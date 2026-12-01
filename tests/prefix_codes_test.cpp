// Checks the progressive layout of the extended codes (prefix_codes.hpp) and
// RefineMode::kProgressive on small synthetic indexes with 3-bit and 8-bit codes:
// - every point's vector reproduces the index's factors, but for the points without a
//   residual, and its two lines hold the bits of its extended code, the most significant in
//   the first line;
// - a kProgressive search returns as many results as RaBitQ-Library's, in ascending order,
//   nearly always the same ones, and every distance of an ID that both return agrees with
//   the library's closely (the full estimate is the library's with its inner product in two
//   parts); the prefix settles points, and the points whose full estimate is used are not
//   more than the library refines;
// - the layout read back from a prefix file gives the same results, and so does the file
//   read into the scattered order, where each line lies in the slot of its point and the
//   slots of a block are a permutation of it;
// - an index without prefix lines refuses kProgressive, and buffers of another size are
//   refused;
// - a code too long for one line per part splits after a given number of bits into parts
//   of several lines, which hold its bits as well, read back from a prefix file into the
//   scattered order, by point or with the lines split into planes, and a kProgressive
//   search on them returns the library's results as closely; a version 1 prefix file (one
//   line per part) is still read;
// - a progressive RefineService's worker answers a request with the full estimate, the
//   extended code's with its inner product in two parts, or, if the prefix's lower bound
//   reaches the published k-th distance, with kSettled, never with kSkipped, and the
//   Searcher's end counts each request once; kDelegated searches on such a service, from
//   the index and from a replica, return what kProgressive searches do, as closely; a
//   progressive service needs an index with prefix lines.
#include "rabitq_cxl/prefix_codes.hpp"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "catch2/catch.hpp"
#include "not_run.hpp"
#include "rabitq_cxl/detail/delegation.hpp"
#include "rabitq_cxl/detail/delegation_worker.hpp"
#include "rabitq_cxl/detail/refine.hpp"
#include "rabitq_cxl/detail/remote_refiner.hpp"
#include "rabitq_cxl/numa_buffer.hpp"
#include "rabitq_cxl/searcher.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"
#include "rabitq_cxl/xy_factors.hpp"
#include "rabitqlib/core/pack_excode.hpp"
#include "rabitqlib/index/detail/buffer.hpp"
#include "rabitqlib/index/ivf/ivf.hpp"
#include "synthetic_index.hpp"

namespace {

constexpr std::size_t kNumPoints = 4000;
constexpr std::size_t kDim = 100;      // the rotator pads it to 128
constexpr std::size_t kWideDim = 300;  // padded to 320: 40 bytes a bit plane
constexpr std::size_t kClusters = 21;
constexpr std::size_t kQueries = 40;
constexpr std::size_t kTotalBits[] = {3, 8};
constexpr std::size_t kKs[] = {10, 100};
constexpr std::size_t kNprobes[] = {3, kClusters};

const synthetic::Data& test_data() {
    static const auto kData = synthetic::make_data(kNumPoints, kQueries, kDim, kClusters);
    return kData;
}

const synthetic::Data& wide_data() {
    static const auto kData =
        synthetic::make_data(kNumPoints, kQueries, kWideDim, kClusters);
    return kData;
}

// The split that attach_prefix takes for prefix_bits (0: one line per part).
rabitq_cxl::PrefixShape shape_of(
    const rabitq_cxl::TieredIvf& index, std::size_t prefix_bits
) {
    const auto& data = index.data();
    const auto shape =
        prefix_bits == 0
            ? rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits)
            : rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits, prefix_bits);
    REQUIRE(shape);
    return *shape;
}

struct Lines {
    std::shared_ptr<rabitq_cxl::NumaBuffer> first;
    std::shared_ptr<rabitq_cxl::NumaBuffer> low;
    std::size_t unsettled = 0;
};

// The prefix parts of every point of the index, from the vectors of `source`, in the split
// of prefix_bits (0: one line per part).
Lines build_lines(
    const rabitq_cxl::TieredIvf& index,
    const synthetic::Data& source = test_data(),
    std::size_t prefix_bits = 0
) {
    const auto& data = index.data();
    const rabitq_cxl::PrefixShape shape = shape_of(index, prefix_bits);
    Lines lines;
    lines.first = std::make_shared<rabitq_cxl::NumaBuffer>(
        index.prefix_buffer_bytes(prefix_bits), std::vector<int>{-1}
    );
    lines.low = std::make_shared<rabitq_cxl::NumaBuffer>(
        index.low_buffer_bytes(prefix_bits), std::vector<int>{-1}
    );
    rabitq_cxl::PrefixScratch scratch(data);
    for (std::size_t c = 0; c < data.num_clusters; ++c) {
        const std::size_t first = data.first_point[c];
        for (std::size_t p = first; p < first + data.cluster_sizes[c]; ++p) {
            const float* vector = source.points.data() + (*data.id(p) * data.dim);
            lines.unsettled += static_cast<std::size_t>(!rabitq_cxl::encode_prefix_lines(
                data,
                shape,
                c,
                p,
                vector,
                lines.first->data() + (p * shape.first_part_bytes()),
                lines.low->data() + (p * shape.low_part_bytes()),
                scratch
            ));
        }
    }
    return lines;
}

// The parts in the scattered order of `bits` (TieredIvf::attach_prefix).
Lines scatter(
    const rabitq_cxl::TieredIvf& index,
    const Lines& lines,
    std::size_t bits,
    std::size_t prefix_bits = 0
) {
    const rabitq_cxl::PrefixShape shape = shape_of(index, prefix_bits);
    const std::size_t first = shape.first_part_bytes();
    const std::size_t low = shape.low_part_bytes();
    Lines moved;
    moved.first = std::make_shared<rabitq_cxl::NumaBuffer>(
        index.prefix_buffer_bytes(prefix_bits), std::vector<int>{-1}
    );
    moved.low = std::make_shared<rabitq_cxl::NumaBuffer>(
        index.low_buffer_bytes(prefix_bits), std::vector<int>{-1}
    );
    for (std::size_t p = 0; p < index.size(); ++p) {
        const std::size_t slot = index.prefix_line_slot(p, bits);
        std::memcpy(
            moved.first->data() + (slot * first), lines.first->data() + (p * first), first
        );
        std::memcpy(moved.low->data() + (slot * low), lines.low->data() + (p * low), low);
    }
    return moved;
}

