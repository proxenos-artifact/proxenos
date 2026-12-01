#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bench_options.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"

namespace rabitq_cxl::bench {

// What one (nprobe, mode) arm measured.
struct ArmResult {
    std::vector<double> qps;       // per measured round, in measurement order
    std::vector<float> latencies;  // microseconds per query over all measured rounds
    SearchStats stats;             // summed over the searchers, last round
    std::size_t delegating = 0;    // threads that delegated
    std::map<int, std::vector<double>> node_qps;  // per node of the search CPUs and round
    // Queries whose result IDs differ from the first mode's at this nprobe; none for it.
    std::optional<std::size_t> changed;
    // --counters: each event's count over the measured rounds, all threads.
    std::vector<std::uint64_t> counters;
};

// How the arm was configured, as printed.
struct ArmLabel {
    std::size_t nprobe = 0;
    std::string mode;
    std::size_t window = 0;
    std::size_t delegates = 0;  // workers
};

// Fraction of the first k ground-truth neighbors found over nq queries.
double recall(
    const std::vector<std::uint32_t>& ids,
    const std::vector<std::int32_t>& gt,
    std::size_t nq,
    std::size_t k,
    std::size_t gt_dim
);

// The number of queries, of k result IDs each, whose IDs differ in any position.
std::size_t changed_queries(
    const std::vector<std::uint32_t>& ids,
    const std::vector<std::uint32_t>& reference,
    std::size_t k
);

// FNV-1a over all result IDs and distances: equal checksums mean identical results.
std::uint64_t checksum(
    const std::vector<std::uint32_t>& ids, const std::vector<float>& distances
);

// Prints tables for a terminal and the stable key=value schema otherwise.
// scripts/lib/runs.py and scripts/summarize_runs.py read the schema.
void print_index(
    const Options& options,
    const TieredIvf& index,
    double seconds,
    std::FILE* output = stdout
);

// One line on how x+y16 stored the index's factors (xy_factors.hpp); nothing without x+y16.
void print_xy16(const TieredIvf& index, std::FILE* output = stdout);

// Human-readable search configuration; prints nothing when redirected.
void print_search(const Options& options, std::size_t nq, std::FILE* output = stdout);

void print_arm(
    const Options& options,
    const ArmLabel& label,
    ArmResult result,
    std::size_t nq,
    double recall,
    std::uint64_t checksum,
    std::FILE* output = stdout
);

// Optional, untimed records of the last round's integer hits and ordered result-ID hash.
void print_query_results(
    const Options& options,
    const ArmLabel& label,
    const std::vector<std::uint32_t>& ids,
    const std::vector<std::int32_t>& gt,
    std::size_t gt_dim,
    std::FILE* output = stdout
);

}  // namespace rabitq_cxl::bench
