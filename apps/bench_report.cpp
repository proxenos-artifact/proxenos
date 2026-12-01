#include "bench_report.hpp"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "bench_round.hpp"

namespace rabitq_cxl::bench {
namespace {

constexpr std::uint32_t kMissing = std::numeric_limits<std::uint32_t>::max();  // padding
constexpr std::uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ULL;

bool table_output(std::FILE* output) { return isatty(fileno(output)) != 0; }

std::string integer_list(const std::vector<int>& values) {
    std::string text;
    for (const int value : values) {
        text += (text.empty() ? "" : ",") + std::to_string(value);
    }
    return text;
}

std::string node_name(int node) {
    if (node == -1) {
        return "process policy";
    }
    return node == kLocalChannels ? "searcher-local" : std::to_string(node);
}

void placement_row(
    std::FILE* output,
    const char* name,
    const NumaBuffer& buffer,
    const PlacementText& check
) {
    std::string nodes;
    for (const int node : buffer.nodes()) {
        nodes += (nodes.empty() ? "" : ",") + node_name(node);
    }
    std::fprintf(
        output,
        "  %-16s %-14s %12s %12s\n",
        name,
        nodes.c_str(),
        check.sampled.c_str(),
        check.misplaced.c_str()
    );
}

double sorted_median(const std::vector<double>& sorted) {
    const std::size_t middle = sorted.size() / 2;
    return sorted.size() % 2 == 1 ? sorted[middle]
                                  : (sorted[middle - 1] + sorted[middle]) / 2;
}

// Nearest-rank percentile.
double percentile(const std::vector<float>& sorted, double fraction) {
    const auto rank =
        static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(sorted.size())));
    return static_cast<double>(sorted[std::max<std::size_t>(rank, 1) - 1]);
}

std::string rounds_text(const std::vector<double>& qps) {
    std::string text;
    for (const double value : qps) {
        text += (text.empty() ? "" : ",") + std::to_string(std::llround(value));
    }
    return text;
}

// NODE:QPS for every node, the median of its rounds.
std::string nodes_text(std::map<int, std::vector<double>> node_qps) {
    std::string text;
    for (auto& [node, qps] : node_qps) {
        std::sort(qps.begin(), qps.end());
        text += (text.empty() ? "" : ",") + std::to_string(node) + ":" +
                std::to_string(std::llround(sorted_median(qps)));
    }
    return text;
}

std::string per_query(std::uint64_t total, std::size_t nq) {
    char text[32];
    std::snprintf(
        text, sizeof(text), "%.2f", static_cast<double>(total) / static_cast<double>(nq)
    );
    return text;
}

std::uint64_t fnv1a(const void* data, std::size_t bytes, std::uint64_t hash) {
    const auto* byte = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) {
        hash = (hash ^ byte[i]) * 0x100000001b3ULL;
    }
    return hash;
}

std::size_t query_hits(const std::uint32_t* ids, const std::int32_t* gt, std::size_t k) {
    std::size_t hits = 0;
    for (std::size_t i = 0; i < k; ++i) {
        const auto id = static_cast<std::int32_t>(ids[i]);
        hits += static_cast<std::size_t>(
            ids[i] != kMissing && std::find(gt, gt + k, id) != gt + k
        );
    }
    return hits;
}

