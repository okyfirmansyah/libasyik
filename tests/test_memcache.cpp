#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "catch2/catch.hpp"
#include "libasyik/error.hpp"
#include "libasyik/memcache.hpp"
#include "libasyik/service.hpp"
#include "thread_checks.hpp"

namespace asyik {

void _TEST_invoke_memcache(){};

namespace {
using test_clock = std::chrono::steady_clock;

// An entry of a 1-second memcache lives at least 999ms after its last put()
// or get() (timestamps are whole milliseconds).
constexpr std::chrono::milliseconds min_lifetime_1s{990};

// Expects `lookup()` (a memcache at()/get()) to still find an entry equal to
// `expected`. `since` must be taken before the entry's last put()/get().
//
// A loaded CI machine can oversleep far beyond any margin a test leaves, so
// "still cached" cannot be assumed from the sleeps alone: a miss fails the test
// only while the minimum lifetime has not actually elapsed. Returns false when
// the entry legitimately expired, so later checks that rely on it can skip.
// (Checks that entries have expired need no such care: sleeps never return
// early.)
template <typename Lookup, typename T>
bool expect_cached(asyik_test::thread_checks& checks,
                   test_clock::time_point since, Lookup&& lookup,
                   const T& expected)
{
  try {
    auto value = lookup();
    THREAD_REQUIRE(checks, value == expected);
    return true;
  } catch (std::out_of_range&) {
    THREAD_REQUIRE(checks, test_clock::now() - since >= min_lifetime_1s);
    LOG(WARNING) << "memcache entry expired because the test overslept; "
                    "check skipped\n";
    return false;
  }
}

// The same, for the main thread.
template <typename Lookup, typename T>
bool expect_cached(test_clock::time_point since, Lookup&& lookup,
                   const T& expected)
{
  asyik_test::thread_checks checks;
  bool cached = false;
  checks.run(
      [&]() { cached = expect_cached(checks, since, lookup, expected); });
  checks.verify();
  return cached;
}
}  // namespace

TEST_CASE("Testing basic of memcache")
{
  auto as = asyik::make_service();
  auto cache = asyik::make_memcache<std::string, int, 5>(as);

  // basic put-get
  cache->put("1", 1);
  cache->put("2", 2);
  cache->put("3", 3);

  REQUIRE(cache->at("1") == 1);
  REQUIRE(cache->at("2") == 2);
  REQUIRE(cache->at("3") == 3);

  REQUIRE(cache->get("1") == 1);
  REQUIRE(cache->get("2") == 2);
  REQUIRE(cache->get("3") == 3);

  // try out of range
  try {
    auto i = cache->at("4");

    REQUIRE(false);
  } catch (std::out_of_range& e) {
    REQUIRE(true);
  }

  try {
    auto i = cache->get("4");

    REQUIRE(false);
  } catch (std::out_of_range& e) {
    REQUIRE(true);
  }

  cache->put("3", 5);
  REQUIRE(cache->get("3") == 5);
  REQUIRE(cache->at("3") == 5);

  // try erasing an item
  cache->erase("1");
  try {
    auto i = cache->at("1");

    REQUIRE(false);
  } catch (std::out_of_range& e) {
    REQUIRE(true);
  }

  // try clearing all entries
  cache->clear();
  try {
    auto i = cache->at("2");

    REQUIRE(false);
  } catch (std::out_of_range& e) {
    REQUIRE(true);
  }

  // try creating memcache for movable only items
  auto cache2 =
      asyik::make_memcache<std::string, std::unique_ptr<std::string>, 1>(as);
  auto since = test_clock::now();
  cache2->put("1",
              std::move(std::unique_ptr<std::string>(new std::string("test"))));
  auto at_1 = [&]() {
    std::string value = *cache2->at("1");
    LOG(INFO) << "test priontout cache2:" << value << "\n";
    return value;
  };
  expect_cached(since, at_1, std::string("test"));
  asyik::sleep_for(std::chrono::milliseconds(500));
  since = test_clock::now();
  cache2->put(
      "1", std::move(std::unique_ptr<std::string>(new std::string("test2"))));
  auto get_1 = test_clock::now();
  if (expect_cached(
          since, [&]() { return std::string(*cache2->get("1")); },
          std::string("test2")))
    expect_cached(get_1, at_1, std::string("test2"));  // get() refreshed it
  asyik::sleep_for(std::chrono::milliseconds(1100));
  try  // passive pruning
  {
    auto i = cache->at("1");

    REQUIRE(false);
  } catch (std::out_of_range& e) {
    REQUIRE(true);
  }

  // cache->get("1"); //=> throw error
  // cache->at("1"); //=> throw error
  // cache->clear();
  // cache->size();
  // cache->erase();

  // cache->count("1"); //=> doesnt update

  as->stop();
  as->run();
}

TEST_CASE("Testing active pruning mechanism")
{
  auto as = asyik::make_service();
  auto cache = asyik::make_memcache<std::string, int, 1, 50>(as);

  as->execute([cache, as]() {
    // test basic timeouts (items live 1000-1020ms after their last put/get)
    auto put_1 = test_clock::now();
    cache->put("1", 11);
    cache->put("2", 22);
    cache->put("3", 3);
    asyik::sleep_for(std::chrono::milliseconds(800));

    auto get_1 = test_clock::now();
    bool has_1 = expect_cached(put_1, [&]() { return cache->get("1"); }, 11);
    auto put_3 = test_clock::now();
    cache->put("3", 33);  // update and relocate "3" to more recent partition
    asyik::sleep_for(std::chrono::milliseconds(800));

    // get() refreshed "1", so it is expected again only if it was found
    if (has_1) expect_cached(get_1, [&]() { return cache->get("1"); }, 11);
    expect_cached(put_3, [&]() { return cache->get("3"); }, 33);
    // 2 should be out of range
    try {
      auto i = cache->at("2");

      REQUIRE(false);
    } catch (std::out_of_range& e) {
      REQUIRE(true);
    }

    asyik::sleep_for(std::chrono::milliseconds(1040));

    // now "1" should be out of range too
    try {
      auto i = cache->get("1");

      REQUIRE(false);
    } catch (std::out_of_range& e) {
      REQUIRE(true);
    }

    as->stop();
  });

  as->run();
}

TEST_CASE("Testing multithreading")
{
  auto as = asyik::make_service();
  auto cache = asyik::make_memcache_mt<int, int, 1, 50>(as);

  asyik_test::thread_checks checks;
  std::atomic<int> num_done{0};
  for (int i = 0; i < 64; i++)
    as->async([cache, as, i, &checks, &num_done]() {
      checks.run([&]() {
        // test basic timeouts (see "Testing active pruning mechanism")
        auto put_1 = test_clock::now();
        cache->put(i * 10 + 1, 11);
        cache->put(i * 10 + 2, 22);
        cache->put(i * 10 + 3, 3);
        asyik::sleep_for(std::chrono::milliseconds(800));

        auto get_1 = test_clock::now();
        bool has_1 = expect_cached(
            checks, put_1, [&]() { return cache->get(i * 10 + 1); }, 11);
        auto put_3 = test_clock::now();
        cache->put(i * 10 + 3,
                   33);  // update and relocate "3" to more recent partition
        asyik::sleep_for(std::chrono::milliseconds(800));

        if (has_1)
          expect_cached(
              checks, get_1, [&]() { return cache->get(i * 10 + 1); }, 11);
        expect_cached(
            checks, put_3, [&]() { return cache->get(i * 10 + 3); }, 33);
        // 2 should be out of range
        auto is_cached = [&](int key) {
          try {
            cache->at(key);
            return true;
          } catch (std::out_of_range&) {
            return false;
          }
        };
        THREAD_REQUIRE(checks, !is_cached(i * 10 + 2));

        // try erasing an item
        cache->erase(i * 10 + 1);
        THREAD_REQUIRE(checks, !is_cached(i * 10 + 1));
      });

      num_done++;
    });

  as->execute([&num_done, as]() {
    while (num_done < 64) asyik::sleep_for(std::chrono::milliseconds(10));

    as->stop();
  });

  as->run();
  checks.verify();
}

TEST_CASE("Testing long expiry does not overflow")
{
  // 30 days: expiry * 1000 exceeds INT_MAX, which used to wrap negative and
  // expire every entry immediately
  auto as = asyik::make_service();
  auto cache = asyik::make_memcache<int, int, 30 * 24 * 3600>(as);
  auto cache_mt = asyik::make_memcache_mt<int, int, 30 * 24 * 3600>(as);

  as->execute([cache, cache_mt, as]() {
    cache->put(1, 11);
    cache_mt->put(1, 11);
    asyik::sleep_for(std::chrono::milliseconds(50));

    REQUIRE(cache->get(1) == 11);
    REQUIRE(cache->at(1) == 11);
    REQUIRE(cache_mt->get(1) == 11);
    REQUIRE(cache_mt->at(1) == 11);

    as->stop();
  });

  as->run();
}

}  // namespace asyik

