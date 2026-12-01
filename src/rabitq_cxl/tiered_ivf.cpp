#include "rabitq_cxl/tiered_ivf.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "detail/ivf_data.hpp"
#include "rabitq_cxl/prefix_codes.hpp"
#include "rabitq_cxl/xy_factors.hpp"
#include "rabitqlib/core/data_layout.hpp"
#include "rabitqlib/core/metric.hpp"
#include "rabitqlib/core/types.hpp"
#include "rabitqlib/fastscan/data_layout.hpp"
#include "rabitqlib/fastscan/pack_codes.hpp"
#include "rabitqlib/index/types.hpp"
#include "rabitqlib/utils/space.hpp"

namespace rabitq_cxl {

static_assert(std::is_same_v<rabitqlib::PID, std::uint32_t>);

namespace {

using detail::IvfData;

// RaBitQ-Library v0.7.0 IVF file format 2, as written by IVF::save in src/index/ivf.cpp.
constexpr std::uint64_t kFormatMagic = 0x3158444951424152ULL;  // "RABQIDX1"
constexpr std::uint32_t kFormatVersion = 2;
constexpr std::uint32_t kFlatRouting = 1;
constexpr std::size_t kBatchSize = rabitqlib::fastscan::kBatchSize;
constexpr std::size_t kCacheLine = 64;

std::size_t checked_mul(std::size_t a, std::size_t b) {
    if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
        throw std::runtime_error("IVF index sizes overflow");
    }
    return a * b;
}

std::size_t checked_add(std::size_t a, std::size_t b) {
    if (b > std::numeric_limits<std::size_t>::max() - a) {
        throw std::runtime_error("IVF index sizes overflow");
    }
    return a + b;
}

std::size_t rotator_bytes(
    rabitqlib::RotatorType type, std::size_t dim, std::size_t padded_dim
) {
    switch (type) {
        case rabitqlib::RotatorType::FhtKacRotator:
            return padded_dim / 2;
        case rabitqlib::RotatorType::MatrixRotator:
            return checked_mul(checked_mul(dim, padded_dim), sizeof(float));
    }
    throw std::runtime_error("invalid rotator type in IVF index");
}

std::shared_ptr<const NumaBuffer> copy_buffer(const NumaBuffer& source, int node) {
    auto copy = std::make_shared<NumaBuffer>(source.size(), std::vector<int>{node});
    std::memcpy(copy->data(), source.data(), source.size());
    return copy;
}

// Byte sizes of the payload sections that follow the header and the cluster sizes.
struct Sections {
    std::size_t rotator = 0;
    std::size_t centroids = 0;
    std::size_t batches = 0;
    std::size_t ex_codes = 0;
    std::size_t ids = 0;
};

// Reads one index file into NUMA-placed buffers, checking every size against the file
// before allocating a payload.
class IvfReader {
   public:
    explicit IvfReader(const std::string& path)
        : path_(path), input_(path, std::ios::binary) {
        if (!input_.is_open()) {
            throw std::runtime_error("cannot open IVF index " + path);
        }
        input_.exceptions(std::ios::failbit | std::ios::badbit);
        input_.seekg(0, std::ios::end);
        file_bytes_ = static_cast<std::size_t>(input_.tellg());
        input_.seekg(0);
    }

    std::unique_ptr<IvfData> read(const Placement& placement) {
        std::size_t align = placement.ex_align;
        if (align != 0 && align != kExAlignAuto &&
            (align < kCacheLine || align > kChunkBytes || (align & (align - 1)) != 0)) {
            throw std::invalid_argument(
                "Placement::ex_align must be 0, kExAlignAuto or a power of two from 64 to "
                "2 "
                "MiB"
            );
        }
        auto data = std::make_unique<IvfData>();
        const auto rotator_type = read_header(*data);
        const std::size_t batches = read_clusters(*data);
        data->batch_bytes = rabitqlib::BatchDataMap<float>::data_bytes(data->padded_dim);
        data->ex_bytes =
            rabitqlib::ExDataMap<float>::data_bytes(data->padded_dim, data->ex_bits);
        data->ex_slot = data->ex_bytes;
        if (align == kExAlignAuto) {
            align = data->ex_bytes <= kLinePairBytes ? kLinePairBytes : 0;
        }
        if (align > 0) {
            data->ex_slot = checked_add(data->ex_bytes, align - 1) / align * align;
        }
        const Sections sections = sections_of(*data, rotator_type, batches);
        read_payload(*data, rotator_type, sections, placement);
        check_ids(*data);
        // RaBitQ-Library uses the high-accuracy FastScan LUT above 2 extended bits.
        data->use_hacc = data->ex_bits > 2;
        data->ip_func = rabitqlib::select_excode_ipfunc(data->ex_bits);
        return data;
    }