// A prefix file of `lines` for `index` at a new temporary path, which it returns: version 2
// with the split of prefix_bits, or version 1 (one line per part, no line counts).
std::string write_prefix_file(
    const rabitq_cxl::TieredIvf& index,
    const Lines& lines,
    std::size_t prefix_bits,
    bool version1 = false
) {
    const rabitq_cxl::PrefixShape shape = shape_of(index, prefix_bits);
    char path[] = "/tmp/rabitq_cxl_prefix_XXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    close(fd);
    rabitq_cxl::PrefixFileHeader header{};
    std::memcpy(
        header.magic,
        version1 ? rabitq_cxl::kPrefixMagicV1 : rabitq_cxl::kPrefixMagic,
        sizeof(header.magic)
    );
    header.num_points = index.size();
    header.padded_dim = index.data().padded_dim;
    header.ex_bits = index.data().ex_bits;
    header.prefix_bits = shape.prefix_bits;
    if (!version1) {
        header.first_lines = shape.first_lines;
        header.low_lines = shape.low_lines;
    }
    std::vector<char> page(rabitq_cxl::kPrefixHeaderBytes, 0);
    std::memcpy(page.data(), &header, sizeof(header));
    std::ofstream output(path, std::ios::binary);
    output.write(page.data(), static_cast<std::streamsize>(page.size()));
    output.write(
        lines.first->data(),
        static_cast<std::streamsize>(index.size() * shape.first_part_bytes())
    );
    output.write(
        lines.low->data(),
        static_cast<std::streamsize>(index.size() * shape.low_part_bytes())
    );
    return path;
}

struct Results {
    explicit Results(std::size_t k) : ids(k), distances(k) {}

    std::vector<std::uint32_t> ids;
    std::vector<float> distances;
};

// What the progressive searches of one index did against the library's.
struct Tally {
    std::size_t queries = 0;
    std::size_t same_ids = 0;
};

// One search's results against the library's: as many, in ascending order, and every
// distance of an ID that both return close to the library's.
void check_results(const Results& expected, const Results& actual, Tally& tally) {
    const std::size_t k = expected.ids.size();
    const auto found = [](const Results& r) {
        return std::count_if(r.ids.begin(), r.ids.end(), [](std::uint32_t id) {
            return id != UINT32_MAX;
        });
    };
    CHECK(found(actual) == found(expected));
    CHECK(std::is_sorted(actual.distances.begin(), actual.distances.end()));
    std::map<std::uint32_t, float> library;
    for (std::size_t i = 0; i < k; ++i) {
        library[expected.ids[i]] = expected.distances[i];
    }
    for (std::size_t i = 0; i < k; ++i) {
        const auto both = library.find(actual.ids[i]);
        if (actual.ids[i] != UINT32_MAX && both != library.end()) {
            CHECK(actual.distances[i] == Approx(both->second).epsilon(1e-4).margin(1e-3));
        }
    }
    ++tally.queries;
    tally.same_ids += static_cast<std::size_t>(actual.ids == expected.ids);
}

void check_search(
    const rabitq_cxl::TieredIvf& index,
    const rabitqlib::ivf::IVF& reference,
    Tally& tally,
    const synthetic::Data& source = test_data()
) {
    rabitq_cxl::Searcher progressive(index);
    rabitq_cxl::Searcher inline_mode(index);
    rabitq_cxl::SearchParams params;
    for (const std::size_t k : kKs) {
        Results expected(k);
        Results actual(k);
        Results inline_results(k);
        params.k = k;
        for (const std::size_t nprobe : kNprobes) {
            params.nprobe = nprobe;
            for (std::size_t q = 0; q < kQueries; ++q) {
                const float* query = source.queries.data() + (q * index.dimension());
                reference.search(
                    query, k, nprobe, expected.ids.data(), expected.distances.data()
                );
                params.mode = rabitq_cxl::RefineMode::kInline;
                inline_mode.search(
                    query,
                    params,
                    inline_results.ids.data(),
                    inline_results.distances.data()
                );
                params.mode = rabitq_cxl::RefineMode::kProgressive;
                for (const std::size_t window : {0, 4}) {
                    params.window = window;
                    params.window2 = window;
                    params.line_copy = window != 0;
                    progressive.search(
                        query, params, actual.ids.data(), actual.distances.data()
                    );
                    check_results(expected, actual, tally);
                }
            }
        }
    }
    const auto& stats = progressive.stats();
    // Two progressive searches per inline search.
    CHECK(stats.settled > 0);
    CHECK(stats.second <= stats.queued - stats.settled);
    CHECK(stats.refined <= stats.second);
    CHECK(stats.refined <= 2 * inline_mode.stats().refined);
}

// kDelegated searches of `index` on a progressive service against the library's.
void check_delegated(
    const rabitq_cxl::TieredIvf& index,
    rabitq_cxl::RefineService& service,
    const rabitqlib::ivf::IVF& reference,
    Tally& tally
) {
    rabitq_cxl::Searcher delegated(index, &service);
    rabitq_cxl::SearchParams params;
    params.mode = rabitq_cxl::RefineMode::kDelegated;
    for (const std::size_t k : kKs) {
        Results expected(k);
        Results actual(k);
        params.k = k;
        for (const std::size_t nprobe : kNprobes) {
            params.nprobe = nprobe;
            for (std::size_t q = 0; q < kQueries; ++q) {
                const float* query = test_data().queries.data() + (q * kDim);
                reference.search(
                    query, k, nprobe, expected.ids.data(), expected.distances.data()
                );
                for (const std::size_t window : {0, 16}) {
                    params.window = window;
                    delegated.search(
                        query, params, actual.ids.data(), actual.distances.data()
                    );
                    check_results(expected, actual, tally);
                }
            }
        }
    }
    const auto& stats = delegated.stats();
    CHECK(stats.settled > 0);
    CHECK(stats.skipped == 0);
    CHECK(stats.queued == stats.settled + stats.second);
    CHECK(stats.refined <= stats.second);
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

}  // namespace

