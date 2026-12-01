#include "rabitq_cxl/searcher.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "detail/cpu.hpp"
#include "detail/delegation.hpp"
#include "detail/ivf_data.hpp"
#include "detail/local_refiner.hpp"
#include "detail/refine.hpp"
#include "detail/remote_refiner.hpp"
#include "detail/ring.hpp"
#include "rabitq_cxl/prefix_codes.hpp"
#include "rabitq_cxl/xy_factors.hpp"
#include "rabitqlib/core/metric.hpp"
#include "rabitqlib/core/types.hpp"
#include "rabitqlib/fastscan/estimator.hpp"
#include "rabitqlib/fastscan/pack_codes.hpp"
#include "rabitqlib/fastscan/query.hpp"
#include "rabitqlib/index/detail/buffer.hpp"
#include "rabitqlib/index/types.hpp"
#include "rabitqlib/utils/space.hpp"

namespace rabitq_cxl {

namespace {

// kProgressive: a point the 1-bit scan admitted, waiting for its first part.
struct PrefixCandidate {
    float lower;   // the 1-bit lower bound
    float margin;  // compact: estimate minus bound; x+y: query-centroid norm
    float ip_x0_qr;
    float g_add;
    std::uint32_t position;
};

// kProgressive: a point its prefix did not rule out, waiting for its low part.
struct LowCandidate {
    float lower;    // the larger of the 1-bit and the prefix's lower bounds
    float partial;  // the split inner product so far
    float g_add;
    float f_add_ex;
    float f_rescale_ex;
    std::uint32_t position;
    std::uint32_t issued;  // first-queue commits before this point's low part was requested
};

struct WideReadCandidate {
    Candidate point;
    std::uint32_t issued;  // first-queue commits when the point joins the second queue
};

}  // namespace

// Per-thread search state, reused across queries.
struct Searcher::State {
    explicit State(const detail::IvfData& data)
        : index(&data)
        , rotated_query(data.padded_dim)
        , centroid_dist(data.num_clusters)
        , lut_scratch(4 * data.padded_dim)
        , lut_u16_scratch(4 * data.padded_dim) {}

