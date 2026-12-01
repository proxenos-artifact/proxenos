#pragma once

#include <sched.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "rabitqlib/index/ivf/ivf.hpp"

// What the search tests share: a small synthetic IVF index that RaBitQ-Library builds and
// saves for TieredIvf::load, the CPUs a test may use, and a bitwise comparison of results.

namespace synthetic {

// Normally distributed points and queries, and a clustering of the points: the first
// clusters - 1 points are centroids, the last centroid lies far away and gets no point.
struct Data {
    std::size_t dim = 0;
    std::size_t clusters = 0;
    std::vector<float> points;  // rows of dim floats
    std::vector<float> queries;
    std::vector<float> centroids;
    std::vector<std::uint32_t> assignments;  // each point's nearest centroid
};

inline std::vector<std::uint32_t> nearest_centroids(const Data& data) {
    const std::size_t dim = data.dim;
    std::vector<std::uint32_t> assignments(data.points.size() / dim);
    for (std::size_t i = 0; i < assignments.size(); ++i) {
        float best = std::numeric_limits<float>::max();
        for (std::size_t c = 0; c < data.clusters; ++c) {
            float distance = 0;
            for (std::size_t j = 0; j < dim; ++j) {
                const float difference =
                    data.points[i * dim + j] - data.centroids[c * dim + j];
                distance += difference * difference;
            }
            if (distance < best) {
                best = distance;
                assignments[i] = static_cast<std::uint32_t>(c);
            }
        }
    }
    return assignments;
}

inline Data make_data(
    std::size_t points, std::size_t queries, std::size_t dim, std::size_t clusters
) {
    Data data;
    data.dim = dim;
    data.clusters = clusters;
    std::mt19937 generator(7);
    std::normal_distribution<float> normal(0.0F, 1.0F);
    data.points.resize(points * dim);
    for (auto& value : data.points) {
        value = normal(generator);
    }
    data.queries.resize(queries * dim);
    for (auto& value : data.queries) {
        value = normal(generator);
    }
    const auto seeds = static_cast<std::ptrdiff_t>((clusters - 1) * dim);
    data.centroids.assign(data.points.begin(), data.points.begin() + seeds);
    data.centroids.resize(clusters * dim, 1000.0F);
    data.assignments = nearest_centroids(data);
    return data;
}

// RaBitQ-Library's IVF index of the data with total_bits bits per dimension, saved to a
// temporary file, which the destructor removes.
class Index {
   public:
    Index(const Data& data, std::size_t total_bits)
        : reference_(
              data.points.size() / data.dim,
              data.dim,
              data.clusters,
              total_bits,
              rabitqlib::METRIC_L2,
              rabitqlib::RotatorType::FhtKacRotator,
              rabitqlib::ivf::InitializerType::Flat
          ) {
        reference_.construct(
            data.points.data(), data.centroids.data(), data.assignments.data()
        );
        char path[] = "/tmp/rabitq_cxl_test_XXXXXX";
        const int fd = mkstemp(path);
        if (fd < 0) {
            throw std::runtime_error("mkstemp failed");
        }
        close(fd);
        path_ = path;
        reference_.save(path_.c_str());
    }
    Index(const Index&) = delete;
    Index& operator=(const Index&) = delete;
    Index(Index&&) = delete;
    Index& operator=(Index&&) = delete;
    ~Index() { unlink(path_.c_str()); }

    [[nodiscard]] const rabitqlib::ivf::IVF& reference() const { return reference_; }
    [[nodiscard]] const std::string& path() const { return path_; }

   private:
    rabitqlib::ivf::IVF reference_;
    std::string path_;
};

// CPUs this process may run on.
inline std::vector<int> allowed_cpus() {
    std::vector<int> cpus;
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
            if (CPU_ISSET(cpu, &set)) {
                cpus.push_back(cpu);
            }
        }
    }
    return cpus;
}

// Pins the calling thread to one CPU; returns whether it could.
inline bool pin_current_thread(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof(set), &set) == 0;
}

// The bits of a float, to compare distances bit for bit.
inline std::uint32_t bits(float value) {
    std::uint32_t result = 0;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

// Same IDs, and distances equal bit for bit.
inline bool same_results(
    const std::vector<std::uint32_t>& ids,
    const std::vector<float>& distances,
    const std::vector<std::uint32_t>& expected_ids,
    const std::vector<float>& expected_distances
) {
    if (ids != expected_ids || distances.size() != expected_distances.size()) {
        return false;
    }
    for (std::size_t i = 0; i < distances.size(); ++i) {
        if (bits(distances[i]) != bits(expected_distances[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace synthetic
