// Checks the delegation protocol of src/rabitq_cxl/detail/delegation_channel.hpp in orders
// of events that the test chooses: no worker thread runs, and the test makes each worker
// pass with Worker::step() between the Searcher side's publications. A worker computes a
// request whose lower bound is below the k-th distance published with or after it, skips
// one whose lower bound reaches a k-th distance published after it (a pass that only skips
// reports that it computed nothing), keeps an estimate it computed before the k-th distance
// fell, judges a new query's requests by that query's distance only, and serves only its
// own channels; what it computes equals refine_distance's estimate, read from the code's
// slot, with either prefetch hint. A channel carries max_window + 1 requests in flight, a
// result is told from its slot's previous one where the request number's low 32 bits wrap,
// and a query that throws with requests in flight leaves the next its own results. The
// channels' parts (each Channel, its requests and its results) start on pairs of cache
// lines and share none, and lie on the node asked for.
#include "rabitq_cxl/detail/delegation.hpp"

#include <sched.h>

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "catch2/catch.hpp"
#include "rabitq_cxl/detail/delegation_worker.hpp"
#include "rabitq_cxl/detail/refine.hpp"
#include "rabitq_cxl/detail/remote_refiner.hpp"
#include "rabitq_cxl/detail/ring.hpp"
#include "rabitq_cxl/numa_buffer.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"
#include "rabitqlib/index/detail/buffer.hpp"
#include "synthetic_index.hpp"

namespace {

using rabitq_cxl::Candidate;
using rabitq_cxl::ChannelEnd;
using rabitq_cxl::RefineService;
using rabitq_cxl::Worker;

constexpr std::size_t kMaxWindow = 64;

bool same_bits(float a, float b) { return synthetic::bits(a) == synthetic::bits(b); }

// A small index of 8-bit codes, built once for every test case, its extended codes (64
// bytes with their factors) in 128-byte slots, so that a worker that addressed them by
// their size would read the wrong ones.
const synthetic::Index& built_index() {
    static const auto kData = synthetic::make_data(256, 1, 64, 4);
    static const synthetic::Index kBuilt(kData, 8);
    return kBuilt;
}

const rabitq_cxl::TieredIvf& test_index() {
    static const auto kIndex = rabitq_cxl::TieredIvf::load(
        built_index().path(), rabitq_cxl::Placement{-1, {-1}, -1, 128}
    );
    return kIndex;
}

// The Searcher's side of one query on a channel: its result buffer of one point, so that
// one inserted distance is the k-th, its statistics and the RemoteRefiner of the query.
struct Query {
    Query(ChannelEnd& end, const std::vector<float>& rotated_query)
        : knns(1), refiner(end, knns, stats, rotated_query.data(), kKbxsumq) {}

    static constexpr float kKbxsumq = 0.5F;
    rabitqlib::buffer::SearchBuffer<float> knns;
    rabitq_cxl::SearchStats stats;
    rabitq_cxl::RemoteRefiner refiner;
};

// A service's channels and the query fields its estimates use, without worker threads.
struct Fixture {
    Fixture(
        const rabitq_cxl::TieredIvf& index,
        std::size_t channels,
        int channel_node = -1,
        rabitq_cxl::WorkerPrefetch prefetch = rabitq_cxl::WorkerPrefetch::kT0
    )
        : data(index.data())
        , service(data, channels, kMaxWindow, channel_node, prefetch)
        , rotated_query(data.padded_dim, 0.25F) {}

    // The estimate that a worker computes for the candidate.
    [[nodiscard]] float estimate(const Candidate& candidate) const {
        return rabitq_cxl::refine_distance(
            {data.ex_code(candidate.position),
             rotated_query.data(),
             candidate.ip_x0_qr,
             candidate.g_add,
             Query::kKbxsumq},
            data.ip_func,
            data.padded_dim,
            data.ex_bits
        );
    }

    const rabitq_cxl::detail::IvfData& data;
    RefineService::Impl service;
    std::vector<float> rotated_query;
};

Candidate candidate(float lower, std::uint32_t position) {
    return {lower, 1.5F, 2.0F, position};
}

}  // namespace

