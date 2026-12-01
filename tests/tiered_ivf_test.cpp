// Checks TieredIvf against RaBitQ-Library's own IVF search on small synthetic indexes with
// 3-bit (FastScan without HACC) and 8-bit codes and one empty cluster. kInline, and
// kLookahead and kDelegated with several windows, must return the same IDs and
// bit-identical distances as rabitqlib::ivf::IVF::search, for k beyond what the probed
// clusters hold and nprobe beyond the number of clusters, with the default memory policy,
// with every data role bound to NUMA node 0, with the extended codes in slots aligned to
// 64 and 128 bytes, and on a replica; all modes must refine the same points, and the
// RefineService may skip only estimates that the scan discards (tests/delegation_test.cpp
// makes it skip one). Also checks two contracts of the API: a RefineService does not reuse the channel of a destroyed
// Searcher, and search rejects a mode that is none of RefineMode's enumerators; and that
// slots hold the file's codes at their aligned starts (the 8-bit codes cross the loader's
// 256 KiB chunks), and an alignment that is no power of two from 64 to 2 MiB is refused.
// kDelegated needs a second CPU for the service's worker: with only one allowed, its checks
// do not run (tests/not_run.hpp) and the others do.
#include "rabitq_cxl/tiered_ivf.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "catch2/catch.hpp"
#include "not_run.hpp"
#include "rabitq_cxl/numa_buffer.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitqlib/index/ivf/ivf.hpp"
#include "synthetic_index.hpp"

namespace {

constexpr std::size_t kNumPoints = 4000;
constexpr std::size_t kDim = 100;      // the rotator pads it to 128
constexpr std::size_t kClusters = 21;  // 20 around data points and one far away, empty
constexpr std::size_t kQueries = 40;
constexpr std::size_t kTotalBits[] = {3, 8};
constexpr std::size_t kKs[] = {10, 500};  // 500 exceeds what one probed cluster holds
constexpr std::size_t kNprobes[] = {1, 3, kClusters, kClusters + 5};
constexpr std::size_t kWindows[] = {0, 1, 5, 64};
constexpr std::size_t kMaxWindow = 64;

const synthetic::Data& test_data() {
    static const auto kData = synthetic::make_data(kNumPoints, kQueries, kDim, kClusters);
    return kData;
}

// RaBitQ-Library's index of the test data with total_bits bits, built once per bit count.
const synthetic::Index& reference_index(std::size_t total_bits) {
    static std::map<std::size_t, std::unique_ptr<const synthetic::Index>> built;
    auto& index = built[total_bits];
    if (!index) {
        index = std::make_unique<const synthetic::Index>(test_data(), total_bits);
    }
    return *index;
}

// An index the checks run on: its bits and the placement TieredIvf loads it with.
struct Config {
    std::size_t total_bits;
    rabitq_cxl::Placement placement;

    [[nodiscard]] std::string name() const {
        return "bits " + std::to_string(total_bits) + ", ex_node " +
               std::to_string(placement.ex_nodes[0]) + ", ex_align " +
               std::to_string(placement.ex_align);
    }
    [[nodiscard]] const rabitqlib::ivf::IVF& reference() const {
        return reference_index(total_bits).reference();
    }
    [[nodiscard]] rabitq_cxl::TieredIvf load() const {
        return rabitq_cxl::TieredIvf::load(reference_index(total_bits).path(), placement);
    }
};

// Every bit count, with the default memory policy, with every data role bound to node 0,
// and with the extended codes in slots aligned to 64 and 128 bytes (3-bit codes take 40
// bytes with their factors and 8-bit ones 120: slots of 64 and 128).
std::vector<Config> configs() {
    std::vector<Config> all;
    for (const std::size_t total_bits : kTotalBits) {
        all.push_back({total_bits, rabitq_cxl::Placement{}});
        all.push_back({total_bits, rabitq_cxl::Placement{0, {0}, 0}});
        all.push_back({total_bits, rabitq_cxl::Placement{-1, {-1}, -1, 64}});
        all.push_back({total_bits, rabitq_cxl::Placement{0, {0}, 0, 128}});
    }
    return all;
}

// The CPU of a RefineService worker, which polls continuously and needs one of its own: the
// second allowed CPU, with this thread pinned to the first; -1 if that is not possible.
int worker_cpu() {
    static const int kCpu = [] {
        const auto cpus = synthetic::allowed_cpus();
        return cpus.size() >= 2 && synthetic::pin_current_thread(cpus[0]) ? cpus[1] : -1;
    }();
    return kCpu;
}

struct Results {
    explicit Results(std::size_t k) : ids(k), distances(k) {}

