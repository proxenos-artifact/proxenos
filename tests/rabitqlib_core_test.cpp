// Checks that RaBitQ-Library's core quantization, fetched by cmake/RaBitQLib.cmake, links
// through rabitq_cxl::rabitq_cxl and works: the squared L2 distance estimated from 8-bit
// codes of a 128-dimensional Gaussian vector must be within 1% of the exact distance.
// The v1 API leaves rotation to the caller; Gaussian data needs none, real data does.
#include <cmath>
#include <cstddef>
#include <memory>
#include <random>
#include <vector>

#include "catch2/catch.hpp"
#include "rabitqlib/core/api.hpp"

namespace {

namespace api = rabitqlib::quant::v1;

constexpr std::size_t kDim = 128;
constexpr std::size_t kTotalBits = 8;  // One sign bit and seven magnitude bits.
// Over seeds 0-49 the largest relative error was 0.12%, while 1-bit codes average 6%: the
// bound leaves a wide margin and still fails for a broken encoder or estimator.
constexpr double kMaxRelativeError = 0.01;

std::vector<float> gaussian(
    std::mt19937& generator, std::normal_distribution<float>& normal
) {
    std::vector<float> values(kDim);
    for (auto& value : values) {
        value = normal(generator);
    }
    return values;
}

double exact_distance(const std::vector<float>& data, const std::vector<float>& query) {
    double exact = 0;
    for (std::size_t i = 0; i < kDim; ++i) {
        const double difference = static_cast<double>(data[i]) - query[i];
        exact += difference * difference;
    }
    return exact;
}

// The squared L2 distance from query to data that the 8-bit code of data estimates.
double estimated_distance(const std::vector<float>& data, const std::vector<float>& query) {
    const api::Parameters parameters{kDim, kTotalBits, rabitqlib::METRIC_L2};
    const auto layout = api::CodeLayout::UnpackedU16;
    const auto sizes = api::requirements(parameters, layout);
    std::vector<std::byte> codes(sizes.code_bytes);
    std::vector<std::byte> scratch(sizes.workspace_bytes + sizes.workspace_alignment - 1);
    void* workspace = scratch.data();
    std::size_t space = scratch.size();
    const void* aligned =
        std::align(sizes.workspace_alignment, sizes.workspace_bytes, workspace, space);
    REQUIRE(aligned != nullptr);  // the encoding workspace fits in the scratch space

    const auto factors = api::encode(
        parameters,
        data.data(),
        nullptr,  // Zero centroid.
        {layout, {codes.data(), codes.size()}, {}},
        {workspace, sizes.workspace_bytes}
    );
    const auto state = api::prepare_query(parameters, query.data(), nullptr);
    return api::compute(state, {layout, {codes.data(), codes.size()}, {}}, factors);
}

}  // namespace

TEST_CASE("8-bit codes estimate the squared L2 distance within 1%") {
    std::mt19937 generator(42);
    std::normal_distribution<float> normal(0.0F, 1.0F);
    const auto data = gaussian(generator, normal);
    const auto query = gaussian(generator, normal);

    const double estimate = estimated_distance(data, query);
    const double exact = exact_distance(data, query);
    const double relative_error = std::fabs(estimate - exact) / exact;
    CAPTURE(estimate, exact);
    CHECK(relative_error <= kMaxRelativeError);  // a NaN estimate fails as well
}