// The worker lags behind a publication that lowered the k-th distance: of two requests
// published before it, it computed the first in time and skips the second, whose lower
// bound reaches the new distance; it computes the request published with that distance.
// A request that the worker never answers hangs the test (CTest's TIMEOUT ends it).
TEST_CASE("a worker skips a request that a later k-th distance rules out") {
    Fixture fixture(test_index(), 1);
    ChannelEnd end{fixture.service.connect()};
    Worker worker(fixture.service, 0, 1);
    Query query(end, fixture.rotated_query);
    const Candidate early = candidate(0.5F, 3);
    const Candidate late = candidate(0.4F, 5);
    const Candidate next = candidate(0.2F, 7);

    query.refiner.issue(early);
    CHECK_FALSE(worker.step());  // invisible to the worker until it is published
    query.refiner.publish();     // with no k-th distance yet
    CHECK(worker.step());
    CHECK(query.refiner.ready());
    query.refiner.issue(late);
    query.refiner.publish();
    query.knns.insert(0, 0.3F);  // the k-th distance falls below late's lower bound
    query.refiner.issue(next);
    query.refiner.publish();
    CHECK(worker.step());  // takes late and next

    // Computed before the k-th distance fell, early's estimate stands; late, which the new
    // distance rules out, is skipped; next, below the distance published with it, is
    // computed.
    CHECK(same_bits(query.refiner.estimate(early), fixture.estimate(early)));
    query.refiner.discard(late);
    CHECK(query.stats.skipped == 1);
    CHECK(same_bits(query.refiner.estimate(next), fixture.estimate(next)));
}

// A pass that only skips requests answers them but computes nothing, and says so: step()
// reports computed requests, and the worker's loop pauses after such a pass.
TEST_CASE("a pass that only skips requests reports that it computed none") {
    Fixture fixture(test_index(), 1);
    ChannelEnd end{fixture.service.connect()};
    Worker worker(fixture.service, 0, 1);
    Query query(end, fixture.rotated_query);
    query.knns.insert(0, 0.3F);
    const Candidate doomed = candidate(0.4F, 5);
    query.refiner.issue(doomed);
    query.refiner.publish();  // with the k-th distance 0.3, below doomed's lower bound
    CHECK_FALSE(worker.step());
    query.refiner.discard(doomed);
    CHECK(query.stats.skipped == 1);
}

// A finished query's k-th distance stays in the channel; the next query's first request
// carries its own, so the worker does not skip it.
TEST_CASE("a new query's request is judged by its own k-th distance") {
    Fixture fixture(test_index(), 1);
    ChannelEnd end{fixture.service.connect()};
    Worker worker(fixture.service, 0, 1);
    {
        Query first(end, fixture.rotated_query);
        first.knns.insert(0, 0.1F);
        first.refiner.issue(candidate(0.05F, 1));
        first.refiner.publish();
        worker.step();
        first.refiner.estimate(candidate(0.05F, 1));
    }
    Query second(end, fixture.rotated_query);
    const Candidate request = candidate(0.5F, 2);
    second.refiner.issue(request);
    second.refiner.publish();
    worker.step();
    CHECK(same_bits(second.refiner.estimate(request), fixture.estimate(request)));
    CHECK(second.stats.skipped == 0);
}

// The Searcher keeps up to max_window + 1 requests in flight (RefineService's contract):
// the channel holds that many, each answered with its own estimate, while the request
// numbers go round the ring.
TEST_CASE("a channel carries max_window + 1 requests in flight round its ring") {
    constexpr std::size_t kInFlight = kMaxWindow + 1;
    constexpr std::size_t kRounds = 3;  // 195 requests, 128 slots
    Fixture fixture(test_index(), 1);
    ChannelEnd end{fixture.service.connect()};
    Worker worker(fixture.service, 0, 1);
    Query query(end, fixture.rotated_query);
    for (std::size_t round = 0; round < kRounds; ++round) {
        std::vector<Candidate> sent;
        for (std::size_t i = 0; i < kInFlight; ++i) {
            sent.push_back(candidate(0.5F, static_cast<std::uint32_t>(end.issued)));
            query.refiner.issue(sent.back());
        }
        query.refiner.publish();
        while (worker.step()) {}
        for (std::size_t i = 0; i < kInFlight; ++i) {
            CAPTURE(round, i);
            CHECK(same_bits(query.refiner.estimate(sent[i]), fixture.estimate(sent[i])));
        }
    }
}