   private:
    template <typename T>
    void read_value(T& value) {
        input_.read(reinterpret_cast<char*>(&value), sizeof(value));
    }

    [[noreturn]] void fail(const std::string& what) const {
        throw std::runtime_error(path_ + ": " + what);
    }

    rabitqlib::RotatorType read_header(IvfData& data) {
        std::uint64_t magic = 0;
        read_value(magic);
        if (magic != kFormatMagic) {
            fail("not a RaBitQ-Library IVF index in format 2");
        }
        std::uint32_t version = 0;
        std::uint32_t flags = 0;
        std::uint64_t padded_dim = 0;
        std::uint32_t routing = 0;
        read_value(version);
        read_value(flags);
        read_value(padded_dim);
        read_value(routing);
        if (version != kFormatVersion) {
            fail("IVF format version " + std::to_string(version) + ", expected 2");
        }
        if (flags != 0) {
            fail("raw-vector IVF indexes are not supported");
        }
        if (routing != kFlatRouting) {
            fail("only flat IVF routing is supported");
        }
        data.padded_dim = static_cast<std::size_t>(padded_dim);
        return read_shape(data);
    }

    rabitqlib::RotatorType read_shape(IvfData& data) {
        rabitqlib::RotatorType rotator_type{};
        rabitqlib::MetricType metric{};
        read_value(data.num_points);
        read_value(data.dim);
        read_value(data.num_clusters);
        read_value(data.ex_bits);
        read_value(rotator_type);
        read_value(metric);
        if (metric != rabitqlib::METRIC_L2) {
            fail("only L2 IVF indexes are supported");
        }
        if (data.ex_bits < 1 || data.ex_bits > 8) {
            fail("IVF index needs 1 to 8 extended bits");
        }
        if (data.num_points == 0 || data.num_points > rabitqlib::kPidMax || data.dim == 0 ||
            data.num_clusters == 0 || data.padded_dim < data.dim ||
            data.padded_dim % kBatchSize != 0) {
            fail("invalid IVF index metadata");
        }
        return rotator_type;
    }

    // Reads the cluster sizes; sets each cluster's first batch and position. Returns the
    // number of FastScan batches.
    std::size_t read_clusters(IvfData& data) {
        header_bytes_ = static_cast<std::size_t>(input_.tellg());
        const std::size_t sizes_bytes = checked_mul(data.num_clusters, sizeof(std::size_t));
        if (sizes_bytes > file_bytes_ - header_bytes_) {
            fail("truncated IVF index");
        }
        header_bytes_ += sizes_bytes;
        data.cluster_sizes.resize(data.num_clusters);
        input_.read(
            reinterpret_cast<char*>(data.cluster_sizes.data()),
            static_cast<std::streamsize>(sizes_bytes)
        );
        data.first_batch.resize(data.num_clusters);
        data.first_point.resize(data.num_clusters);
        std::size_t points = 0;
        std::size_t batches = 0;
        for (std::size_t c = 0; c < data.num_clusters; ++c) {
            const std::size_t size = data.cluster_sizes[c];
            if (size > data.num_points - points) {
                fail("invalid IVF cluster sizes");
            }
            data.first_batch[c] = batches;
            data.first_point[c] = points;
            points += size;
            batches += (size + kBatchSize - 1) / kBatchSize;
        }
        if (points != data.num_points) {
            fail("invalid IVF cluster sizes");
        }
        return batches;
    }

