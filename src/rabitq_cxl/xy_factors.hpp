#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#if defined(__F16C__)
#include <immintrin.h>
#endif

namespace rabitq_cxl {

// Uncompressed factors of the upstream x+y base estimator, in index order on disk.
struct XyFactors {
    float add;
    float rescale;
    float error;
};
static_assert(sizeof(XyFactors) == 12);

struct XyHeader {
    char magic[8];
    std::uint64_t points;
    std::uint64_t dimension;
    std::uint64_t ex_bits;
    std::uint64_t prefix_bits;
    std::uint64_t clusters;
    std::uint64_t unsettled;
};
inline constexpr char kXyMagic[] = "RQCXYF01";

// The high 48 bytes store the same magnitude planes as Proxenos. The last 16 hold
// the uncompressed base factors and one full-code factor. The other full factor
// goes in the low line's padding, or in a dense float array on the same NUMA node.
struct XyLineFactors {
    XyFactors base;
    float full_add;
};
static_assert(sizeof(XyLineFactors) == 16);

// x+y16: the same five factors in the 16 bytes that Proxenos's factor word takes, so both
// parts of a 128-dimensional code fit in their two lines and no factor lies elsewhere. The
// full code's two factors and the prefix's rescale factor stay FP32. The prefix's additive
// factor and its error factor become IEEE binary16 numbers of the value times 2^-exponent,
// one exponent per index and factor (Xy16Scales). The additive factor is rounded toward
// minus infinity and the error factor toward plus infinity, so the decoded lower bound
//   add + g_add + rescale * ip - error * g_error   (g_error >= 0)
// never exceeds the one of the FP32 factors: IEEE addition and multiplication are monotone,
// and decoding (half_to_float times a power of two) is exact. kXy16NeverSettles in the
// error field marks a point without a prefix bound: the 1-bit bound stays its only check.
struct Xy16LineFactors {
    float full_add;
    float full_rescale;
    float prefix_rescale;
    std::uint16_t prefix_add;    // binary16, rounded toward -inf, times 2^add_exponent
    std::uint16_t prefix_error;  // binary16, rounded toward +inf, times 2^error_exponent
};
static_assert(sizeof(Xy16LineFactors) == 16);
// The two binary16 numbers end the line, the additive factor first: one 32-bit word.
static_assert(offsetof(Xy16LineFactors, prefix_add) == 12);
static_assert(offsetof(Xy16LineFactors, prefix_error) == 14);

// A quiet NaN, which the encoder never produces.
inline constexpr std::uint16_t kXy16NeverSettles = 0x7fff;
inline constexpr double kHalfMax = 65504.0;

// The exact value of a finite binary16 number, without F16C.
inline float half_to_float(std::uint16_t half) {
    // Shifting the exponent and fraction into a float's places gives the value times 2^-112,
    // subnormal halves included; 2^112 restores it exactly.
    const auto bits = static_cast<std::uint32_t>(half & 0x7fffU) << 13;
    float magnitude = 0;
    std::memcpy(&magnitude, &bits, sizeof(magnitude));
    const float value = magnitude * 0x1p112F;
    return (half & 0x8000U) != 0 ? -value : value;
}

struct Xy16Prefix {
    float add;
    float error;
};

// The prefix's two factors from the line's last 32-bit word (the additive factor's binary16
// in the low half, the error factor's in the high half), times their exponents' powers of
// two, without F16C.
inline Xy16Prefix decode_xy16_portable(
    std::uint32_t halves, float add_scale, float error_scale
) {
    return {
        half_to_float(static_cast<std::uint16_t>(halves & 0xffffU)) * add_scale,
        half_to_float(static_cast<std::uint16_t>(halves >> 16)) * error_scale
    };
}

// The same with F16C (every x86 target since Ivy Bridge, both test hosts included): one
// VCVTPH2PS converts both numbers and one VMULPS scales both. Both conversions are exact for
// finite numbers, so the two functions agree bit for bit (xy16_test). The word of
// kXy16NeverSettles decodes to a NaN or a large number; the searcher does not use it.
inline Xy16Prefix decode_xy16(std::uint32_t halves, float add_scale, float error_scale) {
#if defined(__F16C__)
    const __m128 both = _mm_cvtph_ps(_mm_cvtsi32_si128(static_cast<int>(halves)));
    const __m128 scaled = _mm_mul_ps(both, _mm_setr_ps(add_scale, error_scale, 0.0F, 0.0F));
    return {_mm_cvtss_f32(scaled), _mm_cvtss_f32(_mm_movehdup_ps(scaled))};
#else
    return decode_xy16_portable(halves, add_scale, error_scale);
#endif
}

enum class HalfRounding { kDown, kUp };

// The binary16 number next to `value` in the direction given: the largest not above it
// (kDown) or the smallest not below it (kUp). Empty if `value` is not finite or that number
// would be an infinity.
inline std::optional<std::uint16_t> half_round(double value, HalfRounding direction) {
    if (!std::isfinite(value)) {
        return std::nullopt;
    }
    const double magnitude = std::fabs(value);
    if (magnitude > kHalfMax) {
        // Beyond the largest finite number: rounding toward zero stops at it, rounding away
        // from zero would give an infinity.
        if (direction == HalfRounding::kDown && value > 0) {
            return std::uint16_t{0x7bff};
        }
        if (direction == HalfRounding::kUp && value < 0) {
            return std::uint16_t{0xfbff};
        }
        return std::nullopt;
    }
    // The spacing of binary16 numbers around |value|: 2^-24 below 2^-14 (subnormals), else
    // 2^(e - 10) in [2^e, 2^(e+1)).
    int exponent = 0;
    std::frexp(magnitude, &exponent);  // magnitude in [2^(exponent-1), 2^exponent)
    const int unit = magnitude < 0x1p-14 ? -24 : exponent - 1 - 10;
    const double steps = std::ldexp(value, -unit);  // exact: a power-of-two scaling
    const double rounded =
        direction == HalfRounding::kDown ? std::floor(steps) : std::ceil(steps);
    const double result = std::ldexp(rounded, unit);
    if (std::fabs(result) > kHalfMax) {
        return std::nullopt;
    }
    const std::uint16_t sign = result < 0 ? 0x8000U : 0;
    const double size = std::fabs(result);
    std::uint16_t bits = 0;
    if (size < 0x1p-14) {
        bits = static_cast<std::uint16_t>(std::ldexp(size, 24));
    } else {
        int e = 0;
        const double fraction = std::frexp(size, &e);  // size = fraction * 2^e, [0.5, 1)
        bits = static_cast<std::uint16_t>(
            ((e - 1 + 15) << 10) | static_cast<int>(std::ldexp(fraction, 11) - 1024)
        );
    }
    bits |= sign;
    if (size == 0) {
        bits = 0;  // +0 for both signs: the same value
    }
    return bits;
}

// The smallest exponent e with max_magnitude * 2^-e <= 65504: the stored values then use the
// whole binary16 range. 0 for an empty or all-zero factor.
inline int half_exponent(double max_magnitude) {
    if (!(max_magnitude > 0) || !std::isfinite(max_magnitude)) {
        return 0;
    }
    int e = static_cast<int>(std::ceil(std::log2(max_magnitude / kHalfMax)));
    while (std::ldexp(max_magnitude, -e) > kHalfMax) {
        ++e;
    }
    while (std::ldexp(max_magnitude, -(e - 1)) <= kHalfMax) {
        --e;
    }
    return e;
}

// How load_xy16 stored an index's factors.
struct Xy16Stats {
    int add_exponent = 0;
    int error_exponent = 0;
    std::uint64_t points = 0;
    std::uint64_t settling = 0;            // with a prefix bound
    std::uint64_t never_not_finite = 0;    // a factor of the file was not finite
    std::uint64_t never_input = 0;         // the file had no bound for it (error < 0)
    std::uint64_t never_out_of_range = 0;  // a rounded factor did not fit binary16
    std::uint64_t violations = 0;          // decoded add above or error below FP32: must be 0
    double max_add_drop = 0;               // largest add - decoded add, in the factor's units
    double max_error_rise = 0;             // largest decoded error - error
    double sum_add_drop = 0;
    double sum_error_rise = 0;
};

}  // namespace rabitq_cxl
