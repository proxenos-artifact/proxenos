// cluster_vectors: k-means clustering of base vectors for build_ivf_index. Trains
// RaBitQ-Library's QGKMeans on a uniform random sample, then assigns every vector to its
// nearest centroid exactly, as RaBitQ-Library's final exact assignment does.
//
// Usage: cluster_vectors <base> <rows> <num_clusters> <sample> <centroids.fvecs>
//                        <assignments.ivecs> [threads]
//        cluster_vectors --build-info
// base is .fvecs, .fbin, .u8bin or .i8bin, of which the first `rows` vectors are clustered
// (0: all). `sample` is the number of training vectors (0: all); RaBitQ-Library asks for at
// least 39 per centroid. The sample and the k-means initialization use fixed seeds.
// Progress goes to stderr; the result is one line of key=value fields. Invalid arguments
// exit with status 2. --build-info prints the build info instead.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "build_info.hpp"
#include "rabitqlib/clustering/qgkmeans.hpp"
#include "vecs.hpp"

namespace {

using Clock = std::chrono::steady_clock;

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

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// Writes rows x cols 4-byte values as .fvecs or .ivecs: an int32 dimension before each row.
template <typename T>
void write_vecs(
    const std::string& path, const T* data, std::size_t rows, std::size_t cols
) {
    static_assert(sizeof(T) == 4, "vecs files hold 4-byte values");
    std::ofstream output(path, std::ios::binary);
    if (!output.is_open()) {
        throw std::runtime_error("cannot create " + path);
    }
    const auto dim = static_cast<std::int32_t>(cols);
    for (std::size_t r = 0; r < rows; ++r) {
        output.write(reinterpret_cast<const char*>(&dim), sizeof(dim));
        output.write(
            reinterpret_cast<const char*>(data + r * cols),
            static_cast<std::streamsize>(cols * sizeof(T))
        );
    }
    output.close();
    if (!output) {
        throw std::runtime_error("cannot write " + path);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    std::size_t rows = 0;
    std::size_t num_clusters = 0;
    std::size_t sample = 0;
    std::size_t threads = 0;
    if (argc < 7 || argc > 8 || !parse_size(argv[2], rows) ||
        !parse_size(argv[3], num_clusters) || num_clusters == 0 ||
        !parse_size(argv[4], sample) ||
        (argc == 8 && (!parse_size(argv[7], threads) || threads == 0))) {
        std::fprintf(
            stderr,
            "usage: %s <base> <rows> <num_clusters> <sample> <centroids.fvecs> "
            "<assignments.ivecs> [threads]\n",
            argv[0]
        );
        return 2;
    }
    try {
        auto start = Clock::now();
        std::size_t num_points = 0;
        std::size_t dim = 0;
        const auto base =
            rabitq_cxl::bench::read_matrix<float>(argv[1], rows, num_points, dim);
        if (rows != 0 && num_points < rows) {
            throw std::runtime_error("base has fewer vectors than requested");
        }
        if (sample == 0 || sample > num_points) {
            sample = num_points;
        }
        if (num_clusters > sample) {
            throw std::runtime_error("more clusters than training vectors");
        }
        const double read_seconds = seconds_since(start);
        std::fprintf(stderr, "read %zu vectors of dimension %zu\n", num_points, dim);

        // A uniform sample without replacement, in base order (selection sampling).
        start = Clock::now();
        std::vector<float> training;
        const float* train = base.data();
        if (sample < num_points) {
            training.resize(sample * dim);
            std::mt19937_64 rng(42);
            std::size_t taken = 0;
            for (std::size_t i = 0; i < num_points && taken < sample; ++i) {
                std::uniform_int_distribution<std::size_t> pick(0, num_points - i - 1);
                if (pick(rng) < sample - taken) {
                    std::memcpy(
                        training.data() + taken * dim,
                        base.data() + i * dim,
                        dim * sizeof(float)
                    );
                    ++taken;
                }
            }
            train = training.data();
        }
        rabitqlib::qgkmeans::QGKMeansParameters parameters;
        parameters.num_threads = static_cast<std::uint32_t>(threads);
        rabitqlib::qgkmeans::QGKMeans kmeans(dim, num_clusters, parameters);
        kmeans.train(sample, train);
        const double train_seconds = seconds_since(start);
        std::fprintf(
            stderr,
            "trained %zu centroids on %zu vectors in %zu iterations\n",
            num_clusters,
            sample,
            kmeans.iteration_stats.size()
        );

        start = Clock::now();
        std::vector<rabitqlib::PID> assignments(num_points);
        std::vector<float> distances(num_points);
        rabitqlib::clustering::detail::exact_assign(
            base.data(),
            kmeans.centroids.data(),
            num_points,
            dim,
            num_clusters,
            false,
            static_cast<std::uint32_t>(rabitqlib::resolve_num_threads(threads)),
            assignments.data(),
            distances.data()
        );
        const double assign_seconds = seconds_since(start);

        std::vector<std::size_t> sizes(num_clusters);
        double objective = 0;
        for (std::size_t i = 0; i < num_points; ++i) {
            ++sizes[assignments[i]];
            objective += distances[i];
        }
        write_vecs(argv[5], kmeans.centroids.data(), num_clusters, dim);
        write_vecs(argv[6], assignments.data(), num_points, 1);
        std::printf(
            "points=%zu dim=%zu clusters=%zu sample=%zu iterations=%zu objective=%.6e "
            "empty_clusters=%zu largest_cluster=%zu read_seconds=%.1f train_seconds=%.1f "
            "assign_seconds=%.1f\n",
            num_points,
            dim,
            num_clusters,
            sample,
            kmeans.iteration_stats.size(),
            objective,
            static_cast<std::size_t>(std::count(sizes.begin(), sizes.end(), std::size_t{0})
            ),
            *std::max_element(sizes.begin(), sizes.end()),
            read_seconds,
            train_seconds,
            assign_seconds
        );
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
    return 0;
}
