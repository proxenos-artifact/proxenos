#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "rabitq_cxl/tiered_ivf.hpp"

namespace rabitq_cxl {

// Where a Searcher gets the extended-code estimates of the points its 1-bit scan admits.
// Admitted points wait in a queue of at most `window` points and are committed in scan
// order, each checked again against the live k-th distance. Full-code modes using that
// check return RaBitQ-Library's results bit for bit.
enum class RefineMode {
    // The Searcher computes each estimate at once (no queue), as RaBitQ-Library does.
    kInline,
    // The Searcher prefetches a queued point's extended code and computes its estimate when
    // the point leaves the queue.
    kLookahead,
    // A RefineService computes the estimates on its own threads, so this thread never loads
    // an extended code; the scan commits returned estimates after each 32-point batch. On a
    // progressive service the workers refine as kProgressive does, from the prefix lines,
    // and the results may differ from RaBitQ-Library's for a few queries, and between runs:
    // which points a worker settles depends on the k-th distance it sees.
    kDelegated,
    // Progressive refinement on an index with prefix lines (TieredIvf::attach_prefix): the
    // Searcher prefetches a queued point's first line; when the point leaves the queue it
    // computes the prefix's lower bound, and only a point that bound does not rule out
    // enters a second queue (SearchParams::window2) with its low line prefetched, for the
    // full estimate. The prefix's bound is probabilistic, like the 1-bit bound, so the
    // results may differ from RaBitQ-Library's for a few queries.
    kProgressive,
    // Full-code control on 128-byte slots. Prefetch both lines, recheck in two queues
    // as in kProgressive, and copy the slot with two 64-byte loads. This mode uses
    // PREFETCHNTA and needs AVX-512.
    kWideRead,
};

// RefineService's channel_node for channels each on the node of the thread that connects to
// it: a Searcher's own node, as Searchers connect on their threads.
inline constexpr int kLocalChannels = -2;

// Largest SearchParams::window and RefineService max_window.
inline constexpr std::size_t kMaxRefineWindow = std::size_t{1} << 16;

// How RefineService workers prefetch the extended codes of a group of requests before
// computing them, and how a kLookahead search prefetches a queued point's code
// (SearchParams::prefetch): PREFETCHT0 (kT0) or the non-temporal PREFETCHNTA (kNta), a hint
// that changes which caches the lines go to and what the hardware prefetchers see, never a
// result. kAuto takes kNta for codes in slots of one line pair (Placement::ex_align), which
// the L2 prefetchers would extend by lines no code needs, and kT0 for longer codes, whose
// lines they stream.
enum class WorkerPrefetch { kT0, kNta, kAuto };

// kProgressive only. kOff keeps the split estimate and skips the prefix bound, as for
// a sentinel on every point.
enum class PrefixPruning { kOn, kOff };

struct SearchParams {
    std::size_t k = 10;
    std::size_t nprobe = 64;
    RefineMode mode = RefineMode::kInline;
    std::size_t window = 16;  // queued points before the scan waits; kInline ignores it
    // kLookahead's and kProgressive's prefetch of a queued code or line
    WorkerPrefetch prefetch = WorkerPrefetch::kT0;
    // kProgressive and kWideRead: first-queue commits a point waits in the second queue
    std::size_t window2 = 4;
    // kProgressive: read each line with one 64-byte load into a local copy and compute from
    // the copy, so that the line sees a single access. Several ascending loads of a line
    // make the L1 next-line prefetcher fetch the line after it, which belongs to another
    // point.
    bool line_copy = false;
    PrefixPruning prefix_pruning = PrefixPruning::kOn;
    // kWideRead: issue the second line's prefetch after the first recheck. By default
    // both prefetches are issued when the point joins the first queue.
    bool wide_read_defer_second_prefetch = false;
};

struct SearchStats {
    std::uint64_t queries = 0;
    std::uint64_t scanned = 0;  // points with a 1-bit estimate
    std::uint64_t queued = 0;   // points whose extended-code estimate was requested
    std::uint64_t refined = 0;  // points whose extended-code estimate was used
    std::uint64_t skipped = 0;  // queued points whose estimate the RefineService skipped
    // kProgressive, and kDelegated on a progressive service, where every queued point is
    // settled or counted in second, and none skipped.
    std::uint64_t settled = 0;  // points whose prefix ruled them out
    std::uint64_t second = 0;   // points whose low line was requested
};

// Computes extended-code estimates for Searchers in kDelegated mode, on worker threads
// pinned to the given CPUs; use cores of the socket the extended codes' memory is attached
// to. A Searcher publishes its k-th distance with its requests, and a worker skips a
// request whose lower bound already reaches it: the Searcher would discard that point. The
// workers poll continuously, so each one occupies its CPU while the service lives. The
// service must outlive its Searchers.
class RefineService {
   public:
    // Serves up to max_searchers Searchers on `index` or its replicas, each with at most
    // max_window + 1 estimates in flight. Each Searcher constructed with the service takes
    // a channel of its own for the rest of the service's life, so max_searchers counts
    // every Searcher ever connected, not the Searchers alive: a destroyed Searcher's
    // channel is not reused, and constructing one more Searcher than max_searchers throws
    // std::runtime_error. The channels lie on channel_node; -1 leaves them to the process
    // memory policy, which places them where the constructing thread first touches them,
    // and kLocalChannels puts each on the node of the thread that connects to it.
    // A progressive service needs an index with prefix lines (TieredIvf::attach_prefix),
    // which its workers read instead of the extended codes: a request's first line, and its
    // low line unless the prefix's lower bound already reaches the published k-th distance.
    RefineService(
        const TieredIvf& index,
        const std::vector<int>& cpus,
        std::size_t max_searchers,
        std::size_t max_window,
        int channel_node = -1,
        WorkerPrefetch prefetch = WorkerPrefetch::kT0,
        bool progressive = false
    );
    RefineService(const RefineService&) = delete;
    RefineService& operator=(const RefineService&) = delete;
    RefineService(RefineService&&) = delete;
    RefineService& operator=(RefineService&&) = delete;
    ~RefineService();

    struct Impl;

   private:
    friend class Searcher;
    std::unique_ptr<Impl> impl_;
};

// Search state for one thread, reused across queries.
class Searcher {
   public:
    // kDelegated searches need a service built on this index or on a replica of it; the
    // Searcher takes one of the service's channels for good (see RefineService).
    explicit Searcher(const TieredIvf& index, RefineService* service = nullptr);
    Searcher(Searcher&& other) noexcept;
    Searcher& operator=(Searcher&& other) noexcept;
    Searcher(const Searcher&) = delete;
    Searcher& operator=(const Searcher&) = delete;
    ~Searcher();

    // Writes params.k IDs and distances in ascending distance order; missing results are
    // UINT32_MAX and +inf. The query has dimension() floats. Throws std::invalid_argument
    // for invalid parameters, such as a mode that is none of RefineMode's enumerators.
    void search(
        const float* query, const SearchParams& params, std::uint32_t* ids, float* distances
    );

    [[nodiscard]] const SearchStats& stats() const;
    void reset_stats();

    struct State;

   private:
    std::unique_ptr<State> state_;
};

}  // namespace rabitq_cxl