    const detail::IvfData* index;
    std::vector<float> rotated_query;
    std::vector<rabitqlib::AnnCandidate<float>> centroid_dist;  // probe order
    std::vector<float> lut_scratch;
    std::vector<std::uint16_t> lut_u16_scratch;
    rabitqlib::SplitBatchQuery<float> query;
    rabitqlib::buffer::SearchBuffer<float> knns;
    std::size_t knns_capacity = 0;
    Ring<Candidate> pending;               // admitted points, oldest first
    Ring<WideReadCandidate> wide_pending;  // kWideRead: awaiting the full estimate
    Ring<PrefixCandidate> prefix_pending;  // kProgressive: waiting for their first parts
    Ring<LowCandidate> low_pending;        // kProgressive: waiting for their low parts
    ChannelEnd channel;                    // its channel when a RefineService is attached
    std::size_t max_window = 0;            // the service's
    bool settling = false;                 // the service is a progressive one
    bool prefetch_nta = false;  // kLookahead prefetches with PREFETCHNTA, this query
    SearchStats stats;
};

namespace {

using State = Searcher::State;

constexpr std::size_t kBatchSize = rabitqlib::fastscan::kBatchSize;

// Inline, lookahead and delegation use one queue and share the same Refiner interface
// (detail/local_refiner.hpp, detail/remote_refiner.hpp). Wide reads use the same batch
// admission loop and commit through two queues.

// The oldest queued point leaves the queue; it is refined if it still beats the live k-th
// distance, so every decision is RaBitQ-Library's, but for a point that a progressive
// service's worker settled: its prefix's lower bound, which is probabilistic like the 1-bit
// bound, reached a k-th distance no smaller than the live one.
template <typename Refiner>
void commit_oldest(State& s, Refiner& refiner) {
    const Candidate candidate = s.pending.pop();
    if (candidate.lower < s.knns.top_dist()) {
        const float distance = refiner.estimate(candidate);
        if (Refiner::kSettles && distance == kSettled) {
            ++s.stats.settled;
            return;
        }
        s.knns.insert(*s.index->id(candidate.position), distance);
        ++s.stats.refined;
    } else {
        refiner.discard(candidate);
    }
}

// `margin` is the point's 1-bit estimate minus its lower bound.
template <typename Refiner>
void admit(
    State& s, Refiner& refiner, const Candidate& candidate, float margin, std::size_t window
) {
    ++s.stats.queued;
    refiner.issue(candidate, margin);
    s.pending.push(candidate);
    while (s.pending.size() > window) {
        commit_oldest(s, refiner);
    }
}

// One FastScan batch of up to 32 points starting at `position`. The filter may use a stale
// k-th distance while points are queued; it only decreases, so the scan admits a superset
// of the points that an immediate refinement would.
template <typename Admit>
void scan_batch(
    State& s,
    const char* batch,
    std::size_t position,
    std::size_t count,
    const Admit& admit_point
) {
    std::array<float, kBatchSize> estimate{};
    std::array<float, kBatchSize> lower{};
    std::array<float, kBatchSize> ip_x0_qr{};
    rabitqlib::split_batch_estdist(
        batch,
        s.query,
        s.index->padded_dim,
        estimate.data(),
        lower.data(),
        ip_x0_qr.data(),
        s.index->use_hacc
    );
    s.stats.scanned += count;
    float distk = s.knns.top_dist();
    for (std::size_t lane = 0; lane < count; ++lane) {
        if (lower[lane] < distk) {
            const auto point = static_cast<std::uint32_t>(position + lane);
            admit_point(
                {lower[lane], ip_x0_qr[lane], s.query.g_add(), point},
                estimate[lane] - lower[lane]
            );
            distk = s.knns.top_dist();
        }
    }
}

template <typename Admit, typename FinishBatch>
void scan_batches(
    State& s, std::size_t nprobe, const Admit& admit_point, const FinishBatch& finish_batch
) {
    const detail::IvfData& index = *s.index;
    for (std::size_t probe = 0; probe < nprobe; ++probe) {
        const auto& centroid = s.centroid_dist[probe];
        const std::size_t cluster = centroid.id;
        s.query.set_g_add(centroid.distance);
        const std::size_t num = index.cluster_sizes[cluster];
        const char* batch = index.first_batch_of(cluster);
        for (std::size_t first = 0; first < num; first += kBatchSize) {
            const std::size_t count = std::min(kBatchSize, num - first);
            scan_batch(s, batch, index.first_point[cluster] + first, count, admit_point);
            finish_batch();
            batch += index.batch_bytes;
        }
    }
}

// Scans the probed clusters in order and ends with an empty queue.
template <typename Refiner>
void scan(State& s, Refiner& refiner, std::size_t nprobe, std::size_t window) {
    s.pending.reset(window);
    scan_batches(
        s,
        nprobe,
        [&](const Candidate& point, float margin) {
            admit(s, refiner, point, margin, window);
        },
        [&] {
            refiner.publish();
            while (!s.pending.empty() && refiner.ready()) {
                commit_oldest(s, refiner);
            }
        }
    );
    while (!s.pending.empty()) {
        commit_oldest(s, refiner);
    }
}

template <bool DeferSecondPrefetch>
class WideReadScan {
   public:
    WideReadScan(State& s, const SearchParams& params)
        : s_(s), index_(*s.index), window_(params.window), window2_(params.window2) {}

    void run(std::size_t nprobe) {
        s_.pending.reset(window_);
        s_.wide_pending.reset(window2_);
        scan_batches(
            s_,
            nprobe,
            [&](const Candidate& point, float /*margin*/) { issue(point); },
            [] {}
        );
        while (!s_.pending.empty()) {
            commit_first();
        }
        while (!s_.wide_pending.empty()) {
            commit_full();
        }
    }

   private:
    void issue(const Candidate& point) {
        const char* code = index_.ex_code(point.position);
        __builtin_prefetch(code, 0, 0);
        if constexpr (!DeferSecondPrefetch) {
            __builtin_prefetch(code + kCacheLine, 0, 0);
        }
        ++s_.stats.queued;
        s_.pending.push(point);
        while (s_.pending.size() > window_) {
            commit_first();
        }
    }