    std::vector<std::uint32_t> ids;
    std::vector<float> distances;
};

// The Searchers of one index, one per mode.
struct Searchers {
    Searchers(const rabitq_cxl::TieredIvf& index, rabitq_cxl::RefineService* service)
        : inline_mode(index)
        , lookahead(index)
        , delegated(index, service)
        , delegates(service != nullptr) {}

    rabitq_cxl::Searcher inline_mode;
    rabitq_cxl::Searcher lookahead;
    rabitq_cxl::Searcher delegated;
    bool delegates;  // kDelegated is checked only with a service
};

// One query with one k and nprobe through every mode and window, against RaBitQ-Library's
// results.
void check_query(
    Searchers& s,
    const float* query,
    const Results& expected,
    std::size_t nprobe,
    const std::string& where
) {
    const std::size_t k = expected.ids.size();
    Results actual(k);
    rabitq_cxl::SearchParams params;
    params.k = k;
    params.nprobe = nprobe;
    const auto check = [&](rabitq_cxl::Searcher& searcher, const char* mode) {
        searcher.search(query, params, actual.ids.data(), actual.distances.data());
        INFO(
            where << ": " << mode << " window " << params.window << ", k " << k
                  << ", nprobe " << nprobe
        );
        CHECK(synthetic::same_results(
            actual.ids, actual.distances, expected.ids, expected.distances
        ));
    };
    check(s.inline_mode, "inline");
    params.mode = rabitq_cxl::RefineMode::kLookahead;
    for (const std::size_t window : kWindows) {
        params.window = window;
        check(s.lookahead, "lookahead");
    }
    if (!s.delegates) {
        return;
    }
    params.mode = rabitq_cxl::RefineMode::kDelegated;
    for (const std::size_t window : kWindows) {
        params.window = window;
        check(s.delegated, "delegated");
    }
}

// A queued mode refines the points that kInline refines, once per window, queues a superset
// of them, and the service skips only estimates that the scan discards.
void check_queued(
    const rabitq_cxl::SearchStats& stats, const rabitq_cxl::SearchStats& inline_stats
) {
    CHECK(stats.refined == std::size(kWindows) * inline_stats.refined);
    CHECK(stats.queued >= stats.refined);
    CHECK(stats.skipped <= stats.queued - stats.refined);
}

// Every query, k and nprobe through every mode, then the points the modes refined.
void check_searchers(
    const rabitq_cxl::TieredIvf& index,
    rabitq_cxl::RefineService* service,
    const rabitqlib::ivf::IVF& reference,
    const std::string& name
) {
    Searchers s(index, service);
    for (const std::size_t k : kKs) {
        Results expected(k);
        for (const std::size_t nprobe : kNprobes) {
            for (std::size_t q = 0; q < kQueries; ++q) {
                const float* query = test_data().queries.data() + q * kDim;
                reference.search(
                    query, k, nprobe, expected.ids.data(), expected.distances.data()
                );
                check_query(
                    s, query, expected, nprobe, name + ", query " + std::to_string(q)
                );
            }
        }
    }
    INFO(name);
    const auto& inline_stats = s.inline_mode.stats();
    CHECK(
        inline_stats.queued == inline_stats.refined
    );  // inline refines every queued point
    check_queued(s.lookahead.stats(), inline_stats);
    if (s.delegates) {
        check_queued(s.delegated.stats(), inline_stats);
    }
}

// Every page of a buffer bound to a node is on it; the default policy binds none.
void check_placement(
    const rabitq_cxl::TieredIvf& index, const rabitq_cxl::Placement& placement
) {
    if (placement.hot_node < 0) {
        return;
    }
    const rabitq_cxl::NumaBuffer* buffers[] = {
        &index.centroid_buffer(),
        &index.batch_buffer(),
        &index.ex_buffer(),
        &index.id_buffer()
    };
    for (const auto* buffer : buffers) {
        CHECK(rabitq_cxl::node_fraction(*buffer) == 1.0);
    }
}

}  // namespace

TEST_CASE("TieredIvf loads RaBitQ-Library's index onto its nodes, and replicas too") {
    for (const auto& config : configs()) {
        INFO(config.name());
        const auto index = config.load();
        CHECK(index.size() == kNumPoints);
        CHECK(index.dimension() == kDim);
        CHECK(index.num_clusters() == kClusters);
        CHECK(index.total_bits() == config.total_bits);
        check_placement(index, config.placement);
        const auto replica =
            index.replicate(config.placement.hot_node, config.placement.id_node);
        CHECK(&replica.ex_buffer() == &index.ex_buffer());  // shares the extended codes
        CHECK(&replica.batch_buffer() != &index.batch_buffer());  // copies the hot data
        check_placement(replica, config.placement);
    }
}

