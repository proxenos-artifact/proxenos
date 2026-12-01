#include "rabitq_cxl/prefix_codes.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

#include "rabitqlib/core/data_layout.hpp"
#include "rabitqlib/core/pack_excode.hpp"

namespace rabitq_cxl {
namespace {

namespace packing = rabitqlib::quant::rabitq_impl::ex_bits;

// Relative difference beyond which a vector does not reproduce the index's factors.
constexpr double kFactorTolerance = 1e-3;

}  // namespace

std::optional<PrefixShape> prefix_shape(std::size_t padded_dim, std::size_t ex_bits) {
    for (std::size_t prefix_bits = ex_bits; prefix_bits-- > 1;) {
        const auto shape = prefix_shape(padded_dim, ex_bits, prefix_bits);
        if (shape && shape->first_lines == 1 && shape->low_lines == 1) {
            return shape;
        }
    }
    return std::nullopt;
}

std::optional<PrefixShape> prefix_shape(
    std::size_t padded_dim, std::size_t ex_bits, std::size_t prefix_bits
) {
    if (prefix_bits == 0 || prefix_bits >= ex_bits) {
        return std::nullopt;
    }
    PrefixShape shape;
    shape.prefix_bits = prefix_bits;
    shape.low_bits = ex_bits - prefix_bits;
    shape.prefix_bytes = padded_dim * shape.prefix_bits / 8;
    shape.low_bytes = padded_dim * shape.low_bits / 8;
    const auto lines = [](std::size_t bytes) {
        return (bytes + kPrefixLineBytes - 1) / kPrefixLineBytes;
    };
    shape.first_lines = lines(shape.prefix_bytes + kPrefixFactorBytes);
    shape.low_lines = lines(shape.low_bytes);
    if (shape.first_lines > kMaxPartLines || shape.low_lines > kMaxPartLines) {
        return std::nullopt;
    }
    return shape;
}

PrefixScratch::PrefixScratch(const detail::IvfData& data)
    : rotated(data.padded_dim)
    , residual(data.padded_dim)
    , ex(data.padded_dim)
    , prefix(data.padded_dim)
    , low(data.padded_dim) {}

bool encode_prefix_lines(
    const detail::IvfData& data,
    const PrefixShape& shape,
    std::size_t cluster,
    std::size_t position,
    const float* vector,
    char* first_part,
    char* low_part,
    PrefixScratch& s
) {
    if (!data.ex_codes) {
        throw std::invalid_argument("encode_prefix_lines requires original extended codes");
    }
    const std::size_t dim = data.padded_dim;
    const std::size_t ex_bits = data.ex_bits;
    data.rotator->rotate(vector, s.rotated.data());
    const float* centroid = data.centroid(cluster);
    const char* record = data.ex_code(position);
    packing::unpacking_rabitqplus_code(
        reinterpret_cast<const std::uint8_t*>(record), s.ex.data(), dim, ex_bits
    );
    const rabitqlib::ConstExDataMap<float> stored(record, dim, ex_bits);

    const double cb_full = -(static_cast<double>(std::size_t{1} << ex_bits) - 0.5);
    const double cb_prefix =
        -(static_cast<double>(std::size_t{1} << shape.prefix_bits) - 0.5);
    const auto low_mask = static_cast<std::uint8_t>((1U << shape.low_bits) - 1);
    double l2_sqr = 0;
    double abs_sum = 0;      // sum of |residual|: twice <residual, 1-bit code>
    double full_resi = 0;    // <residual, full code>
    double full_cent = 0;    // <centroid, full code>
    double prefix_resi = 0;  // <residual, prefix code>
    double prefix_cent = 0;  // <centroid, prefix code>
    double prefix_norm_sqr = 0;
    for (std::size_t i = 0; i < dim; ++i) {
        const double r = static_cast<double>(s.rotated[i]) - centroid[i];
        const unsigned total = s.ex[i] + (static_cast<unsigned>(r > 0) << ex_bits);
        const double full = static_cast<double>(total) + cb_full;
        const double prefix = static_cast<double>(total >> shape.low_bits) + cb_prefix;
        l2_sqr += r * r;
        abs_sum += std::abs(r);
        full_resi += full * r;
        full_cent += full * centroid[i];
        prefix_resi += prefix * r;
        prefix_cent += prefix * centroid[i];
        prefix_norm_sqr += prefix * prefix;
        s.prefix[i] = static_cast<std::uint8_t>(s.ex[i] >> shape.low_bits);
        s.low[i] = static_cast<std::uint8_t>(s.ex[i] & low_mask);
    }
    std::memset(first_part, 0, shape.first_part_bytes());
    std::memset(low_part, 0, shape.low_part_bytes());
    packing::packing_rabitqplus_code(
        s.prefix.data(), reinterpret_cast<std::uint8_t*>(first_part), dim, shape.prefix_bits
    );
    packing::packing_rabitqplus_code(
        s.low.data(), reinterpret_cast<std::uint8_t*>(low_part), dim, shape.low_bits
    );

    PrefixFactors factors{0, stored.f_add_ex(), stored.f_rescale_ex(), kNeverSettles << 24};
    bool reproduced = l2_sqr > 0 && full_resi > 0 && prefix_resi > 0 && abs_sum > 0;
    if (reproduced) {
        // The index's factors of the full code, from this vector.
        const double f_rescale = -2 * l2_sqr / full_resi;
        const double f_add = l2_sqr + (2 * l2_sqr * full_cent / full_resi);
        reproduced = std::abs(f_rescale - factors.f_rescale_ex) <=
                         kFactorTolerance * std::abs(f_rescale) &&
                     std::abs(f_add - factors.f_add_ex) <=
                         kFactorTolerance * (l2_sqr + std::abs(f_add));
    }
    if (reproduced) {
        const double f_rescale_prefix = -2 * l2_sqr / prefix_resi;
        factors.f_add_prefix =
            static_cast<float>(l2_sqr + (2 * l2_sqr * prefix_cent / prefix_resi));
        const double scale =
            f_rescale_prefix / (static_cast<double>(factors.f_rescale_ex) *
                                static_cast<double>(std::size_t{1} << shape.low_bits));
        // The margins of the two codes share every term but this one (rabitq_impl.hpp):
        // ||r||^2 ||code||^2 / <r, code>^2 - 1, with ||1-bit code||^2 = dim / 4.
        const double prefix_term =
            (l2_sqr * prefix_norm_sqr / (prefix_resi * prefix_resi)) - 1;
        const double bit_term =
            (l2_sqr * (static_cast<double>(dim) / 4) / (abs_sum * abs_sum / 4)) - 1;
        const double ratio =
            bit_term > 0 ? std::sqrt(std::max(prefix_term, 0.0) / bit_term) : 2.0;
        const double scaled = std::round(scale * 4194304.0);
        if (scaled >= 1 && scaled < 16777216.0 && ratio <= 1) {
            const auto ratio_up =
                static_cast<std::uint32_t>(std::min(254.0, std::ceil(ratio * 254.0 + 0.5)));
            factors.packed = static_cast<std::uint32_t>(scaled) | (ratio_up << 24);
        } else {
            reproduced = false;
        }
    }
    std::memcpy(
        first_part + shape.first_part_bytes() - kPrefixFactorBytes,
        &factors,
        sizeof(factors)
    );
    return reproduced;
}

PrefixFileHeader read_prefix_header(const std::string& path, const detail::IvfData& data) {
    std::ifstream input(path, std::ios::binary);
    PrefixFileHeader header{};
    if (!input.read(reinterpret_cast<char*>(&header), sizeof(header))) {
        throw std::runtime_error("cannot read prefix file " + path);
    }
    std::optional<PrefixShape> shape;
    if (std::memcmp(header.magic, kPrefixMagicV1, sizeof(header.magic)) == 0) {
        shape = prefix_shape(data.padded_dim, data.ex_bits);
        if (shape) {
            header.first_lines = shape->first_lines;
            header.low_lines = shape->low_lines;
        }
    } else if (std::memcmp(header.magic, kPrefixMagic, sizeof(header.magic)) == 0) {
        shape = prefix_shape(data.padded_dim, data.ex_bits, header.prefix_bits);
    }
    if (!shape || header.num_points != data.num_points ||
        header.padded_dim != data.padded_dim || header.ex_bits != data.ex_bits ||
        header.prefix_bits != shape->prefix_bits ||
        header.first_lines != shape->first_lines || header.low_lines != shape->low_lines) {
        throw std::runtime_error(path + ": not the prefix file of this index");
    }
    return header;
}

PrefixShape prefix_shape_of(const PrefixFileHeader& header) {
    const auto shape = prefix_shape(header.padded_dim, header.ex_bits, header.prefix_bits);
    if (!shape || shape->first_lines != header.first_lines ||
        shape->low_lines != header.low_lines) {
        throw std::runtime_error("prefix file header: no such split");
    }
    return *shape;
}

}  // namespace rabitq_cxl
