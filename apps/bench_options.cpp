#include "bench_options.hpp"

#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>

#include "rabitq_cxl/numa_buffer.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"

namespace rabitq_cxl::bench {
namespace {

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    std::size_t begin = 0;
    while (true) {
        const std::size_t end = text.find(separator, begin);
        parts.push_back(text.substr(begin, end - begin));
        if (end == std::string::npos) {
            return parts;
        }
        begin = end + 1;
    }
}

std::size_t parse_size(const std::string& text, std::size_t min_value) {
    return static_cast<std::size_t>(parse_integer(
        text, static_cast<long long>(min_value), std::numeric_limits<long long>::max()
    ));
}

int parse_node(const std::string& text, bool allow_local) {
    if (allow_local && text == "local") {
        return kLocalNode;
    }
    return static_cast<int>(parse_integer(text, -1, std::numeric_limits<int>::max()));
}

// `local`, or a comma-separated list of nodes.
std::vector<int> parse_nodes(const std::string& text) {
    if (text == "local") {
        return {kLocalNode};
    }
    std::vector<int> nodes;
    for (const auto& part : split(text, ',')) {
        nodes.push_back(parse_node(part, false));
    }
    return nodes;
}

std::vector<std::size_t> parse_nprobes(const std::string& text) {
    std::vector<std::size_t> nprobes;
    for (const auto& part : split(text, ',')) {
        nprobes.push_back(parse_size(part, 1));
    }
    return nprobes;
}

std::vector<std::string> parse_modes(const std::string& text) {
    const std::vector<std::string> known{
        "inline",
        "lookahead",
        "wide-read",
        "delegated",
        "progressive",
        "delegated-progressive"
    };
    auto modes = split(text, ',');
    for (const auto& mode : modes) {
        if (std::find(known.begin(), known.end(), mode) == known.end()) {
            throw UsageError("unknown mode: " + mode);
        }
    }
    return modes;
}

// NAME=CONFIG[:CONFIG1],... with the numbers in hexadecimal.
std::vector<CounterSpec> parse_counters(const std::string& text) {
    std::vector<CounterSpec> counters;
    for (const auto& part : split(text, ',')) {
        const std::size_t equals = part.find('=');
        if (equals == std::string::npos || equals == 0) {
            throw UsageError("--counters needs NAME=CONFIG[:CONFIG1]: " + part);
        }
        CounterSpec spec;
        spec.name = part.substr(0, equals);
        const auto numbers = split(part.substr(equals + 1), ':');
        try {
            std::size_t used = 0;
            spec.config = std::stoull(numbers.at(0), &used, 16);
            if (used != numbers[0].size() || numbers.size() > 2) {
                throw UsageError("");
            }
            if (numbers.size() == 2) {
                spec.config1 = std::stoull(numbers[1], &used, 16);
                if (used != numbers[1].size()) {
                    throw UsageError("");
                }
            }
        } catch (const std::exception&) {
            throw UsageError(
                "--counters needs NAME=CONFIG[:CONFIG1] in hexadecimal: " + part
            );
        }
        counters.push_back(spec);
    }
    return counters;
}

using Setter = std::function<void(Options&, const std::string&)>;

// One entry per option: how its value is parsed into Options.
const std::map<std::string, Setter>& setters() {
    static const std::map<std::string, Setter> kTable{
        {"--index", [](Options& o, const std::string& v) { o.index = v; }},
        {"--queries", [](Options& o, const std::string& v) { o.queries = v; }},
        {"--gt", [](Options& o, const std::string& v) { o.gt = v; }},
        {"--cpus",
         [](Options& o, const std::string& v) {
             o.cpu_list = v;
             o.cpus = parse_cpus(v);
         }},
        {"--delegate-cpus",
         [](Options& o, const std::string& v) { o.delegate_cpus = parse_cpus(v); }},
        {"--hot-node",
         [](Options& o, const std::string& v) { o.hot_node = parse_node(v, true); }},
        {"--ex-node", [](Options& o, const std::string& v) { o.ex_nodes = parse_nodes(v); }
        },
        {"--id-node",
         [](Options& o, const std::string& v) { o.id_node = parse_node(v, true); }},
        {"--ex-align",
         [](Options& o, const std::string& v) {
             o.ex_align = v == "auto" ? kExAlignAuto : parse_size(v, 0);
         }},
        {"--home-node",
         [](Options& o, const std::string& v) { o.home_node = parse_node(v, false); }},
        {"--delegate-prefetch",
         [](Options& o, const std::string& v) {
             if (v != "t0" && v != "nta" && v != "auto") {
                 throw UsageError("--delegate-prefetch must be t0, nta or auto");
             }
             o.delegate_prefetch = v;
         }},
        {"--lookahead-prefetch",
         [](Options& o, const std::string& v) {
             if (v != "t0" && v != "nta" && v != "auto") {
                 throw UsageError("--lookahead-prefetch must be t0, nta or auto");
             }
             o.lookahead_prefetch = v;
         }},
        {"--wide-read-defer-second-prefetch",
         [](Options& o, const std::string& v) {
             o.wide_read_defer_second_prefetch = parse_integer(v, 0, 1) == 1;
         }},
        {"--prefix", [](Options& o, const std::string& v) { o.prefix = v; }},
        {"--xy-factors", [](Options& o, const std::string& v) { o.xy_factors = v; }},
        {"--xy-format", [](Options& o, const std::string& v) { o.xy_format = v; }},
        {"--prefix-node",
         [](Options& o, const std::string& v) { o.prefix_nodes = parse_nodes(v); }},
        {"--low-node",
         [](Options& o, const std::string& v) { o.low_nodes = parse_nodes(v); }},
        {"--dense-low",
         [](Options& o, const std::string& v) { o.dense_low = parse_integer(v, 0, 1) == 1; }
        },
        {"--prefix-pruning",
         [](Options& o, const std::string& v) {
             if (v != "on" && v != "off") {
                 throw UsageError("--prefix-pruning must be on or off");
             }
             o.prefix_pruning = v;
         }},
        {"--line-copy",
         [](Options& o, const std::string& v) { o.line_copy = parse_integer(v, 0, 1) == 1; }
        },
        {"--window2", [](Options& o, const std::string& v) { o.window2 = parse_size(v, 0); }
        },
        {"--prefix-scatter",
         [](Options& o, const std::string& v) {
             o.prefix_scatter = static_cast<std::size_t>(
                 parse_integer(v, 0, static_cast<long long>(kMaxScatterBits))
             );
         }},
        {"--report-residency",
         [](Options& o, const std::string& v) {
             o.report_residency = parse_integer(v, 0, 1) == 1;
         }},
        {"--prefix-split-lines",
         [](Options& o, const std::string& v) {
             o.prefix_split_lines = parse_integer(v, 0, 1) == 1;
         }},
        {"--counters",
         [](Options& o, const std::string& v) { o.counters = parse_counters(v); }},
        {"--channel-node",
         [](Options& o, const std::string& v) {
             o.channel_node = v == "local" ? kLocalChannels : parse_node(v, false);
         }},
        {"--nprobe", [](Options& o, const std::string& v) { o.nprobes = parse_nprobes(v); }
        },
        {"--modes", [](Options& o, const std::string& v) { o.modes = parse_modes(v); }},
        {"--window", [](Options& o, const std::string& v) { o.window = parse_size(v, 0); }},
        {"--delegate-window",
         [](Options& o, const std::string& v) { o.delegate_window = parse_size(v, 0); }},
        {"--k", [](Options& o, const std::string& v) { o.k = parse_size(v, 1); }},
        {"--nq", [](Options& o, const std::string& v) { o.nq = parse_size(v, 1); }},
        {"--warmup", [](Options& o, const std::string& v) { o.warmup = parse_size(v, 0); }},
        {"--rounds", [](Options& o, const std::string& v) { o.rounds = parse_size(v, 1); }},
        {"--report-per-query",
         [](Options& o, const std::string& v) {
             o.report_per_query = parse_integer(v, 0, 1) == 1;
         }},
    };
    return kTable;
}

bool has_mode(const Options& options, const std::string& mode) {
    return std::find(options.modes.begin(), options.modes.end(), mode) !=
           options.modes.end();
}

void check_modes(const Options& options) {
    if (options.wide_read_defer_second_prefetch && !has_mode(options, "wide-read")) {
        throw UsageError("--wide-read-defer-second-prefetch 1 needs the wide-read mode");
    }
    const bool delegated =
        has_mode(options, "delegated") || has_mode(options, "delegated-progressive");
    if (delegated && options.delegate_cpus.empty()) {
        throw UsageError("the delegated modes need --delegate-cpus");
    }
    if (delegated && options.ex_nodes[0] == kLocalNode) {
        throw UsageError("the delegated modes need one shared copy of the extended codes");
    }
    if ((has_mode(options, "progressive") || has_mode(options, "delegated-progressive")) &&
        options.prefix.empty()) {
        throw UsageError("the progressive modes need --prefix");
    }
    if (options.dense_low &&
        (!has_mode(options, "progressive") || has_mode(options, "delegated-progressive"))) {
        throw UsageError("--dense-low 1 requires progressive self-reads");
    }
    if (options.prefix_pruning != "on" && !has_mode(options, "progressive")) {
        throw UsageError("--prefix-pruning off needs the progressive mode");
    }
    if (!options.xy_factors.empty() &&
        (options.modes.size() != 1 || !has_mode(options, "progressive") ||
         options.prefix_pruning != "on")) {
        throw UsageError("--xy-factors requires the progressive mode with pruning on");
    }
    if (options.xy_format != "raw" && options.xy_format != "half16") {
        throw UsageError("--xy-format takes raw or half16");
    }
    if (options.xy_format == "half16" && options.xy_factors.empty()) {
        throw UsageError("--xy-format half16 needs --xy-factors");
    }
    for (const auto* nodes : {&options.prefix_nodes, &options.low_nodes}) {
        if (std::find(nodes->begin(), nodes->end(), kLocalNode) != nodes->end()) {
            throw UsageError("--prefix-node and --low-node take nodes, not local");
        }
    }
    if (options.window2 > kMaxRefineWindow) {
        throw UsageError("--window2 must not exceed " + std::to_string(kMaxRefineWindow));
    }
    const std::size_t align = options.ex_align;
    if (align != 0 && align != kExAlignAuto &&
        (align < 64 || align > kChunkBytes || (align & (align - 1)) != 0)) {
        throw UsageError("--ex-align must be 0, auto or a power of two from 64 to 2097152");
    }
    if (options.window > kMaxRefineWindow || options.delegate_window > kMaxRefineWindow) {
        throw UsageError(
            "--window and --delegate-window must not exceed " +
            std::to_string(kMaxRefineWindow)
        );
    }
}

void check_cpus(const Options& options) {
    for (const auto* list : {&options.cpus, &options.delegate_cpus}) {
        for (const int cpu : *list) {
            node_of_cpu(cpu);  // throws a UsageError for a CPU that does not exist
        }
    }
    for (const int cpu : options.delegate_cpus) {
        if (std::find(options.cpus.begin(), options.cpus.end(), cpu) !=
            options.cpus.end()) {
            throw UsageError(
                "--delegate-cpus overlaps --cpus; workers need CPUs of their own"
            );
        }
    }
}

void check_nodes(const Options& options) {
    std::vector<int> nodes = options.ex_nodes;
    nodes.insert(nodes.end(), options.prefix_nodes.begin(), options.prefix_nodes.end());
    nodes.insert(nodes.end(), options.low_nodes.begin(), options.low_nodes.end());
    nodes.insert(
        nodes.end(),
        {options.hot_node, options.id_node, options.home_node, options.channel_node}
    );
    for (const int node : nodes) {
        const std::string path = "/sys/devices/system/node/node" + std::to_string(node);
        if (node >= 0 && access(path.c_str(), F_OK) != 0) {
            throw UsageError("no NUMA node " + std::to_string(node));
        }
    }
}

}  // namespace