    Sections sections_of(
        const IvfData& data, rabitqlib::RotatorType rotator_type, std::size_t batches
    ) const {
        Sections sections;
        sections.rotator = rotator_bytes(rotator_type, data.dim, data.padded_dim);
        sections.centroids =
            checked_mul(checked_mul(data.num_clusters, data.padded_dim), sizeof(float));
        sections.batches = checked_mul(batches, data.batch_bytes);
        sections.ex_codes = checked_mul(data.num_points, data.ex_bytes);
        sections.ids = checked_mul(data.num_points, sizeof(std::uint32_t));
        std::size_t expected = header_bytes_;
        for (const std::size_t bytes :
             {sections.rotator,
              sections.centroids,
              sections.batches,
              sections.ex_codes,
              sections.ids}) {
            expected = checked_add(expected, bytes);
        }
        if (expected != file_bytes_) {
            fail("file size does not match the IVF metadata");
        }
        return sections;
    }

    void read_payload(
        IvfData& data,
        rabitqlib::RotatorType rotator_type,
        const Sections& sections,
        const Placement& placement
    ) {
        auto rotator = rabitqlib::rotator_impl::make_rotator_for_loading(
            data.dim, rotator_type, data.padded_dim
        );
        rotator->load(input_);
        data.rotator = std::move(rotator);
        data.centroids = read_buffer(sections.centroids, {placement.hot_node});
        data.batches = read_buffer(sections.batches, {placement.hot_node});
        if (placement.load_ex_codes) {
            data.ex_codes = read_ex_codes(data, sections.ex_codes, placement.ex_nodes);
        } else {
            input_.seekg(static_cast<std::streamoff>(sections.ex_codes), std::ios::cur);
        }
        data.ids = read_buffer(sections.ids, {placement.id_node});
    }

    std::shared_ptr<const NumaBuffer> read_buffer(
        std::size_t bytes, std::vector<int> nodes
    ) {
        auto buffer = std::make_shared<NumaBuffer>(bytes, std::move(nodes));
        input_.read(buffer->data(), static_cast<std::streamsize>(bytes));
        return buffer;
    }

    // The extended codes, each at the start of its slot of data.ex_slot bytes; the file
    // packs them, `bytes` in all. Read in chunks of about 256 KiB of whole codes, so the
    // copy needs no second buffer of the whole section; the bytes between codes stay zero.
    std::shared_ptr<const NumaBuffer> read_ex_codes(
        const IvfData& data, std::size_t bytes, std::vector<int> nodes
    ) {
        if (data.ex_slot == data.ex_bytes) {
            return read_buffer(bytes, std::move(nodes));
        }
        auto buffer = std::make_shared<NumaBuffer>(
            checked_mul(data.num_points, data.ex_slot), std::move(nodes)
        );
        const std::size_t chunk_points = std::min(
            std::max<std::size_t>(1, (std::size_t{256} << 10) / data.ex_bytes),
            data.num_points
        );
        std::vector<char> chunk(chunk_points * data.ex_bytes);
        for (std::size_t first = 0; first < data.num_points; first += chunk_points) {
            const std::size_t count = std::min(chunk_points, data.num_points - first);
            input_.read(chunk.data(), static_cast<std::streamsize>(count * data.ex_bytes));
            for (std::size_t p = 0; p < count; ++p) {
                std::memcpy(
                    buffer->data() + (first + p) * data.ex_slot,
                    chunk.data() + p * data.ex_bytes,
                    data.ex_bytes
                );
            }
        }
        return buffer;
    }

    void check_ids(const IvfData& data) const {
        for (std::size_t p = 0; p < data.num_points; ++p) {
            if (*data.id(p) >= data.num_points) {
                fail("invalid point ID in IVF index");
            }
        }
    }

    std::string path_;
    std::ifstream input_;
    std::size_t file_bytes_ = 0;
    std::size_t header_bytes_ = 0;  // bytes before the payload sections
};

}  // namespace

TieredIvf::TieredIvf(std::unique_ptr<IvfData> data) : data_(std::move(data)) {}
TieredIvf::TieredIvf(TieredIvf&& other) noexcept = default;
TieredIvf& TieredIvf::operator=(TieredIvf&& other) noexcept = default;
TieredIvf::~TieredIvf() = default;

TieredIvf TieredIvf::load(const std::string& path, const Placement& placement) {
    return TieredIvf(IvfReader(path).read(placement));
}

TieredIvf TieredIvf::replicate(int hot_node, int id_node) const {
    auto data = std::make_unique<IvfData>(*data_);
    data->centroids = copy_buffer(*data_->centroids, hot_node);
    data->batches = copy_buffer(*data_->batches, hot_node);
    data->ids = copy_buffer(*data_->ids, id_node);
    return TieredIvf(std::move(data));
}

