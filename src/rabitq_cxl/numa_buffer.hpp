#pragma once

#include <cstddef>
#include <optional>
#include <vector>

namespace rabitq_cxl {

// Bytes per placement chunk of a NumaBuffer: one transparent huge page.
inline constexpr std::size_t kChunkBytes = std::size_t{2} << 20;

// The pages a NumaBuffer asks the kernel for: transparent huge pages (madvise
// MADV_HUGEPAGE), or base pages only (MADV_NOHUGEPAGE). Both are advice; huge_page_fraction
// tells what the kernel granted.
enum class Pages { kHuge, kSmall };

// Anonymous memory for one data role, placed in 2 MiB chunks: chunk i is bound to NUMA node
// nodes[i % nodes.size()] with mbind(MPOL_BIND) before its first touch, so its pages are
// allocated there or not at all, and a node < 0 leaves the chunk to the process memory
// policy (an empty list is {-1}). {4} puts the whole buffer on node 4, {1, 4, 4, 4} every
// fourth chunk on node 1 and the others on node 4. Transparent huge pages are requested
// unless `pages` is Pages::kSmall.
class NumaBuffer {
   public:
    NumaBuffer() = default;
    NumaBuffer(std::size_t bytes, std::vector<int> nodes, Pages pages = Pages::kHuge);
    ~NumaBuffer();
    NumaBuffer(const NumaBuffer&) = delete;
    NumaBuffer& operator=(const NumaBuffer&) = delete;
    NumaBuffer(NumaBuffer&& other) noexcept;
    NumaBuffer& operator=(NumaBuffer&& other) noexcept;

    [[nodiscard]] char* data() noexcept { return data_; }
    [[nodiscard]] const char* data() const noexcept { return data_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] const std::vector<int>& nodes() const noexcept { return nodes_; }

   private:
    void release() noexcept;

    char* data_ = nullptr;
    std::size_t size_ = 0;
    void* mapping_ = nullptr;
    std::size_t mapping_bytes_ = 0;
    std::vector<int> nodes_{-1};
};

// The most pages of a buffer that placement_check samples.
inline constexpr std::size_t kMaxPlacementSamples = 4096;

// The byte offsets, ascending, of the pages to sample in a buffer of `bytes` bytes that
// NumaBuffer places on `nodes`, for pages of `page_bytes`. Only chunks bound to a node are
// sampled. Every position of the repeated node list that the buffer reaches gets an equal
// share of max_samples, and a position with fewer pages than its share gets all of them and
// leaves the rest to the others: whatever the list's period, every position is sampled if
// max_samples allows one sample each, and a buffer with at most max_samples such pages is
// sampled whole. A position's share cuts its pages, taken chunk by chunk, into equal
// strata, and one page of each is sampled, at a varying place in it, so the samples spread
// over the position's chunks and over the pages within them. Throws std::invalid_argument
// unless page_bytes divides kChunkBytes.
std::vector<std::size_t> placement_sample_offsets(
    std::size_t bytes,
    const std::vector<int>& nodes,
    std::size_t page_bytes,
    std::size_t max_samples
);

// What placement_check found. Of the `probed` pages, those that placement_sample_offsets
// picks, `sampled` were resident (allocated), and `misplaced` of those were not on their
// chunk's node.
struct PlacementCheck {
    std::size_t probed = 0;
    std::size_t sampled = 0;
    std::size_t misplaced = 0;

    // The fraction of sampled pages on their chunk's node; nullopt if none was sampled.
    [[nodiscard]] std::optional<double> fraction() const;
};

// Looks up with move_pages the node of each page of placement_sample_offsets(buffer.size(),
// buffer.nodes(), the system page size, kMaxPlacementSamples). Probes nothing for a buffer
// left to the process memory policy.
PlacementCheck placement_check(const NumaBuffer& buffer);

// placement_check(buffer).fraction().
std::optional<double> node_fraction(const NumaBuffer& buffer);

// The fraction of the buffer's bytes in transparent huge pages: the AnonHugePages of the
// mappings in /proc/self/smaps that lie within its 2 MiB chunks, over its size; nullopt for
// an empty buffer or an unreadable file.
std::optional<double> huge_page_fraction(const NumaBuffer& buffer);

}  // namespace rabitq_cxl