TEST_CASE("multi-thread memcache hands out copies, and visit()")
{
  auto as = asyik::make_service();
  auto single = asyik::make_memcache<int, int, 5>(as);
  auto cache = asyik::make_memcache_mt<int, std::string, 5>(as);
  // a reference would dangle once the lock is released
  static_assert(!std::is_reference<decltype(cache->get(0))>::value,
                "multi-thread get() must return a copy");
  static_assert(!std::is_reference<decltype(cache->at(0))>::value,
                "multi-thread at() must return a copy");
  static_assert(std::is_reference<decltype(single->get(0))>::value,
                "single-thread get() still returns a reference");

  // readers and writers on plain threads: values must never be torn
  std::atomic<bool> corrupted{false};
  std::vector<std::thread> threads;
  auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
  for (int t = 0; t < 4; t++)
    threads.emplace_back([&, t]() {
      unsigned n = t;
      while (std::chrono::steady_clock::now() < until) {
        int key = n++ % 4;
        try {
          if (n % 3 == 0) {
            cache->put(key, std::string(64 + n % 64, char('a' + n % 26)));
          } else {
            std::string v = n % 2 ? cache->get(key) : cache->at(key);
            if (v.size() < 64 || v.find_first_not_of(v[0]) != std::string::npos)
              corrupted = true;
          }
        } catch (std::out_of_range&) {
        }
      }
    });
  for (auto& t : threads) t.join();
  REQUIRE(!corrupted);

  as->execute([&]() {
    // stop also when a REQUIRE fails, so a failure cannot hang the test
    struct stopper {
      asyik::service_ptr as;
      ~stopper() { as->stop(); }
    } stop_on_exit{as};

    // keys from 100 on: the threads above used 0-3
    // const at() (used to call itself forever)
    single->put(100, 10);
    const auto& const_single = *single;
    REQUIRE(const_single.at(100) == 10);
    cache->put(100, "one");
    const auto& const_cache = *cache;
    REQUIRE(const_cache.at(100) == "one");

    // in-place access
    REQUIRE(cache->visit(100, [](std::string& v) { v += "!"; }));
    REQUIRE(cache->get(100) == "one!");
    REQUIRE(!cache->visit(101, [](std::string&) { REQUIRE(false); }));

    // non-copyable values
    auto owned = asyik::make_memcache_mt<int, std::unique_ptr<int>, 5>(as);
    owned->put(1, std::make_unique<int>(7));
    int seen = 0;
    REQUIRE(owned->visit(1, [&](std::unique_ptr<int>& p) { seen = *p; }));
    REQUIRE(seen == 7);
  });
  as->run();
}

