// Checks apps/bench_round.hpp's rounds, which share pinned_round: timed_round (mem_bench's)
// counts the bytes a reader completes after the stop request over the time they took, not
// over the requested round; run_round (tiered_ivf_bench's) hands out every query once, also
// when one thread fails before the start; and an error comes back after every thread has
// joined. The readers sleep instead of reading memory, so the test times the accounting,
// not a machine.
#include "bench_round.hpp"

#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <thread>
#include <vector>

#include "catch2/catch.hpp"

namespace {

using rabitq_cxl::bench::run_round;
using rabitq_cxl::bench::timed_round;
using std::chrono::milliseconds;

// The CPUs this process may run on, at most `count` of them.
std::vector<int> allowed_cpus(std::size_t count) {
    cpu_set_t set;
    REQUIRE(sched_getaffinity(0, sizeof(set), &set) == 0);
    std::vector<int> cpus;
    for (int cpu = 0; cpu < CPU_SETSIZE && cpus.size() < count; ++cpu) {
        if (CPU_ISSET(cpu, &set)) {
            cpus.push_back(cpu);
        }
    }
    return cpus;
}

// Waits for the stop request, then goes on for `extra` before returning `bytes`, as a
// reader does that finishes a long batch after the round.
std::size_t late_reader(
    const std::atomic<bool>& stop, milliseconds extra, std::size_t bytes
) {
    while (!stop.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(milliseconds(1));
    }
    std::this_thread::sleep_for(extra);
    return bytes;
}

}  // namespace

// 140 MB completed 40 ms after a 100 ms round took at least 140 ms: at most 1 GB/s. Timing
// the round alone, as before, gave 1.4.
TEST_CASE("bytes completed after the stop request count over the time they took") {
    const auto cpus = allowed_cpus(1);
    const double gbps =
        timed_round(cpus, milliseconds(100), [](std::size_t, const auto& stop) {
            return late_reader(stop, milliseconds(40), 140'000'000);
        });
    CHECK(gbps <= 1.0);
    CHECK(gbps > 0.1);  // the round did not take ten times as long
}

// Every reader's bytes count, over the time to the last reader's return.
TEST_CASE("a round spans to the last reader's return") {
    const auto cpus = allowed_cpus(2);
    if (cpus.size() < 2) {
        SUCCEED("one CPU only");
        return;
    }
    const double gbps =
        timed_round(cpus, milliseconds(100), [](std::size_t t, const auto& stop) {
            return late_reader(stop, milliseconds(t == 0 ? 0 : 60), 80'000'000);
        });
    CHECK(gbps <= 1.0);  // 160 MB over at least 160 ms
    CHECK(gbps > 0.1);
}

// A reader's error is rethrown once all threads have joined.
TEST_CASE("a reader's error is rethrown after the round") {
    const auto cpus = allowed_cpus(2);
    CHECK_THROWS_AS(
        timed_round(
            cpus,
            milliseconds(10),
            [](std::size_t t, const auto& stop) -> std::size_t {
                if (t == 0) {
                    throw std::runtime_error("reader failed");
                }
                return late_reader(stop, milliseconds(0), 1);
            }
        ),
        std::runtime_error
    );
}

// Every query runs once, on the threads that started, and prepare ran on each thread first.
TEST_CASE("run_round hands out every query once") {
    const auto cpus = allowed_cpus(4);
    constexpr std::size_t kQueries = 1000;
    std::vector<std::atomic<int>> runs(kQueries);
    std::vector<std::atomic<bool>> prepared(cpus.size());
    std::atomic<bool> unprepared_search{false};
    const double seconds = run_round(
        cpus,
        kQueries,
        [&](std::size_t t) { prepared[t].store(true); },
        [&](std::size_t t, std::size_t q) {
            if (!prepared[t].load()) {
                unprepared_search.store(true);
            }
            runs[q].fetch_add(1);
        }
    );
    CHECK(seconds >= 0.0);
    CHECK_FALSE(unprepared_search.load());
    for (const auto& count : runs) {
        CHECK(count.load() == 1);
    }
}

// A thread whose prepare throws runs no query; the others drain them all, and the error
// comes back after the round.
TEST_CASE("run_round rethrows a prepare error after the others drained the queries") {
    const auto cpus = allowed_cpus(2);
    if (cpus.size() < 2) {
        SUCCEED("one CPU only");
        return;
    }
    constexpr std::size_t kQueries = 200;
    std::atomic<std::size_t> done{0};
    std::atomic<bool> failed_thread_searched{false};
    CHECK_THROWS_AS(
        run_round(
            cpus,
            kQueries,
            [](std::size_t t) {
                if (t == 0) {
                    throw std::runtime_error("prepare failed");
                }
            },
            [&](std::size_t t, std::size_t /*q*/) {
                if (t == 0) {
                    failed_thread_searched.store(true);
                }
                done.fetch_add(1);
            }
        ),
        std::runtime_error
    );
    CHECK_FALSE(failed_thread_searched.load());
    CHECK(done.load() == kQueries);
}