// result.qps and result.latencies are sorted; qps_rounds retains measurement order.
void print_table_arm(
    std::FILE* output,
    const Options& options,
    const ArmLabel& label,
    const ArmResult& result,
    std::size_t nq,
    double recall,
    std::uint64_t checksum,
    const std::string& qps_rounds
) {
    const std::string recall_label = "Recall@" + std::to_string(options.k);
    std::fprintf(
        output,
        "\n%-8s %-12s %12s %11s %12s %12s\n"
        "%8zu %-12s %12.1f %10.2f%% %12.1f %12.1f\n",
        "Nprobe",
        "Mode",
        "QPS",
        recall_label.c_str(),
        "p50 (us)",
        "p99 (us)",
        label.nprobe,
        label.mode.c_str(),
        sorted_median(result.qps),
        recall * 100.0,
        percentile(result.latencies, 0.5),
        percentile(result.latencies, 0.99)
    );
    std::fprintf(
        output,
        "  QPS min/max: %.1f / %.1f\n  QPS rounds: %s\n"
        "  Searchers: %zu (%zu delegating)   Workers: %zu\n"
        "  Window: %zu\n",
        result.qps.front(),
        result.qps.back(),
        qps_rounds.c_str(),
        options.cpus.size(),
        result.delegating,
        label.delegates,
        label.window
    );
    const auto& stats = result.stats;
    std::fprintf(
        output,
        "  Points/query (last round)\n"
        "  %12s %12s %12s %12s\n  %12s %12s %12s %12s\n",
        "Scanned",
        "Queued",
        "Used",
        "Skipped",
        per_query(stats.scanned, nq).c_str(),
        per_query(stats.queued, nq).c_str(),
        per_query(stats.refined, nq).c_str(),
        per_query(stats.skipped, nq).c_str()
    );
    std::fprintf(
        output,
        "  Checksum: %016llx\n  Search-node QPS: %s\n",
        static_cast<unsigned long long>(checksum),
        nodes_text(result.node_qps).c_str()
    );
}

}  // namespace

void print_index(
    const Options& options, const TieredIvf& index, double seconds, std::FILE* output
) {
    const auto centroids = placement_text(placement_check(index.centroid_buffer()));
    const auto batches = placement_text(placement_check(index.batch_buffer()));
    const auto ex = placement_text(placement_check(index.ex_buffer()));
    const auto ids = placement_text(placement_check(index.id_buffer()));
    if (table_output(output)) {
        std::fprintf(
            output,
            "Index\n  File: %s\n"
            "  Vectors: %zu   Dimension: %zu   Clusters: %zu   Bits/dim: %zu\n"
            "  Extended record: %zu B   Slot: %zu B   Load: %.1f s\n\n"
            "  %-16s %-14s %12s %12s\n",
            options.index.c_str(),
            index.size(),
            index.dimension(),
            index.num_clusters(),
            index.total_bits(),
            index.ex_bytes(),
            index.ex_slot(),
            seconds,
            "Buffer",
            "NUMA nodes",
            "Sampled",
            "Misplaced"
        );
        placement_row(output, "Centroids", index.centroid_buffer(), centroids);
        placement_row(output, "Hot codes", index.batch_buffer(), batches);
        placement_row(output, "Extended codes", index.ex_buffer(), ex);
        placement_row(output, "IDs", index.id_buffer(), ids);
        std::fprintf(
            output, "  Placement checks sampled resident pages; '-' means not checked.\n\n"
        );
        return;
    }
    std::fprintf(
        output,
        "index=%s points=%zu dim=%zu clusters=%zu bits=%zu ex_bytes=%zu ex_slot=%zu "
        "load_seconds=%.1f hot_node=%s "
        "centroids_on_node=%s batches_on_node=%s ex_node=%s ex_on_node=%s id_node=%s "
        "ids_on_node=%s centroids_sampled=%s centroids_misplaced=%s batches_sampled=%s "
        "batches_misplaced=%s ex_sampled=%s ex_misplaced=%s ids_sampled=%s "
        "ids_misplaced=%s\n",
        options.index.c_str(),
        index.size(),
        index.dimension(),
        index.num_clusters(),
        index.total_bits(),
        index.ex_bytes(),
        index.ex_slot(),
        seconds,
        integer_list(index.batch_buffer().nodes()).c_str(),
        centroids.on_node.c_str(),
        batches.on_node.c_str(),
        integer_list(index.ex_buffer().nodes()).c_str(),
        ex.on_node.c_str(),
        integer_list(index.id_buffer().nodes()).c_str(),
        ids.on_node.c_str(),
        centroids.sampled.c_str(),
        centroids.misplaced.c_str(),
        batches.sampled.c_str(),
        batches.misplaced.c_str(),
        ex.sampled.c_str(),
        ex.misplaced.c_str(),
        ids.sampled.c_str(),
        ids.misplaced.c_str()
    );
}