    void commit_first() {
        const Candidate point = s_.pending.pop();
        ++commits_;
        if (point.lower < s_.knns.top_dist()) {
            if constexpr (DeferSecondPrefetch) {
                __builtin_prefetch(index_.ex_code(point.position) + kCacheLine, 0, 0);
            }
            __builtin_prefetch(index_.id(point.position), 0, 3);
            s_.wide_pending.push({point, commits_});
        }
        while (!s_.wide_pending.empty() &&
               commits_ - s_.wide_pending.front().issued >= window2_) {
            commit_full();
        }
    }

    void commit_full() {
        const Candidate point = s_.wide_pending.pop().point;
        if (!(point.lower < s_.knns.top_dist())) {
            return;
        }
        alignas(kCacheLine) char code[kLinePairBytes];
        copy_lines(code, index_.ex_code(point.position), 2);
        const float distance = refine_distance(
            {code, s_.rotated_query.data(), point.ip_x0_qr, point.g_add, s_.query.kbxsumq()
            },
            index_.ip_func,
            index_.padded_dim,
            index_.ex_bits
        );
        s_.knns.insert(*index_.id(point.position), distance);
        ++s_.stats.refined;
    }

    State& s_;
    const detail::IvfData& index_;
    std::size_t window_;
    std::size_t window2_;
    std::uint32_t commits_ = 0;
};

// kInline is the local backend without a queue, kLookahead with one.
void scan_local(State& s, std::size_t nprobe, std::size_t window) {
    const float* rotated_query = s.rotated_query.data();
    const float kbxsumq = s.query.kbxsumq();
    LocalRefiner refiner(*s.index, rotated_query, kbxsumq, window > 0, s.prefetch_nta);
    scan(s, refiner, nprobe, window);
}

void scan_delegated(State& s, std::size_t nprobe, std::size_t window) {
    if (s.settling) {
        ProgressiveRemoteRefiner refiner(
            s.channel, s.knns, s.stats, s.rotated_query.data(), s.query.kbxsumq()
        );
        scan(s, refiner, nprobe, window);
        return;
    }
    RemoteRefiner refiner(
        s.channel, s.knns, s.stats, s.rotated_query.data(), s.query.kbxsumq()
    );
    scan(s, refiner, nprobe, window);
}

// kProgressive. The scan queues admitted points for their first parts and commits them in
// scan order; a point whose prefix does not rule it out waits in a second queue for its low
// part and its full estimate. A part of several lines is prefetched and copied line by
// line, from one place or from the planes of split lines.
// kXy16: x+y's five factors packed in the first line's 16 bytes (xy_factors.hpp); the full
// code's rescale factor is read there, like kCompact's.
enum class Factors { kCompact, kXyInline, kXyOverflow, kXy16 };

template <PrefixPruning Pruning, Factors Layout = Factors::kCompact>
class ProgressiveScan {
   public:
    ProgressiveScan(State& s, const SearchParams& params)
        : s_(s)
        , index_(*s.index)
        , query_(s.rotated_query.data())
        , window_(params.window)
        , window2_(params.window2)
        , nta_(s.prefetch_nta)
        , line_copy_(params.line_copy)
        , full_scale_(static_cast<float>(std::size_t{1} << index_.ex_bits))
        , prefix_scale_(static_cast<float>(std::size_t{1} << index_.prefix_bits))
        , low_scale_(static_cast<float>(std::size_t{1} << index_.low_bits))
        , kbx_full_(s.query.kbxsumq())
        // kbxsumq is the sum of the query's coordinates times the full code's offset.
        , kbx_prefix_(kbx_full_ * (prefix_scale_ - 0.5F) / (full_scale_ - 0.5F)) {}

