#include "delegation_worker.hpp"

#include <algorithm>

#include "cpu.hpp"
#include "rabitq_cxl/prefix_codes.hpp"
#include "refine.hpp"

namespace rabitq_cxl {
namespace {

// Requests a worker prefetches before computing them, and at most this many per channel.
constexpr std::size_t kWorkerGroup = 16;
constexpr std::size_t kChannelShare = 4;

}  // namespace

// Worker w serves channels w, w + workers, ... Each pass gathers up to kWorkerGroup
// requests, at most kChannelShare per channel, starting one channel further than the
// previous pass so that busy channels do not delay the others, prefetches their extended
// codes, then computes them. Requests the Searcher will discard are answered at once.
Worker::Worker(RefineService::Impl& service, std::size_t worker, std::size_t workers)
    : service_(service)
    , first_(worker)
    , stride_(workers)
    , mine_(
          worker < service.channels.size()
              ? (service.channels.size() - worker - 1) / workers + 1
              : 0
      )
    , consumed_(service.channels.size(), 0)
    , ex_base_(service.ex_codes->data()) {
    group_.reserve(kWorkerGroup);
    if (service.progressive) {
        bounds_.reserve(kWorkerGroup);
        low_.reserve(kWorkerGroup);
        prefix_base_ = service.prefix_lines->data();
        low_base_ = service.low_lines->data();
        full_scale_ = static_cast<float>(std::size_t{1} << service.ex_bits);
        prefix_scale_ = static_cast<float>(std::size_t{1} << service.prefix_bits);
        low_scale_ = static_cast<float>(std::size_t{1} << service.low_bits);
    }
}

// Inlines every function of a pass into the polling loop, so that it polls and gathers
// without calls; only refine_distance (refine.cpp) stays a call.
[[gnu::flatten]] void Worker::run() {
    while (!service_.stop.load(std::memory_order_relaxed)) {
        if (!step()) {
            cpu_relax();
        }
    }
}

bool Worker::step() {
    if (!gather()) {
        return false;
    }
    if (service_.progressive) {
        compute_progressive();
    } else {
        compute();
    }
    return true;
}

bool Worker::gather() {
    group_.clear();
    bounds_.clear();
    for (std::size_t i = 0; i < mine_ && group_.size() < kWorkerGroup; ++i) {
        take(first_ + ((start_ + i) % mine_) * stride_);
    }
    if (mine_ > 0) {
        start_ = (start_ + 1) % mine_;
    }
    return !group_.empty();
}

// Takes the next requests of channel c into the group; a channel not yet built has none.
void Worker::take(std::size_t c) {
    Channel* built = service_.channels[c].load(std::memory_order_acquire);
    if (built == nullptr) {
        return;
    }
    Channel& channel = *built;
    const std::uint64_t produced = std::min(
        channel.published.produced.load(std::memory_order_acquire),
        consumed_[c] + kChannelShare
    );
    const float bound = channel.published.bound.load(std::memory_order_relaxed);
    std::uint64_t n = consumed_[c];
    for (; n < produced && group_.size() < kWorkerGroup; ++n) {
        admit(channel, c, n, bound);
    }
    consumed_[c] = n;
}

void Worker::admit(Channel& channel, std::size_t c, std::uint64_t n, float bound) {
    const Request& request = channel.requests[n & channel.mask];
    if (service_.progressive) {
        prefetch_line(prefix_base_ + line_offset(request));
        group_.emplace_back(c, n);
        bounds_.push_back(bound);
        return;
    }
    if (!(request.lower < bound)) {
        answer(channel, n, kSkipped);
        return;
    }
    if (service_.prefetch == WorkerPrefetch::kNta) {
        prefetch_range<0>(ex_code(request), service_.ex_bytes);
    } else {
        prefetch_range(ex_code(request), service_.ex_bytes);
    }
    group_.emplace_back(c, n);
}

void Worker::compute() {
    for (const auto& [c, n] : group_) {
        Channel& channel = *service_.channels[c].load(std::memory_order_relaxed);
        const Request& request = channel.requests[n & channel.mask];
        const float distance = refine_distance(
            {ex_code(request),
             channel.query.rotated_query,
             request.ip_x0_qr,
             request.g_add,
             channel.query.kbxsumq},
            service_.ip_func,
            service_.padded_dim,
            service_.ex_bits
        );
        answer(channel, n, distance);
    }
}

// The group on a progressive service, as ProgressiveScan (searcher.cpp) refines a point:
// every request's first line, read with one load, gives the prefix's lower bound; a request
// that the bound rules out against the k-th distance it was taken at is settled, and the
// others' low lines are prefetched and then read for the full estimates. The published
// distance only decreases within a query and the Searcher commits a point only after its
// answer, so a settled point could not have entered the result with a valid bound.
void Worker::compute_progressive() {
    low_.clear();
    for (std::size_t i = 0; i < group_.size(); ++i) {
        const auto& [c, n] = group_[i];
        Channel& channel = *service_.channels[c].load(std::memory_order_relaxed);
        const Request& request = channel.requests[n & channel.mask];
        const float margin = request.lower;  // a progressive service's requests carry it
        alignas(kCacheLine) char line[kCacheLine];
        copy_line(line, prefix_base_ + line_offset(request));
        const PrefixView view = prefix_view(line, kPrefixLineBytes, service_.low_bits);
        const float ip_prefix = service_.prefix_ip(
            channel.query.rotated_query,
            reinterpret_cast<const std::uint8_t*>(line),
            service_.padded_dim
        );
        if (view.settles) {
            // kbxsumq is the sum of the query's coordinates times the full code's offset.
            const float kbx_prefix =
                channel.query.kbxsumq * (prefix_scale_ - 0.5F) / (full_scale_ - 0.5F);
            const float estimate =
                view.f_add_prefix + request.g_add +
                (view.f_rescale_prefix *
                 ((prefix_scale_ * request.ip_x0_qr) + ip_prefix + kbx_prefix));
            if (!(estimate - (view.margin_ratio * margin) < bounds_[i])) {
                answer(channel, n, kSettled);
                continue;
            }
        }
        const char* low_line = low_base_ + line_offset(request);
        prefetch_line(low_line);
        low_.push_back(
            {&channel,
             n,
             low_line,
             (full_scale_ * request.ip_x0_qr) + (low_scale_ * ip_prefix),
             request.g_add,
             view.f_add_ex,
             view.f_rescale_ex}
        );
    }
    for (const LowWork& work : low_) {
        alignas(kCacheLine) char line[kCacheLine];
        copy_line(line, work.low_line);
        const float ip_low = service_.low_ip(
            work.channel->query.rotated_query,
            reinterpret_cast<const std::uint8_t*>(line),
            service_.padded_dim
        );
        answer(
            *work.channel,
            work.n,
            work.f_add_ex + work.g_add +
                (work.f_rescale_ex * (work.partial + ip_low + work.channel->query.kbxsumq))
        );
    }
}

// The offset of the request's point in both buffers of prefix lines.
std::size_t Worker::line_offset(const Request& request) const {
    return scattered_slot(
               request.position, service_.line_scatter_bits, service_.line_scatter_end
           ) *
           kPrefixLineBytes;
}

void Worker::prefetch_line(const char* line) const {
    if (service_.prefetch == WorkerPrefetch::kNta) {
        __builtin_prefetch(line, 0, 0);
    } else {
        __builtin_prefetch(line, 0, 3);
    }
}

const char* Worker::ex_code(const Request& request) const {
    return ex_base_ + std::size_t{request.position} * service_.ex_slot;
}

void Worker::answer(Channel& channel, std::uint64_t n, float distance) {
    channel.results[n & channel.mask].store(
        pack_result(n, distance), std::memory_order_release
    );
}

}  // namespace rabitq_cxl
