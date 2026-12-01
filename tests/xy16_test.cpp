// Checks the binary16 codec of x+y16 (xy_factors.hpp) against an exhaustive oracle:
// - half_to_float decodes every finite binary16 number exactly, subnormals and -0 included;
// - half_round returns the largest binary16 number not above the value (kDown) or the
//   smallest not below it (kUp), for every binary16 number itself, the midpoints and the
//   neighbouring doubles of each, random magnitudes from 2^-40 to 2^20 of both signs and the
//   edges of the range; it returns nothing for an infinity, a NaN, or a value whose rounded
//   number would not be finite, and never returns kXy16NeverSettles;
// - decode_xy16 (F16C where the target has it) agrees bit for bit with the portable decoder
//   for every finite binary16 number in either half and random pairs, at several scales;
// - half_exponent gives the smallest exponent that brings the largest magnitude into range.
#include "rabitq_cxl/xy_factors.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include "catch2/catch.hpp"

namespace {
using rabitq_cxl::half_round;
using rabitq_cxl::half_to_float;
using rabitq_cxl::HalfRounding;

// The value of a finite binary16 number, from its fields.
double reference_value(std::uint16_t bits) {
    const int exponent = (bits >> 10) & 0x1f;
    const int fraction = bits & 0x3ff;
    const double magnitude = exponent == 0 ? std::ldexp(fraction, -24)
                                           : std::ldexp(1024 + fraction, exponent - 25);
    return (bits & 0x8000U) != 0 ? -magnitude : magnitude;
}

// Every finite binary16 value, ascending, -0 merged into +0.
std::vector<double> finite_values() {
    std::vector<double> values;
    for (std::uint32_t bits = 0; bits <= 0xffff; ++bits) {
        if (((bits >> 10) & 0x1f) != 0x1f) {
            values.push_back(reference_value(static_cast<std::uint16_t>(bits)));
        }
    }
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    return values;
}

std::optional<double> oracle(const std::vector<double>& values, double v, HalfRounding r) {
    if (!std::isfinite(v)) {
        return std::nullopt;
    }
    if (r == HalfRounding::kDown) {
        const auto it = std::upper_bound(values.begin(), values.end(), v);
        if (it == values.begin()) {
            return std::nullopt;
        }
        return *(it - 1);
    }
    const auto it = std::lower_bound(values.begin(), values.end(), v);
    if (it == values.end()) {
        return std::nullopt;
    }
    return *it;
}

void check(const std::vector<double>& values, double v) {
    for (const auto r : {HalfRounding::kDown, HalfRounding::kUp}) {
        INFO("value " << v << " direction " << (r == HalfRounding::kDown ? "down" : "up"));
        const auto expected = oracle(values, v, r);
        const auto actual = half_round(v, r);
        REQUIRE(actual.has_value() == expected.has_value());
        if (actual) {
            REQUIRE(*actual != rabitq_cxl::kXy16NeverSettles);
            REQUIRE(static_cast<double>(half_to_float(*actual)) == *expected);
        }
    }
}
}  // namespace

TEST_CASE("half_to_float decodes every finite binary16 number exactly") {
    for (std::uint32_t bits = 0; bits <= 0xffff; ++bits) {
        if (((bits >> 10) & 0x1f) == 0x1f) {
            continue;
        }
        const auto half = static_cast<std::uint16_t>(bits);
        REQUIRE(static_cast<double>(half_to_float(half)) == reference_value(half));
    }
    CHECK(std::signbit(half_to_float(0x8000)));
}