    void run(std::size_t nprobe) {
        s_.prefix_pending.reset(window_);
        s_.low_pending.reset(window2_);
        std::array<float, kBatchSize> estimate{};
        std::array<float, kBatchSize> lower{};
        std::array<float, kBatchSize> ip_x0_qr{};
        for (std::size_t probe = 0; probe < nprobe; ++probe) {
            const std::size_t cluster = s_.centroid_dist[probe].id;
            s_.query.set_g_add(s_.centroid_dist[probe].distance);
            const float g_add = s_.query.g_add();
            const std::size_t num = index_.cluster_sizes[cluster];
            const char* batch = index_.first_batch_of(cluster);
            for (std::size_t first = 0; first < num; first += kBatchSize) {
                const std::size_t count = std::min(kBatchSize, num - first);
                rabitqlib::split_batch_estdist(
                    batch,
                    s_.query,
                    index_.padded_dim,
                    estimate.data(),
                    lower.data(),
                    ip_x0_qr.data(),
                    index_.use_hacc
                );
                s_.stats.scanned += count;
                float distk = s_.knns.top_dist();
                for (std::size_t lane = 0; lane < count; ++lane) {
                    if (lower[lane] < distk) {
                        const auto position = static_cast<std::uint32_t>(
                            index_.first_point[cluster] + first + lane
                        );
                        ++s_.stats.queued;
                        prefetch_part(
                            index_.prefix_line(position),
                            index_.first_lines,
                            index_.first_stride
                        );
                        s_.prefix_pending.push(
                            {lower[lane],
                             Layout == Factors::kCompact ? estimate[lane] - lower[lane]
                                                         : s_.query.g_error(),
                             ip_x0_qr[lane],
                             g_add,
                             position}
                        );
                        while (s_.prefix_pending.size() > window_) {
                            commit_prefix();
                        }
                        distk = s_.knns.top_dist();
                    }
                }
                batch += index_.batch_bytes;
            }
        }
        while (!s_.prefix_pending.empty()) {
            commit_prefix();
        }
        while (!s_.low_pending.empty()) {
            commit_low();
        }
    }

   private:
    void prefetch(const char* line) const {
        if (nta_) {
            __builtin_prefetch(line, 0, 0);
        } else {
            __builtin_prefetch(line, 0, 3);
        }
    }
    void prefetch_part(const char* part, std::size_t lines, std::size_t stride) const {
        for (std::size_t i = 0; i < lines; ++i) {
            prefetch(part + (i * stride));
        }
    }

    // The oldest point leaves the first queue (test_prefix), and then the points of the
    // second queue whose low parts have had their time.
    void commit_prefix() {
        const PrefixCandidate c = s_.prefix_pending.pop();
        ++commits_;
        test_prefix(c);
        // A point leaves the second queue window2 commits of the first queue after its low
        // line was requested: long enough for the line to arrive, and no longer, since the
        // k-th distance stays stale until the point's full estimate is in.
        while (!s_.low_pending.empty() &&
               commits_ - s_.low_pending.front().issued >= window2_) {
            commit_low();
        }
    }

    // The point's first part is read only if the point still beats the live k-th distance,
    // and its low part requested only if the prefix's lower bound does too.
    void test_prefix(const PrefixCandidate& c) {
        const float distk = s_.knns.top_dist();
        if (!(c.lower < distk)) {
            return;
        }
        const char* line = index_.prefix_line(c.position);
        alignas(kCacheLine) char copy[kMaxPartLines * kCacheLine];
        // Split lines are copied together whatever line_copy says: the kernels read a part
        // whole.
        if (line_copy_ || index_.first_stride != kCacheLine) {
            copy_lines(copy, line, index_.first_lines, index_.first_stride);
            line = copy;
        }
        const PrefixView view = factors(line);
        float lower = c.lower;
        const float ip_prefix = index_.prefix_ip(
            query_, reinterpret_cast<const std::uint8_t*>(line), index_.padded_dim
        );
        if constexpr (Pruning == PrefixPruning::kOn) {
            if (view.settles) {
                const float estimate =
                    view.f_add_prefix + c.g_add +
                    (view.f_rescale_prefix *
                     ((prefix_scale_ * c.ip_x0_qr) + ip_prefix + kbx_prefix_));
                const float bound = estimate - (view.margin_ratio * c.margin);
                if (!(bound < distk)) {
                    ++s_.stats.settled;
                    return;
                }
                lower = std::max(lower, bound);
            }
        }
        const float partial = (full_scale_ * c.ip_x0_qr) + (low_scale_ * ip_prefix);
        const char* low = index_.low_line(c.position);
        if (index_.low_slot_bytes < kCacheLine) {
            // A packed low code: the one or two lines that cover it.
            const auto offset = reinterpret_cast<std::uintptr_t>(low) % kCacheLine;
            prefetch(low - offset);
            if (offset + index_.low_slot_bytes > kCacheLine) {
                prefetch(low - offset + kCacheLine);
            }
        } else {
            prefetch_part(low, index_.low_line_count, index_.low_stride);
        }
        if constexpr (Layout == Factors::kXyOverflow) {
            prefetch(scale_line(index_.line_slot(c.position)));
        }
        __builtin_prefetch(index_.id(c.position), 0, 3);
        ++s_.stats.second;
        s_.low_pending.push(
            {lower, partial, c.g_add, view.f_add_ex, view.f_rescale_ex, c.position, commits_
            }
        );
    }

