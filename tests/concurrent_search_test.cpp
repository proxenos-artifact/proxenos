// Checks searches that run at once against RaBitQ-Library's own search. kThreads threads
// search every query kRounds times, with the windows and the top-k and nprobe settings in
// turn, each thread with a kDelegated Searcher on one RefineService of kWorkers workers and
// with a Searcher for kInline and kLookahead, every other thread on a replica of the index.
// Every result
// must equal the reference, computed before the threads start, in IDs and distances bit for
// bit. The workers poll continuously and every thread runs on a CPU of its own: with fewer
// than kWorkers + kThreads allowed CPUs the check does not run (tests/not_run.hpp).
// Catch2's assertions are not thread-safe, so the threads collect what differs and the test
// case checks it after they end.
#include <atomic>
#include <cstdint>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "catch2/catch.hpp"
#include "not_run.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"
#include "synthetic_index.hpp"

namespace {

using rabitq_cxl::RefineMode;

constexpr std::size_t kNumPoints = 4000;
constexpr std::size_t kDim = 100;
constexpr std::size_t kClusters = 21;  // the last one gets no point
constexpr std::size_t kQueries = 40;
constexpr std::size_t kTotalBits = 8;
constexpr std::size_t kWindows[] = {0, 1, 5, 64};
constexpr std::size_t kMaxWindow = 64;
constexpr std::size_t kThreads = 4;
constexpr std::size_t kWorkers = 2;
constexpr std::size_t kRounds = 8;

// Query q searches with kSettings[q % 3] and kWindows[q % 4], so every pair occurs: from
// one point of one cluster to a hundred over every cluster, the empty one included.
struct Setting {
    std::size_t k;
    std::size_t nprobe;
};
constexpr Setting kSettings[] = {{10, 3}, {1, 1}, {100, kClusters}};

struct Results {
    std::vector<std::uint32_t> ids;
    std::vector<float> distances;
};

// What every thread shares: the index and its replica, the service and the reference
// results.
struct Shared {
    const rabitq_cxl::TieredIvf& index;
    const rabitq_cxl::TieredIvf& replica;
    rabitq_cxl::RefineService& service;
    const std::vector<float>& queries;
    const std::vector<Results>& expected;
    std::atomic<std::size_t>& arrived;  // threads at the start line
};

// One thread's searches, on the index or its replica; returns a description of each result
// that differs.
std::vector<std::string> search_all(
    const Shared& shared, const rabitq_cxl::TieredIvf& index, int cpu
) {
    std::vector<std::string> failures;
    if (!synthetic::pin_current_thread(cpu)) {
        failures.push_back("cannot pin a thread to CPU " + std::to_string(cpu));
    }
    rabitq_cxl::Searcher delegated(index, &shared.service);
    rabitq_cxl::Searcher local(index);
    struct Arm {
        RefineMode mode;
        rabitq_cxl::Searcher* searcher;
        const char* name;
    };
    const Arm arms[] = {
        {RefineMode::kDelegated, &delegated, "delegated"},
        {RefineMode::kInline, &local, "inline"},
        {RefineMode::kLookahead, &local, "lookahead"},
    };
    Results actual;
    ++shared.arrived;  // start together, so that the searches overlap
    while (shared.arrived.load() < kThreads) {
        std::this_thread::yield();
    }
    for (std::size_t round = 0; round < kRounds; ++round) {
        for (std::size_t q = 0; q < kQueries; ++q) {
            const std::size_t window = kWindows[q % std::size(kWindows)];
            const Setting setting = kSettings[q % std::size(kSettings)];
            actual.ids.resize(setting.k);
            actual.distances.resize(setting.k);
            for (const Arm& arm : arms) {
                arm.searcher->search(
                    shared.queries.data() + q * kDim,
                    {setting.k, setting.nprobe, arm.mode, window},
                    actual.ids.data(),
                    actual.distances.data()
                );
                const Results& expected = shared.expected[q];
                if (!synthetic::same_results(
                        actual.ids, actual.distances, expected.ids, expected.distances
                    )) {
                    failures.push_back(
                        std::string(arm.name) + " k " + std::to_string(setting.k) +
                        " nprobe " + std::to_string(setting.nprobe) + " window " +
                        std::to_string(window) + ", round " + std::to_string(round) +
                        ", query " + std::to_string(q)
                    );
                }
            }
        }
    }
    return failures;
}

// RaBitQ-Library's results of every query, computed before any thread starts.
std::vector<Results> reference_results(
    const synthetic::Index& built, const std::vector<float>& queries
) {
    std::vector<Results> expected(kQueries);
    for (std::size_t q = 0; q < kQueries; ++q) {
        const Setting setting = kSettings[q % std::size(kSettings)];
        expected[q] = {
            std::vector<std::uint32_t>(setting.k), std::vector<float>(setting.k)
        };
        built.reference().search(
            queries.data() + q * kDim,
            setting.k,
            setting.nprobe,
            expected[q].ids.data(),
            expected[q].distances.data()
        );
    }
    return expected;
}

// Runs search_all on kThreads threads at once, on the CPUs after the workers', the odd ones
// on the replica; returns what differs, over all threads.
std::vector<std::string> search_at_once(
    const Shared& shared, const std::vector<int>& cpus
) {
    std::vector<std::vector<std::string>> failures(kThreads);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (std::size_t t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            const auto& index = t % 2 == 0 ? shared.index : shared.replica;
            failures[t] = search_all(shared, index, cpus[kWorkers + t]);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    std::vector<std::string> all;
    for (const auto& thread_failures : failures) {
        all.insert(all.end(), thread_failures.begin(), thread_failures.end());
    }
    return all;
}

}  // namespace

TEST_CASE("searches at once return RaBitQ-Library's results bit for bit") {
    const auto cpus = synthetic::allowed_cpus();
    if (cpus.size() < kWorkers + kThreads) {
        test_support::not_run(
            "concurrent searches need " + std::to_string(kWorkers + kThreads) + " CPUs, " +
            std::to_string(cpus.size()) + " allowed"
        );
        return;
    }
    const auto data = synthetic::make_data(kNumPoints, kQueries, kDim, kClusters);
    const synthetic::Index built(data, kTotalBits);
    const auto expected = reference_results(built, data.queries);
    const auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    const auto replica = index.replicate(-1, -1);
    const std::vector<int> worker_cpus(cpus.begin(), cpus.begin() + kWorkers);
    rabitq_cxl::RefineService service(index, worker_cpus, kThreads, kMaxWindow);
    std::atomic<std::size_t> arrived{0};
    const Shared shared{index, replica, service, data.queries, expected, arrived};

    const auto failures = search_at_once(shared, cpus);
    for (const auto& failure : failures) {
        UNSCOPED_INFO(failure << " differs from the reference");
    }
    INFO(
        kThreads * kRounds * kQueries << " searches per arm, on " << kThreads << " threads"
    );
    CHECK(failures.empty());
}
