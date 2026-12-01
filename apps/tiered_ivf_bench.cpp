// tiered_ivf_bench: search throughput of TieredIvf per refinement mode and data placement.
//
// Usage: tiered_ivf_bench --index FILE --queries FILE --gt FILE --cpus LIST
//                         [--hot-node N|local] [--ex-node N[,N...]|local]
//                         [--id-node N|local] [--ex-align 0|auto|64|128...]
//                         [--nprobe 32,64,128] [--modes inline,lookahead,delegated,
//                                           progressive,delegated-progressive,wide-read]
//                         [--window 4] [--delegate-window 16] [--delegate-cpus LIST]
//                         [--channel-node N|local] [--delegate-prefetch t0|nta|auto]
//                         [--home-node N] [--k 10]
//                         [--lookahead-prefetch t0|nta|auto]
//                         [--wide-read-defer-second-prefetch 0|1]
//                         [--prefix FILE] [--prefix-node N[,N...]] [--low-node N[,N...]]
//                         [--xy-factors FILE] [--xy-format raw|half16]
//                         [--window2 4] [--line-copy 0|1] [--prefix-scatter BITS]
//                         [--prefix-split-lines 0|1] [--dense-low 0|1]
//                         [--prefix-pruning on|off]
//                         [--counters NAME=CONFIG[:CONFIG1],...] [--report-residency 0|1]
//                         [--nq N] [--warmup 1] [--rounds 5]
//                         [--report-per-query 0|1]
//        tiered_ivf_bench --build-info
//
// Queries are .fvecs, .fbin, .u8bin or .i8bin, and the ground truth .ivecs or .ibin
// (big-ann-benchmarks formats; see vecs.hpp).
//
// One search thread is pinned to each CPU of LIST (for example 32-63 or 0-7,16). A node of
// -1 (the default) leaves that role to the process memory policy; `local` gives every NUMA
// node of LIST its own copy of the hot data or IDs, used by the threads on that node, while
// the extended codes stay one shared copy unless --ex-node is local too (then every node
// loads a whole copy; not with the delegated mode). A list of nodes for --ex-node places
// the extended codes in 2 MiB chunks, the list repeated over them: 1,4,4,4 keeps every
// fourth chunk on node 1 and the others on node 4. --ex-align A (Placement::ex_align, a
// power of two from 64 to 2 MiB) gives each extended code a slot of its size rounded up to
// a multiple of A, starting on such a boundary (0, the default, packs them as the file
// does; auto: 128 for codes of up to 128 bytes, else packed). The index is loaded by the
// main thread pinned to the first CPU of LIST. The delegated mode refines on RefineService
// workers pinned to the --delegate-cpus, which must not be in LIST (use other physical
// cores: the workers poll continuously), except that threads on --home-node (the node the
// extended codes' memory is attached to) refine inline; the service's channels lie on
// --channel-node (default -1: the process memory policy, which places them on the main
// thread's node; local: each on its searcher's node), and the workers prefetch each group's
// codes with PREFETCHT0, or with --delegate-prefetch nta PREFETCHNTA (auto: nta for codes
// in one-pair slots, else t0). --window is the lookahead mode's SearchParams::window and
// --delegate-window the delegated mode's. --lookahead-prefetch gives the lookahead mode's prefetch of a queued code the hint that
// --delegate-prefetch gives the workers'.
// wide-read prefetches both lines of each 128-byte extended-code slot with PREFETCHNTA
// at issue and uses --window and --window2 as the two queue depths. It always copies the
// slot with two 64-byte loads at refinement. Use --ex-align auto for short codes and an
// AVX-512 build.
// The progressive mode (RefineMode::kProgressive) needs --prefix, the index's prefix file
// from build_prefix_codes: its first lines go to --prefix-node and its low lines to
// --low-node (each default: the --ex-node list); --window is its first queue and --window2
// its second, and --lookahead-prefetch its prefetch hint; --prefix-scatter B stores the
// lines of each block of 2^B points in a permuted order (TieredIvf::attach_prefix), so that
// the reads of points scanned one after another form no stream; --prefix-split-lines 1
// stores line i of every part in a plane of its own, so that the lines of a part of several
// lines are not neighbours either. The delegated-progressive
// mode is the delegated mode on a progressive RefineService, whose workers read the prefix
// lines, with the threads on --home-node in the progressive mode. The other modes keep
// reading the extended codes on --ex-node. --counters counts raw core-PMU events of the
// process in user mode over the measured rounds (perf_counters.hpp) and prints each per
// query.
// With only --modes progressive, the original extended-code section is skipped. The
// --ex-node list still gives the default placement of the two prefix buffers.
// --report-residency 1 prints index-buffer bytes per NUMA node after loading and after
// the measured search; snapshots are outside all measured rounds.
// --dense-low 1 stores the low payloads of short progressive records consecutively.
// --prefix-pruning on|off applies to the progressive mode. off keeps the split layout, the
// 1-bit rechecks and the split FP32 estimate, and skips the prefix bound.
//
// Prints readable tables on a terminal and the key=value lines below when redirected or
// piped, with no format option.
// --build-info always keeps its key=value format. All reporting is outside timed searches.
// --report-per-query 1 writes one query= row per query from the final measured round,
// with its number of ground-truth hits and a hash over its ordered result IDs.
//
// When redirected, prints one `index` line per copy with each buffer's nodes and the
// fraction of its sampled pages on them, and at its end, for each buffer, the number of its
// sampled pages and of those not on their nodes (*_sampled and *_misplaced; up to 4096
// pages per buffer), then one line per (nprobe, mode): the number of threads that
// delegated, QPS as the median, minimum and maximum over the measured rounds and per round
// in order, recall@k against the first k ground-truth neighbors, per-query point counts of
// the last round (scanned, queued, refined, and skipped: delegated estimates the service
// skipped), the median and 99th percentile of per-query search time over
// all measured rounds (lat_p50_us, lat_p99_us; each thread runs one query at a time, so
// this is time under the given load), a checksum of all result IDs and distances (equal
// checksums: identical results), for every NUMA node of LIST the median over the
// measured rounds of its threads' QPS (qps_nodes=NODE:QPS,...; queries are handed out
// dynamically, so a slower node runs fewer of them), the lookahead mode's prefetch hint, and
// the number of queries whose result IDs
// in the last round differ, in any position, from those of the first mode of --modes at
// this nprobe (changed; - for that first mode itself). bench_report.cpp writes every key
// of both kinds of line.
// Invalid arguments exit with status 2. --build-info prints the
// build info instead.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "bench_deployment.hpp"
#include "bench_options.hpp"
#include "bench_report.hpp"
#include "bench_round.hpp"
#include "build_info.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"
#include "vecs.hpp"