void print_xy16(const TieredIvf& index, std::FILE* output) {
    const Xy16Stats* stats = index.xy16_stats();
    if (stats == nullptr) {
        return;
    }
    const double settling = stats->settling == 0 ? 1.0 : static_cast<double>(stats->settling);
    std::fprintf(
        output,
        "xy16_points=%llu xy16_settling=%llu xy16_never_input=%llu xy16_never_not_finite=%llu "
        "xy16_never_out_of_range=%llu xy16_violations=%llu xy16_add_exponent=%d "
        "xy16_error_exponent=%d xy16_max_add_drop=%.9g xy16_mean_add_drop=%.9g "
        "xy16_max_error_rise=%.9g xy16_mean_error_rise=%.9g\n",
        static_cast<unsigned long long>(stats->points),
        static_cast<unsigned long long>(stats->settling),
        static_cast<unsigned long long>(stats->never_input),
        static_cast<unsigned long long>(stats->never_not_finite),
        static_cast<unsigned long long>(stats->never_out_of_range),
        static_cast<unsigned long long>(stats->violations),
        stats->add_exponent,
        stats->error_exponent,
        stats->max_add_drop,
        stats->sum_add_drop / settling,
        stats->max_error_rise,
        stats->sum_error_rise / settling
    );
}

void print_search(const Options& options, std::size_t nq, std::FILE* output) {
    if (!table_output(output)) {
        return;
    }
    std::fprintf(
        output,
        "Search\n  Queries/round: %zu   Top-k: %zu   Warm-up: %zu   Timed rounds: %zu\n"
        "  CPUs: %s (%zu searchers)\n",
        nq,
        options.k,
        options.warmup,
        options.rounds,
        options.cpu_list.c_str(),
        options.cpus.size()
    );
    if (std::find(options.modes.begin(), options.modes.end(), "delegated") !=
            options.modes.end() ||
        std::find(options.modes.begin(), options.modes.end(), "delegated-progressive") !=
            options.modes.end()) {
        std::fprintf(
            output,
            "  Worker CPUs: %s   Channel node: %s\n  Inline home node: %s\n",
            integer_list(options.delegate_cpus).c_str(),
            node_name(options.channel_node).c_str(),
            options.home_node == -1 ? "none" : std::to_string(options.home_node).c_str()
        );
    }
    std::fprintf(output, "  QPS: median of rounds; latency: all timed queries.\n");
    std::fflush(output);
}

double recall(
    const std::vector<std::uint32_t>& ids,
    const std::vector<std::int32_t>& gt,
    std::size_t nq,
    std::size_t k,
    std::size_t gt_dim
) {
    std::size_t hits = 0;
    for (std::size_t q = 0; q < nq; ++q) {
        hits += query_hits(ids.data() + q * k, gt.data() + q * gt_dim, k);
    }
    return static_cast<double>(hits) / static_cast<double>(nq * k);
}

std::size_t changed_queries(
    const std::vector<std::uint32_t>& ids,
    const std::vector<std::uint32_t>& reference,
    std::size_t k
) {
    std::size_t changed = 0;
    for (std::size_t first = 0; first + k <= ids.size(); first += k) {
        changed += static_cast<std::size_t>(!std::equal(
            ids.begin() + static_cast<std::ptrdiff_t>(first),
            ids.begin() + static_cast<std::ptrdiff_t>(first + k),
            reference.begin() + static_cast<std::ptrdiff_t>(first)
        ));
    }
    return changed;
}

std::uint64_t checksum(
    const std::vector<std::uint32_t>& ids, const std::vector<float>& distances
) {
    const auto hash = fnv1a(ids.data(), ids.size() * sizeof(ids[0]), kFnvOffsetBasis);
    return fnv1a(distances.data(), distances.size() * sizeof(distances[0]), hash);
}

