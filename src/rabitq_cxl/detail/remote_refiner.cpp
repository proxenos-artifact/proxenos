#include "remote_refiner.hpp"

#include "cpu.hpp"

namespace rabitq_cxl {

RemoteRefiner::RemoteRefiner(
    ChannelEnd& end,
    const rabitqlib::buffer::SearchBuffer<float>& knns,
    SearchStats& stats,
    const float* rotated_query,
    float kbxsumq
)
    : end_(end), knns_(knns), stats_(stats) {
    // No request is in flight between queries, so the service reads these only after they
    // are published with this query's first request.
    end_.channel->query = {rotated_query, kbxsumq};
}

RemoteRefiner::~RemoteRefiner() {
    publish();
    while (end_.awaited < end_.issued) {
        take();
    }
}

void RemoteRefiner::issue(const Candidate& candidate) {
    const std::uint64_t n = end_.issued++;
    end_.channel->requests[n & end_.channel->mask] = {
        candidate.position, candidate.ip_x0_qr, candidate.g_add, candidate.lower
    };
}

// Publishing once per scanned batch rather than per request saves transfers of the shared
// cache line.
void RemoteRefiner::publish() noexcept {
    if (end_.published != end_.issued) {
        Published& published = end_.channel->published;
        published.bound.store(knns_.top_dist(), std::memory_order_relaxed);
        published.produced.store(end_.issued, std::memory_order_release);
        end_.published = end_.issued;
    }
}

bool RemoteRefiner::ready() const noexcept {
    float distance = 0;
    return peek(end_.awaited, distance);
}

float RemoteRefiner::estimate(const Candidate& /*candidate*/) {
    publish();  // the awaited request must be visible to the service
    return take();
}

void RemoteRefiner::discard(const Candidate& /*candidate*/) {
    publish();
    if (take() == kSkipped) {
        ++stats_.skipped;
    }
}

void ProgressiveRemoteRefiner::issue(const Candidate& candidate, float margin) {
    const std::uint64_t n = end_.issued++;
    end_.channel->requests[n & end_.channel->mask] = {
        candidate.position, candidate.ip_x0_qr, candidate.g_add, margin
    };
}

float ProgressiveRemoteRefiner::estimate(const Candidate& /*candidate*/) {
    publish();
    const float distance = take();
    stats_.second += static_cast<std::uint64_t>(distance != kSettled);
    return distance;
}

void ProgressiveRemoteRefiner::discard(const Candidate& /*candidate*/) {
    publish();
    const float distance = take();
    if (distance == kSettled) {
        ++stats_.settled;
    } else {
        ++stats_.second;
    }
}

// Whether request n's result is written; if so, stores its distance.
bool RemoteRefiner::peek(std::uint64_t n, float& distance) const noexcept {
    return unpack_result(
        end_.channel->results[n & end_.channel->mask].load(std::memory_order_acquire),
        n,
        distance
    );
}

float RemoteRefiner::take() noexcept {
    float distance = 0;
    while (!peek(end_.awaited, distance)) {
        cpu_relax();
    }
    ++end_.awaited;
    return distance;
}

}  // namespace rabitq_cxl