namespace rabitq_cxl::bench {
namespace {

// What a --modes entry runs and how its result line labels it.
struct ModeSpec {
    ArmLabel label;
    RefineMode mode = RefineMode::kInline;
    bool progressive_service = false;  // delegated-progressive
};

ModeSpec mode_spec(const Options& options, const std::string& name, std::size_t nprobe) {
    ModeSpec spec;
    spec.label.nprobe = nprobe;
    spec.label.mode = name;
    if (name == "inline") {
        spec.mode = RefineMode::kInline;
    } else if (name == "lookahead") {
        spec.mode = RefineMode::kLookahead;
        spec.label.window = options.window;
    } else if (name == "wide-read") {
        spec.mode = RefineMode::kWideRead;
        spec.label.window = options.window;
    } else if (name == "progressive") {
        spec.mode = RefineMode::kProgressive;
        spec.label.window = options.window;
    } else {
        spec.mode = RefineMode::kDelegated;
        spec.progressive_service = name == "delegated-progressive";
        spec.label.window = options.delegate_window;
        spec.label.delegates = options.delegate_cpus.size();
    }
    return spec;
}

// What every arm of the run shares.
struct Context {
    const Options& options;
    const Deployment& deployment;
    const std::vector<float>& queries;
    std::size_t nq;
    std::size_t dim;
    const PerfCounters* counters;  // null unless --counters
    std::vector<std::uint32_t>& ids;
    std::vector<float>& distances;
};

WorkerPrefetch prefetch_of(const std::string& name) {
    if (name == "nta") {
        return WorkerPrefetch::kNta;
    }
    return name == "auto" ? WorkerPrefetch::kAuto : WorkerPrefetch::kT0;
}

PrefixPruning prefix_pruning_of(const std::string& name) {
    return name == "off" ? PrefixPruning::kOff : PrefixPruning::kOn;
}

// One (nprobe, mode) arm: per-thread searchers and parameters, warm-up and measured rounds.
class Arm {
   public:
    Arm(Context& context, const ModeSpec& spec) : context_(context), spec_(spec) {
        const Options& options = context.options;
        const std::size_t threads = options.cpus.size();
        params_.assign(
            threads,
            {options.k,
             spec.label.nprobe,
             spec.mode,
             spec.label.window,
             prefetch_of(options.lookahead_prefetch),
             options.window2,
             options.line_copy,
             spec.mode == RefineMode::kProgressive
                 ? prefix_pruning_of(options.prefix_pruning)
                 : PrefixPruning::kOn,
             options.wide_read_defer_second_prefetch}
        );
        // In delegated runs, threads on the home node need no channel: they refine inline,
        // or, beside a progressive service, in the progressive mode.
        for (std::size_t t = 0; t < threads; ++t) {
            if (spec.mode == RefineMode::kDelegated && node(t) == options.home_node) {
                params_[t].mode = spec.progressive_service ? RefineMode::kProgressive
                                                           : RefineMode::kInline;
                params_[t].window = options.window;
            }
            delegating_ +=
                static_cast<std::size_t>(params_[t].mode == RefineMode::kDelegated);
        }
        // The service exists only during delegated runs: its workers poll continuously.
        if (delegating_ > 0) {
            service_ = std::make_unique<RefineService>(
                context.deployment.primary(),
                context.options.delegate_cpus,
                delegating_,
                context.options.delegate_window,
                context.options.channel_node,
                prefetch_of(context.options.delegate_prefetch),
                spec.progressive_service
            );
        }
        searchers_.resize(threads);
    }

