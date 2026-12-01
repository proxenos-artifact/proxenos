#pragma once

#include <cstddef>

#include "cpu.hpp"
#include "ivf_data.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "refine.hpp"

namespace rabitq_cxl {

// The refinement backend of kInline and kLookahead searches: the Searcher's own thread
// computes each estimate when its point leaves the queue, after prefetching the point's
// code when it entered it (prefetch is false for a queue that holds no point), with
// PREFETCHT0 or, if nta, PREFETCHNTA.
//
// Backend interface used by the scan (RemoteRefiner implements it too):
//   issue(c, m)  a point entered the queue; m is its 1-bit estimate minus its lower bound
//   publish()    end of a scanned batch
//   ready()      whether the oldest point's estimate can be taken without waiting
//   estimate(c)  the oldest point's estimate, which the scan will use
//   discard(c)   the oldest point leaves without its estimate being used
class LocalRefiner {
   public:
    static constexpr bool kSettles = false;  // estimate() never returns kSettled

    LocalRefiner(
        const detail::IvfData& index,
        const float* rotated_query,
        float kbxsumq,
        bool prefetch,
        bool nta
    )
        : index_(index)
        , rotated_query_(rotated_query)
        , kbxsumq_(kbxsumq)
        , prefetch_(prefetch)
        , nta_(nta) {}

    void issue(const Candidate& candidate, float /*margin*/) const {
        if (prefetch_) {
            if (nta_) {
                prefetch_range<0>(index_.ex_code(candidate.position), index_.ex_bytes);
            } else {
                prefetch_range(index_.ex_code(candidate.position), index_.ex_bytes);
            }
            __builtin_prefetch(index_.id(candidate.position), 0, 3);
        }
    }

    void publish() const {}

    // Estimates are computed on demand, so the scan never commits early.
    [[nodiscard]] bool ready() const { return false; }

    float estimate(const Candidate& candidate) {
        return refine_distance(
            {index_.ex_code(candidate.position),
             rotated_query_,
             candidate.ip_x0_qr,
             candidate.g_add,
             kbxsumq_},
            index_.ip_func,
            index_.padded_dim,
            index_.ex_bits
        );
    }

    void discard(const Candidate& /*candidate*/) const {}

   private:
    const detail::IvfData& index_;
    const float* rotated_query_;
    float kbxsumq_;
    bool prefetch_;
    bool nta_;
};

}  // namespace rabitq_cxl