    // The oldest point leaves the second queue: its full estimate, as
    // rabitqlib::split_distance_boosting computes it, with the code's inner product in two
    // parts.
    void commit_low() {
        const LowCandidate c = s_.low_pending.pop();
        if (!(c.lower < s_.knns.top_dist())) {
            return;
        }
        const char* line = index_.low_line(c.position);
        alignas(kCacheLine) char copy[kMaxPartLines * kCacheLine];
        if (index_.low_slot_bytes < kCacheLine) {
            if (line_copy_) {
                const auto offset = reinterpret_cast<std::uintptr_t>(line) % kCacheLine;
                const char* base = line - offset;
                copy_line(copy, base);
                if (offset + index_.low_slot_bytes > kCacheLine) {
                    copy_line(copy + kCacheLine, base + kCacheLine);
                }
                line = copy + offset;
            }
        } else if (line_copy_ || index_.low_stride != kCacheLine) {
            copy_lines(copy, line, index_.low_line_count, index_.low_stride);
            line = copy;
        }
        const float distance = full_distance(c, line);
        s_.knns.insert(*index_.id(c.position), distance);
        ++s_.stats.refined;
    }

    float full_distance(const LowCandidate& c, const char* low) {
        const float ip_low = index_.low_ip(
            query_, reinterpret_cast<const std::uint8_t*>(low), index_.padded_dim
        );
        float scale = c.f_rescale_ex;
        if constexpr (Layout == Factors::kXyInline) {
            std::memcpy(&scale, low + kCacheLine - sizeof(scale), sizeof(scale));
        } else if constexpr (Layout == Factors::kXyOverflow) {
            const auto slot = index_.line_slot(c.position);
            const char* line = scale_line(slot);
            alignas(kCacheLine) char copy[kCacheLine];
            if (line_copy_) {
                copy_line(copy, line);
                line = copy;
            }
            std::memcpy(&scale, line + (slot % 16) * sizeof(scale), sizeof(scale));
        }
        return c.f_add_ex + c.g_add + (scale * (c.partial + ip_low + kbx_full_));
    }

    const char* scale_line(std::size_t slot) const {
        return index_.xy_scales->data() + (slot / 16) * kCacheLine;
    }

    PrefixView factors(const char* line) const {
        if constexpr (Layout == Factors::kCompact) {
            return prefix_view(line, index_.first_lines * kCacheLine, index_.low_bits);
        } else if constexpr (Layout == Factors::kXy16) {
            Xy16LineFactors xy{};
            std::memcpy(&xy, line + kCacheLine - sizeof(xy), sizeof(xy));
            std::uint32_t halves = 0;
            std::memcpy(&halves, line + kCacheLine - sizeof(halves), sizeof(halves));
            const bool settles = xy.prefix_error != kXy16NeverSettles;
            const Xy16Prefix prefix =
                decode_xy16(halves, index_.xy16_add_scale, index_.xy16_error_scale);
            return {
                settles ? prefix.add : 0.0F,
                xy.prefix_rescale,
                xy.full_add,
                xy.full_rescale,
                settles ? prefix.error : 0.0F,
                settles
            };
        } else {
            XyLineFactors xy{};
            std::memcpy(&xy, line + kCacheLine - sizeof(xy), sizeof(xy));
            return {
                xy.base.add,
                xy.base.rescale,
                xy.full_add,
                0,
                xy.base.error,
                xy.base.error >= 0
            };
        }
    }

