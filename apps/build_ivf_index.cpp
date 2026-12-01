// build_ivf_index: builds a RaBitQ-Library IVF index (format 2, flat routing, L2 metric,
// FHT-Kac rotation) from base vectors and a precomputed clustering, for TieredIvf::load.
//
// Usage: build_ivf_index <base> <centroids.fvecs> <assignments.ivecs> <total_bits>
//                        <output.index> [threads]
//        build_ivf_index --build-info
// base is .fvecs, .fbin, .u8bin or .i8bin. assignments.ivecs holds one cluster number for
// each of the first N base vectors, and the index holds those N vectors, so a clustering of
// a prefix (such as cluster_vectors writes) indexes that prefix. total_bits is 2 to 9 (one
// sign bit plus extended bits). Prints one line of key=value fields; invalid arguments exit
// with status 2. --build-info prints the build info instead.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

#include "build_info.hpp"
#include "rabitqlib/index/ivf/ivf.hpp"
#include "vecs.hpp"

namespace {

// Parses a whole decimal argument, or returns false.
bool parse_size(const char* text, std::size_t& value) {
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 10);
    if (end == text || *end != '\0' || text[0] == '-') {
        return false;
    }
    value = static_cast<std::size_t>(parsed);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    std::size_t total_bits = 0;
    std::size_t threads = 0;
    if (argc < 6 || argc > 7 || !parse_size(argv[4], total_bits) || total_bits < 2 ||
        total_bits > 9 || (argc == 7 && (!parse_size(argv[6], threads) || threads == 0))) {
        std::fprintf(
            stderr,
            "usage: %s <base.fvecs> <centroids.fvecs> <assignments.ivecs> <total_bits 2-9> "
            "<output.index> [threads]\n",
            argv[0]
        );
        return 2;
    }
    try {
        std::size_t num_points = 0;
        std::size_t dim = 0;
        std::size_t num_clusters = 0;
        std::size_t centroid_dim = 0;
        std::size_t assigned = 0;
        std::size_t assignment_dim = 0;
        const auto assignments = rabitq_cxl::bench::read_matrix<std::int32_t>(
            argv[3], 0, assigned, assignment_dim
        );
        const auto base =
            rabitq_cxl::bench::read_matrix<float>(argv[1], assigned, num_points, dim);
        const auto centroids =
            rabitq_cxl::bench::read_matrix<float>(argv[2], 0, num_clusters, centroid_dim);
        if (centroid_dim != dim || assigned != num_points || assignment_dim != 1) {
            throw std::runtime_error("base, centroids and assignments do not match");
        }
        std::vector<rabitqlib::PID> cluster_ids(num_points);
        for (std::size_t i = 0; i < num_points; ++i) {
            if (assignments[i] < 0 ||
                static_cast<std::size_t>(assignments[i]) >= num_clusters) {
                throw std::runtime_error("assignment out of range");
            }
            cluster_ids[i] = static_cast<rabitqlib::PID>(assignments[i]);
        }

        rabitqlib::ivf::IVF index(
            num_points,
            dim,
            num_clusters,
            total_bits,
            rabitqlib::METRIC_L2,
            rabitqlib::RotatorType::FhtKacRotator,
            rabitqlib::ivf::InitializerType::Flat
        );
        const auto start = std::chrono::steady_clock::now();
        if (threads == 0) {
            index.construct(base.data(), centroids.data(), cluster_ids.data());
        } else {
            index.construct(
                base.data(), centroids.data(), cluster_ids.data(), false, threads
            );
        }
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        index.save(argv[5]);
        std::printf(
            "points=%zu dim=%zu clusters=%zu total_bits=%zu construct_seconds=%.1f "
            "output=%s\n",
            num_points,
            dim,
            num_clusters,
            total_bits,
            seconds,
            argv[5]
        );
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
    return 0;
}
