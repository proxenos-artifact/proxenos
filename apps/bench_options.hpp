#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

#include "perf_counters.hpp"

// Command line of tiered_ivf_bench (usage in the header of tiered_ivf_bench.cpp), and the
// parsers of CPU lists and numbers that mem_bench shares.

namespace rabitq_cxl::bench {

// --hot-node/--ex-node/--id-node local: each NUMA node of the search CPUs gets its own
// copy.
inline constexpr int kLocalNode = -2;

class UsageError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

struct Options {
    std::string index;
    std::string queries;
    std::string gt;
    std::string cpu_list;
    std::vector<int> cpus;
    std::vector<int> delegate_cpus;
    int hot_node = -1;
    std::vector<int> ex_nodes{-1};  // node of each 2 MiB chunk, repeated; or {kLocalNode}
    int id_node = -1;
    std::size_t ex_align = 0;  // Placement::ex_align: 0 or a power of two, 64-2 MiB
    int home_node = -1;
    int channel_node = -1;  // RefineService's channels: -1 memory policy, kLocalChannels
    std::string delegate_prefetch = "t0";   // t0, nta or auto (WorkerPrefetch)
    std::string lookahead_prefetch = "t0";  // the same for SearchParams::prefetch
    std::string prefix;      // --prefix: the index's prefix file, for the progressive mode
    std::string xy_factors;  // uncompressed upstream base factors for this prefix file
    std::string xy_format = "raw";  // --xy-format raw (FP32, x+y) or half16 (x+y16, 16 B)
    std::vector<int> prefix_nodes;      // of its first lines; empty: ex_nodes
    std::vector<int> low_nodes;         // of its low lines; empty: ex_nodes
    std::string prefix_pruning = "on";  // --prefix-pruning on or off
    std::size_t window2 = 4;            // SearchParams::window2
    bool dense_low = false;
    bool line_copy = false;             // --line-copy 1: SearchParams::line_copy
    std::size_t prefix_scatter = 0;     // --prefix-scatter: attach_prefix's scatter_bits
    bool report_residency = false;      // --report-residency 1
    bool prefix_split_lines = false;    // --prefix-split-lines 1: attach_prefix's split_lines
    std::vector<CounterSpec> counters;  // --counters
    std::vector<std::size_t> nprobes{32, 64, 128};
    std::vector<std::string> modes{"inline", "lookahead"};
    std::size_t window = 4;
    std::size_t delegate_window = 16;
    std::size_t k = 10;
    std::size_t nq = 0;
    std::size_t warmup = 1;
    std::size_t rounds = 5;
    bool report_per_query = false;
    bool wide_read_defer_second_prefetch = false;
};

// Throws UsageError for anything invalid, including CPUs and nodes that do not exist.
Options parse_options(int argc, char** argv);

// The CPUs of a list such as 0-31,64-95, in its order; throws UsageError if malformed or
// if a CPU is not below CPU_SETSIZE, the CPUs that a thread can be pinned to.
std::vector<int> parse_cpus(const std::string& text);

// A decimal integer from min_value to max_value, as strtoll reads it; throws UsageError for
// anything else, including a number beyond the range of long long.
long long parse_integer(const std::string& text, long long min_value, long long max_value);

// The NUMA node of a CPU, from sysfs.
int node_of_cpu(int cpu);

}  // namespace rabitq_cxl::bench
