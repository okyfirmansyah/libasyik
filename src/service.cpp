#include "libasyik/service.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <regex>
#ifdef _WIN32
#include <windows.h>
// (timeapi.h must follow windows.h)
#include <timeapi.h>
#endif

#include "aixlog.hpp"
#include "boost/fiber/all.hpp"
#include "libasyik/asyik_round_robin.hpp"
#include "libasyik/tls.hpp"

namespace ip = boost::asio::ip;
namespace asio = boost::asio;
namespace fibers = boost::fibers;
namespace beast = boost::beast;

namespace asyik {
std::chrono::time_point<std::chrono::high_resolution_clock>
    service::start;  //!!!

std::shared_ptr<fibers::buffered_channel<std::function<void()>>> service::tasks;
std::shared_ptr<AixLog::Sink> service::default_log_sink;

service::service(struct service::private_&&)
    : stopped(false),
      io_service(),
      strand(io_service),
      execute_tasks(
          std::make_shared<fibers::buffered_channel<std::function<void()>>>(
              1024))
{
  // services can be created by several threads at once
  static std::once_flag log_once;
  std::call_once(log_once, []() {
    default_log_sink =
        AixLog::Log::init<AixLog::SinkCout>(AixLog::Severity::info);
  });
  fibers::use_scheduling_algorithm<asyik::asyik_round_robin>();
  execute_task_count = 0;
}

tls::client_context_ptr service::get_tls_client_context() const
{
  if (auto ctx = std::atomic_load(&tls_client_context)) return ctx;
  return tls::default_client_context();
}

service_ptr make_service()
{
  return std::make_shared<service>(service::private_{});
}

std::atomic<uint32_t> service::async_task_started;
std::atomic<uint32_t> service::async_task_terminated;
std::atomic<uint32_t> service::async_task_error;
std::atomic<uint32_t> service::async_queue_size;

async_stats service::get_async_stats()
{
  async_stats stats;

  stats.task_started = async_task_started;
  stats.task_terminated = async_task_terminated;
  stats.task_error = async_task_error;
  stats.queue_size = async_queue_size;

  return stats;
}

#ifdef _WIN32
namespace {
// Windows rounds every timed wait up to the system tick (~15.6ms by default),
// which would turn the run loop's 100us/5ms idle sleeps and asyik::sleep_for
// into 15.6ms stalls. Request 1ms timer resolution while a service runs.
struct timer_resolution_guard {
  timer_resolution_guard() { timeBeginPeriod(1); }
  ~timer_resolution_guard() { timeEndPeriod(1); }
};
}  // namespace
#endif

thread_local service_wptr service::active_service;
void service::run(bool stop_on_complete)
{
  BOOST_ASSERT_MSG(!stopped,
                   "Re-run already stopped service is not supported, please "
                   "use different thread and create new service!");
#ifdef _WIN32
  timer_resolution_guard timer_resolution;
#endif

  service::active_service = shared_from_this();
  fiber fb([as = shared_from_this()]() {
    std::function<void()> tsk;
    while (!as->stopped && boost::fibers::channel_op_status::closed !=
                               as->execute_tasks->pop(tsk)) {
      as->active_fiber_count.fetch_add(1, std::memory_order_relaxed);
      fiber fb(std::allocator_arg, as->fiber_stack_pool_,
               [tsk_in = std::move(tsk), as]() mutable {
                 // RAII guard: decrement the counter when this fiber finishes,
                 // regardless of exceptions. The guard destructor runs inside
                 // the still-active fiber (before Boost.Fiber GC takes over),
                 // so the decrement is always visible to the post-drain wait
                 // loop.
                 struct FiberGuard {
                   std::atomic<int>& ctr;
                   ~FiberGuard() noexcept
                   {
                     ctr.fetch_sub(1, std::memory_order_release);
                   }
                 } guard{as->active_fiber_count};

                 tsk_in();

                 // Eagerly destroy captured objects (beast streams, websockets,
                 // any Asio-registered handles) HERE, while this fiber is still
                 // executing and the io_context is provably alive.  When
                 // Boost.Fiber later reclaims this fiber's context, tsk_in is
                 // already empty so its destructor is a no-op and the
                 // use-after-free race is eliminated.
                 tsk_in = {};
               });
      fb.detach();
    }
  });

  // in-thread io_service loop
  // Use adaptive sleep to avoid busy-polling and excessive clock_gettime
  // syscalls, which are especially expensive on VPS/cloud environments where
  // clock_gettime may not be handled by vDSO and becomes a real syscall.
  int idle_count = 0;
  while (!stopped && (!stop_on_complete || execute_task_count > 0)) {
    if (io_service.poll()) {
      idle_count = 0;
    } else {
      idle_count++;
      if (idle_count < 100) {
        // brief spin phase: yield to other fibers quickly
        boost::this_fiber::yield();
      } else if (idle_count < 200) {
        // short sleep phase (use boost directly to avoid check_interrupt
        // in the service run-loop; the main fiber must not be interrupted)
        boost::this_fiber::sleep_for(std::chrono::microseconds(100));
      } else {
        // deep idle: sleep longer to minimize CPU/syscall overhead
        boost::this_fiber::sleep_for(std::chrono::milliseconds(5));
      }
    }
    if (!stopped && (!stop_on_complete || execute_task_count > 0))
      io_service.restart();
  }

  execute_tasks->close();

  // The drain phases below keep polling while fibers finish. poll() stops the
  // io_context whenever it runs out of work (e.g. every fiber is in
  // sleep_for), after which it returns immediately until restart(): an async
  // operation a fiber starts after that would never complete, leaving the
  // fiber suspended forever (and the thread hanging at exit).
  auto drain_poll = [this]() {
    if (io_service.stopped()) io_service.restart();
    io_service.poll();
  };

  // Phase 1: drain the task channel – give all dispatched-but-not-yet-started
  // fibers a chance to pick up their task and begin executing.
  for (int i = 0; i < 200; i++) {
    drain_poll();
    boost::this_fiber::yield();
  }

  fb.join();

  // The dispatcher leaves once `stopped` is set, with whatever was queued
  // behind stop(). Those tasks will not run: destroy them, so that their
  // promises break and nobody waits for them forever. The queue is closed, so
  // none can follow. Must precede phase 2, whose fibers may be waiting.
  // (Modelled in formal/ServiceLifecycle.tla.)
  {
    std::function<void()> discarded;
    while (execute_tasks->try_pop(discarded) ==
           boost::fibers::channel_op_status::success)
      discarded = {};
  }

  // Phase 2: wait until every active fiber has both finished executing its task
  // AND destroyed its captured objects (tsk_in = {} above). This guarantees
  // that Asio-registered objects (beast websocket streams, etc.) are destroyed
  // while the io_context is still alive, preventing the use-after-free crash
  // that occurs when Boost.Fiber defers context-reclaim past io_context
  // teardown.
  {
    // Phase 2a: graceful wait — give fibers a chance to finish normally.
    const auto graceful_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (active_fiber_count.load(std::memory_order_acquire) > 0) {
      if (std::chrono::steady_clock::now() > graceful_deadline) {
        break;
      }
      drain_poll();
      boost::this_fiber::yield();
    }

    // Phase 2b: forceful — if fibers are still alive, activate the scheduler
    // stop flag so that any worker fiber reaching a suspension point
    // (check_interrupt) will throw operation_aborted and unwind.
    if (active_fiber_count.load(std::memory_order_acquire) > 0) {
      LOG(INFO) << "service::run(): "
                << active_fiber_count.load(std::memory_order_relaxed)
                << " fiber(s) still active, triggering scheduler stop\n";
      auto* sched = asyik_round_robin::current();
      if (sched) sched->request_stop();

      const auto force_deadline =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
      while (active_fiber_count.load(std::memory_order_acquire) > 0) {
        if (std::chrono::steady_clock::now() > force_deadline) {
          LOG(WARNING)
              << "service::run(): "
              << active_fiber_count.load(std::memory_order_relaxed)
              << " fiber(s) still active after scheduler stop, forcing exit\n";
          break;
        }
        drain_poll();
        boost::this_fiber::yield();
      }
    }

    // Final flush: any deregistrations queued by the last batch of fiber
    // completions are processed here, before the io_context is destroyed.
    for (int i = 0; i < 20; i++) {
      drain_poll();
      boost::this_fiber::yield();
    }
  }

  service::active_service.reset();
}

void service::init_workers()
{
  // async() calls this when the pool is not up yet, which several threads
  // can see at once: each used to start its own pool
  static std::once_flag once;
  std::call_once(once, []() {
    // Get thread multiplier from environment variable, default to 5
    int multiplier = 5;
    const char* env_multiplier = std::getenv("ASYIK_THREAD_MULTIPLIER");
    if (env_multiplier != nullptr) {
      multiplier = std::atoi(env_multiplier);
      if (multiplier <= 0) {
        multiplier = 5;  // fallback to default if invalid value
      }
    }

    int pool_size = std::thread::hardware_concurrency() * multiplier;
    std::atomic_store(
        &tasks,
        std::make_shared<fibers::buffered_channel<std::function<void()>>>(
            1024));
    is_workers_initiated(true);

    for (std::size_t i = 0; i < (size_t)pool_size; ++i) {
      std::thread th([]() {
        std::function<void()> tsk;
        auto safe_tasks = std::atomic_load(&tasks);
        while (boost::fibers::channel_op_status::closed !=
               safe_tasks->pop(tsk)) {
          async_queue_size--;
          fiber fb([tsk_in = std::move(tsk)]() {
            async_task_started++;
            tsk_in();
            async_task_terminated++;
          });

          fb.detach();
        };
      });
      th.detach();
    };
  });
}
}  // namespace asyik