TEST_CASE("the two lines of a point hold its extended code, most significant bits first") {
    for (const std::size_t total_bits : kTotalBits) {
        INFO("bits " << total_bits);
        const synthetic::Index built(test_data(), total_bits);
        const auto index =
            rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
        const auto& data = index.data();
        const auto shape = rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits);
        REQUIRE(shape);
        CHECK(shape->prefix_bits + shape->low_bits == data.ex_bits);
        CHECK(shape->prefix_bytes + rabitq_cxl::kPrefixFactorBytes <= 64);
        const Lines lines = build_lines(index);
        // The points that are centroids have no residual, so no factors to reproduce.
        CHECK(lines.unsettled == kClusters - 1);
        namespace packing = rabitqlib::quant::rabitq_impl::ex_bits;
        std::vector<std::uint8_t> ex(data.padded_dim);
        std::vector<std::uint8_t> prefix(data.padded_dim);
        std::vector<std::uint8_t> low(data.padded_dim);
        for (std::size_t p = 0; p < data.num_points; p += 37) {
            const auto as_bytes = [](const char* line) {
                return reinterpret_cast<const std::uint8_t*>(line);
            };
            packing::unpacking_rabitqplus_code(
                as_bytes(data.ex_code(p)), ex.data(), data.padded_dim, data.ex_bits
            );
            packing::unpacking_rabitqplus_code(
                as_bytes(lines.first->data() + (p * 64)),
                prefix.data(),
                data.padded_dim,
                shape->prefix_bits
            );
            packing::unpacking_rabitqplus_code(
                as_bytes(lines.low->data() + (p * 64)),
                low.data(),
                data.padded_dim,
                shape->low_bits
            );
            bool same = true;
            for (std::size_t i = 0; i < data.padded_dim; ++i) {
                same = same && ex[i] == ((prefix[i] << shape->low_bits) | low[i]);
            }
            CHECK(same);
            const auto view = rabitq_cxl::prefix_view(
                lines.first->data() + (p * 64), 64, shape->low_bits
            );
            CHECK((!view.settles || view.margin_ratio <= 1.0F));
        }
    }
}

TEST_CASE("progressive-only loading skips the original extended codes") {
    using namespace rabitq_cxl;
    const auto& input = test_data();
    const synthetic::Index built(input, 8);
    Placement placement;
    placement.ex_align = kExAlignAuto;
    auto retained = TieredIvf::load(built.path(), placement);
    const auto lines = build_lines(retained);
    const auto path = write_prefix_file(retained, lines, 0);

    placement.load_ex_codes = false;
    auto omitted = TieredIvf::load(built.path(), placement);
    CHECK(omitted.ex_buffer().size() == 0);
    REQUIRE(retained.ex_buffer().size() == retained.size() * retained.ex_slot());
    retained.attach_prefix_file(path, {-1}, {-1}, 7);
    omitted.attach_prefix_file(path, {-1}, {-1}, 7);
    unlink(path.c_str());
    const auto replica = omitted.replicate(-1, -1);
    CHECK(replica.ex_buffer().size() == 0);
    REQUIRE(replica.prefix_buffer() == omitted.prefix_buffer());
    REQUIRE(replica.low_buffer() == omitted.low_buffer());

    Searcher full(retained);
    Searcher progressive(replica);
    SearchParams params;
    params.k = 10;
    params.nprobe = 3;
    params.window = params.window2 = 2;
    params.line_copy = true;
    Results expected(params.k);
    Results actual(params.k);
    REQUIRE_THROWS_AS(
        progressive.search(
            input.queries.data(), params, actual.ids.data(), actual.distances.data()
        ),
        std::invalid_argument
    );
    params.mode = RefineMode::kProgressive;
    for (std::size_t i = 0; i < kQueries; ++i) {
        const float* query = input.queries.data() + i * kDim;
        full.search(query, params, expected.ids.data(), expected.distances.data());
        progressive.search(query, params, actual.ids.data(), actual.distances.data());
        REQUIRE(synthetic::same_results(
            actual.ids, actual.distances, expected.ids, expected.distances
        ));
    }
}