namespace {

// The first position past the last whole block of 2^bits points; 0 without scattering.
std::size_t scatter_end(std::size_t num_points, std::size_t bits) {
    if (bits > kMaxScatterBits) {
        throw std::invalid_argument("prefix lines: scatter_bits exceeds kMaxScatterBits");
    }
    return bits == 0 ? 0 : (num_points >> bits) << bits;
}

// The split that attach_prefix takes for prefix_bits; throws if the code has none.
PrefixShape attached_shape(const IvfData& data, std::size_t prefix_bits) {
    const auto shape = prefix_bits == 0
                           ? prefix_shape(data.padded_dim, data.ex_bits)
                           : prefix_shape(data.padded_dim, data.ex_bits, prefix_bits);
    if (!shape) {
        throw std::invalid_argument(
            prefix_bits == 0 ? "the extended codes are too long for one line per part"
                             : "the extended codes have no split of these prefix bits"
        );
    }
    return *shape;
}

}  // namespace

std::size_t TieredIvf::prefix_line_slot(std::size_t position, std::size_t scatter_bits)
    const {
    return scattered_slot(
        position, scatter_bits, scatter_end(data_->num_points, scatter_bits)
    );
}

void TieredIvf::attach_prefix(
    std::shared_ptr<const NumaBuffer> first_parts,
    std::shared_ptr<const NumaBuffer> low_parts,
    std::size_t scatter_bits,
    std::size_t prefix_bits,
    bool split_lines,
    bool dense_low
) {
    if (split_lines && dense_low) {
        throw std::invalid_argument("packed low codes are stored by point, not in split lines");
    }
    const PrefixShape shape = attached_shape(*data_, prefix_bits);
    const std::size_t end = scatter_end(data_->num_points, scatter_bits);
    if (!first_parts || !low_parts ||
        first_parts->size() != prefix_buffer_bytes(prefix_bits) ||
        low_parts->size() != low_buffer_bytes(prefix_bits, dense_low)) {
        throw std::invalid_argument("prefix buffers of another size than the index needs");
    }
    data_->prefix_bits = shape.prefix_bits;
    data_->low_bits = shape.low_bits;
    data_->first_lines = shape.first_lines;
    data_->low_line_count = shape.low_lines;
    const std::size_t plane = (data_->num_points + 1) * kPrefixLineBytes;
    data_->first_slot_bytes = split_lines ? kPrefixLineBytes : shape.first_part_bytes();
    data_->first_stride = split_lines ? plane : kPrefixLineBytes;
    data_->low_slot_bytes = split_lines ? kPrefixLineBytes
                            : dense_low ? shape.low_bytes
                                        : shape.low_part_bytes();
    data_->low_stride = split_lines ? plane : kPrefixLineBytes;
    data_->prefix_ip = rabitqlib::select_excode_ipfunc(shape.prefix_bits);
    data_->low_ip = rabitqlib::select_excode_ipfunc(shape.low_bits);
    data_->prefix_lines = std::move(first_parts);
    data_->low_lines = std::move(low_parts);
    data_->line_scatter_bits = scatter_bits;
    data_->line_scatter_end = end;
    data_->xy_factors = false;
    data_->xy_scales.reset();
    data_->xy16 = false;
    data_->xy16_stats.reset();
}