// A slot holds the file's code, which the packed load holds at position * ex_bytes, at a
// multiple of the alignment, and zeros after it.
TEST_CASE("TieredIvf puts each extended code at the start of an aligned slot") {
    for (const std::size_t total_bits : kTotalBits) {
        const Config packed{total_bits, rabitq_cxl::Placement{}};
        const auto reference = packed.load();
        CHECK(reference.ex_slot() == reference.ex_bytes());
        for (const std::size_t align : {64, 128, 256}) {
            const Config slotted{total_bits, rabitq_cxl::Placement{-1, {-1}, -1, align}};
            INFO(slotted.name());
            const auto index = slotted.load();
            const std::size_t bytes = index.ex_bytes();
            const std::size_t slot = index.ex_slot();
            CHECK(bytes == reference.ex_bytes());
            CHECK(slot % align == 0);
            CHECK(slot >= bytes);
            CHECK(slot < bytes + align);
            REQUIRE(index.ex_buffer().size() == kNumPoints * slot);
            const char* codes = index.ex_buffer().data();
            const char* file = reference.ex_buffer().data();
            bool same = true;
            bool zero = true;
            for (std::size_t p = 0; p < kNumPoints; ++p) {
                same =
                    same &&
                    std::equal(file + p * bytes, file + (p + 1) * bytes, codes + p * slot);
                zero = zero && std::all_of(
                                   codes + p * slot + bytes,
                                   codes + (p + 1) * slot,
                                   [](char c) { return c == 0; }
                               );
            }
            CHECK(same);
            CHECK(zero);
        }
    }
}

// kExAlignAuto gives codes of up to 128 bytes 128-byte slots and packs longer ones: 3- and
// 8-bit codes at dimension 128 take 40 and 120 bytes, 8-bit ones at 256 take 232.
TEST_CASE("automatic alignment slots codes of one line pair and packs longer ones") {
    const rabitq_cxl::Placement automatic{-1, {-1}, -1, rabitq_cxl::kExAlignAuto};
    for (const std::size_t total_bits : kTotalBits) {
        const Config config{total_bits, automatic};
        INFO(config.name());
        const auto index = config.load();
        CHECK(index.ex_bytes() <= rabitq_cxl::kLinePairBytes);
        CHECK(index.ex_slot() == rabitq_cxl::kLinePairBytes);
    }
    const auto data = synthetic::make_data(300, 1, 200, 3);
    const synthetic::Index built(data, 8);
    const auto index = rabitq_cxl::TieredIvf::load(built.path(), automatic);
    CHECK(index.ex_bytes() > rabitq_cxl::kLinePairBytes);
    CHECK(index.ex_slot() == index.ex_bytes());
}

TEST_CASE("TieredIvf refuses an alignment other than 0, auto or a power of two, 64-2 MiB") {
    for (const std::size_t align : std::vector<std::size_t>{2, 32, 96, 192, 4u << 20}) {
        INFO("ex_align " << align);
        const Config config{8, rabitq_cxl::Placement{-1, {-1}, -1, align}};
        CHECK_THROWS_AS(config.load(), std::invalid_argument);
    }
}

TEST_CASE("every mode returns RaBitQ-Library's results bit for bit") {
    const int cpu = worker_cpu();
    if (cpu < 0) {
        test_support::not_run("kDelegated: the RefineService's worker needs a second CPU");
    }
    for (const auto& config : configs()) {
        const auto index = config.load();
        // The index's and the replica's delegated Searchers share the service.
        // Channels on node 0 with every role bound there, each on its Searcher's node with
        // 128-byte slots, else where the memory policy puts them.
        std::unique_ptr<rabitq_cxl::RefineService> service;
        if (cpu >= 0) {
            int channel_node = config.placement.hot_node;
            if (config.placement.ex_align == 128) {
                channel_node = rabitq_cxl::kLocalChannels;
            }
            service = std::make_unique<rabitq_cxl::RefineService>(
                index, std::vector<int>{cpu}, 2, kMaxWindow, channel_node
            );
        }
        check_searchers(index, service.get(), config.reference(), config.name());
        const auto replica =
            index.replicate(config.placement.hot_node, config.placement.id_node);
        check_searchers(
            replica, service.get(), config.reference(), config.name() + " replica"
        );
    }
}

