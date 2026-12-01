#pragma once

#include <cstdint>

#include "delegation_channel.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitqlib/index/detail/buffer.hpp"
#include "refine.hpp"

namespace rabitq_cxl {

// The Searcher's end of its channel, kept across queries.
struct ChannelEnd {
    Channel* channel = nullptr;
    std::uint64_t issued = 0;     // requests written
    std::uint64_t published = 0;  // requests made visible to the service
    std::uint64_t awaited = 0;    // requests whose result was taken
};

// The refinement backend of kDelegated searches (see LocalRefiner for the interface).
// Destroying it takes every outstanding result, so no request outlives the query's buffers,
// also when a search throws.
class RemoteRefiner {
   public:
    // Whether estimate() may return kSettled, for a point the scan must then drop.
    static constexpr bool kSettles = false;

    RemoteRefiner(
        ChannelEnd& end,
        const rabitqlib::buffer::SearchBuffer<float>& knns,
        SearchStats& stats,
        const float* rotated_query,
        float kbxsumq
    );
    RemoteRefiner(const RemoteRefiner&) = delete;
    RemoteRefiner& operator=(const RemoteRefiner&) = delete;
    RemoteRefiner(RemoteRefiner&&) = delete;
    RemoteRefiner& operator=(RemoteRefiner&&) = delete;
    ~RemoteRefiner();

    void issue(const Candidate& candidate);
    void issue(const Candidate& candidate, float /*margin*/) { issue(candidate); }
    void publish() noexcept;
    [[nodiscard]] bool ready() const noexcept;
    float estimate(const Candidate& candidate);
    void discard(const Candidate& candidate);

   protected:
    bool peek(std::uint64_t n, float& distance) const noexcept;
    float take() noexcept;

    ChannelEnd& end_;
    const rabitqlib::buffer::SearchBuffer<float>& knns_;
    SearchStats& stats_;
};

// The backend of kDelegated searches on a progressive service: a request carries its
// point's 1-bit margin in place of its lower bound, and its result is the full estimate or
// kSettled, never kSkipped. It counts the requests whose low line the worker read
// (SearchStats::second) and, of the discarded ones, those the worker settled; the scan
// counts the settled ones whose result it asked for.
class ProgressiveRemoteRefiner : public RemoteRefiner {
   public:
    static constexpr bool kSettles = true;

    using RemoteRefiner::RemoteRefiner;

    void issue(const Candidate& candidate, float margin);
    float estimate(const Candidate& candidate);
    void discard(const Candidate& candidate);
};

}  // namespace rabitq_cxl