    ArmResult run() {
        ArmResult result;
        result.delegating = delegating_;
        // Of the current round: microseconds and the thread that ran it, per query.
        std::vector<float> latency(context_.nq);
        std::vector<std::size_t> thread_of(context_.nq);
        const auto prepare = [this](std::size_t t) { prepare_thread(t); };
        const auto search = [&](std::size_t t, std::size_t q) {
            latency[q] = search_one(t, q);
            thread_of[q] = t;
        };
        const Options& options = context_.options;
        const PerfCounters* counters = context_.counters;
        if (counters != nullptr) {
            result.counters.assign(options.counters.size(), 0);
        }
        for (std::size_t round = 0; round < options.warmup + options.rounds; ++round) {
            const auto before =
                counters != nullptr ? counters->read() : std::vector<std::uint64_t>{};
            const double seconds = run_round(options.cpus, context_.nq, prepare, search);
            if (round >= options.warmup) {
                record(result, latency, thread_of, seconds);
                if (counters != nullptr) {
                    const auto after = counters->read();
                    for (std::size_t i = 0; i < after.size(); ++i) {
                        result.counters[i] += after[i] - before[i];
                    }
                }
            }
        }
        for (const auto& searcher : searchers_) {
            add(result.stats, searcher->stats());
        }
        return result;
    }

   private:
    [[nodiscard]] int node(std::size_t t) const {
        return context_.deployment.thread_nodes()[t];
    }

    // Adds a measured round to the result: its latencies, its QPS and each node's QPS.
    void record(
        ArmResult& result,
        const std::vector<float>& latency,
        const std::vector<std::size_t>& thread_of,
        double seconds
    ) const {
        result.latencies.insert(result.latencies.end(), latency.begin(), latency.end());
        result.qps.push_back(static_cast<double>(context_.nq) / seconds);
        std::map<int, std::size_t> queries;  // run by each node's threads
        for (const int n : context_.deployment.thread_nodes()) {
            queries[n] = 0;
        }
        for (const std::size_t t : thread_of) {
            ++queries[node(t)];
        }
        for (const auto& [n, count] : queries) {
            result.node_qps[n].push_back(static_cast<double>(count) / seconds);
        }
    }