TEST_CASE("half_round rounds to the binary16 neighbour in the direction asked") {
    const auto values = finite_values();
    REQUIRE(values.size() == 63487);  // 2 * 31744 finite encodings, two zeros merged
    for (std::size_t i = 0; i < values.size(); ++i) {
        const double v = values[i];
        check(values, v);
        check(values, std::nextafter(v, -std::numeric_limits<double>::infinity()));
        check(values, std::nextafter(v, std::numeric_limits<double>::infinity()));
        if (i + 1 < values.size()) {
            check(values, (v + values[i + 1]) / 2);
        }
    }
    std::mt19937_64 random(20261126);
    std::uniform_real_distribution<double> log2_magnitude(-40, 20);
    for (int i = 0; i < 200000; ++i) {
        const double v = std::exp2(log2_magnitude(random)) * ((random() & 1U) ? -1 : 1);
        check(values, v);
    }
    for (const double v :
         {0.0, -0.0, 65504.0, -65504.0, 65504.5, -65504.5, 65519.0, 65520.0, 65536.0, 1e300,
          -1e300, 5e-324, -5e-324, 0x1p-24, 0x1p-25, 0x1.8p-25, -0x1p-25,
          std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
          std::numeric_limits<double>::quiet_NaN()}) {
        check(values, v);
    }
    // The edges explicitly: the largest finite number in, the next binade out.
    CHECK(half_round(65504.5, HalfRounding::kDown) == std::optional<std::uint16_t>{0x7bff});
    CHECK_FALSE(half_round(65504.5, HalfRounding::kUp).has_value());
    CHECK_FALSE(half_round(-65504.5, HalfRounding::kDown).has_value());
    CHECK(half_round(-65504.5, HalfRounding::kUp) == std::optional<std::uint16_t>{0xfbff});
}

TEST_CASE("decode_xy16 agrees bit for bit with the portable decoder") {
#if defined(__F16C__)
    INFO("F16C decoder");
#else
    INFO("portable decoder only");
#endif
    const auto bits_of = [](float f) {
        std::uint32_t b = 0;
        std::memcpy(&b, &f, sizeof(b));
        return b;
    };
    const auto same = [&](std::uint32_t halves, float add_scale, float error_scale) {
        const auto fast = rabitq_cxl::decode_xy16(halves, add_scale, error_scale);
        const auto slow = rabitq_cxl::decode_xy16_portable(halves, add_scale, error_scale);
        INFO("halves " << std::hex << halves << " scales " << add_scale << " " << error_scale);
        REQUIRE(bits_of(fast.add) == bits_of(slow.add));
        REQUIRE(bits_of(fast.error) == bits_of(slow.error));
        // And each is the exact value of its binary16 number times its scale.
        REQUIRE(static_cast<double>(slow.add) ==
                reference_value(static_cast<std::uint16_t>(halves & 0xffffU)) * add_scale);
        REQUIRE(static_cast<double>(slow.error) ==
                reference_value(static_cast<std::uint16_t>(halves >> 16)) * error_scale);
    };
    // The two datasets' scales (DEEP 2^-16 and 2^-20, BIGANN 2^1 and 2^-11), 1 and extremes
    // whose products stay normal floats.
    const std::vector<std::pair<float, float>> scales{
        {0x1p-16F, 0x1p-20F}, {0x1p1F, 0x1p-11F}, {1.0F, 1.0F}, {0x1p-100F, 0x1p100F}
    };
    for (const auto& [add_scale, error_scale] : scales) {
        for (std::uint32_t h = 0; h <= 0xffff; ++h) {
            if (((h >> 10) & 0x1f) == 0x1f) {
                continue;  // infinities and NaNs: never stored as a bound
            }
            same(h | (0x3c00U << 16), add_scale, error_scale);  // every add, error 1
            same(0x3c00U | (h << 16), add_scale, error_scale);  // add 1, every error
        }
    }
    std::mt19937_64 random(16);
    for (int i = 0; i < 200000; ++i) {
        auto halves = static_cast<std::uint32_t>(random());
        if (((halves >> 10) & 0x1f) == 0x1f) {
            halves ^= 0x0400U;
        }
        if (((halves >> 26) & 0x1f) == 0x1f) {
            halves ^= 0x04000000U;
        }
        same(halves, 0x1p1F, 0x1p-11F);
    }
}

TEST_CASE("half_exponent brings the largest magnitude into binary16's range") {
    CHECK(rabitq_cxl::half_exponent(0) == 0);
    std::mt19937_64 random(7);
    std::uniform_real_distribution<double> log2_magnitude(-60, 60);
    for (int i = 0; i < 100000; ++i) {
        const double m = std::exp2(log2_magnitude(random));
        const int e = rabitq_cxl::half_exponent(m);
        REQUIRE(std::ldexp(m, -e) <= rabitq_cxl::kHalfMax);
        REQUIRE(std::ldexp(m, -(e - 1)) > rabitq_cxl::kHalfMax);
    }
    // The two datasets' largest factors (Table 4's runs): DEEP's additive 0.708899, BIGANN's
    // 90237.5.
    CHECK(rabitq_cxl::half_exponent(0.708899) == -16);
    CHECK(rabitq_cxl::half_exponent(90237.5) == 1);
}