TEST_CASE("x+y full factors survive inline and dense overflow layout and scattering") {
    using namespace rabitq_cxl;
    // Optional CXL correctness check. The default CTest needs no NUMA binding.
    const auto* node_env = std::getenv("RABITQ_XY_TEST_NODE");
    const int cold = node_env ? std::stoi(node_env) : -1;
    for (const std::size_t dim : {96, 128}) {
        const auto input = synthetic::make_data(1057, 19, dim, 6);
        const synthetic::Index built(input, 8);
        auto compact = TieredIvf::load(built.path(), {});
        const auto lines = build_lines(compact, input);
        const auto prefix = write_prefix_file(compact, lines, 0);
        const auto xy_path = prefix + ".xy";
        const auto shape = shape_of(compact, 0);
        XyHeader header{
            {},
            compact.size(),
            dim,
            7,
            shape.prefix_bits,
            compact.num_clusters(),
            compact.size()
        };
        std::memcpy(header.magic, kXyMagic, sizeof(header.magic));
        const std::vector<XyFactors> never_settle(compact.size(), XyFactors{0, 0, -1});
        {
            std::ofstream out(xy_path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(&header), sizeof(header));
            out.write(
                reinterpret_cast<const char*>(never_settle.data()),
                static_cast<std::streamsize>(never_settle.size() * sizeof(XyFactors))
            );
        }
        Placement placement;
        placement.load_ex_codes = false;
        auto xy = TieredIvf::load(built.path(), placement);
        xy.attach_prefix_file(prefix, {cold}, {cold}, 6, false, xy_path);
        compact.attach_prefix_file(prefix, {-1}, {-1}, 6);
        unlink(xy_path.c_str());
        unlink(prefix.c_str());
        const auto replica = xy.replicate(-1, -1);
        REQUIRE((xy.xy_scale_buffer() != nullptr) == (dim == 128));
        CHECK(replica.xy_scale_buffer() == xy.xy_scale_buffer());
        if (dim == 128) {
            CHECK(xy.xy_scale_buffer()->size() == 64 * ((xy.size() + 15) / 16));
        }
        if (cold >= 0) {
            for (auto [name, buffer] :
                 std::vector<std::pair<const char*, const NumaBuffer*>>{
                     {"prefix", replica.prefix_buffer()},
                     {"low", replica.low_buffer()},
                     {"xy_scale", replica.xy_scale_buffer()}
                 }) {
                if (!buffer) {
                    continue;
                }
                const auto placement = placement_check(*buffer);
                std::printf(
                    "dim=%zu buffer=%s target=%d sampled=%zu misplaced=%zu\n",
                    dim,
                    name,
                    cold,
                    placement.sampled,
                    placement.misplaced
                );
                REQUIRE(placement.sampled > 0);
                REQUIRE(placement.misplaced == 0);
            }
        }
        Searcher reference(compact);
        Searcher search(replica);
        SearchParams params;
        params.mode = RefineMode::kProgressive;
        params.k = 25;
        params.nprobe = 5;
        params.window = params.window2 = 2;
        params.line_copy = true;
        Results expected(params.k), actual(params.k);
        for (std::size_t q = 0; q < input.queries.size(); q += dim) {
            params.prefix_pruning = PrefixPruning::kOff;
            reference.search(
                input.queries.data() + q,
                params,
                expected.ids.data(),
                expected.distances.data()
            );
            params.prefix_pruning = PrefixPruning::kOn;
            search.search(
                input.queries.data() + q, params, actual.ids.data(), actual.distances.data()
            );
            REQUIRE(synthetic::same_results(
                actual.ids, actual.distances, expected.ids, expected.distances
            ));
        }
        CHECK(search.stats().settled == 0);
        CHECK(search.stats().refined == reference.stats().refined);
        CHECK(search.stats().refined > 0);
    }
}

namespace {
// Writes an x+y factor file for `index` next to `prefix` and returns its path.
std::string write_xy_file(
    const rabitq_cxl::TieredIvf& index,
    const std::string& prefix,
    std::size_t dim,
    const std::vector<rabitq_cxl::XyFactors>& factors
) {
    using namespace rabitq_cxl;
    const auto path = prefix + ".xy";
    const auto shape = shape_of(index, 0);
    XyHeader header{
        {}, index.size(), dim, 7, shape.prefix_bits, index.num_clusters(), 0
    };
    std::memcpy(header.magic, kXyMagic, sizeof(header.magic));
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(
        reinterpret_cast<const char*>(factors.data()),
        static_cast<std::streamsize>(factors.size() * sizeof(XyFactors))
    );
    return path;
}
}  // namespace

TEST_CASE("x+y16 keeps all five factors in the first line, rounded conservatively") {
    using namespace rabitq_cxl;
    for (const std::size_t dim : {96, 128}) {
        INFO("dim " << dim);
        const auto input = synthetic::make_data(1057, 19, dim, 6);
        const synthetic::Index built(input, 8);
        auto compact = TieredIvf::load(built.path(), {});
        const auto lines = build_lines(compact, input);
        const auto prefix = write_prefix_file(compact, lines, 0);
        compact.attach_prefix_file(prefix, {-1}, {-1}, 0);
        // Factors of every kind the encoder must handle: wide positive and negative additive
        // factors, binary16 numbers themselves, zero, subnormal-sized, no bound (-1), and
        // non-finite values in each field.
        std::mt19937_64 random(dim);
        std::uniform_real_distribution<float> unit(0, 1);
        const float scale = dim == 96 ? 0.7F : 90000.0F;
        std::vector<XyFactors> factors(compact.size());
        std::size_t expect_not_finite = 0, expect_input = 0;
        for (std::size_t p = 0; p < factors.size(); ++p) {
            auto& f = factors[p];
            f = {(unit(random) * 1.05F - 0.05F) * scale, -unit(random), unit(random) * scale / 30};
            switch (p % 13) {
                case 1: f.add = 1.5F * std::ldexp(1.0F, dim == 96 ? -16 : 2); break;
                case 2: f.add = 0; f.error = 0; break;
                case 3: f.add = -1e-9F; f.error = 1e-30F; break;
                case 4: f = {0, 0, -1}; ++expect_input; break;
                case 5: f.add = std::numeric_limits<float>::quiet_NaN(); ++expect_not_finite; break;
                case 6: f.error = std::numeric_limits<float>::infinity(); ++expect_not_finite; break;
                case 7: f.rescale = -std::numeric_limits<float>::infinity(); ++expect_not_finite; break;
                default: break;
            }
        }
        const auto xy_path = write_xy_file(compact, prefix, dim, factors);
        Placement placement;
        placement.load_ex_codes = false;
        auto half = TieredIvf::load(built.path(), placement);
        half.attach_prefix_file(prefix, {-1}, {-1}, 0, false, xy_path, true);
        unlink(xy_path.c_str());
        unlink(prefix.c_str());
        REQUIRE(half.xy_scale_buffer() == nullptr);
        const auto* stats = half.xy16_stats();
        REQUIRE(stats != nullptr);
        CHECK(stats->points == half.size());
        CHECK(stats->violations == 0);
        CHECK(stats->never_input == expect_input);
        CHECK(stats->never_not_finite == expect_not_finite);
        CHECK(stats->never_out_of_range == 0);
        CHECK(stats->settling == half.size() - expect_input - expect_not_finite);
        const float add_scale = std::ldexp(1.0F, stats->add_exponent);
        const float error_scale = std::ldexp(1.0F, stats->error_exponent);
        const auto part = shape_of(compact, 0).first_part_bytes();
        REQUIRE(part == kCacheLine);
        for (std::size_t p = 0; p < half.size(); ++p) {
            const char* line = half.prefix_buffer()->data() + p * part;
            const char* original = compact.prefix_buffer()->data() + p * part;
            // The bit planes and the low line stay as they were.
            REQUIRE(std::memcmp(line, original, part - sizeof(Xy16LineFactors)) == 0);
            REQUIRE(
                std::memcmp(
                    half.low_buffer()->data() + p * kCacheLine,
                    compact.low_buffer()->data() + p * kCacheLine,
                    kCacheLine
                ) == 0
            );
            Xy16LineFactors packed{};
            std::memcpy(&packed, line + part - sizeof(packed), sizeof(packed));
            PrefixFactors full{};
            std::memcpy(&full, original + part - sizeof(full), sizeof(full));
            REQUIRE(packed.full_add == full.f_add_ex);
            REQUIRE(packed.full_rescale == full.f_rescale_ex);
            const auto& f = factors[p];
            const bool bounded = std::isfinite(f.add) && std::isfinite(f.rescale) &&
                                 std::isfinite(f.error) && f.error >= 0;
            if (!bounded) {
                REQUIRE(packed.prefix_error == kXy16NeverSettles);
                continue;
            }
            REQUIRE(packed.prefix_rescale == f.rescale);
            const double add = half_to_float(packed.prefix_add) * add_scale;
            const double error = half_to_float(packed.prefix_error) * error_scale;
            REQUIRE(add <= f.add);
            REQUIRE(error >= f.error);
            // Tight: one binary16 step of the scaled range at most.
            REQUIRE(f.add - add <= std::ldexp(32.0, stats->add_exponent));
            REQUIRE(error - f.error <= std::ldexp(32.0, stats->error_exponent));
        }
    }
}

