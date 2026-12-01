#include "bench_deployment.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <string>

#include "bench_report.hpp"
#include "bench_round.hpp"
#include "rabitq_cxl/numa_buffer.hpp"

namespace rabitq_cxl::bench {
namespace {

using Clock = std::chrono::steady_clock;

bool same_placement(const Placement& a, const Placement& b) {
    return a.hot_node == b.hot_node && a.ex_nodes == b.ex_nodes && a.id_node == b.id_node &&
           a.ex_align == b.ex_align;
}

Placement resolve(const Options& options, int node) {
    const auto pick = [node](int option) { return option == kLocalNode ? node : option; };
    std::vector<int> ex_nodes;
    std::transform(
        options.ex_nodes.begin(), options.ex_nodes.end(), std::back_inserter(ex_nodes), pick
    );
    const bool progressive_only = std::all_of(
        options.modes.begin(),
        options.modes.end(),
        [](const std::string& mode) { return mode == "progressive"; }
    );
    return {
        pick(options.hot_node),
        ex_nodes,
        pick(options.id_node),
        options.ex_align,
        !progressive_only
    };
}

}  // namespace

Deployment::Deployment(const Options& options) {
    for (const int cpu : options.cpus) {
        thread_nodes_.push_back(node_of_cpu(cpu));
    }
    for (const int node : thread_nodes_) {
        if (copy_of_node_.count(node) == 0) {
            add_copy(options, node);
        }
    }
    std::fflush(stdout);
}

void Deployment::add_copy(const Options& options, int node) {
    const Placement placement = resolve(options, node);
    const auto shared =
        std::find_if(placements_.begin(), placements_.end(), [&](const Placement& p) {
            return same_placement(p, placement);
        });
    if (shared != placements_.end()) {
        copy_of_node_[node] = copies_[shared - placements_.begin()].get();
        return;
    }
    const auto start = Clock::now();
    const bool replica = !copies_.empty() &&
                         placements_.front().ex_nodes == placement.ex_nodes &&
                         placements_.front().ex_align == placement.ex_align;
    copies_.push_back(std::make_unique<TieredIvf>(
        replica ? copies_.front()->replicate(placement.hot_node, placement.id_node)
                : TieredIvf::load(options.index, placement)
    ));
    if (!replica && !options.prefix.empty()) {
        copies_.back()->attach_prefix_file(
            options.prefix,
            options.prefix_nodes.empty() ? placement.ex_nodes : options.prefix_nodes,
            options.low_nodes.empty() ? placement.ex_nodes : options.low_nodes,
            options.prefix_scatter,
            options.prefix_split_lines,
            options.xy_factors,
            options.xy_format == "half16",
            options.dense_low
        );
    }
    placements_.push_back(placement);
    copy_of_node_[node] = copies_.back().get();
    print_index(
        options,
        *copies_.back(),
        std::chrono::duration<double>(Clock::now() - start).count()
    );
    print_xy16(*copies_.back());
}

const TieredIvf& Deployment::copy_for(int node) const { return *copy_of_node_.at(node); }

}  // namespace rabitq_cxl::bench