std::vector<int> parse_cpus(const std::string& text) {
    std::vector<int> cpus;
    for (const auto& part : split(text, ',')) {
        const auto range = split(part, '-');
        if (range.size() > 2) {
            throw UsageError("invalid CPU list: " + text);
        }
        const auto first =
            static_cast<int>(parse_integer(range.front(), 0, CPU_SETSIZE - 1));
        const auto last =
            static_cast<int>(parse_integer(range.back(), first, CPU_SETSIZE - 1));
        for (int cpu = first; cpu <= last; ++cpu) {
            cpus.push_back(cpu);
        }
    }
    return cpus;
}

long long parse_integer(const std::string& text, long long min_value, long long max_value) {
    char* end = nullptr;
    errno = 0;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (text.empty() || *end != '\0' || errno == ERANGE || value < min_value ||
        value > max_value) {
        throw UsageError(
            "invalid number: " + text + ", expected an integer from " +
            std::to_string(min_value) + " to " + std::to_string(max_value)
        );
    }
    return value;
}

int node_of_cpu(int cpu) {
    for (int node = 0; node < 1024; ++node) {
        const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                                 "/node" + std::to_string(node);
        if (access(path.c_str(), F_OK) == 0) {
            return node;
        }
    }
    throw UsageError("no NUMA node for CPU " + std::to_string(cpu));
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; i += 2) {
        const std::string name = argv[i];
        if (i + 1 >= argc) {
            throw UsageError("missing value for " + name);
        }
        const auto setter = setters().find(name);
        if (setter == setters().end()) {
            throw UsageError("unknown option: " + name);
        }
        setter->second(options, argv[i + 1]);
    }
    if (options.index.empty() || options.queries.empty() || options.gt.empty() ||
        options.cpus.empty()) {
        throw UsageError("--index, --queries, --gt and --cpus are required");
    }
    check_modes(options);
    check_cpus(options);
    check_nodes(options);
    return options;
}

}  // namespace rabitq_cxl::bench