// A result word tells request n's result from the word before it in n's slot, request
// n - capacity's or the slot's initial zero, also where the low 32 bits of n wrap: the
// largest capacity is 2^17, so a narrower tag would mistake one for the other.
TEST_CASE("a result is told from its slot's previous one across wraps of the number") {
    constexpr std::uint64_t kWrap = std::uint64_t{1} << 32;
    for (const std::uint64_t capacity :
         {rabitq_cxl::ring_capacity(kMaxWindow),
          rabitq_cxl::ring_capacity(rabitq_cxl::kMaxRefineWindow)}) {
        for (const std::uint64_t n :
             {std::uint64_t{0},
              capacity - 1,
              capacity,
              kWrap - capacity - 1,
              kWrap - 1,
              kWrap,
              kWrap + capacity - 1,
              kWrap + capacity,
              3 * kWrap - 1}) {
            CAPTURE(capacity, n);
            const std::uint64_t own = rabitq_cxl::pack_result(n, 0.75F);
            float distance = 0;
            CHECK(rabitq_cxl::unpack_result(own, n, distance));
            CHECK(same_bits(distance, 0.75F));
            const std::uint64_t before =
                n < capacity ? 0 : rabitq_cxl::pack_result(n - capacity, 0.75F);
            CHECK_FALSE(rabitq_cxl::unpack_result(before, n, distance));
        }
    }
}

// A search that throws with requests in flight, published or not, takes their results as
// its RemoteRefiner is destroyed, so the channel's next query gets its own estimates rather
// than the stale ones. A worker thread answers, as in a RefineService.
TEST_CASE("a query that throws with requests in flight leaves its channel in order") {
    Fixture fixture(test_index(), 1);
    ChannelEnd end{fixture.service.connect()};
    Worker worker(fixture.service, 0, 1);
    std::atomic<bool> stop{false};
    std::thread serving([&] {
        while (!stop.load()) {
            worker.step();
        }
    });
    const auto failing_query = [&] {
        Query query(end, fixture.rotated_query);
        query.refiner.issue(candidate(0.5F, 3));
        query.refiner.publish();
        query.refiner.issue(candidate(0.5F, 5));
        throw std::runtime_error("the search failed");
    };
    CHECK_THROWS_AS(failing_query(), std::runtime_error);
    const ChannelEnd after = end;
    Query next(end, fixture.rotated_query);
    const Candidate request = candidate(0.5F, 7);
    next.refiner.issue(request);
    const float distance = next.refiner.estimate(request);
    stop = true;
    serving.join();
    CHECK(after.issued == 2);
    CHECK(after.published == 2);
    CHECK(after.awaited == 2);
    CHECK(same_bits(distance, fixture.estimate(request)));
}

// With two workers on two channels, each answers only the channel it serves.
TEST_CASE("a worker answers only the channels it serves") {
    Fixture fixture(test_index(), 2);
    ChannelEnd ends[] = {{fixture.service.connect()}, {fixture.service.connect()}};
    Worker workers[] = {{fixture.service, 0, 2}, {fixture.service, 1, 2}};
    for (std::size_t c = 0; c < 2; ++c) {
        CAPTURE(c);
        Query query(ends[c], fixture.rotated_query);
        const Candidate request = candidate(0.5F, static_cast<std::uint32_t>(c));
        query.refiner.issue(request);
        query.refiner.publish();
        CHECK_FALSE(workers[1 - c].step());  // the other worker's channels only
        CHECK(workers[c].step());
        CHECK(same_bits(query.refiner.estimate(request), fixture.estimate(request)));
    }
}

