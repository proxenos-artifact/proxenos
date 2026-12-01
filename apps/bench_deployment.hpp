#pragma once

#include <map>
#include <memory>
#include <vector>

#include "bench_options.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"

namespace rabitq_cxl::bench {

// The index copies of a run. Every NUMA node of the search CPUs resolves the
// --*-node options to a Placement (`local` becoming that node); nodes with the same
// placement share a copy, a node that differs only in hot data or IDs replicates the first
// copy, and one with its own extended codes loads its own. Loading reports every copy in
// the selected output format.
class Deployment {
   public:
    explicit Deployment(const Options& options);

    [[nodiscard]] const std::vector<int>& thread_nodes() const { return thread_nodes_; }
    [[nodiscard]] const TieredIvf& primary() const { return *copies_.front(); }
    [[nodiscard]] const TieredIvf& copy_for(int node) const;
    // Reports resident bytes of each distinct index buffer and the per-node sum.
    void report_residency(const char* phase) const;

   private:
    void add_copy(const Options& options, int node);

    std::vector<int> thread_nodes_;  // node of each search CPU
    std::vector<std::unique_ptr<TieredIvf>> copies_;
    std::vector<Placement> placements_;  // of each copy
    std::map<int, const TieredIvf*> copy_of_node_;
};

}  // namespace rabitq_cxl::bench
