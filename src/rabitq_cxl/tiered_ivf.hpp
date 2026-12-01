#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "rabitq_cxl/numa_buffer.hpp"
#include "rabitq_cxl/xy_factors.hpp"

namespace rabitq_cxl {

namespace detail {
struct IvfData;
}  // namespace detail

// NUMA node of each data role; -1 keeps the process memory policy (first touch).
struct Placement {
    int hot_node = -1;  // centroids and 1-bit FastScan batches, read for every probed point
    // Extended codes and their factors, read only for refined points: the node of each 2
    // MiB chunk, the list repeated over the buffer (see NumaBuffer), so {1, 4, 4, 4} keeps
    // a quarter of them on node 1 and the rest on node 4.
    std::vector<int> ex_nodes{-1};
    int id_node = -1;  // point IDs, read only for refined points
    // 0 packs the extended codes as the file does; a power of two from 64 to 2 MiB gives
    // each code a slot of its size rounded up to a multiple of it, starting on such a
    // boundary, so that with 128 a code of up to 128 bytes lies within one aligned pair of
    // cache lines, a pair the hardware prefetches together; kExAlignAuto chooses 128 for
    // codes of up to 128 bytes and packs longer ones, whose consecutive lines the hardware
    // prefetchers stream.
    std::size_t ex_align = 0;
    // Omit the original extended codes. Attach a prefix file before a progressive search.
    bool load_ex_codes = true;
};

inline constexpr std::size_t kExAlignAuto = 1;      // see Placement::ex_align
inline constexpr std::size_t kMaxScatterBits = 30;  // see TieredIvf::attach_prefix
inline constexpr std::size_t kLinePairBytes = 128;

// An IVF-RaBitQ index saved by RaBitQ-Library v0.7.0 (format 2, flat routing, L2 metric,
// extended codes), with each data role in its own NUMA-placed buffer. Immutable after
// load; any number of Searchers may use it concurrently.
class TieredIvf {
   public:
    static TieredIvf load(const std::string& path, const Placement& placement);

    // A copy whose hot data and IDs are on the given nodes, for searchers on another
    // socket; the extended codes are shared, not copied.
    [[nodiscard]] TieredIvf replicate(int hot_node, int id_node) const;

    TieredIvf(TieredIvf&& other) noexcept;
    TieredIvf& operator=(TieredIvf&& other) noexcept;
    TieredIvf(const TieredIvf&) = delete;
    TieredIvf& operator=(const TieredIvf&) = delete;
    ~TieredIvf();

    // Attaches the progressive layout of the extended codes (prefix_codes.hpp) for
    // RefineMode::kProgressive: the first parts and the low parts of all points, in
    // buffers of prefix_buffer_bytes(prefix_bits) and low_buffer_bytes(prefix_bits). The
    // split is prefix_shape(padded_dim, ex_bits), one line per part, for prefix_bits 0, and
    // prefix_shape(padded_dim, ex_bits, prefix_bits) otherwise. The other modes keep
    // reading the codes the index was loaded with. The parts are in index order, or with
    // scatter_bits = b > 0 each block of 2^b points in the permuted order of
    // prefix_line_slot(), which keeps points scanned one after another pages apart (at most
    // kMaxScatterBits). With split_lines the buffers hold each part's lines in planes:
    // line i of the part in slot s at (i x (size() + 1) + s) lines (IvfData::first_stride).
    // Throws std::invalid_argument for a split that the code has not, buffers of another
    // size or too many bits.
    void attach_prefix(
        std::shared_ptr<const NumaBuffer> first_parts,
        std::shared_ptr<const NumaBuffer> low_parts,
        std::size_t scatter_bits = 0,
        std::size_t prefix_bits = 0,
        bool split_lines = false,
        bool dense_low = false
    );
    // The same from a prefix file (build_prefix_codes), whose parts are in index order and
    // whose header gives the split, into buffers on the given nodes, in the order that
    // scatter_bits asks for, with the lines split if split_lines. dense_low packs short low
    // codes one after another, without padding each to a line.
    void attach_prefix_file(
        const std::string& path,
        std::vector<int> first_nodes,
        std::vector<int> low_nodes,
        std::size_t scatter_bits = 0,
        bool split_lines = false,
        const std::string& xy_factors = {},
        bool xy_half = false,  // x+y16: the factors in 16 bytes (xy_factors.hpp)
        bool dense_low = false
    );
    // The slot of a point's two parts in the buffers that attach_prefix would take with
    // these scatter_bits: its first part starts at slot * first_lines lines, its low part
    // at slot * low_lines lines.
    [[nodiscard]] std::size_t prefix_line_slot(
        std::size_t position, std::size_t scatter_bits
    ) const;
    // Bytes of the buffers of first parts and of low parts for the split of prefix_bits
    // (as attach_prefix takes it): one part per point and one part of padding.
    [[nodiscard]] std::size_t prefix_buffer_bytes(std::size_t prefix_bits = 0) const;
    [[nodiscard]] std::size_t low_buffer_bytes(
        std::size_t prefix_bits = 0, bool dense_low = false
    ) const;
    // The prefix's extended bits per dimension; 0 without the layout.
    [[nodiscard]] std::size_t prefix_bits() const;
    // The attached buffers; null without the layout.
    [[nodiscard]] const NumaBuffer* prefix_buffer() const;
    [[nodiscard]] const NumaBuffer* low_buffer() const;
    [[nodiscard]] const NumaBuffer* xy_scale_buffer() const;
    // How x+y16 stored the factors; null unless attached with xy_half.
    [[nodiscard]] const Xy16Stats* xy16_stats() const;

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t dimension() const;
    [[nodiscard]] std::size_t num_clusters() const;
    [[nodiscard]] std::size_t total_bits() const;
    // Bytes of one point's extended code and factors, and from one point's to the next.
    [[nodiscard]] std::size_t ex_bytes() const;
    [[nodiscard]] std::size_t ex_slot() const;

    [[nodiscard]] const NumaBuffer& centroid_buffer() const;
    [[nodiscard]] const NumaBuffer& batch_buffer() const;
    // Empty when Placement::load_ex_codes was false.
    [[nodiscard]] const NumaBuffer& ex_buffer() const;
    [[nodiscard]] const NumaBuffer& id_buffer() const;

    // The loaded data, for Searcher and RefineService.
    [[nodiscard]] const detail::IvfData& data() const { return *data_; }

   private:
    explicit TieredIvf(std::unique_ptr<detail::IvfData> data);

    std::unique_ptr<detail::IvfData> data_;
};

}  // namespace rabitq_cxl
