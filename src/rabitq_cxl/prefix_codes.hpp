#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "rabitq_cxl/detail/ivf_data.hpp"

// The progressive layout of the extended codes: each code split by bit significance over
// two parts of whole cache lines, so that a refinement can read the first part, tighten the
// point's lower bound, and read the other only if the point can still beat the k-th
// distance. A short code takes one line per part; a long one, several.
//
// A point's total code is, per dimension, a sign bit and ex_bits extended bits: a point of
// a uniform grid. Its prefix_bits most significant extended bits name the cell of a coarser
// grid, so they are a (1 + prefix_bits)-bit code of the same vector, with an estimator of
// its own: the formulas of RaBitQ-Library's ex_bits_code_with_factor applied to that code
// (the library's x+y split, RaBitQ-Library PR #76, computes the same factors for its base
// layer). The first part holds the prefix of every dimension, packed as RaBitQ-Library
// packs an extended code of that width, and 16 bytes of factors at its end; the low part
// holds the remaining low_bits bits, packed the same way. The two kinds of parts lie in two
// buffers, so that reading a first part puts no low part next to it.

namespace rabitq_cxl {

inline constexpr std::size_t kPrefixLineBytes = 64;
inline constexpr std::size_t kPrefixFactorBytes = 16;
// The most lines a part may take: a search copies a part to its stack.
inline constexpr std::size_t kMaxPartLines = 32;

// How many extended bits go to each part, and how many lines each part takes.
struct PrefixShape {
    std::size_t prefix_bits = 0;
    std::size_t low_bits = 0;
    std::size_t prefix_bytes = 0;  // the packed prefix of one point
    std::size_t low_bytes = 0;     // the packed low bits of one point
    std::size_t first_lines = 1;   // the prefix and the factors
    std::size_t low_lines = 1;

    [[nodiscard]] std::size_t first_part_bytes() const {
        return first_lines * kPrefixLineBytes;
    }
    [[nodiscard]] std::size_t low_part_bytes() const {
        return low_lines * kPrefixLineBytes;
    }
};

// The split with the longest prefix that fits one line per part: the packed prefix and the
// factors in one line, the packed low bits in one line. None for codes too long for two
// lines.
std::optional<PrefixShape> prefix_shape(std::size_t padded_dim, std::size_t ex_bits);

// The split with prefix_bits extended bits in the prefix, each part in as few lines as hold
// it. None unless 0 < prefix_bits < ex_bits and each part takes at most kMaxPartLines.
std::optional<PrefixShape> prefix_shape(
    std::size_t padded_dim, std::size_t ex_bits, std::size_t prefix_bits
);

// The factors at the end of a first part. The prefix's estimate feeds only a bound, so its
// scale is kept as a 24-bit ratio to the full code's and its error margin as an 8-bit ratio
// to the 1-bit code's, rounded up; the full code's factors are the index's own.
struct PrefixFactors {
    float f_add_prefix;
    float f_add_ex;
    float f_rescale_ex;
    std::uint32_t packed;  // bits 0-23: scale ratio * 2^22; bits 24-31: margin ratio * 254
};
static_assert(sizeof(PrefixFactors) == kPrefixFactorBytes);

// The margin ratio of a line whose prefix must never settle its point.
inline constexpr std::uint32_t kNeverSettles = 255;

// What a search reads from a first part besides the packed prefix.
struct PrefixView {
    float f_add_prefix;
    float f_rescale_prefix;
    float f_add_ex;
    float f_rescale_ex;
    float margin_ratio;  // of the 1-bit code's margin; meaningless unless settles
    bool settles;
};

inline PrefixView prefix_view(
    const char* first_part, std::size_t first_part_bytes, std::size_t low_bits
) {
    PrefixFactors factors;
    std::memcpy(
        &factors, first_part + first_part_bytes - kPrefixFactorBytes, sizeof(factors)
    );
    const std::uint32_t ratio = factors.packed >> 24;
    const auto scale = static_cast<float>(factors.packed & 0xffffffU) * (1.0F / 4194304.0F);
    return {
        factors.f_add_prefix,
        factors.f_rescale_ex * scale * static_cast<float>(std::size_t{1} << low_bits),
        factors.f_add_ex,
        factors.f_rescale_ex,
        static_cast<float>(ratio) * (1.0F / 254.0F),
        ratio != kNeverSettles
    };
}

// Buffers that encode_prefix_lines reuses.
struct PrefixScratch {
    explicit PrefixScratch(const detail::IvfData& data);

    std::vector<float> rotated;
    std::vector<float> residual;
    std::vector<std::uint8_t> ex;
    std::vector<std::uint8_t> prefix;
    std::vector<std::uint8_t> low;
};

// Writes the two parts of the point at `position` in `cluster` (shape.first_part_bytes()
// and shape.low_part_bytes()) from its extended code in `data` and its vector (data.dim
// floats), which gives the residual that the prefix's factors need. Returns false, and
// writes a first part that never settles, if the vector does not reproduce the index's own
// factors of the full code: then
// it is not the vector the index was built from, or its residual has a coordinate whose
// sign the index's 1-bit code rounds the other way.
bool encode_prefix_lines(
    const detail::IvfData& data,
    const PrefixShape& shape,
    std::size_t cluster,
    std::size_t position,
    const float* vector,
    char* first_part,
    char* low_part,
    PrefixScratch& scratch
);

// A file of prefix lines for one index: this header in its first 4096 bytes, then the first
// parts of all points in index order, then their low parts. Version 1 ("RQCXPFX1") has
// neither line count: one line per part, the split of prefix_shape(padded_dim, ex_bits).
struct PrefixFileHeader {
    char magic[8];  // "RQCXPFX2"
    std::uint64_t num_points;
    std::uint64_t padded_dim;
    std::uint64_t ex_bits;
    std::uint64_t prefix_bits;
    std::uint64_t unsettled;  // points whose first part never settles
    std::uint64_t first_lines;
    std::uint64_t low_lines;
};
inline constexpr std::size_t kPrefixHeaderBytes = 4096;
inline constexpr char kPrefixMagic[9] = "RQCXPFX2";
inline constexpr char kPrefixMagicV1[9] = "RQCXPFX1";

// The header of the prefix file at `path` (either version; a version 1 header comes back
// with its line counts filled in), checked against `data`; throws std::runtime_error if the
// file is not for this index.
PrefixFileHeader read_prefix_header(const std::string& path, const detail::IvfData& data);

// The split that a checked header describes.
PrefixShape prefix_shape_of(const PrefixFileHeader& header);

}  // namespace rabitq_cxl
