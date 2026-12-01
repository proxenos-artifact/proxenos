#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>

#include "bench_deployment.hpp"

namespace rabitq_cxl::bench {
namespace {

using NodeBytes = std::map<int, std::uint64_t>;

struct Mapping {
    std::uintptr_t end;
    std::optional<NodeBytes> resident;
};

using Mappings = std::map<std::uintptr_t, Mapping>;

// numa_maps counts pages in units of kernelpagesize_kB, including base pages in a THP.
// Use maps as well so we only attribute whole mappings to their buffer.
Mappings read_mappings() {
    Mappings mappings;
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        std::istringstream fields(line);
        std::uintptr_t start = 0;
        std::uintptr_t end = 0;
        char dash = 0;
        if (fields >> std::hex >> start >> dash >> end && dash == '-' && start < end) {
            mappings.emplace(start, Mapping{end, std::nullopt});
        }
    }
    std::ifstream numa_maps("/proc/self/numa_maps");
    while (std::getline(numa_maps, line)) {
        std::istringstream fields(line);
        std::uintptr_t start = 0;
        fields >> std::hex >> start;
        const auto mapping = mappings.find(start);
        if (mapping == mappings.end()) {
            continue;
        }
        NodeBytes pages;
        std::uint64_t page_bytes = 0;
        for (std::string field; fields >> field;) {
            if (field.compare(0, 18, "kernelpagesize_kB=") == 0) {
                page_bytes = 1024 * std::stoull(field.substr(18));
            } else if (field.size() > 2 && field[0] == 'N' && field[1] >= '0' &&
                       field[1] <= '9') {
                const auto equals = field.find('=');
                if (equals != std::string::npos) {
                    pages[std::stoi(field.substr(1, equals - 1))] =
                        std::stoull(field.substr(equals + 1));
                }
            }
        }
        if (page_bytes != 0 || pages.empty()) {
            for (auto& [node, count] : pages) {
                count *= page_bytes;
            }
            mapping->second.resident = std::move(pages);
        }
    }
    return mappings;
}

void add_bytes(NodeBytes& total, const NodeBytes& bytes) {
    for (const auto& [node, count] : bytes) {
        total[node] += count;
    }
}

std::optional<NodeBytes> resident_bytes(
    const Mappings& mappings, const NumaBuffer* buffer
) {
    NodeBytes bytes;
    if (buffer == nullptr || buffer->size() == 0) {
        return bytes;
    }
    const auto start = reinterpret_cast<std::uintptr_t>(buffer->data());
    const auto size = (buffer->size() + kChunkBytes - 1) / kChunkBytes * kChunkBytes;
    const auto end = start + size;
    auto mapping = mappings.find(start);
    // A gap, a VMA crossing a buffer boundary, or unavailable procfs rows are unknown.
    for (auto address = start; address < end; ++mapping) {
        if (mapping == mappings.end() || mapping->first != address ||
            mapping->second.end > end || !mapping->second.resident) {
            return std::nullopt;
        }
        add_bytes(bytes, *mapping->second.resident);
        address = mapping->second.end;
    }
    return bytes;
}

void print_resident(
    const char* phase,
    const char* buffer,
    std::size_t copy,
    std::size_t logical_bytes,
    const std::optional<NodeBytes>& bytes
) {
    std::printf(
        "resident phase=%s buffer=%s copy=%zu logical_bytes=%zu",
        phase,
        buffer,
        copy,
        logical_bytes
    );
    if (!bytes) {
        std::printf(" resident_bytes=- node_bytes=-\n");
        return;
    }
    std::uint64_t total = 0;
    std::string per_node;
    for (const auto& [node, count] : *bytes) {
        total += count;
        per_node += (per_node.empty() ? "" : ",") + std::to_string(node) + ":" +
                    std::to_string(count);
    }
    std::printf(
        " resident_bytes=%llu node_bytes=%s\n",
        static_cast<unsigned long long>(total),
        per_node.empty() ? "none" : per_node.c_str()
    );
}

}  // namespace

void Deployment::report_residency(const char* phase) const {
    const Mappings mappings = read_mappings();
    std::unordered_set<const NumaBuffer*> reported;
    NodeBytes total;
    std::size_t logical_total = 0;
    bool complete = true;
    for (std::size_t copy = 0; copy < copies_.size(); ++copy) {
        const TieredIvf& index = *copies_[copy];
        const std::pair<const char*, const NumaBuffer*> buffers[] = {
            {"centroids", &index.centroid_buffer()},
            {"batches", &index.batch_buffer()},
            {"ids", &index.id_buffer()},
            {"ex_code", &index.ex_buffer()},
            {"prefix", index.prefix_buffer()},
            {"low", index.low_buffer()},
            {"xy_scale", index.xy_scale_buffer()},
        };
        for (const auto& [name, buffer] : buffers) {
            const std::size_t size = buffer == nullptr ? 0 : buffer->size();
            if (size == 0 ? copy != 0 : !reported.insert(buffer).second) {
                continue;
            }
            const auto bytes = resident_bytes(mappings, buffer);
            print_resident(phase, name, copy, size, bytes);
            logical_total += size;
            if (bytes) {
                add_bytes(total, *bytes);
            } else {
                complete = false;
            }
        }
    }
    print_resident(
        phase,
        "total",
        0,
        logical_total,
        complete ? std::optional<NodeBytes>{total} : std::nullopt
    );
    std::fflush(stdout);
}

}  // namespace rabitq_cxl::bench