namespace {
// Repack before timing. Only the final first/low lines and any dense overflow array
// survive. Input factors and the old compact metadata do not occupy query-time DRAM.
std::shared_ptr<NumaBuffer> attach_xy_factors(
    const std::string& path,
    const IvfData& data,
    const PrefixShape& shape,
    std::size_t scatter_bits,
    std::size_t end,
    NumaBuffer& first,
    NumaBuffer& low
) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    const auto bytes =
        checked_add(sizeof(XyHeader), checked_mul(data.num_points, sizeof(XyFactors)));
    if (input.tellg() != static_cast<std::streamoff>(bytes)) {
        throw std::runtime_error(path + ": wrong x+y factor file length");
    }
    input.seekg(0);
    XyHeader header{};
    input.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (std::memcmp(header.magic, kXyMagic, sizeof(header.magic)) != 0 ||
        header.points != data.num_points || header.dimension != data.padded_dim ||
        header.clusters != data.num_clusters || header.ex_bits != data.ex_bits ||
        header.prefix_bits != shape.prefix_bits || shape.first_lines != 1 ||
        shape.low_lines != 1 || shape.prefix_bytes + sizeof(XyLineFactors) > kCacheLine) {
        throw std::runtime_error(path + ": incompatible x+y factors");
    }
    std::shared_ptr<NumaBuffer> scales;
    if (shape.low_bytes + sizeof(float) > kCacheLine) {
        const auto lines = checked_add(data.num_points, 15) / 16;
        scales = std::make_shared<NumaBuffer>(checked_mul(lines, kCacheLine), low.nodes());
    }
    std::vector<XyFactors> batch(16384);
    for (std::size_t p = 0; p < data.num_points; p += batch.size()) {
        const auto count = std::min(batch.size(), data.num_points - p);
        input.read(
            reinterpret_cast<char*>(batch.data()),
            static_cast<std::streamsize>(count * sizeof(XyFactors))
        );
        for (std::size_t i = 0; i < count; ++i) {
            const auto slot = scattered_slot(p + i, scatter_bits, end);
            char* tail = first.data() + (slot + 1) * kCacheLine - sizeof(XyLineFactors);
            PrefixFactors original{};
            std::memcpy(&original, tail, sizeof(original));
            const XyLineFactors factors{batch[i], original.f_add_ex};
            std::memcpy(tail, &factors, sizeof(factors));
            char* scale = scales ? scales->data() + slot * sizeof(float)
                                 : low.data() + (slot + 1) * kCacheLine - sizeof(float);
            std::memcpy(scale, &original.f_rescale_ex, sizeof(float));
        }
    }
    return scales;
}

// x+y16 (xy_factors.hpp): the same input file, packed into the first line's 16 bytes. Two
// passes: the largest magnitude of each FP16 factor over the points with a bound sets its
// exponent; then every point is encoded and its decoded factors checked against the FP32
// ones. Neither the low line nor any other buffer changes.
std::shared_ptr<Xy16Stats> attach_xy16_factors(
    const std::string& path,
    const IvfData& data,
    const PrefixShape& shape,
    std::size_t scatter_bits,
    std::size_t end,
    NumaBuffer& first
) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    const auto bytes =
        checked_add(sizeof(XyHeader), checked_mul(data.num_points, sizeof(XyFactors)));
    if (input.tellg() != static_cast<std::streamoff>(bytes)) {
        throw std::runtime_error(path + ": wrong x+y factor file length");
    }
    input.seekg(0);
    XyHeader header{};
    input.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (std::memcmp(header.magic, kXyMagic, sizeof(header.magic)) != 0 ||
        header.points != data.num_points || header.dimension != data.padded_dim ||
        header.clusters != data.num_clusters || header.ex_bits != data.ex_bits ||
        header.prefix_bits != shape.prefix_bits || shape.first_lines != 1 ||
        shape.low_lines != 1 ||
        shape.prefix_bytes + sizeof(Xy16LineFactors) > kCacheLine) {
        throw std::runtime_error(path + ": incompatible x+y factors for x+y16");
    }
    const auto has_bound = [](const XyFactors& f) {
        return f.error >= 0 && std::isfinite(f.add) && std::isfinite(f.rescale) &&
               std::isfinite(f.error);
    };
    std::vector<XyFactors> batch(16384);
    const auto for_each_batch = [&](const auto& visit) {
        input.seekg(static_cast<std::streamoff>(sizeof(XyHeader)));
        for (std::size_t p = 0; p < data.num_points; p += batch.size()) {
            const auto count = std::min(batch.size(), data.num_points - p);
            input.read(
                reinterpret_cast<char*>(batch.data()),
                static_cast<std::streamsize>(count * sizeof(XyFactors))
            );
            visit(p, count);
        }
    };
    double max_add = 0, max_error = 0;
    for_each_batch([&](std::size_t, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            if (has_bound(batch[i])) {
                max_add = std::max(max_add, std::fabs(static_cast<double>(batch[i].add)));
                max_error = std::max(max_error, static_cast<double>(batch[i].error));
            }
        }
    });
    auto stats = std::make_shared<Xy16Stats>();
    stats->add_exponent = half_exponent(max_add);
    stats->error_exponent = half_exponent(max_error);
    stats->points = data.num_points;
    const float add_scale = std::ldexp(1.0F, stats->add_exponent);
    const float error_scale = std::ldexp(1.0F, stats->error_exponent);
    for_each_batch([&](std::size_t p, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            const XyFactors& in = batch[i];
            const auto slot = scattered_slot(p + i, scatter_bits, end);
            char* tail = first.data() + (slot + 1) * kCacheLine - sizeof(Xy16LineFactors);
            PrefixFactors original{};
            std::memcpy(&original, tail, sizeof(original));
            Xy16LineFactors out{
                original.f_add_ex, original.f_rescale_ex, in.rescale, 0, kXy16NeverSettles
            };
            if (!std::isfinite(in.add) || !std::isfinite(in.rescale) ||
                !std::isfinite(in.error)) {
                ++stats->never_not_finite;
            } else if (in.error < 0) {
                ++stats->never_input;
            } else {
                const auto add = half_round(
                    std::ldexp(static_cast<double>(in.add), -stats->add_exponent),
                    HalfRounding::kDown
                );
                const auto error = half_round(
                    std::ldexp(static_cast<double>(in.error), -stats->error_exponent),
                    HalfRounding::kUp
                );
                if (!add || !error) {
                    ++stats->never_out_of_range;
                } else {
                    out.prefix_add = *add;
                    out.prefix_error = *error;
                    const double add_back = half_to_float(*add) * add_scale;
                    const double error_back = half_to_float(*error) * error_scale;
                    const double drop = static_cast<double>(in.add) - add_back;
                    const double rise = error_back - static_cast<double>(in.error);
                    if (drop < 0 || rise < 0 || *error == kXy16NeverSettles) {
                        ++stats->violations;
                    }
                    stats->max_add_drop = std::max(stats->max_add_drop, drop);
                    stats->max_error_rise = std::max(stats->max_error_rise, rise);
                    stats->sum_add_drop += drop;
                    stats->sum_error_rise += rise;
                    ++stats->settling;
                }
            }
            std::memcpy(tail, &out, sizeof(out));
        }
    });
    if (stats->violations != 0) {
        throw std::runtime_error(path + ": x+y16 rounding not conservative");
    }
    return stats;
}
}  // namespace

