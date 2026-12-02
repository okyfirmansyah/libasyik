#ifndef LIBASYIK_ASYIK_SQL_HPP
#define LIBASYIK_ASYIK_SQL_HPP

#include <atomic>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "aixlog.hpp"
#include "asyik_fwd.hpp"
#include "boost/algorithm/string/predicate.hpp"
#include "boost/fiber/all.hpp"
#include "common.hpp"
#include "internal/soci_internal.hpp"
#include "service.hpp"
#include "soci-postgresql.h"
#include "soci-sqlite3.h"
#include "soci.h"

namespace fibers = boost::fibers;
using fiber = boost::fibers::fiber;

namespace asyik {
void _TEST_invoke_sql();

static auto& sql_backend_postgresql = soci::postgresql;
static auto& sql_backend_sqlite3 = soci::sqlite3;

template <typename F, typename C>
sql_pool_ptr make_sql_pool(F&& factory, C&& connectString, size_t num_pool = 2);

class sql_pool : public std::enable_shared_from_this<sql_pool> {
 private:
  struct private_ {};

 public:
  ~sql_pool(){};
  sql_pool& operator=(const sql_pool&) = delete;
  sql_pool() = delete;
  sql_pool(const sql_pool&) = delete;
  sql_pool(sql_pool&&) = default;
  sql_pool& operator=(sql_pool&&) = default;

  sql_pool(struct private_) : health_check_period(60){};
  sql_session_ptr get_session(service_ptr as);
  void set_health_check_period(int sec) { health_check_period = sec; }

 private:
  fibers::mutex mtx_;
  std::list<std::unique_ptr<soci::session>> soci_sessions;
  std::atomic<int> health_check_period;

  friend class sql_session;
  template <typename F, typename C>
  friend sql_pool_ptr make_sql_pool(F&&, C&&, size_t);
};

template <typename F, typename C>
sql_pool_ptr make_sql_pool(F&& factory, C&& connectString, size_t num_pool)
{
  auto p = std::make_shared<sql_pool>(sql_pool::private_{});

  for (size_t i = 0; i < num_pool; i++) {
    std::lock_guard<fibers::mutex> l(p->mtx_);

    std::unique_ptr<soci::session> s(new soci::session(
        std::forward<F>(factory), std::forward<C>(connectString)));
    p->soci_sessions.push_back(std::move(s));
  };

  std::thread th([w = sql_pool_wptr(p), &f = std::forward<F>(factory),
                  connectString = std::string{connectString}]() {
    int i = 0;
    while (true) {
      sql_pool_ptr p;
      sleep_for(std::chrono::seconds(1));
      if ((p = w.lock())) {
        if (++i >= p->health_check_period) {
          i = 0;
          // test every soci_session here
          std::unique_lock<fibers::mutex> l(p->mtx_);
          auto sessions = std::move(p->soci_sessions);
          p->soci_sessions.resize(0);
          while (sessions.size()) {
            auto sql = std::move(sessions.front());
            sessions.pop_front();
            l.unlock();
            try {
              *sql << "SELECT 1;";
              l.lock();
              p->soci_sessions.push_back(std::move(sql));
            } catch (std::exception& e) {
              try {
                LOG(WARNING) << "health check failed: " << e.what()
                             << "\nrenew SOCI session...\n";

                std::unique_ptr<soci::session> s(
                    new soci::session(std::forward<F>(f), connectString));
                l.lock();
                p->soci_sessions.push_back(std::move(s));
              } catch (std::exception& e) {
                LOG(WARNING)
                    << "renew SOCI session failed: " << e.what() << "\n";
                l.lock();
                p->soci_sessions.push_back(std::move(sql));
              }
            }
          }
        }
        p.reset();
      } else
        break;
    }
  });
  th.detach();

  return p;
}  // namespace asyik

class sql_session : public std::enable_shared_from_this<sql_session> {
 private:
  struct private_ {};

 public:
  ~sql_session()
  {
    // ensure any active LISTEN handlers are removed and watcher stopped
    try {
      unlisten_all();
    } catch (...) {
    }
    if (auto p = pool.lock()) {
      std::lock_guard<fibers::mutex> l(p->mtx_);
      p->soci_sessions.push_back(std::move(soci_session));
    }
  }
  sql_session& operator=(const sql_session&) = delete;
  sql_session() = delete;
  sql_session(const sql_session&) = delete;
  sql_session(sql_session&&) = default;
  sql_session& operator=(sql_session&&) = default;

  sql_session(struct private_){};

  using notify_handler_t = std::function<void(const std::string& channel,
                                              const std::string& payload)>;

  // Start listening on a Postgre channel. The handler will be invoked
  // whenever a notification on `channel` is received. This only declares
  // the interface; the implementation is postgres-specific and will be
  // provided in the .cpp file.
  void listen(const std::string& channel, notify_handler_t handler);

