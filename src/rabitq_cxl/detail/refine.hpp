#pragma once

#include <cstddef>
#include <cstdint>

#include "ivf_data.hpp"

namespace rabitq_cxl {

// A point the 1-bit scan admitted for refinement: its lower bound and inner product from
// the FastScan batch, its cluster's centroid correction, and its position in the index.
struct Candidate {
    float lower;
    float ip_x0_qr;
    float g_add;
    std::uint32_t position;
};

// What an extended-code estimate needs besides the code itself.
struct RefineInput {
    const char* ex;
    const float* rotated_query;
    float ip_x0_qr;
    float g_add;
    float kbxsumq;
};

// The single out-of-line estimator of every refinement path, so that all compute the same
// floating-point operations.
float refine_distance(
    const RefineInput& input, ExIpFunc ip_func, std::size_t padded_dim, std::size_t ex_bits
);

}  // namespace rabitq_cxl
