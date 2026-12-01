#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "delegation.hpp"

namespace rabitq_cxl {

// A RefineService worker, serving channels worker, worker + workers, ...
// (delegation_worker.cpp). step() makes one pass over them and returns whether it computed
// any request: a pass that only skipped requests (answering them at once) returns false,
// like one that found none, and run(), which repeats step() until the service stops, pauses
// after it. Tests call step() without a thread, to order the worker's passes and the
// Searcher's publications as they choose.
//
// A progressive service's worker skips no request: it reads each one's first line and
// answers kSettled if the prefix's lower bound reaches the k-th distance the request was
// taken at; it reads the low lines of the group's other requests after all its first lines,
// for their full estimates.
class Worker {
   public:
    Worker(RefineService::Impl& service, std::size_t worker, std::size_t workers);

    void run();
    bool step();

   private:
    bool gather();
    void take(std::size_t c);
    void admit(Channel& channel, std::size_t c, std::uint64_t n, float bound);
    void compute();
    void compute_progressive();
    void prefetch_line(const char* line) const;
    [[nodiscard]] std::size_t line_offset(const Request& request) const;
    [[nodiscard]] const char* ex_code(const Request& request) const;
    static void answer(Channel& channel, std::uint64_t n, float distance);

    // A request of the group whose first line did not settle it, waiting for its low line.
    struct LowWork {
        Channel* channel;
        std::uint64_t n;
        const char* low_line;
        float partial;  // the query's inner product with the code but for its low bits
        float g_add;
        float f_add_ex;
        float f_rescale_ex;
    };

    RefineService::Impl& service_;
    std::size_t first_;
    std::size_t stride_;
    std::size_t mine_;  // channels this worker serves
    std::size_t start_ = 0;
    std::vector<std::uint64_t> consumed_;  // requests taken per channel
    std::vector<std::pair<std::size_t, std::uint64_t>> group_;  // (channel, request)
    const char* ex_base_;
    // A progressive service's.
    std::vector<float> bounds_;  // the k-th distance each request of the group was taken at
    std::vector<LowWork> low_;
    const char* prefix_base_ = nullptr;
    const char* low_base_ = nullptr;
    float full_scale_ = 0;
    float prefix_scale_ = 0;
    float low_scale_ = 0;
};

}  // namespace rabitq_cxl