    State& s_;
    const detail::IvfData& index_;
    const float* query_;
    std::size_t window_;
    std::size_t window2_;
    bool nta_;
    bool line_copy_;
    std::uint32_t commits_ = 0;  // points that have left the first queue, this query
    float full_scale_;
    float prefix_scale_;
    float low_scale_;
    float kbx_full_;
    float kbx_prefix_;
};

void scan_progressive(State& s, const SearchParams& params, std::size_t nprobe) {
    if (s.index->xy_factors) {
        if (params.prefix_pruning != PrefixPruning::kOn) {
            throw std::invalid_argument("x+y factor records require pruning on");
        }
        if (s.index->xy16) {
            ProgressiveScan<PrefixPruning::kOn, Factors::kXy16>(s, params).run(nprobe);
        } else if (s.index->xy_scales) {
            ProgressiveScan<PrefixPruning::kOn, Factors::kXyOverflow>(s, params).run(nprobe
            );
        } else {
            ProgressiveScan<PrefixPruning::kOn, Factors::kXyInline>(s, params).run(nprobe);
        }
        return;
    }
    switch (params.prefix_pruning) {
        case PrefixPruning::kOn:
            ProgressiveScan<PrefixPruning::kOn>(s, params).run(nprobe);
            return;
        case PrefixPruning::kOff:
            ProgressiveScan<PrefixPruning::kOff>(s, params).run(nprobe);
            return;
    }
    throw std::invalid_argument("Searcher::search: invalid PrefixPruning");
}

// Whether `mode` is one of RefineMode's enumerators, which a cast integer need not be.
bool known_mode(RefineMode mode) {
    switch (mode) {
        case RefineMode::kInline:
        case RefineMode::kLookahead:
        case RefineMode::kWideRead:
        case RefineMode::kDelegated:
        case RefineMode::kProgressive:
            return true;
    }
    return false;
}

void check_arguments(
    const State& s,
    const float* query,
    const SearchParams& params,
    const std::uint32_t* ids,
    const float* distances
) {
    if (query == nullptr || ids == nullptr || distances == nullptr) {
        throw std::invalid_argument("Searcher::search: null query or output");
    }
    if (!known_mode(params.mode)) {
        throw std::invalid_argument(
            "Searcher::search: invalid RefineMode " +
            std::to_string(static_cast<int>(params.mode))
        );
    }
    if (params.k == 0 || params.k > s.index->num_points ||
        params.k > rabitqlib::buffer::kSearchBufferMaxPointCount) {
        throw std::invalid_argument("Searcher::search: k must be between 1 and the size");
    }
    if (params.nprobe == 0) {
        throw std::invalid_argument("Searcher::search: nprobe must be positive");
    }
    if (params.mode == RefineMode::kWideRead) {
#if !defined(__AVX512F__)
        throw std::invalid_argument("Searcher::search: kWideRead needs an AVX-512 build");
#else
        if (s.index->ex_slot != kLinePairBytes || !s.index->ex_codes ||
            params.window2 > kMaxRefineWindow) {
            throw std::invalid_argument(
                "Searcher::search: kWideRead needs loaded 128-byte code slots and window2 "
                "<= kMaxRefineWindow"
            );
        }
#endif
    }
    if (params.mode != RefineMode::kInline && params.window > kMaxRefineWindow) {
        throw std::invalid_argument("Searcher::search: window exceeds kMaxRefineWindow");
    }
    if (params.mode != RefineMode::kProgressive && !s.index->ex_codes) {
        throw std::invalid_argument(
            "Searcher::search: this mode requires original extended codes"
        );
    }
    if (params.mode == RefineMode::kProgressive &&
        (s.index->prefix_bits == 0 || params.window2 > kMaxRefineWindow)) {
        throw std::invalid_argument(
            "Searcher::search: kProgressive needs an index with prefix lines and window2 "
            "<= kMaxRefineWindow"
        );
    }
    if (params.mode == RefineMode::kDelegated &&
        (s.channel.channel == nullptr || params.window > s.max_window)) {
        throw std::invalid_argument(
            "Searcher::search: kDelegated needs a RefineService and window <= its "
            "max_window"
        );
    }
}

// Rotates the query and orders the clusters by centroid distance, as RaBitQ-Library's
// FlatInitializer does.
void order_clusters(State& s, const float* query, std::size_t nprobe) {
    const detail::IvfData& index = *s.index;
    index.rotator->rotate(query, s.rotated_query.data());
    for (std::size_t c = 0; c < index.num_clusters; ++c) {
        s.centroid_dist[c].id = static_cast<rabitqlib::PID>(c);
        s.centroid_dist[c].distance = std::sqrt(rabitqlib::euclidean_sqr(
            s.rotated_query.data(), index.centroid(c), index.padded_dim
        ));
    }
    std::partial_sort(
        s.centroid_dist.begin(),
        s.centroid_dist.begin() + static_cast<std::ptrdiff_t>(nprobe),
        s.centroid_dist.end()
    );
}

void reset_query(State& s, std::size_t k) {
    const detail::IvfData& index = *s.index;
    if (s.knns_capacity == k) {
        s.knns.clear();
    } else {
        s.knns = rabitqlib::buffer::SearchBuffer<float>(k);
        s.knns_capacity = k;
    }
    s.query.reset(
        s.rotated_query.data(),
        index.padded_dim,
        index.ex_bits,
        s.lut_scratch.data(),
        index.use_hacc ? s.lut_u16_scratch.data() : nullptr,
        rabitqlib::METRIC_L2,
        index.use_hacc
    );
}

void write_results(State& s, std::size_t k, std::uint32_t* ids, float* distances) {
    const std::size_t found = s.knns.size();
    s.knns.copy_results(ids, distances);
    std::fill(ids + found, ids + k, rabitqlib::kPidMax);
    std::fill(distances + found, distances + k, std::numeric_limits<float>::infinity());
}

}  // namespace

Searcher::Searcher(const TieredIvf& index, RefineService* service)
    : state_(std::make_unique<State>(index.data())) {
    if (service != nullptr) {
        RefineService::Impl& impl = *service->impl_;
        if (impl.ex_codes != index.data().ex_codes ||
            (impl.progressive && impl.prefix_lines != index.data().prefix_lines)) {
            throw std::invalid_argument("RefineService serves a different index");
        }
        state_->channel.channel = impl.connect();
        state_->max_window = impl.max_window;
        state_->settling = impl.progressive;
    }
}
Searcher::Searcher(Searcher&& other) noexcept = default;
Searcher& Searcher::operator=(Searcher&& other) noexcept = default;
Searcher::~Searcher() = default;

const SearchStats& Searcher::stats() const { return state_->stats; }
void Searcher::reset_stats() { state_->stats = SearchStats{}; }

void Searcher::search(
    const float* query, const SearchParams& params, std::uint32_t* ids, float* distances
) {
    State& s = *state_;
    check_arguments(s, query, params, ids, distances);
    const std::size_t nprobe = std::min(params.nprobe, s.index->num_clusters);
    order_clusters(s, query, nprobe);
    reset_query(s, params.k);
    s.prefetch_nta =
        params.prefetch == WorkerPrefetch::kNta ||
        (params.prefetch == WorkerPrefetch::kAuto && s.index->ex_slot == kLinePairBytes);
    switch (params.mode) {
        case RefineMode::kInline:
            scan_local(s, nprobe, 0);
            break;
        case RefineMode::kLookahead:
            scan_local(s, nprobe, params.window);
            break;
        case RefineMode::kWideRead:
            if (params.wide_read_defer_second_prefetch) {
                WideReadScan<true>(s, params).run(nprobe);
            } else {
                WideReadScan<false>(s, params).run(nprobe);
            }
            break;
        case RefineMode::kDelegated:
            scan_delegated(s, nprobe, params.window);
            break;
        case RefineMode::kProgressive:
            scan_progressive(s, params, nprobe);
            break;
    }
    write_results(s, params.k, ids, distances);
    ++s.stats.queries;
}

}  // namespace rabitq_cxl