TEST_CASE("x+y16 reads its full factors from the first line, scattered too") {
    using namespace rabitq_cxl;
    for (const std::size_t dim : {96, 128}) {
        INFO("dim " << dim);
        const auto input = synthetic::make_data(1057, 19, dim, 6);
        const synthetic::Index built(input, 8);
        auto compact = TieredIvf::load(built.path(), {});
        const auto lines = build_lines(compact, input);
        const auto prefix = write_prefix_file(compact, lines, 0);
        const std::vector<XyFactors> never_settle(compact.size(), XyFactors{0, 0, -1});
        const auto xy_path = write_xy_file(compact, prefix, dim, never_settle);
        Placement placement;
        placement.load_ex_codes = false;
        auto half = TieredIvf::load(built.path(), placement);
        half.attach_prefix_file(prefix, {-1}, {-1}, 6, false, xy_path, true);
        compact.attach_prefix_file(prefix, {-1}, {-1}, 6);
        unlink(xy_path.c_str());
        unlink(prefix.c_str());
        REQUIRE(half.xy16_stats()->never_input == half.size());
        const auto replica = half.replicate(-1, -1);
        REQUIRE(replica.xy_scale_buffer() == nullptr);
        REQUIRE(replica.xy16_stats() == half.xy16_stats());
        Searcher reference(compact);
        Searcher search(replica);
        SearchParams params;
        params.mode = RefineMode::kProgressive;
        params.k = 25;
        params.nprobe = 5;
        params.window = params.window2 = 2;
        params.line_copy = true;
        Results expected(params.k), actual(params.k);
        for (std::size_t q = 0; q < input.queries.size(); q += dim) {
            params.prefix_pruning = PrefixPruning::kOff;
            reference.search(
                input.queries.data() + q,
                params,
                expected.ids.data(),
                expected.distances.data()
            );
            params.prefix_pruning = PrefixPruning::kOn;
            search.search(
                input.queries.data() + q, params, actual.ids.data(), actual.distances.data()
            );
            REQUIRE(synthetic::same_results(
                actual.ids, actual.distances, expected.ids, expected.distances
            ));
        }
        CHECK(search.stats().settled == 0);
        CHECK(search.stats().refined == reference.stats().refined);
        CHECK(search.stats().refined > 0);
    }
}

TEST_CASE("dense low codes preserve every payload and progressive result across cache lines"
) {
    using namespace rabitq_cxl;
    constexpr std::size_t kPoints = 1001;
    const auto input = synthetic::make_data(kPoints, 8, 96, 13);
    const synthetic::Index built(input, 8);
    auto aligned = TieredIvf::load(built.path(), Placement{});
    const auto shape = shape_of(aligned, 0);
    REQUIRE(shape.low_bytes == 36);
    const auto lines = build_lines(aligned, input);
    const auto path = write_prefix_file(aligned, lines, 0);
    aligned.attach_prefix(lines.first, lines.low);
    auto dense = TieredIvf::load(built.path(), Placement{});
    dense.attach_prefix_file(path, {-1}, {-1}, 0, false, {}, false, true);
    unlink(path.c_str());
    REQUIRE(dense.low_buffer()->size() == (kPoints * 36 + 63) / 64 * 64);
    for (std::size_t i = 0; i < kPoints; ++i) {
        const auto* payload = dense.data().low_line(i);
        REQUIRE(payload == dense.low_buffer()->data() + i * 36);
        REQUIRE(std::memcmp(payload, aligned.data().low_line(i), 36) == 0);
    }
    Searcher compact(dense);
    Searcher reference(aligned);
    SearchParams params;
    params.mode = RefineMode::kProgressive;
    params.k = 100;
    params.nprobe = 13;
    params.window = params.window2 = 2;
    Results expected(params.k), actual(params.k);
    for (const bool copy : {false, true}) {
        params.line_copy = copy;
        for (const auto pruning :
             {PrefixPruning::kOn, PrefixPruning::kOff}) {
            params.prefix_pruning = pruning;
            for (std::size_t i = 0; i < 8; ++i) {
                const float* q = input.queries.data() + i * input.dim;
                reference.search(q, params, expected.ids.data(), expected.distances.data());
                compact.search(q, params, actual.ids.data(), actual.distances.data());
                REQUIRE(synthetic::same_results(
                    actual.ids, actual.distances, expected.ids, expected.distances
                ));
            }
        }
    }
}