void TieredIvf::attach_prefix_file(
    const std::string& path,
    std::vector<int> first_nodes,
    std::vector<int> low_nodes,
    std::size_t scatter_bits,
    bool split_lines,
    const std::string& xy_factors,
    bool xy_half,
    bool dense_low
) {
    if (xy_half && xy_factors.empty()) {
        throw std::invalid_argument("x+y16 needs an x+y factor file");
    }
    if (split_lines && !xy_factors.empty()) {
        throw std::invalid_argument("x+y factors need the parts by point, not split lines");
    }
    if (dense_low && !xy_factors.empty()) {
        throw std::invalid_argument("x+y factors need the low parts padded to a line");
    }
    const PrefixFileHeader header = read_prefix_header(path, *data_);
    const PrefixShape shape = prefix_shape_of(header);
    // The split as attach_prefix takes it: a version 1 file's is the one-line split.
    const std::size_t prefix_bits =
        shape.first_lines == 1 && shape.low_lines == 1 ? 0 : shape.prefix_bits;
    std::ifstream input(path, std::ios::binary);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    input.seekg(static_cast<std::streamoff>(kPrefixHeaderBytes));
    const std::size_t end = scatter_end(data_->num_points, scatter_bits);
    auto first = std::make_shared<NumaBuffer>(
        prefix_buffer_bytes(prefix_bits), std::move(first_nodes)
    );
    auto low = std::make_shared<NumaBuffer>(
        low_buffer_bytes(prefix_bits, dense_low), std::move(low_nodes)
    );
    // The file's parts are in index order, each padded to whole lines. Each goes to its
    // slot: whole; as its first slot_bytes when the low codes are packed; or, with split
    // lines, a line to each plane.
    const std::size_t plane = (data_->num_points + 1) * kPrefixLineBytes;
    const auto read_part = [&](NumaBuffer& buffer, std::size_t part, std::size_t slot_bytes) {
        if (end == 0 && !split_lines && slot_bytes == part) {
            input.read(
                buffer.data(),
                static_cast<std::streamsize>(checked_mul(data_->num_points, part))
            );
            return;
        }
        constexpr std::size_t kChunkPoints = std::size_t{1} << 14;
        std::vector<char> chunk(kChunkPoints * part);
        for (std::size_t p = 0; p < data_->num_points; p += kChunkPoints) {
            const std::size_t count = std::min(kChunkPoints, data_->num_points - p);
            input.read(chunk.data(), static_cast<std::streamsize>(count * part));
            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t slot = scattered_slot(p + i, scatter_bits, end);
                if (!split_lines) {
                    std::memcpy(
                        buffer.data() + slot * slot_bytes, chunk.data() + i * part, slot_bytes
                    );
                    continue;
                }
                for (std::size_t line = 0; line < part / kPrefixLineBytes; ++line) {
                    std::memcpy(
                        buffer.data() + line * plane + slot * kPrefixLineBytes,
                        chunk.data() + i * part + line * kPrefixLineBytes,
                        kPrefixLineBytes
                    );
                }
            }
        }
    };
    read_part(*first, shape.first_part_bytes(), shape.first_part_bytes());
    read_part(
        *low, shape.low_part_bytes(), dense_low ? shape.low_bytes : shape.low_part_bytes()
    );
    std::shared_ptr<NumaBuffer> scales;
    std::shared_ptr<Xy16Stats> half;
    if (xy_half) {
        half = attach_xy16_factors(xy_factors, *data_, shape, scatter_bits, end, *first);
    } else if (!xy_factors.empty()) {
        scales = attach_xy_factors(xy_factors, *data_, shape, scatter_bits, end, *first, *low);
    }
    attach_prefix(
        std::move(first), std::move(low), scatter_bits, prefix_bits, split_lines, dense_low
    );
    data_->xy_factors = !xy_factors.empty();
    data_->xy_scales = std::move(scales);
    if (half) {
        data_->xy16 = true;
        data_->xy16_add_scale = std::ldexp(1.0F, half->add_exponent);
        data_->xy16_error_scale = std::ldexp(1.0F, half->error_exponent);
        data_->xy16_stats = std::move(half);
    }
}

