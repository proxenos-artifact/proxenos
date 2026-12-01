#pragma once

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <functional>
#include <numeric>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "rabitq_cxl/numa_buffer.hpp"

namespace rabitq_cxl::bench {

using Clock = std::chrono::steady_clock;

// A fraction with three decimals, or - for none, as the programs print them.
inline std::string fraction_text(std::optional<double> fraction) {
    char text[16] = "-";
    if (fraction) {
        std::snprintf(text, sizeof(text), "%.3f", *fraction);
    }
    return text;
}

// A buffer's placement check as the programs print it: the fraction of its sampled pages on
// their nodes (- if none was sampled), and the counts of sampled and misplaced pages (- for
// a buffer left to the process memory policy, where no page was probed).
struct PlacementText {
    std::string on_node;
    std::string sampled;
    std::string misplaced;
};

inline PlacementText placement_text(const PlacementCheck& check) {
    const bool bound = check.probed > 0;
    return {
        fraction_text(check.fraction()),
        bound ? std::to_string(check.sampled) : "-",
        bound ? std::to_string(check.misplaced) : "-"
    };
}

inline double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    return values.size() % 2 == 1 ? values[middle]
                                  : (values[middle - 1] + values[middle]) / 2;
}

inline void pin_current_thread(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    const int error = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    if (error != 0) {
        throw std::system_error(error, std::generic_category(), "pthread_setaffinity_np");
    }
}

// Runs f, returning what it threw.
template <typename F>
std::exception_ptr attempt(F f) {
    try {
        f();
    } catch (...) { return std::current_exception(); }
    return nullptr;
}

// When a round started and when its last thread finished.
struct RoundSpan {
    Clock::time_point begin;
    Clock::time_point end;

    [[nodiscard]] double seconds() const {
        return std::chrono::duration<double>(end - begin).count();
    }
};

// Runs body(thread) on one thread pinned to each CPU. Each thread pins itself and runs
// prepare(thread); once all have, they start body together, and the calling thread runs
// meanwhile(), which must not throw, then joins them. Returns the span from the common
// start to the last thread's finish. If a thread cannot be created, the ones that were are
// released without running body, joined, and the error rethrown; otherwise the first error
// of any thread is rethrown after all have joined.
template <typename Prepare, typename Body, typename Meanwhile>
RoundSpan pinned_round(
    const std::vector<int>& cpus, Prepare prepare, Body body, Meanwhile meanwhile
) {
    std::atomic<std::size_t> ready{0};
    std::atomic<bool> start{false};
    std::atomic<bool> abandoned{false};
    std::vector<Clock::time_point> finish(cpus.size());
    std::vector<std::exception_ptr> errors(cpus.size());
    std::vector<std::thread> threads;
    threads.reserve(cpus.size());
    const auto join = [&] {
        for (auto& thread : threads) {
            thread.join();
        }
    };
    try {
        for (std::size_t t = 0; t < cpus.size(); ++t) {
            threads.emplace_back([&, t] {
                errors[t] = attempt([&] {
                    pin_current_thread(cpus[t]);
                    prepare(t);
                });
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {}
                if (!errors[t] && !abandoned.load(std::memory_order_relaxed)) {
                    errors[t] = attempt([&] { body(t); });
                }
                finish[t] = Clock::now();
            });
        }
    } catch (...) {
        abandoned.store(true, std::memory_order_relaxed);
        start.store(true, std::memory_order_release);
        join();
        throw;
    }
    while (ready.load(std::memory_order_acquire) < cpus.size()) {}
    const Clock::time_point begin = Clock::now();
    start.store(true, std::memory_order_release);
    meanwhile();
    join();
    for (const auto& error : errors) {
        if (error) {
            std::rethrow_exception(error);
        }
    }
    return {begin, *std::max_element(finish.begin(), finish.end())};
}

// Runs search(thread, query) for queries 0..nq-1 on one thread per CPU, handing out queries
// dynamically. prepare(thread) runs on each pinned thread before the clock starts. Returns
// the wall time from the common start to the last thread's finish (see pinned_round).
template <typename Prepare, typename Search>
double run_round(
    const std::vector<int>& cpus, std::size_t nq, Prepare prepare, Search search
) {
    std::atomic<std::size_t> next{0};
    const auto drain = [&](std::size_t t) {
        for (std::size_t q = next.fetch_add(1, std::memory_order_relaxed); q < nq;
             q = next.fetch_add(1, std::memory_order_relaxed)) {
            search(t, q);
        }
    };
    return pinned_round(cpus, prepare, drain, [] {}).seconds();
}

// A reader of thread t: reads until stop and returns the bytes it completed, counting only
// whole batches, so the bytes it returns were read before it returned.
using Reader = std::function<std::size_t(std::size_t, const std::atomic<bool>&)>;

// Runs read(thread, stop) on one thread pinned to each CPU, asks them to stop after
// `length`, and returns the GB/s (1e9 bytes per second) of all the bytes they completed
// over the time they took: from the common start to the last reader's return, since a
// reader finishes its batch after the stop request and those bytes take that time. Errors
// as in pinned_round.
inline double timed_round(
    const std::vector<int>& cpus, std::chrono::nanoseconds length, const Reader& read
) {
    std::atomic<bool> stop{false};
    std::vector<std::size_t> bytes(cpus.size(), 0);
    const RoundSpan span = pinned_round(
        cpus,
        [](std::size_t) {},
        [&](std::size_t t) { bytes[t] = read(t, stop); },
        [&] {
            std::this_thread::sleep_for(length);
            stop.store(true, std::memory_order_relaxed);
        }
    );
    const auto total = std::accumulate(bytes.begin(), bytes.end(), std::size_t{0});
    return static_cast<double>(total) / span.seconds() / 1e9;
}

}  // namespace rabitq_cxl::bench