    void prepare_thread(std::size_t t) {
        if (!searchers_[t]) {
            const bool delegates = params_[t].mode == RefineMode::kDelegated;
            searchers_[t] = std::make_unique<Searcher>(
                context_.deployment.copy_for(node(t)), delegates ? service_.get() : nullptr
            );
        }
        searchers_[t]->reset_stats();
    }

    // Searches query q on thread t; returns its time in microseconds.
    float search_one(std::size_t t, std::size_t q) {
        const std::size_t k = context_.options.k;
        const float* query = context_.queries.data() + q * context_.dim;
        std::uint32_t* ids = &context_.ids[q * k];
        float* distances = &context_.distances[q * k];
        const auto start = Clock::now();
        searchers_[t]->search(query, params_[t], ids, distances);
        return std::chrono::duration<float, std::micro>(Clock::now() - start).count();
    }

    static void add(SearchStats& total, const SearchStats& stats) {
        total.scanned += stats.scanned;
        total.queued += stats.queued;
        total.refined += stats.refined;
        total.skipped += stats.skipped;
        total.settled += stats.settled;
        total.second += stats.second;
    }

    Context& context_;
    const ModeSpec& spec_;
    std::vector<SearchParams> params_;
    std::size_t delegating_ = 0;
    std::unique_ptr<RefineService> service_;
    std::vector<std::unique_ptr<Searcher>> searchers_;
};

int run(const Options& options) {
    pin_current_thread(options.cpus.front());
    std::size_t nq = 0;
    std::size_t dim = 0;
    std::size_t gt_rows = 0;
    std::size_t gt_dim = 0;
    const auto queries = read_matrix<float>(options.queries, options.nq, nq, dim);
    const auto gt = read_matrix<std::int32_t>(options.gt, nq, gt_rows, gt_dim);
    if (gt_dim < options.k) {
        throw UsageError("--k exceeds the neighbors per ground-truth row");
    }
    if (gt_rows < nq) {
        throw std::runtime_error("ground truth has fewer rows than queries");
    }
    // Before any other thread exists: the counters cover the threads created after them.
    std::unique_ptr<PerfCounters> counters;
    if (!options.counters.empty()) {
        counters = std::make_unique<PerfCounters>(options.counters);
    }
    const Deployment deployment(options);
    if (deployment.primary().dimension() != dim) {
        throw std::runtime_error("query and index dimensions differ");
    }
    if (options.report_residency) {
        deployment.report_residency("loaded");
    }
    std::vector<std::uint32_t> ids(nq * options.k);
    std::vector<float> distances(nq * options.k);
    Context context{
        options, deployment, queries, nq, dim, counters.get(), ids, distances
    };
    print_search(options, nq);
    std::vector<std::uint32_t> first_ids;  // of the first mode at the current nprobe
    for (const std::size_t nprobe : options.nprobes) {
        for (const auto& name : options.modes) {
            const ModeSpec spec = mode_spec(options, name, nprobe);
            ArmResult result = Arm(context, spec).run();
            if (&name == &options.modes.front()) {
                first_ids = ids;
            } else {
                result.changed = changed_queries(ids, first_ids, options.k);
            }
            print_arm(
                options,
                spec.label,
                std::move(result),
                nq,
                recall(ids, gt, nq, options.k, gt_dim),
                checksum(ids, distances)
            );
            print_query_results(options, spec.label, ids, gt, gt_dim);
        }
    }
    if (options.report_residency) {
        deployment.report_residency("steady");
    }
    return 0;
}

}  // namespace
}  // namespace rabitq_cxl::bench

int main(int argc, char** argv) {
    using rabitq_cxl::bench::UsageError;
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    try {
        return rabitq_cxl::bench::run(rabitq_cxl::bench::parse_options(argc, argv));
    } catch (const UsageError& error) {
        std::fprintf(
            stderr,
            "error: %s\nsee the header of tiered_ivf_bench.cpp for usage\n",
            error.what()
        );
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
