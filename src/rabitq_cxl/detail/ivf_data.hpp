#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "rabitq_cxl/numa_buffer.hpp"
#include "rabitq_cxl/xy_factors.hpp"
#include "rabitqlib/core/rotator.hpp"

namespace rabitq_cxl {

using ExIpFunc = float (*)(const float*, const std::uint8_t*, std::size_t);

// Where the prefix parts of the point at `position` lie in their buffers when each block of
// 2^bits points is stored in a permuted order (TieredIvf::attach_prefix): its position with
// the low `bits` bits multiplied by an odd constant, a bijection of the block. Points
// scanned one after another then lie far apart within the block, on other pages, so their
// reads form no stream that a hardware prefetcher would extend by lines of other points.
// Positions from `end` on, past the last whole block, keep their place.
inline std::size_t scattered_slot(std::size_t position, std::size_t bits, std::size_t end) {
    if (position >= end) {
        return position;
    }
    const std::size_t mask = (std::size_t{1} << bits) - 1;
    return (position & ~mask) | ((position * 0x9E3779B97F4A7C15ULL) & mask);
}

namespace detail {

// A loaded index. Points are numbered by their position in the file: point p's extended
// code is ex_code(p) and its ID ids[p]; cluster c holds positions first_point[c] onwards.
// Replicas copy this struct: buffers are shared until replicate() swaps in new ones.
struct IvfData {
    std::size_t num_points = 0;
    std::size_t dim = 0;
    std::size_t padded_dim = 0;
    std::size_t num_clusters = 0;
    std::size_t ex_bits = 0;
    std::size_t batch_bytes = 0;  // one FastScan batch of 32 points
    std::size_t ex_bytes = 0;     // one point's extended code and factors
    std::size_t ex_slot = 0;      // from one point's extended code to the next, >= ex_bytes
    bool use_hacc = false;
    ExIpFunc ip_func = nullptr;
    std::shared_ptr<const rabitqlib::Rotator<float>> rotator;
    std::vector<std::size_t> cluster_sizes;
    std::vector<std::size_t> first_batch;         // index of each cluster's first batch
    std::vector<std::size_t> first_point;         // position of each cluster's first point
    std::shared_ptr<const NumaBuffer> centroids;  // rotated, num_clusters x padded_dim
    std::shared_ptr<const NumaBuffer> batches;
    std::shared_ptr<const NumaBuffer> ex_codes;
    std::shared_ptr<const NumaBuffer> ids;
    // The progressive layout (prefix_codes.hpp), when attached: every point's first part
    // and low part, of first_lines and low_line_count lines, and the kernels of their
    // packed codes.
    std::size_t prefix_bits = 0;  // 0: not attached
    std::size_t low_bits = 0;
    std::size_t first_lines = 1;
    std::size_t low_line_count = 1;
    // Where the lines of a part lie: by point, each part's lines one after another (slot
    // bytes = the part's lines x 64, stride 64), or split, line i of every part in a plane
    // of its own (slot bytes 64, stride = a plane), so that no two lines of one part are
    // neighbours that a hardware prefetcher would fetch for each other. Packed low parts
    // (--dense-low) have low slot bytes below 64, so a low code may start inside a line.
    std::size_t first_slot_bytes = 64;
    std::size_t first_stride = 64;
    std::size_t low_slot_bytes = 64;
    std::size_t low_stride = 64;
    ExIpFunc prefix_ip = nullptr;
    ExIpFunc low_ip = nullptr;
    std::shared_ptr<const NumaBuffer> prefix_lines;
    std::shared_ptr<const NumaBuffer> low_lines;
    bool xy_factors = false;
    // With a full low line, adjacent groups of 16 points share one extra cache line.
    std::shared_ptr<const NumaBuffer> xy_scales;
    // x+y16 (xy_factors.hpp): the first lines hold Xy16LineFactors, decoded with these
    // per-index powers of two.
    bool xy16 = false;
    float xy16_add_scale = 1;
    float xy16_error_scale = 1;
    std::shared_ptr<const Xy16Stats> xy16_stats;
    // The order of the parts in both buffers (scattered_slot); end 0: by position.
    std::size_t line_scatter_bits = 0;
    std::size_t line_scatter_end = 0;

    [[nodiscard]] const char* ex_code(std::size_t position) const {
        return ex_codes->data() + position * ex_slot;
    }
    [[nodiscard]] const std::uint32_t* id(std::size_t position) const {
        return reinterpret_cast<const std::uint32_t*>(ids->data()) + position;
    }
    [[nodiscard]] const char* first_batch_of(std::size_t cluster) const {
        return batches->data() + first_batch[cluster] * batch_bytes;
    }
    [[nodiscard]] std::size_t line_slot(std::size_t position) const {
        return scattered_slot(position, line_scatter_bits, line_scatter_end);
    }
    // The first line of the point's first part, and of its low part; line i lies i strides
    // further. A first part is line-aligned; a packed low part may start inside a line.
    [[nodiscard]] const char* prefix_line(std::size_t position) const {
        return prefix_lines->data() + line_slot(position) * first_slot_bytes;
    }
    [[nodiscard]] const char* low_line(std::size_t position) const {
        return low_lines->data() + line_slot(position) * low_slot_bytes;
    }
    [[nodiscard]] const float* centroid(std::size_t cluster) const {
        return reinterpret_cast<const float*>(centroids->data()) + cluster * padded_dim;
    }
};

}  // namespace detail
}  // namespace rabitq_cxl