TEST_CASE("a progressive search returns the library's results but for a few queries") {
    for (const std::size_t total_bits : kTotalBits) {
        INFO("bits " << total_bits);
        const synthetic::Index built(test_data(), total_bits);
        auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
        CHECK(index.prefix_bits() == 0);
        Lines lines = build_lines(index);

        // The layout through a prefix file gives the same lines.
        const std::string path = write_prefix_file(index, lines, 0);
        auto from_file = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
        from_file.attach_prefix_file(path, {-1}, {-1});
        unlink(path.c_str());
        CHECK(
            std::memcmp(
                from_file.prefix_buffer()->data(), lines.first->data(), index.size() * 64
            ) == 0
        );
        CHECK(
            std::memcmp(
                from_file.low_buffer()->data(), lines.low->data(), index.size() * 64
            ) == 0
        );

        // The same file in the scattered order: blocks of 2^7 points, permuted.
        constexpr std::size_t kScatterBits = 7;
        auto scattered = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
        {
            // The file is gone; write it again for this copy, as a version 1 file.
            const std::string again = write_prefix_file(index, lines, 0, true);
            scattered.attach_prefix_file(again, {-1}, {-1}, kScatterBits);
            unlink(again.c_str());
        }
        std::vector<bool> taken(index.size(), false);
        bool moved = false;
        for (std::size_t p = 0; p < index.size(); ++p) {
            const std::size_t slot = scattered.prefix_line_slot(p, kScatterBits);
            REQUIRE(slot < index.size());
            CHECK((slot >> kScatterBits) == (p >> kScatterBits));
            CHECK_FALSE(taken[slot]);
            taken[slot] = true;
            moved = moved || slot != p;
            CHECK(
                scattered.data().prefix_line(p) ==
                scattered.prefix_buffer()->data() + (slot * 64)
            );
            CHECK(
                std::memcmp(
                    scattered.data().prefix_line(p), lines.first->data() + (p * 64), 64
                ) == 0
            );
            CHECK(
                std::memcmp(
                    scattered.data().low_line(p), lines.low->data() + (p * 64), 64
                ) == 0
            );
        }
        CHECK(moved);
        CHECK(
            scattered.prefix_line_slot(index.size() - 1, kScatterBits) == index.size() - 1
        );
        CHECK_THROWS_AS(
            index.attach_prefix(lines.first, lines.low, rabitq_cxl::kMaxScatterBits + 1),
            std::invalid_argument
        );

        index.attach_prefix(lines.first, lines.low);
        CHECK(index.prefix_bits() > 0);
        Tally tally;
        check_search(index, built.reference(), tally);
        check_search(from_file, built.reference(), tally);
        Tally scattered_tally;
        check_search(scattered, built.reference(), scattered_tally);
        check_search(from_file, built.reference(), scattered_tally);
        CHECK(scattered_tally.same_ids == tally.same_ids);
        INFO("same IDs in " << tally.same_ids << " of " << tally.queries << " searches");
        CHECK(tally.same_ids * 100 >= tally.queries * 90);
    }
}

TEST_CASE("turning off prefix pruning preserves the sentinel's estimates and queues") {
    const synthetic::Index built(test_data(), 8);
    auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    auto sentinel_index = index.replicate(-1, -1);
    const Lines lines = build_lines(index);
    const Lines sentinel_lines = build_lines(sentinel_index);
    const std::size_t bytes = shape_of(index, 0).first_part_bytes();
    for (std::size_t p = 0; p < index.size(); ++p) {
        char* tail =
            sentinel_lines.first->data() + (p + 1) * bytes - rabitq_cxl::kPrefixFactorBytes;
        rabitq_cxl::PrefixFactors factors;
        std::memcpy(&factors, tail, sizeof(factors));
        factors.packed = (factors.packed & 0xffffffU) | (rabitq_cxl::kNeverSettles << 24);
        std::memcpy(tail, &factors, sizeof(factors));
    }
    index.attach_prefix(lines.first, lines.low);
    sentinel_index.attach_prefix(sentinel_lines.first, sentinel_lines.low);
    rabitq_cxl::Searcher off(index);
    rabitq_cxl::Searcher sentinel(sentinel_index);
    rabitq_cxl::SearchParams params;
    params.mode = rabitq_cxl::RefineMode::kProgressive;
    params.k = 100;
    params.nprobe = 3;
    params.window = 2;
    params.window2 = 2;
    params.line_copy = true;
    params.prefetch = rabitq_cxl::WorkerPrefetch::kNta;
    Results expected(params.k);
    Results actual(params.k);
    for (std::size_t q = 0; q < kQueries; ++q) {
        CAPTURE(q);
        const float* query = test_data().queries.data() + q * kDim;
        params.prefix_pruning = rabitq_cxl::PrefixPruning::kOn;
        sentinel.search(query, params, expected.ids.data(), expected.distances.data());
        params.prefix_pruning = rabitq_cxl::PrefixPruning::kOff;
        off.search(query, params, actual.ids.data(), actual.distances.data());
        CHECK(synthetic::same_results(
            actual.ids, actual.distances, expected.ids, expected.distances
        ));
    }
    CHECK(off.stats().settled == 0);
    CHECK(sentinel.stats().settled == 0);
    CHECK(off.stats().queued == sentinel.stats().queued);
    CHECK(off.stats().second == sentinel.stats().second);
    CHECK(off.stats().refined == sentinel.stats().refined);
    CHECK(off.stats().second > off.stats().refined);
}

TEST_CASE("kProgressive needs prefix lines of the index's size") {
    const synthetic::Index built(test_data(), 8);
    auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    rabitq_cxl::Searcher searcher(index);
    rabitq_cxl::SearchParams params;
    params.mode = rabitq_cxl::RefineMode::kProgressive;
    std::vector<std::uint32_t> ids(params.k);
    std::vector<float> distances(params.k);
    CHECK_THROWS_AS(
        searcher.search(test_data().queries.data(), params, ids.data(), distances.data()),
        std::invalid_argument
    );
    auto small = std::make_shared<rabitq_cxl::NumaBuffer>(64, std::vector<int>{-1});
    CHECK_THROWS_AS(index.attach_prefix(small, small), std::invalid_argument);
}

