#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include "cpu.hpp"

// Delegated refinement, after Odinfs's delegation threads on the memory's own node and
// ffwd's request channel: a Searcher on another socket sends
// each admitted point to a RefineService worker on the extended codes' home socket.
//
// One channel per Searcher: a single-producer, single-consumer ring of requests and of
// their results, indexed by request number modulo the capacity. The Searcher publishes
// requests through `published`, on a cache line of its own so that the worker polling it
// never takes the line of fields both sides only read. A request holds only what varies
// within a query, four to a cache line; the query's fields are written once per query,
// while no request is in flight. A result is one 64-bit word, the low 32 bits of request
// number + 1 and the distance's bits, so one load tells whether it is ready and returns it.
// The service keeps every channel and its two rings in one buffer on a chosen node, each
// part on whole pairs of cache lines, so that no line, nor a pair the hardware prefetches
// together, holds two channels' data or a channel's requests and results.
//
// A progressive service (RefineService's `progressive`) reads the index's prefix lines
// (prefix_codes.hpp): its requests carry the point's 1-bit margin, which the prefix's lower
// bound needs, in place of the 1-bit lower bound, and its results may be kSettled.

namespace rabitq_cxl {

struct Request {
    std::uint32_t position;
    float ip_x0_qr;
    float g_add;
    // The point's 1-bit lower bound, by which a worker skips it. On a progressive service,
    // the point's 1-bit margin instead (its 1-bit estimate minus that bound): the worker
    // there skips nothing and tests the prefix's lower bound, which is the tighter one.
    float lower;
};

// The distance a worker returns for an estimate it skipped.
inline constexpr float kSkipped = std::numeric_limits<float>::infinity();

// The distance a progressive service's worker returns for a point that its first line
// settled: the prefix's lower bound reached the published k-th distance, so the worker did
// not read the point's low line.
inline constexpr float kSettled = -std::numeric_limits<float>::infinity();

inline std::uint64_t pack_result(std::uint64_t n, float distance) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &distance, sizeof(bits));
    return (static_cast<std::uint64_t>(bits) << 32) | static_cast<std::uint32_t>(n + 1);
}

// Whether `value`, read from request n's result slot, is n's result; if so, stores its
// distance. The slot holds either n's result or the one before it there, n - capacity's (or
// the zero it starts with), whose low 32 bits differ while the capacity is below 2^32.
inline bool unpack_result(std::uint64_t value, std::uint64_t n, float& distance) {
    if (static_cast<std::uint32_t>(value) != static_cast<std::uint32_t>(n + 1)) {
        return false;
    }
    const auto bits = static_cast<std::uint32_t>(value >> 32);
    std::memcpy(&distance, &bits, sizeof(distance));
    return true;
}

// What the Searcher writes once per query, on a cache line of its own.
struct alignas(kCacheLine) QueryFields {
    const float* rotated_query = nullptr;
    float kbxsumq = 0;
};

// What the Searcher publishes with its requests: how many it has written, and its k-th
// distance at that moment. The distance only decreases within a query, a query's first
// requests are published with its own, and the Searcher commits a point only after the
// worker answered it, so a request whose lower bound reaches `bound` will be discarded.
struct alignas(kCacheLine) Published {
    std::atomic<std::uint64_t> produced{0};
    std::atomic<float> bound{std::numeric_limits<float>::max()};
};

struct alignas(kCacheLine) Channel {
    Channel(Request* requests, std::atomic<std::uint64_t>* results, std::size_t capacity)
        : requests(requests), results(results), mask(capacity - 1) {}

    Request* requests;                    // capacity of them
    std::atomic<std::uint64_t>* results;  // capacity of them, pack_result values
    std::size_t mask;
    QueryFields query;    // of the current query
    Published published;  // requests and the k-th distance
};

}  // namespace rabitq_cxl