std::size_t TieredIvf::prefix_buffer_bytes(std::size_t prefix_bits) const {
    return checked_mul(
        data_->num_points + 1, attached_shape(*data_, prefix_bits).first_part_bytes()
    );
}
std::size_t TieredIvf::low_buffer_bytes(std::size_t prefix_bits, bool dense_low) const {
    const auto shape = attached_shape(*data_, prefix_bits);
    if (!dense_low) {
        return checked_mul(data_->num_points + 1, shape.low_part_bytes());
    }
    if (shape.first_lines != 1 || shape.low_lines != 1) {
        throw std::invalid_argument("dense low codes require a short two-line record");
    }
    // Make the last aligned whole-line load valid even for a short final record.
    const auto bytes = checked_mul(data_->num_points, shape.low_bytes);
    return checked_add(bytes, kCacheLine - 1) / kCacheLine * kCacheLine;
}
std::size_t TieredIvf::prefix_bits() const { return data_->prefix_bits; }
const NumaBuffer* TieredIvf::prefix_buffer() const { return data_->prefix_lines.get(); }
const NumaBuffer* TieredIvf::low_buffer() const { return data_->low_lines.get(); }
const NumaBuffer* TieredIvf::xy_scale_buffer() const { return data_->xy_scales.get(); }
const Xy16Stats* TieredIvf::xy16_stats() const { return data_->xy16_stats.get(); }

std::size_t TieredIvf::size() const { return data_->num_points; }
std::size_t TieredIvf::dimension() const { return data_->dim; }
std::size_t TieredIvf::num_clusters() const { return data_->num_clusters; }
std::size_t TieredIvf::total_bits() const { return data_->ex_bits + 1; }
std::size_t TieredIvf::ex_bytes() const { return data_->ex_bytes; }
std::size_t TieredIvf::ex_slot() const { return data_->ex_slot; }
const NumaBuffer& TieredIvf::centroid_buffer() const { return *data_->centroids; }
const NumaBuffer& TieredIvf::batch_buffer() const { return *data_->batches; }
const NumaBuffer& TieredIvf::ex_buffer() const {
    static const NumaBuffer kEmpty;
    return data_->ex_codes ? *data_->ex_codes : kEmpty;
}
const NumaBuffer& TieredIvf::id_buffer() const { return *data_->ids; }

}  // namespace rabitq_cxl