TEST_CASE("memcache lookups without exceptions, get_or_put, size")
{
  auto as = asyik::make_service();
  auto single = asyik::make_memcache<std::string, std::string, 5>(as);
  auto multi = asyik::make_memcache_mt<std::string, std::string, 5>(as);

  as->execute([&]() {
    struct stopper {
      asyik::service_ptr as;
      ~stopper() { as->stop(); }
    } stop_on_exit{as};

    auto check = [](auto& cache) {
      // put() takes lvalues too
      std::string value = "v1";
      cache->put("a", value);
      REQUIRE(value == "v1");
      REQUIRE(cache->contains("a"));
      REQUIRE(!cache->contains("b"));

      REQUIRE(cache->try_get("a") == std::optional<std::string>("v1"));
      REQUIRE(!cache->try_get("b"));

      // get_or_put: existing value wins, missing one is created
      int made = 0;
      auto make = [&made]() {
        made++;
        return std::string("made");
      };
      REQUIRE(cache->get_or_put("a", make) == "v1");
      REQUIRE(cache->get_or_put("b", make) == "made");
      REQUIRE(cache->get_or_put("b", make) == "made");
      REQUIRE(made == 1);

      REQUIRE(cache->size() == 2);
      REQUIRE(cache->erase("a"));
      REQUIRE(!cache->erase("a"));
      REQUIRE(cache->size() == 1);
      cache->clear();
      REQUIRE(cache->size() == 0);
    };
    check(single);
    check(multi);

    // single-thread get_or_put() hands out the stored value itself
    single->get_or_put("ref", []() { return std::string("x"); }) += "y";
    REQUIRE(single->at("ref") == "xy");
  });
  as->run();
}

TEST_CASE("multi-thread memcache get_or_put creates each value once")
{
  auto as = asyik::make_service();
  auto cache = asyik::make_memcache_mt<int, int, 5>(as);
  std::atomic<int> made{0};

  std::vector<std::thread> threads;
  for (int t = 0; t < 8; t++)
    threads.emplace_back([&]() {
      for (int i = 0; i < 2000; i++) {
        int key = i % 50;
        int v = cache->get_or_put(key, [&made, key]() {
          made++;
          return key * 10;
        });
        if (v != key * 10) made += 1000;  // wrong value: fail below
      }
    });
  for (auto& t : threads) t.join();
  REQUIRE(made == 50);
  REQUIRE(cache->size() == 50);
}