TEST_CASE("a long code splits into parts of several lines, read and searched as lines are"
) {
    const synthetic::Index built(wide_data(), 8);
    auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    const auto& data = index.data();
    REQUIRE(data.padded_dim == 320);
    // No split has one line per part, and a split needs 0 < prefix bits < ex_bits.
    CHECK_FALSE(rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits));
    CHECK_THROWS_AS(index.prefix_buffer_bytes(), std::invalid_argument);
    CHECK_FALSE(rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits, 0));
    CHECK_FALSE(rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits, data.ex_bits));
    constexpr std::size_t kPrefixBits = 2;
    const rabitq_cxl::PrefixShape shape = shape_of(index, kPrefixBits);
    CHECK(shape.prefix_bytes == 80);  // 2 bits of 320 dimensions; with 16 bytes of factors
    CHECK(shape.first_lines == 2);
    CHECK(shape.low_bytes == 200);
    CHECK(shape.low_lines == 4);
    const std::size_t first_bytes = shape.first_part_bytes();
    const std::size_t low_bytes = shape.low_part_bytes();

    const Lines lines = build_lines(index, wide_data(), kPrefixBits);
    CHECK(lines.unsettled == kClusters - 1);
    namespace packing = rabitqlib::quant::rabitq_impl::ex_bits;
    std::vector<std::uint8_t> ex(data.padded_dim);
    std::vector<std::uint8_t> prefix(data.padded_dim);
    std::vector<std::uint8_t> low(data.padded_dim);
    const auto as_bytes = [](const char* part) {
        return reinterpret_cast<const std::uint8_t*>(part);
    };
    for (std::size_t p = 0; p < data.num_points; p += 37) {
        packing::unpacking_rabitqplus_code(
            as_bytes(data.ex_code(p)), ex.data(), data.padded_dim, data.ex_bits
        );
        packing::unpacking_rabitqplus_code(
            as_bytes(lines.first->data() + (p * first_bytes)),
            prefix.data(),
            data.padded_dim,
            shape.prefix_bits
        );
        packing::unpacking_rabitqplus_code(
            as_bytes(lines.low->data() + (p * low_bytes)),
            low.data(),
            data.padded_dim,
            shape.low_bits
        );
        bool same = true;
        for (std::size_t i = 0; i < data.padded_dim; ++i) {
            same = same && ex[i] == ((prefix[i] << shape.low_bits) | low[i]);
        }
        CHECK(same);
        const auto view = rabitq_cxl::prefix_view(
            lines.first->data() + (p * first_bytes), first_bytes, shape.low_bits
        );
        CHECK((!view.settles || view.margin_ratio <= 1.0F));
    }

    // Read back from a prefix file into the scattered order: each part in its point's slot.
    constexpr std::size_t kScatterBits = 7;
    const std::string path = write_prefix_file(index, lines, kPrefixBits);
    auto scattered = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    scattered.attach_prefix_file(path, {-1}, {-1}, kScatterBits);
    unlink(path.c_str());
    CHECK(scattered.prefix_bits() == kPrefixBits);
    CHECK(scattered.data().first_lines == 2);
    CHECK(scattered.data().low_line_count == 4);
    bool moved = false;
    for (std::size_t p = 0; p < index.size(); ++p) {
        const std::size_t slot = scattered.prefix_line_slot(p, kScatterBits);
        moved = moved || slot != p;
        CHECK(
            scattered.data().prefix_line(p) ==
            scattered.prefix_buffer()->data() + (slot * first_bytes)
        );
        CHECK(
            std::memcmp(
                scattered.data().prefix_line(p),
                lines.first->data() + (p * first_bytes),
                first_bytes
            ) == 0
        );
        CHECK(
            std::memcmp(
                scattered.data().low_line(p), lines.low->data() + (p * low_bytes), low_bytes
            ) == 0
        );
    }
    CHECK(moved);

    // The same file with the lines split into planes: line i of a part a plane further.
    const std::string split_path = write_prefix_file(index, lines, kPrefixBits);
    auto split = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    split.attach_prefix_file(split_path, {-1}, {-1}, kScatterBits, true);
    unlink(split_path.c_str());
    const auto& split_data = split.data();
    const std::size_t plane = (index.size() + 1) * 64;
    CHECK(split_data.first_stride == plane);
    CHECK(split_data.low_stride == plane);
    for (std::size_t p = 0; p < index.size(); p += 7) {
        const std::size_t slot = split.prefix_line_slot(p, kScatterBits);
        CHECK(split_data.prefix_line(p) == split.prefix_buffer()->data() + (slot * 64));
        for (std::size_t line = 0; line < shape.first_lines; ++line) {
            CHECK(
                std::memcmp(
                    split_data.prefix_line(p) + (line * plane),
                    lines.first->data() + (p * first_bytes) + (line * 64),
                    64
                ) == 0
            );
        }
        for (std::size_t line = 0; line < shape.low_lines; ++line) {
            CHECK(
                std::memcmp(
                    split_data.low_line(p) + (line * plane),
                    lines.low->data() + (p * low_bytes) + (line * 64),
                    64
                ) == 0
            );
        }
    }

    // Buffers of this split, attached as it, but not as the one-line split or another one.
    CHECK_THROWS_AS(index.attach_prefix(lines.first, lines.low), std::invalid_argument);
    CHECK_THROWS_AS(
        index.attach_prefix(lines.first, lines.low, 0, kPrefixBits + 1),
        std::invalid_argument
    );
    index.attach_prefix(lines.first, lines.low, 0, kPrefixBits);
    CHECK(index.prefix_bits() == kPrefixBits);
    Tally tally;
    check_search(index, built.reference(), tally, wide_data());
    check_search(scattered, built.reference(), tally, wide_data());
    check_search(split, built.reference(), tally, wide_data());
    INFO("same IDs in " << tally.same_ids << " of " << tally.queries << " searches");
    CHECK(tally.same_ids * 100 >= tally.queries * 90);

    // A progressive service reads one line per part.
    CHECK_THROWS_AS(
        rabitq_cxl::RefineService::Impl(
            index.data(), 1, 16, -1, rabitq_cxl::WorkerPrefetch::kAuto, true
        ),
        std::invalid_argument
    );
}