// SearchParams::prefetch is a hint: kLookahead returns the library's results with each.
TEST_CASE("the lookahead mode's prefetch hint changes no result") {
    for (const auto& config : configs()) {
        INFO(config.name());
        const auto index = config.load();
        rabitq_cxl::Searcher searcher(index);
        rabitq_cxl::SearchParams params;
        params.mode = rabitq_cxl::RefineMode::kLookahead;
        params.window = 5;
        params.nprobe = 3;
        Results expected(params.k);
        Results actual(params.k);
        for (const auto prefetch :
             {rabitq_cxl::WorkerPrefetch::kNta, rabitq_cxl::WorkerPrefetch::kAuto}) {
            params.prefetch = prefetch;
            for (std::size_t q = 0; q < kQueries; ++q) {
                const float* query = test_data().queries.data() + q * kDim;
                config.reference().search(
                    query,
                    params.k,
                    params.nprobe,
                    expected.ids.data(),
                    expected.distances.data()
                );
                searcher.search(query, params, actual.ids.data(), actual.distances.data());
                CHECK(synthetic::same_results(
                    actual.ids, actual.distances, expected.ids, expected.distances
                ));
            }
        }
    }
}

// max_searchers counts every Searcher that connected over the service's life: with one
// channel, a second Searcher is refused also after the first is gone.
TEST_CASE("a RefineService does not reuse a destroyed Searcher's channel") {
    const int cpu = worker_cpu();
    if (cpu < 0) {
        test_support::not_run("RefineService channels: its worker needs a second CPU");
        return;
    }
    for (const auto& config : configs()) {
        INFO(config.name());
        const auto index = config.load();
        rabitq_cxl::RefineService service(index, {cpu}, 1, kMaxWindow);
        { const rabitq_cxl::Searcher first(index, &service); }
        CHECK_THROWS_AS(rabitq_cxl::Searcher(index, &service), std::runtime_error);
    }
}

TEST_CASE("search rejects a mode that is none of RefineMode's enumerators") {
    for (const auto& config : configs()) {
        INFO(config.name());
        const auto index = config.load();
        rabitq_cxl::Searcher searcher(index);
        rabitq_cxl::SearchParams params;
        // A value of RefineMode's underlying int but of no enumerator, as the analyzer
        // reports. NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
        params.mode = static_cast<rabitq_cxl::RefineMode>(99);
        std::vector<std::uint32_t> ids(params.k);
        std::vector<float> distances(params.k);
        CHECK_THROWS_AS(
            searcher.search(
                test_data().queries.data(), params, ids.data(), distances.data()
            ),
            std::invalid_argument
        );
        CHECK(searcher.stats().queries == 0);  // and no query is counted
    }
}

TEST_CASE("wide reads refine the same points and return the inline result bit for bit") {
#if defined(__AVX512F__)
    using rabitq_cxl::Placement;
    using rabitq_cxl::RefineMode;
    using rabitq_cxl::Searcher;
    using rabitq_cxl::SearchParams;
    using rabitq_cxl::TieredIvf;
    const auto& source = reference_index(8);
    const auto index = TieredIvf::load(source.path(), Placement{-1, {-1}, -1, 128});
    REQUIRE(index.ex_slot() == 128);
    Searcher inline_mode(index);
    Searcher wide(index);
    Searcher deferred(index);
    SearchParams params;
    params.window = 2;
    params.window2 = 2;
    for (const std::size_t k : kKs) {
        params.k = k;
        Results expected(k);
        Results actual(k);
        for (const std::size_t nprobe : kNprobes) {
            params.nprobe = nprobe;
            for (std::size_t q = 0; q < kQueries; ++q) {
                CAPTURE(k, nprobe, q);
                const float* query = test_data().queries.data() + q * kDim;
                params.mode = RefineMode::kInline;
                inline_mode.search(
                    query, params, expected.ids.data(), expected.distances.data()
                );
                params.mode = RefineMode::kWideRead;
                wide.search(query, params, actual.ids.data(), actual.distances.data());
                CHECK(synthetic::same_results(
                    actual.ids, actual.distances, expected.ids, expected.distances
                ));
                SearchParams deferred_params = params;
                deferred_params.wide_read_defer_second_prefetch = true;
                deferred.search(
                    query, deferred_params, actual.ids.data(), actual.distances.data()
                );
                CHECK(synthetic::same_results(
                    actual.ids, actual.distances, expected.ids, expected.distances
                ));
            }
        }
    }
    CHECK(wide.stats().refined == inline_mode.stats().refined);
    CHECK(wide.stats().queued > wide.stats().refined);
    CHECK(deferred.stats().queued == wide.stats().queued);
    CHECK(deferred.stats().refined == wide.stats().refined);

    const auto packed = TieredIvf::load(source.path(), Placement{});
    Searcher packed_searcher(packed);
    Results result(params.k);
    CHECK_THROWS_AS(
        packed_searcher.search(
            test_data().queries.data(), params, result.ids.data(), result.distances.data()
        ),
        std::invalid_argument
    );
#else
    test_support::not_run("wide reads need an AVX-512 build");
#endif
}
