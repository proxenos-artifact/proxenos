#include "rabitq_cxl/numa_buffer.hpp"

#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace rabitq_cxl {
namespace {

constexpr int kMpolBind = 2;  // MPOL_BIND in <linux/mempolicy.h>
// 2^64 over the golden ratio: the step of a Weyl sequence, whose multiples spread evenly.
constexpr std::uint64_t kGoldenStep = 0x9E3779B97F4A7C15ULL;

std::size_t round_up(std::size_t value, std::size_t multiple) {
    return (value + multiple - 1) / multiple * multiple;
}

// a * b / c without overflow, for a result that fits.
std::size_t mul_div(std::size_t a, std::size_t b, std::size_t c) {
    return static_cast<std::size_t>(static_cast<unsigned __int128>(a) * b / c);
}

int chunk_node(const std::vector<int>& nodes, std::size_t chunk) {
    return nodes[chunk % nodes.size()];
}

void bind_range(char* data, std::size_t bytes, int node) {
    constexpr std::size_t kBitsPerWord = sizeof(unsigned long) * CHAR_BIT;
    const auto node_index = static_cast<std::size_t>(node);
    std::vector<unsigned long> mask(node_index / kBitsPerWord + 1, 0);
    mask[node_index / kBitsPerWord] |= 1UL << (node_index % kBitsPerWord);
    // The kernel reads maxnode - 1 bits, hence the + 1.
    const unsigned long max_node = mask.size() * kBitsPerWord + 1;
    if (syscall(SYS_mbind, data, bytes, kMpolBind, mask.data(), max_node, 0) != 0) {
        throw std::system_error(errno, std::generic_category(), "mbind");
    }
}

// Binds each run of chunks that ask for the same node with one mbind call.
void bind_chunks(char* data, std::size_t bytes, const std::vector<int>& nodes) {
    const std::size_t chunks = bytes / kChunkBytes;
    std::size_t first = 0;
    while (first < chunks) {
        const int node = chunk_node(nodes, first);
        std::size_t end = first + 1;
        while (end < chunks && chunk_node(nodes, end) == node) {
            ++end;
        }
        if (node >= 0) {
            bind_range(data + first * kChunkBytes, (end - first) * kChunkBytes, node);
        }
        first = end;
    }
}

// The pages of a buffer of `pages` pages that each position of the node list has, in the
// chunks at that position; 0 for a position whose node is < 0 or that no chunk reaches.
std::vector<std::size_t> position_pages(
    std::size_t pages, std::size_t chunk_pages, const std::vector<int>& nodes
) {
    const std::size_t chunks = (pages + chunk_pages - 1) / chunk_pages;
    const std::size_t period = nodes.size();
    std::vector<std::size_t> counts(period, 0);
    for (std::size_t p = 0; p < std::min(period, chunks); ++p) {
        if (nodes[p] >= 0) {
            // Only the last chunk, at position (chunks - 1) % period, can be short.
            const std::size_t missing =
                (chunks - 1) % period == p ? chunks * chunk_pages - pages : 0;
            counts[p] = (chunks - p + period - 1) / period * chunk_pages - missing;
        }
    }
    return counts;
}

// Splits max_samples over the positions with pages, fewest pages first: each gets its pages
// or an equal share of the samples left, whichever is smaller.
std::vector<std::size_t> position_shares(
    const std::vector<std::size_t>& counts, std::size_t max_samples
) {
    std::vector<std::pair<std::size_t, std::size_t>> order;  // (pages, position)
    for (std::size_t p = 0; p < counts.size(); ++p) {
        if (counts[p] > 0) {
            order.emplace_back(counts[p], p);
        }
    }
    std::sort(order.begin(), order.end());
    std::vector<std::size_t> shares(counts.size(), 0);
    std::size_t left = max_samples;
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        const auto [count, p] = order[rank];
        shares[p] = std::min(count, left / (order.size() - rank));
        left -= shares[p];
    }
    return shares;
}

// Stratum i of `strata` equal strata of `pages` pages: the page at the fraction of the
// stratum that the top 32 bits of `place` give.
std::size_t stratum_page(
    std::size_t pages, std::size_t strata, std::size_t i, std::uint64_t place
) {
    const std::size_t first = mul_div(i, pages, strata);
    const std::size_t width = mul_div(i + 1, pages, strata) - first;
    return first + mul_div(place >> 32, width, std::size_t{1} << 32);
}

}  // namespace