void print_query_results(
    const Options& options,
    const ArmLabel& label,
    const std::vector<std::uint32_t>& ids,
    const std::vector<std::int32_t>& gt,
    std::size_t gt_dim,
    std::FILE* output
) {
    if (!options.report_per_query) {
        return;
    }
    const std::size_t k = options.k;
    const std::size_t nq = ids.size() / k;
    for (std::size_t q = 0; q < nq; ++q) {
        const auto* row = ids.data() + q * k;
        const auto hits = query_hits(row, gt.data() + q * gt_dim, k);
        const auto hash = fnv1a(row, k * sizeof(*row), kFnvOffsetBasis);
        std::fprintf(
            output,
            "query=%zu query_nprobe=%zu mode=%s k=%zu hits=%zu id_hash=%016llx\n",
            q,
            label.nprobe,
            label.mode.c_str(),
            k,
            hits,
            static_cast<unsigned long long>(hash)
        );
    }
    std::fflush(output);
}

namespace {

// " ctr_NAME=<count per query>" for every --counters event, over the measured rounds.
std::string counters_text(const Options& options, const ArmResult& result, std::size_t nq) {
    std::string text;
    const double queries = static_cast<double>(nq) * static_cast<double>(options.rounds);
    for (std::size_t i = 0; i < result.counters.size(); ++i) {
        char value[32];
        std::snprintf(
            value, sizeof(value), "%.2f", static_cast<double>(result.counters[i]) / queries
        );
        text += " ctr_" + options.counters[i].name + "=" + value;
    }
    return text;
}

}  // namespace

void print_arm(
    const Options& options,
    const ArmLabel& label,
    ArmResult result,
    std::size_t nq,
    double recall,
    std::uint64_t checksum,
    std::FILE* output
) {
    const std::string qps_rounds = rounds_text(result.qps);
    std::sort(result.qps.begin(), result.qps.end());
    std::sort(result.latencies.begin(), result.latencies.end());
    if (table_output(output)) {
        print_table_arm(output, options, label, result, nq, recall, checksum, qps_rounds);
        std::fflush(output);
        return;
    }
    const SearchStats& stats = result.stats;
    const bool wide_read = label.mode == "wide-read";
    const char* second_prefetch = "";
    if (wide_read) {
        second_prefetch = options.wide_read_defer_second_prefetch
                              ? " wide_read_second_prefetch=recheck"
                              : " wide_read_second_prefetch=admission";
    }
    std::fprintf(
        output,
        "nprobe=%zu mode=%s window=%zu k=%zu nq=%zu threads=%zu cpus=%s "
        "delegates=%zu home_node=%d delegating=%zu qps=%.1f qps_min=%.1f "
        "qps_max=%.1f rounds=%zu qps_rounds=%s recall=%.4f scanned=%s queued=%s "
        "refined=%s skipped=%s lat_p50_us=%.1f lat_p99_us=%.1f "
        "checksum=%016llx qps_nodes=%s changed=%s "
        "lookahead_prefetch=%s settled=%s second=%s window2=%zu line_copy=%d%s%s%s\n",
        label.nprobe,
        label.mode.c_str(),
        label.window,
        options.k,
        nq,
        options.cpus.size(),
        options.cpu_list.c_str(),
        label.delegates,
        options.home_node,
        result.delegating,
        sorted_median(result.qps),
        result.qps.front(),
        result.qps.back(),
        options.rounds,
        qps_rounds.c_str(),
        recall,
        per_query(stats.scanned, nq).c_str(),
        per_query(stats.queued, nq).c_str(),
        per_query(stats.refined, nq).c_str(),
        per_query(stats.skipped, nq).c_str(),
        percentile(result.latencies, 0.5),
        percentile(result.latencies, 0.99),
        static_cast<unsigned long long>(checksum),
        nodes_text(std::move(result.node_qps)).c_str(),
        result.changed ? std::to_string(*result.changed).c_str() : "-",
        wide_read ? "nta" : options.lookahead_prefetch.c_str(),
        per_query(stats.settled, nq).c_str(),
        per_query(stats.second, nq).c_str(),
        options.window2,
        static_cast<int>(wide_read || options.line_copy),
        second_prefetch,
        options.dense_low ? " dense_low=1" : "",
        counters_text(options, result, nq).c_str()
    );
    std::fflush(output);
}

}  // namespace rabitq_cxl::bench
