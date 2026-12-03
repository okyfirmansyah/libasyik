#ifndef LIBASYIK_TESTS_THREAD_CHECKS_HPP
#define LIBASYIK_TESTS_THREAD_CHECKS_HPP

#include <atomic>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <string>

#include "catch2/catch.hpp"

namespace asyik_test {

// Catch2 assertions are not thread-safe, and a failing one that throws into an
// ignored future goes unnoticed. Code outside the main thread uses
// THREAD_REQUIRE inside run(); the main thread calls verify() at the end.
class thread_checks {
 public:
  // Runs `body` and records any exception it throws.
  template <typename F>
  void run(F&& body)
  {
    try {
      body();
    } catch (const failure&) {
      // already recorded
    } catch (const std::exception& e) {
      add(std::string("unexpected exception: ") + e.what());
    } catch (...) {
      add("unexpected exception");
    }
  }

  // Use THREAD_REQUIRE. Throws when the check fails.
  void require(bool ok, const char* expr, const char* file, int line)
  {
    num_checks++;
    if (ok) return;
    add(std::string(file) + ":" + std::to_string(line) + ": " + expr);
    throw failure(expr);
  }

  // Main thread only, when no other thread uses this object any more.
  void verify()
  {
    std::lock_guard<std::mutex> l(mtx);
    INFO("first failure: " << first_failure);
    REQUIRE(num_failures == 0);
    REQUIRE(num_checks > 0);
  }

 private:
  struct failure : std::runtime_error {
    using std::runtime_error::runtime_error;
  };

  void add(const std::string& what)
  {
    std::lock_guard<std::mutex> l(mtx);
    if (!num_failures++) first_failure = what;
  }

  std::mutex mtx;
  std::string first_failure;
  int num_failures = 0;
  std::atomic<int> num_checks{0};
};

}  // namespace asyik_test

#define THREAD_REQUIRE(checks, ...)                                        \
  (checks).require(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, \
                   __LINE__)

#endif