// No worker thread runs: the test makes each worker pass, as tests/delegation_test.cpp
// does.
TEST_CASE("a progressive service's worker settles a request or returns its full estimate") {
    const synthetic::Index built(test_data(), 8);
    auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
    const auto& data = index.data();
    CHECK_THROWS_AS(
        rabitq_cxl::RefineService::Impl(
            data, 1, 16, -1, rabitq_cxl::WorkerPrefetch::kAuto, true
        ),
        std::invalid_argument
    );
    const Lines lines = build_lines(index);
    index.attach_prefix(lines.first, lines.low);
    for (const auto prefetch :
         {rabitq_cxl::WorkerPrefetch::kT0, rabitq_cxl::WorkerPrefetch::kAuto}) {
        rabitq_cxl::RefineService::Impl service(data, 1, 16, -1, prefetch, true);
        rabitq_cxl::ChannelEnd end{service.connect()};
        rabitq_cxl::Worker worker(service, 0, 1);
        const std::vector<float> rotated_query(data.padded_dim, 0.25F);
        constexpr float kKbxsumq = 0.5F;
        constexpr float kIp = 1.5F;
        constexpr float kAdd = 2.0F;
        std::size_t settled = 0;
        std::size_t computed = 0;
        for (std::uint32_t p = 1; p < data.num_points; p += 97) {
            CAPTURE(p);
            const auto view =
                rabitq_cxl::prefix_view(data.prefix_line(p), 64, data.low_bits);
            if (!view.settles) {
                continue;
            }
            const float full = rabitq_cxl::refine_distance(
                {data.ex_code(p), rotated_query.data(), kIp, kAdd, kKbxsumq},
                data.ip_func,
                data.padded_dim,
                data.ex_bits
            );
            // One query per k-th distance: far above the point's estimates, where the
            // worker must return the full estimate, and far below them, where the prefix's
            // bound settles the point unless the request's margin is larger still.
            const auto answer = [&](float kth, float margin, rabitq_cxl::SearchStats& stats
                                ) {
                rabitqlib::buffer::SearchBuffer<float> knns(1);
                rabitq_cxl::ProgressiveRemoteRefiner refiner(
                    end, knns, stats, rotated_query.data(), kKbxsumq
                );
                knns.insert(0, kth);
                const rabitq_cxl::Candidate candidate{kth - 1.0F, kIp, kAdd, p};
                refiner.issue(candidate, margin);
                refiner.publish();
                CHECK(worker.step());
                return refiner.estimate(candidate);
            };
            const float spread = 1e4F * (1.0F + std::abs(full));
            rabitq_cxl::SearchStats stats;
            CHECK(
                answer(full + spread, 0.0F, stats) ==
                Approx(full).epsilon(1e-4).margin(1e-3)
            );
            CHECK(stats.second == 1);
            CHECK(answer(full - spread, 0.0F, stats) == rabitq_cxl::kSettled);
            CHECK(stats.second == 1);
            if (view.margin_ratio > 0) {
                const float margin = 4.0F * spread / view.margin_ratio;
                CHECK(
                    answer(full - spread, margin, stats) ==
                    Approx(full).epsilon(1e-4).margin(1e-3)
                );
                CHECK(stats.second == 2);
                ++computed;
            }
            ++settled;
        }
        CHECK(settled > 10);
        CHECK(computed > 10);

        // The worker skips no request: one that the Searcher discards is settled, or has
        // had its low line read, and is counted once.
        rabitqlib::buffer::SearchBuffer<float> knns(1);
        rabitq_cxl::SearchStats stats;
        {
            rabitq_cxl::ProgressiveRemoteRefiner refiner(
                end, knns, stats, rotated_query.data(), kKbxsumq
            );
            knns.insert(0, -1e30F);
            const rabitq_cxl::Candidate above{0.0F, kIp, kAdd, 1};
            const rabitq_cxl::Candidate below{-2e30F, kIp, kAdd, 1};
            refiner.issue(above, 0.0F);
            refiner.issue(below, 0.0F);
            refiner.publish();
            CHECK(worker.step());
            refiner.discard(above);
            refiner.discard(below);
        }
        CHECK(stats.skipped == 0);
        CHECK(stats.settled + stats.second == 2);
    }
}

TEST_CASE(
    "a delegated search on a progressive service returns the library's results but "
    "for a few queries"
) {
    const int cpu = worker_cpu();
    if (cpu < 0) {
        test_support::not_run("a progressive service's worker needs a second CPU");
        return;
    }
    for (const std::size_t total_bits : kTotalBits) {
        INFO("bits " << total_bits);
        const synthetic::Index built(test_data(), total_bits);
        auto index = rabitq_cxl::TieredIvf::load(built.path(), rabitq_cxl::Placement{});
        CHECK_THROWS_AS(
            rabitq_cxl::RefineService(
                index,
                std::vector<int>{cpu},
                1,
                16,
                -1,
                rabitq_cxl::WorkerPrefetch::kAuto,
                true
            ),
            std::invalid_argument
        );
        // The 8-bit index with its lines in the scattered order, which the workers follow.
        const std::size_t scatter_bits = total_bits == 8 ? 9 : 0;
        const Lines lines = scatter(index, build_lines(index), scatter_bits);
        index.attach_prefix(lines.first, lines.low, scatter_bits);
        rabitq_cxl::RefineService service(
            index, std::vector<int>{cpu}, 2, 16, -1, rabitq_cxl::WorkerPrefetch::kAuto, true
        );
        Tally tally;
        check_delegated(index, service, built.reference(), tally);
        // A replica shares the prefix lines, so the same service serves it.
        const auto replica = index.replicate(-1, -1);
        check_delegated(replica, service, built.reference(), tally);
        INFO("same IDs in " << tally.same_ids << " of " << tally.queries << " searches");
        CHECK(tally.same_ids * 100 >= tally.queries * 90);
    }
}