// No pair of cache lines holds parts of two channels, or a channel's requests and results.
TEST_CASE("a service's channels share no pair of cache lines") {
    constexpr std::size_t kChannels = 3;
    Fixture fixture(test_index(), kChannels);
    const std::size_t capacity = rabitq_cxl::ring_capacity(kMaxWindow);
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> parts;  // [first, last] byte
    for (std::size_t c = 0; c < kChannels; ++c) {
        const rabitq_cxl::Channel* channel = fixture.service.connect();
        const auto add = [&](const void* begin, std::size_t bytes) {
            const auto first = reinterpret_cast<std::uintptr_t>(begin);
            CHECK(first % (2 * rabitq_cxl::kCacheLine) == 0);
            parts.emplace_back(first, first + bytes - 1);
        };
        add(channel, sizeof(*channel));
        add(channel->requests, capacity * sizeof(rabitq_cxl::Request));
        add(channel->results, capacity * sizeof(std::uint64_t));
    }
    const auto line = [](std::uintptr_t byte) {
        return byte / (2 * rabitq_cxl::kCacheLine);
    };
    for (std::size_t i = 0; i < parts.size(); ++i) {
        for (std::size_t j = i + 1; j < parts.size(); ++j) {
            CAPTURE(i, j);
            CHECK(
                (line(parts[i].second) < line(parts[j].first) ||
                 line(parts[j].second) < line(parts[i].first))
            );
        }
    }
}

// The channels' memory lies on the node given; node 0 exists on every machine.
TEST_CASE("a service's channels lie on the node asked for") {
    Fixture fixture(test_index(), 3, 0);
    CHECK(rabitq_cxl::node_fraction(fixture.service.channel_memory) == 1.0);
}

// A non-temporal prefetch hint changes no estimate.
TEST_CASE("a worker that prefetches non-temporally computes the same estimate") {
    Fixture fixture(test_index(), 1, -1, rabitq_cxl::WorkerPrefetch::kNta);
    ChannelEnd end{fixture.service.connect()};
    Worker worker(fixture.service, 0, 1);
    Query query(end, fixture.rotated_query);
    const Candidate request = candidate(0.5F, 3);
    query.refiner.issue(request);
    query.refiner.publish();
    CHECK(worker.step());
    CHECK(same_bits(query.refiner.estimate(request), fixture.estimate(request)));
}

// With kLocalChannels a channel exists once a thread connects, on that thread's node, at
// its slot's offset in its own buffer; a worker passes over channels not yet built.
TEST_CASE("local channels are built on the connecting thread's node") {
    Fixture fixture(test_index(), 2, rabitq_cxl::kLocalChannels);
    CHECK(fixture.service.channels[0].load() == nullptr);
    Worker worker(fixture.service, 0, 1);
    CHECK_FALSE(worker.step());  // no channel yet
    ChannelEnd end{fixture.service.connect()};
    CHECK(fixture.service.channels[0].load() == end.channel);
    CHECK(fixture.service.channels[1].load() == nullptr);
    CHECK(end.channel == static_cast<const void*>(fixture.service.local_memory[0].data()));
    unsigned cpu = 0;
    unsigned node = 0;
    REQUIRE(getcpu(&cpu, &node) == 0);
    CHECK(
        fixture.service.local_memory[0].nodes() == std::vector<int>{static_cast<int>(node)}
    );
    CHECK(rabitq_cxl::node_fraction(fixture.service.local_memory[0]) == 1.0);
    ChannelEnd second{fixture.service.connect()};
    CHECK(
        second.channel ==
        static_cast<const void*>(
            fixture.service.local_memory[1].data() + fixture.service.channel_bytes
        )
    );
    Query query(end, fixture.rotated_query);
    const Candidate request = candidate(0.5F, 5);
    query.refiner.issue(request);
    query.refiner.publish();
    CHECK(worker.step());
    CHECK(same_bits(query.refiner.estimate(request), fixture.estimate(request)));
}

// kAuto resolves to PREFETCHNTA for codes in one-pair slots and PREFETCHT0 for packed ones.
TEST_CASE("an automatic prefetch hint follows the codes' slots") {
    const Fixture slotted(test_index(), 1, -1, rabitq_cxl::WorkerPrefetch::kAuto);
    CHECK(slotted.service.prefetch == rabitq_cxl::WorkerPrefetch::kNta);
    const auto packed =
        rabitq_cxl::TieredIvf::load(built_index().path(), rabitq_cxl::Placement{});
    const Fixture fixture(packed, 1, -1, rabitq_cxl::WorkerPrefetch::kAuto);
    CHECK(fixture.service.prefetch == rabitq_cxl::WorkerPrefetch::kT0);
}