  // Stop listening on a previously listened channel.
  void unlisten(const std::string& channel);

  // Stop listening on all channels.
  void unlisten_all();

  template <typename... Args>
  void query(string_view s, Args&&... args)
  {
    service
        ->async([&args..., s, self = this]() {
          self->with_connection([&]() {
            ((*self->soci_session << s), ..., std::forward<Args>(args));
          });
        })
        .get();
  };

  /// Execute a query and return a rowset for multi-row iteration.
  ///
  /// Unlike query(), which works best for INSERT/UPDATE or single-row SELECT
  /// with soci::into(), query_rows() returns a soci::rowset<soci::row> that
  /// can be iterated with a range-for loop.
  ///
  /// Example:
  ///   auto rs = ses->query_rows("SELECT id, name FROM persons");
  ///   for (const auto& r : rs) {
  ///       int id = r.get<int>(0);
  ///       std::string name = r.get<std::string>(1);
  ///   }
  ///
  /// With bind parameters:
  ///   auto rs = ses->query_rows("SELECT * FROM persons WHERE id > :min",
  ///                             soci::use(min_id));
  template <typename... Args>
  soci::rowset<soci::row> query_rows(string_view s, Args&&... args)
  {
    return service
        ->async([&args..., s, self = this]() {
          return self->with_connection([&]() {
            soci::rowset<soci::row> rs = ((self->soci_session->prepare << s),
                                          ..., std::forward<Args>(args));
            return rs;
          });
        })
        .get();
  };

  void begin();
  void commit();
  void rollback();

 private:
  sql_pool_wptr pool;
  service_ptr service;

 public:
  std::unique_ptr<soci::session> soci_session;

  // notification handlers registered via `listen`.
  fibers::mutex notify_mtx;
  std::unordered_map<std::string, notify_handler_t> notify_handlers;
  // Asio object used to watch a duplicate of the libpq socket (created when
  // needed). Windows has no posix::stream_descriptor, so wrap it as a socket.
#ifdef _WIN32
  using notify_stream_type = asio::ip::tcp::socket;
#else
  using notify_stream_type = asio::posix::stream_descriptor;
#endif
  std::unique_ptr<notify_stream_type> notify_stream;
  // retries the watcher while a query holds the connection
  std::unique_ptr<asio::steady_timer> notify_retry;
  std::atomic<bool> notify_running{false};

 private:
  // libpq connections are not thread-safe: queries run on async() workers
  // while the LISTEN watcher reads notifications on the service thread.
  // Every use of the connection holds this lock. It is a thread mutex: never
  // suspend the fiber while holding it, or another fiber of the same worker
  // can wait for it and block the only thread able to release it.
  std::mutex conn_mtx;

  // Notifications read from the connection, not yet handed to their handlers.
  // Never suspend while holding pending_mtx either.
  std::mutex pending_mtx;
  std::deque<std::pair<std::string, std::string>> pending_notifications;
  bool delivering = false;

  // Moves the notifications libpq has received to pending_notifications; the
  // caller holds conn_mtx. Queries call it too, since a query reads whatever
  // arrives on the connection while it runs.
  void collect_notifications();

  // Hands pending notifications to their handlers. Can suspend the fiber: the
  // caller must not hold conn_mtx.
  void deliver_notifications();

  // Runs f holding the connection, then delivers what arrived meanwhile.
  template <typename F>
  auto with_connection(F&& f) -> decltype(f())
  {
    std::unique_lock<std::mutex> l(conn_mtx);
    if constexpr (std::is_void_v<decltype(f())>) {
      f();
      collect_notifications();
      l.unlock();
      deliver_notifications();
    } else {
      auto result = f();
      collect_notifications();
      l.unlock();
      deliver_notifications();
      return result;
    }
  }

  friend class sql_pool;
};

class sql_transaction : public std::enable_shared_from_this<sql_transaction> {
 public:
  ~sql_transaction()
  {
    if (!handled) rollback();
  }
  sql_transaction& operator=(const sql_transaction&) = delete;
  sql_transaction() = delete;
  sql_transaction(const sql_transaction&) = delete;
  sql_transaction(sql_transaction&&) = default;
  sql_transaction& operator=(sql_transaction&&) = default;

  sql_transaction(sql_session_ptr ses) : session(ses), handled(false)
  {
    session->begin();
  };

  void begin()
  {
    handled = false;
    session->begin();
  }

  void commit()
  {
    session->commit();
    handled = true;
  }

  void rollback()
  {
    session->rollback();
    handled = true;
  }

 private:
  sql_session_ptr session;
  bool handled;

  friend class sql_session;
};

}  // namespace asyik

#endif