NumaBuffer::NumaBuffer(std::size_t bytes, std::vector<int> nodes, Pages pages)
    : nodes_(std::move(nodes)) {
    if (nodes_.empty()) {
        nodes_ = {-1};
    }
    if (bytes == 0) {
        return;
    }
    if (bytes > std::numeric_limits<std::size_t>::max() - 2 * kChunkBytes) {
        throw std::length_error("NumaBuffer: size too large");
    }
    // Map one extra huge page so that the buffer can start on a 2 MiB boundary.
    const std::size_t payload_bytes = round_up(bytes, kChunkBytes);
    mapping_bytes_ = payload_bytes + kChunkBytes;
    void* mapping = mmap(
        nullptr, mapping_bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (mapping == MAP_FAILED) {
        throw std::system_error(errno, std::generic_category(), "mmap");
    }
    mapping_ = mapping;
    const auto address = reinterpret_cast<std::uintptr_t>(mapping);
    data_ = static_cast<char*>(mapping) + (round_up(address, kChunkBytes) - address);
    size_ = bytes;
    // Best effort either way: huge_page_fraction reports what the kernel granted.
    static_cast<void>(madvise(
        data_, payload_bytes, pages == Pages::kHuge ? MADV_HUGEPAGE : MADV_NOHUGEPAGE
    ));
    try {
        bind_chunks(data_, payload_bytes, nodes_);
    } catch (...) {
        release();
        throw;
    }
}

NumaBuffer::~NumaBuffer() { release(); }

NumaBuffer::NumaBuffer(NumaBuffer&& other) noexcept
    : data_(std::exchange(other.data_, nullptr))
    , size_(std::exchange(other.size_, 0))
    , mapping_(std::exchange(other.mapping_, nullptr))
    , mapping_bytes_(std::exchange(other.mapping_bytes_, 0))
    , nodes_(std::move(other.nodes_)) {}

NumaBuffer& NumaBuffer::operator=(NumaBuffer&& other) noexcept {
    if (this != &other) {
        release();
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
        mapping_ = std::exchange(other.mapping_, nullptr);
        mapping_bytes_ = std::exchange(other.mapping_bytes_, 0);
        nodes_ = std::move(other.nodes_);
    }
    return *this;
}

void NumaBuffer::release() noexcept {
    if (mapping_ != nullptr) {
        munmap(mapping_, mapping_bytes_);
    }
    data_ = nullptr;
    size_ = 0;
    mapping_ = nullptr;
    mapping_bytes_ = 0;
}

std::vector<std::size_t> placement_sample_offsets(
    std::size_t bytes,
    const std::vector<int>& nodes,
    std::size_t page_bytes,
    std::size_t max_samples
) {
    if (page_bytes == 0 || kChunkBytes % page_bytes != 0) {
        throw std::invalid_argument(
            "placement_sample_offsets: page_bytes " + std::to_string(page_bytes) +
            " does not divide 2 MiB"
        );
    }
    const std::size_t chunk_pages = kChunkBytes / page_bytes;
    const std::size_t pages =
        bytes / page_bytes + static_cast<std::size_t>(bytes % page_bytes != 0);
    const auto counts = position_pages(pages, chunk_pages, nodes);
    const auto shares = position_shares(counts, max_samples);
    std::vector<std::size_t> offsets;
    std::uint64_t place = 0;  // a Weyl sequence over all samples
    for (std::size_t p = 0; p < counts.size(); ++p) {
        for (std::size_t i = 0; i < shares[p]; ++i) {
            place += kGoldenStep;
            // The page's number among the position's pages, chunk by chunk.
            const std::size_t own = stratum_page(counts[p], shares[p], i, place);
            const std::size_t chunk = p + own / chunk_pages * nodes.size();
            offsets.push_back((chunk * chunk_pages + own % chunk_pages) * page_bytes);
        }
    }
    std::sort(offsets.begin(), offsets.end());
    return offsets;
}

std::optional<double> PlacementCheck::fraction() const {
    if (sampled == 0) {
        return std::nullopt;
    }
    return static_cast<double>(sampled - misplaced) / static_cast<double>(sampled);
}

PlacementCheck placement_check(const NumaBuffer& buffer) {
    const auto page_bytes = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    const auto offsets = placement_sample_offsets(
        buffer.size(), buffer.nodes(), page_bytes, kMaxPlacementSamples
    );
    std::vector<const void*> addresses;
    addresses.reserve(offsets.size());
    for (const std::size_t offset : offsets) {
        addresses.push_back(buffer.data() + offset);
    }
    // With a null node list, move_pages only reports the node of each page.
    std::vector<int> status(addresses.size(), -1);
    if (!addresses.empty() &&
        syscall(
            SYS_move_pages, 0, addresses.size(), addresses.data(), nullptr, status.data(), 0
        ) != 0) {
        throw std::system_error(errno, std::generic_category(), "move_pages");
    }
    PlacementCheck check;
    check.probed = offsets.size();
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        const int node = chunk_node(buffer.nodes(), offsets[i] / kChunkBytes);
        check.sampled += static_cast<std::size_t>(status[i] >= 0);
        check.misplaced += static_cast<std::size_t>(status[i] >= 0 && status[i] != node);
    }
    return check;
}

std::optional<double> node_fraction(const NumaBuffer& buffer) {
    return placement_check(buffer).fraction();
}

std::optional<double> huge_page_fraction(const NumaBuffer& buffer) {
    std::ifstream smaps("/proc/self/smaps");
    if (buffer.size() == 0 || !smaps) {
        return std::nullopt;
    }
    const auto first = reinterpret_cast<std::uintptr_t>(buffer.data());
    const std::uintptr_t last = first + round_up(buffer.size(), kChunkBytes);
    bool inside = false;  // whether the current mapping lies within the buffer
    std::size_t huge_bytes = 0;
    std::string line;
    while (std::getline(smaps, line)) {
        std::uintptr_t begin = 0;
        std::uintptr_t end = 0;
        std::size_t kib = 0;
        // A mapping starts with its address range; its fields follow, one per line.
        if (std::sscanf(line.c_str(), "%" SCNxPTR "-%" SCNxPTR, &begin, &end) == 2) {
            inside = begin >= first && end <= last;
        } else if (inside &&
                   std::sscanf(line.c_str(), "AnonHugePages: %zu kB", &kib) == 1) {
            huge_bytes += kib << 10;
        }
    }
    return std::min(
        1.0, static_cast<double>(huge_bytes) / static_cast<double>(buffer.size())
    );
}

}  // namespace rabitq_cxl
