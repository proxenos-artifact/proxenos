// prefix_probe: how many refinements a prefix of the extended code settles.
//
// Usage: prefix_probe --index FILE --base FILE --queries FILE --gt FILE
//                     [--nq 1000] [--k 10,100] [--nprobe 16,32,64,128] [--threads 32]
//                     [--dims D[,D...]]
//                     [--pca-dims D[,D...]] [--pca-sample 200000] [--errors 1]
//
// A micro-experiment for progressive refinement, not a performance measurement. A point's
// total code is, per dimension, a sign bit and ex_bits extended bits: a point u of a
// uniform grid. Its m most significant extended bits name the cell of a coarser grid, so
// they are a (1 + m)-bit code of the same vector with an estimator and an error margin of
// their own (the formulas of RaBitQ-Library's ex_bits_code_with_factor, applied to the
// coarser code). If an index stored the extended bits by significance, a refinement could
// read the first m bit planes, tighten the point's lower bound, and read the rest only if
// the point can still beat the k-th distance.
//
// For each k, nprobe and m = 0 (the blocking search as it is) to ex_bits - 1, the probe
// searches the queries with that rule and prints per query: the points the 1-bit scan
// admits (admitted), those the prefix does not settle and whose full estimate is computed
// (full), those of the full estimates that enter the result (useful), recall@k, and the
// queries whose result IDs differ from m = 0 (changed). The prefix factors need each
// point's residual, which the index does not keep: the probe reads the point's vector from
// the base file, rotates it and subtracts the rotated centroid. As a check it recomputes
// every full estimate from the unpacked code the same way and prints its relative
// difference from the index's own estimate: the mean, the largest, and the points beyond
// 1e-3 and 1e-2.
//
// --dims adds a control per D: the same rule with a prefix by dimension instead of by bit
// significance, the full extended code of the point's first D dimensions and only the sign
// bit of the others (lines with dims=D in place of planes=m). The code that this prefix
// names takes the known coordinates as they are and gives every other one its sign times
// one magnitude per point, the one that aligns the code best with the point's residual
// (which an index would have to store with the prefix's factors), so the control's error
// margin is the smallest that such a prefix can have under the same estimator.
//
// --pca-dims adds, per D, a second control by dimension: the residual's first D coordinates
// in the basis of the residuals' principal components (computed from --pca-sample points
// spread over the index), kept exactly, and the norm of the rest; the bound is the partial
// distance over those D coordinates plus the squared difference of the remaining norms, a
// strict lower bound (lines with pca=D). D = 11 is what 48 bytes of float32 and a norm
// hold; larger D give the control more than a line can hold.
//
// --errors 1 prints, per number of planes m, the error of the m-plane prefix's estimate of
// the squared distance against the exact one over the admitted points, with the prefix's
// own factors and with the full code's factors applied to the prefix (the low bits replaced
// by the middle of their range), as SAQ's progressive estimator does.
//
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "bench_options.hpp"
#include "bench_report.hpp"
#include "rabitq_cxl/detail/ivf_data.hpp"
#include "rabitq_cxl/detail/refine.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"
#include "rabitqlib/core/metric.hpp"
#include "rabitqlib/core/pack_excode.hpp"
#include "rabitqlib/core/types.hpp"
#include "rabitqlib/fastscan/estimator.hpp"
#include "rabitqlib/fastscan/pack_codes.hpp"
#include "rabitqlib/fastscan/query.hpp"
#include "rabitqlib/index/detail/buffer.hpp"
#include "rabitqlib/index/types.hpp"
#include "rabitqlib/utils/space.hpp"
#include "vecs.hpp"

namespace {

using rabitq_cxl::detail::IvfData;

constexpr std::size_t kBatchSize = rabitqlib::fastscan::kBatchSize;
constexpr std::size_t kMaxPlanes = 8;
constexpr std::size_t kMaxDims = 4;  // --dims entries
constexpr double kEpsilon = 1.9;     // RaBitQ-Library's kConstEpsilon

// A big-ann-benchmarks base file (.fbin, .u8bin or .i8bin), mapped; rows are read as float.
class Base {
   public:
    explicit Base(const std::string& path) {
        const std::string ext = path.substr(path.rfind('.') + 1);
        if (ext == "fbin") {
            width_ = 4;
        } else if (ext == "u8bin" || ext == "i8bin") {
            width_ = 1;
            is_signed_ = ext == "i8bin";
        } else {
            throw std::runtime_error("base file must be .fbin, .u8bin or .i8bin");
        }
        const int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0) {
            throw std::runtime_error("cannot open " + path);
        }
        struct stat st{};
        fstat(fd, &st);
        bytes_ = static_cast<std::size_t>(st.st_size);
        map_ =
            static_cast<const char*>(mmap(nullptr, bytes_, PROT_READ, MAP_SHARED, fd, 0));
        close(fd);
        if (map_ == MAP_FAILED) {
            throw std::runtime_error("cannot map " + path);
        }
        std::uint32_t header[2];
        std::memcpy(header, map_, sizeof(header));
        rows_ = header[0];
        dim_ = header[1];
    }
    Base(const Base&) = delete;
    Base& operator=(const Base&) = delete;
    ~Base() { munmap(const_cast<char*>(map_), bytes_); }

    [[nodiscard]] std::size_t dim() const { return dim_; }

    void row(std::size_t id, float* out) const {
        if (id >= rows_) {
            throw std::runtime_error("ID beyond the base file");
        }
        const char* p = map_ + 8 + id * dim_ * width_;
        if (width_ == 4) {
            std::memcpy(out, p, dim_ * sizeof(float));
        } else if (is_signed_) {
            for (std::size_t i = 0; i < dim_; ++i) {
                out[i] = static_cast<float>(static_cast<std::int8_t>(p[i]));
            }
        } else {
            for (std::size_t i = 0; i < dim_; ++i) {
                out[i] = static_cast<float>(static_cast<std::uint8_t>(p[i]));
            }
        }
    }

   private:
    const char* map_ = nullptr;
    std::size_t bytes_ = 0;
    std::size_t rows_ = 0;
    std::size_t dim_ = 0;
    std::size_t width_ = 4;
    bool is_signed_ = false;
};

// A point's estimate and error margin from its sign bit and m extended bit planes, for
// m = 1 to ex_bits (index m - 1); m = ex_bits is the full code.
struct PrefixInfo {
    std::array<float, kMaxPlanes> estimate{};
    std::array<float, kMaxPlanes> margin{};
    // The same from the full code of the first --dims dimensions and the other signs.
    std::array<float, kMaxDims> dim_estimate{};
    std::array<float, kMaxDims> dim_margin{};
    std::array<float, kMaxDims> pca_bound{};  // --pca-dims
};

// Error sums of --errors, per number of planes (index m - 1).
struct ErrorSums {
    std::array<double, kMaxPlanes> own_abs{};
    std::array<double, kMaxPlanes> own_sq{};
    std::array<double, kMaxPlanes> reused_abs{};
    std::array<double, kMaxPlanes> reused_sq{};
    std::uint64_t points = 0;
};

// What one search rule did, summed over the queries.
struct Counts {
    std::uint64_t admitted = 0;
    std::uint64_t full = 0;
    std::uint64_t useful = 0;
};

// Per-thread search state.
struct State {
    explicit State(const IvfData& data, std::size_t base_dim)
        : index(&data)
        , rotated_query(data.padded_dim)
        , centroid_dist(data.num_clusters)
        , lut_scratch(4 * data.padded_dim)
        , lut_u16_scratch(4 * data.padded_dim)
        , raw(base_dim)
        , rotated(data.padded_dim)
        , residual(data.padded_dim)
        , ex(data.padded_dim) {}

    const IvfData* index;
    std::vector<float> rotated_query;
    std::vector<rabitqlib::AnnCandidate<float>> centroid_dist;
    std::vector<float> lut_scratch;
    std::vector<std::uint16_t> lut_u16_scratch;
    rabitqlib::SplitBatchQuery<float> query;
    rabitqlib::buffer::SearchBuffer<float> knns;
    std::vector<float> raw;
    std::vector<float> rotated;
    std::vector<float> residual;
    std::vector<std::uint8_t> ex;
    std::vector<std::size_t> dims;             // --dims
    std::vector<std::size_t> pca_dims;         // --pca-dims
    const std::vector<double>* pca = nullptr;  // components, one row of dim each
    bool errors = false;                       // --errors
    ErrorSums error_sums;
    std::unordered_map<std::uint32_t, PrefixInfo> memo;  // of the current query
    double check_sum = 0;
    double check_max = 0;
    std::uint64_t checked = 0;
    std::uint64_t check_above_1e3 = 0;  // points whose difference exceeds 1e-3
    std::uint64_t check_above_1e2 = 0;
};

// The prefix estimates of the point at `position` in `cluster`, from its vector.
PrefixInfo prefix_info(
    State& s, const Base& base, std::size_t cluster, std::uint32_t position, float g_add
) {
    const IvfData& index = *s.index;
    const std::size_t dim = index.padded_dim;
    const std::size_t ex_bits = index.ex_bits;
    base.row(*index.id(position), s.raw.data());
    index.rotator->rotate(s.raw.data(), s.rotated.data());
    const float* centroid = index.centroid(cluster);
    double l2_sqr = 0;
    for (std::size_t i = 0; i < dim; ++i) {
        s.residual[i] = s.rotated[i] - centroid[i];
        l2_sqr += static_cast<double>(s.residual[i]) * s.residual[i];
    }
    rabitqlib::quant::rabitq_impl::ex_bits::unpacking_rabitqplus_code(
        reinterpret_cast<const std::uint8_t*>(index.ex_code(position)),
        s.ex.data(),
        dim,
        ex_bits
    );
    PrefixInfo info;
    const double query_norm = std::sqrt(static_cast<double>(g_add));
    for (std::size_t m = 1; m <= ex_bits; ++m) {
        const std::size_t shift = ex_bits - m;
        const double cb = -(static_cast<double>(1U << m) - 0.5);
        double ip_resi = 0;   // <residual, xu>
        double ip_cent = 0;   // <centroid, xu>
        double ip_query = 0;  // <rotated query, xu>
        double norm_sqr = 0;  // ||xu||^2
        for (std::size_t i = 0; i < dim; ++i) {
            const unsigned total =
                s.ex[i] + (static_cast<unsigned>(s.residual[i] > 0) << ex_bits);
            const double xu = static_cast<double>(total >> shift) + cb;
            ip_resi += xu * s.residual[i];
            ip_cent += xu * centroid[i];
            ip_query += xu * s.rotated_query[i];
            norm_sqr += xu * xu;
        }
        if (l2_sqr == 0 || ip_resi <= 0) {
            info.estimate[m - 1] = g_add;
            info.margin[m - 1] = 0;
            continue;
        }
        // ||r||^2 + ||q - c||^2 - 2 <r, q - c>, with <r, q - c> estimated as
        // <xu, q - c> ||r||^2 / <xu, r>.
        info.estimate[m - 1] = static_cast<float>(
            l2_sqr + g_add - (2 * l2_sqr * (ip_query - ip_cent) / ip_resi)
        );
        const double normalized =
            ((l2_sqr * norm_sqr / (ip_resi * ip_resi)) - 1) / static_cast<double>(dim - 1);
        info.margin[m - 1] = static_cast<float>(
            2 * kEpsilon * std::sqrt(l2_sqr) * query_norm *
            std::sqrt(std::max(normalized, 0.0))
        );
    }
    // The control: the full code of the first `known` dimensions, the sign of the others.
    const double cb = -(static_cast<double>(1U << ex_bits) - 0.5);
    if (s.errors && l2_sqr > 0) {
        double exact = 0;
        double ip_resi_full = 0;
        for (std::size_t i = 0; i < dim; ++i) {
            const double qc = static_cast<double>(s.rotated_query[i]) - centroid[i];
            exact += (qc - s.residual[i]) * (qc - s.residual[i]);
            const unsigned total =
                s.ex[i] + (static_cast<unsigned>(s.residual[i] > 0) << ex_bits);
            ip_resi_full += (static_cast<double>(total) + cb) * s.residual[i];
        }
        // Errors relative to ||r||^2 + ||q - c||^2, the scale of the squared distance: an
        // exact distance near 0 (a query on a data point) would blow up a plain ratio.
        const double scale = l2_sqr + static_cast<double>(g_add);
        if (scale > 0 && ip_resi_full > 0) {
            for (std::size_t m = 1; m < ex_bits; ++m) {
                const std::size_t shift = ex_bits - m;
                const double middle = (static_cast<double>(1U << shift) - 1) / 2;
                double ip_query = 0;
                double ip_cent = 0;
                for (std::size_t i = 0; i < dim; ++i) {
                    const unsigned total =
                        s.ex[i] + (static_cast<unsigned>(s.residual[i] > 0) << ex_bits);
                    const double xu =
                        static_cast<double>((total >> shift) << shift) + middle + cb;
                    ip_query += xu * s.rotated_query[i];
                    ip_cent += xu * centroid[i];
                }
                const double reused =
                    l2_sqr + g_add - (2 * l2_sqr * (ip_query - ip_cent) / ip_resi_full);
                const double own_error = (info.estimate[m - 1] - exact) / scale;
                const double reused_error = (reused - exact) / scale;
                s.error_sums.own_abs[m - 1] += std::abs(own_error);
                s.error_sums.own_sq[m - 1] += own_error * own_error;
                s.error_sums.reused_abs[m - 1] += std::abs(reused_error);
                s.error_sums.reused_sq[m - 1] += reused_error * reused_error;
            }
            ++s.error_sums.points;
        }
    }
    if (s.pca != nullptr && !s.pca_dims.empty()) {
        std::vector<double> qp(dim);
        std::vector<double> rp(dim);
        for (std::size_t j = 0; j < dim; ++j) {
            const double* component = s.pca->data() + (j * dim);
            double q = 0;
            double r = 0;
            for (std::size_t i = 0; i < dim; ++i) {
                q += component[i] * (static_cast<double>(s.rotated_query[i]) - centroid[i]);
                r += component[i] * s.residual[i];
            }
            qp[j] = q;
            rp[j] = r;
        }
        double q_total = 0;
        double r_total = 0;
        for (std::size_t j = 0; j < dim; ++j) {
            q_total += qp[j] * qp[j];
            r_total += rp[j] * rp[j];
        }
        for (std::size_t d = 0; d < s.pca_dims.size(); ++d) {
            const std::size_t known = std::min(s.pca_dims[d], dim);
            double partial = 0;
            double q_known = 0;
            double r_known = 0;
            for (std::size_t j = 0; j < known; ++j) {
                partial += (qp[j] - rp[j]) * (qp[j] - rp[j]);
                q_known += qp[j] * qp[j];
                r_known += rp[j] * rp[j];
            }
            const double gap = std::sqrt(std::max(q_total - q_known, 0.0)) -
                               std::sqrt(std::max(r_total - r_known, 0.0));
            info.pca_bound[d] = static_cast<float>(partial + (gap * gap));
        }
    }
    for (std::size_t d = 0; d < s.dims.size(); ++d) {
        const std::size_t known = std::min(s.dims[d], dim);
        const auto full_coordinate = [&](std::size_t i) {
            return static_cast<double>(
                       s.ex[i] + (static_cast<unsigned>(s.residual[i] > 0) << ex_bits)
                   ) +
                   cb;
        };
        // The magnitude c of the unknown coordinates that maximizes the code's cosine with
        // the residual, (A + c S)^2 / (N + c^2 n): c = S N / (A n).
        double known_resi = 0;  // A: <residual, xu> over the known dimensions
        double known_norm = 0;  // N: ||xu||^2 over them
        double rest_abs = 0;    // S: sum of |residual| over the others
        for (std::size_t i = 0; i < dim; ++i) {
            if (i < known) {
                const double xu = full_coordinate(i);
                known_resi += xu * s.residual[i];
                known_norm += xu * xu;
            } else {
                rest_abs += std::abs(s.residual[i]);
            }
        }
        const double magnitude =
            known < dim && known_resi > 0
                ? rest_abs * known_norm / (known_resi * static_cast<double>(dim - known))
                : 0.0;
        double ip_resi = 0;
        double ip_cent = 0;
        double ip_query = 0;
        double norm_sqr = 0;
        for (std::size_t i = 0; i < dim; ++i) {
            const double xu = i < known ? full_coordinate(i)
                                        : (s.residual[i] > 0 ? magnitude : -magnitude);
            ip_resi += xu * s.residual[i];
            ip_cent += xu * centroid[i];
            ip_query += xu * s.rotated_query[i];
            norm_sqr += xu * xu;
        }
        if (l2_sqr == 0 || ip_resi <= 0) {
            info.dim_estimate[d] = g_add;
            info.dim_margin[d] = 0;
            continue;
        }
        info.dim_estimate[d] = static_cast<float>(
            l2_sqr + g_add - (2 * l2_sqr * (ip_query - ip_cent) / ip_resi)
        );
        const double normalized =
            ((l2_sqr * norm_sqr / (ip_resi * ip_resi)) - 1) / static_cast<double>(dim - 1);
        info.dim_margin[d] = static_cast<float>(
            2 * kEpsilon * std::sqrt(l2_sqr) * query_norm *
            std::sqrt(std::max(normalized, 0.0))
        );
    }
    return info;
}

// The principal components of the residuals (rotated vector minus rotated centroid) of
// `sample` points spread over the index, from their second moment, by Jacobi rotations; one
// component of padded_dim values a row, largest eigenvalue first.
std::vector<double> principal_components(
    const IvfData& index, const Base& base, std::size_t sample
) {
    const std::size_t dim = index.padded_dim;
    std::vector<double> a(dim * dim, 0.0);
    std::vector<float> raw(index.dim);
    std::vector<float> rotated(dim);
    sample = std::min(sample, index.num_points);
    for (std::size_t i = 0; i < sample; ++i) {
        const std::size_t p = i * index.num_points / sample;
        const auto next =
            std::upper_bound(index.first_point.begin(), index.first_point.end(), p);
        const auto cluster = static_cast<std::size_t>(next - index.first_point.begin()) - 1;
        base.row(*index.id(p), raw.data());
        index.rotator->rotate(raw.data(), rotated.data());
        const float* centroid = index.centroid(cluster);
        for (std::size_t r = 0; r < dim; ++r) {
            const double x = static_cast<double>(rotated[r]) - centroid[r];
            for (std::size_t c = 0; c < dim; ++c) {
                a[r * dim + c] += x * (static_cast<double>(rotated[c]) - centroid[c]);
            }
        }
    }
    std::vector<double> v(dim * dim, 0.0);
    for (std::size_t i = 0; i < dim; ++i) {
        v[i * dim + i] = 1.0;
    }
    for (int sweep = 0; sweep < 60; ++sweep) {
        double off = 0;
        double diag = 0;
        for (std::size_t p = 0; p < dim; ++p) {
            diag += a[p * dim + p] * a[p * dim + p];
            for (std::size_t q = p + 1; q < dim; ++q) {
                off += a[p * dim + q] * a[p * dim + q];
            }
        }
        if (off <= 1e-24 * diag) {
            break;
        }
        for (std::size_t p = 0; p < dim; ++p) {
            for (std::size_t q = p + 1; q < dim; ++q) {
                const double apq = a[p * dim + q];
                if (std::abs(apq) < 1e-300) {
                    continue;
                }
                const double theta = (a[q * dim + q] - a[p * dim + p]) / (2 * apq);
                const double t = (theta >= 0 ? 1.0 : -1.0) /
                                 (std::abs(theta) + std::sqrt(theta * theta + 1));
                const double c = 1 / std::sqrt(t * t + 1);
                const double sn = t * c;
                for (std::size_t k = 0; k < dim; ++k) {  // columns p and q
                    const double akp = a[k * dim + p];
                    const double akq = a[k * dim + q];
                    a[k * dim + p] = c * akp - sn * akq;
                    a[k * dim + q] = sn * akp + c * akq;
                }
                for (std::size_t k = 0; k < dim; ++k) {  // rows p and q
                    const double apk = a[p * dim + k];
                    const double aqk = a[q * dim + k];
                    a[p * dim + k] = c * apk - sn * aqk;
                    a[q * dim + k] = sn * apk + c * aqk;
                }
                for (std::size_t k = 0; k < dim; ++k) {
                    const double vkp = v[k * dim + p];
                    const double vkq = v[k * dim + q];
                    v[k * dim + p] = c * vkp - sn * vkq;
                    v[k * dim + q] = sn * vkp + c * vkq;
                }
            }
        }
    }
    std::vector<std::size_t> order(dim);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
        return a[x * dim + x] > a[y * dim + y];
    });
    std::vector<double> components(dim * dim);
    for (std::size_t j = 0; j < dim; ++j) {
        for (std::size_t i = 0; i < dim; ++i) {
            components[j * dim + i] = v[i * dim + order[j]];
        }
    }
    double total = 0;
    for (std::size_t i = 0; i < dim; ++i) {
        total += a[i * dim + i];
    }
    double running = 0;
    std::printf("pca sample=%zu energy of the first components:", sample);
    for (std::size_t j = 0; j < dim; ++j) {
        running += a[order[j] * dim + order[j]];
        if (j + 1 == 11 || j + 1 == 24 || j + 1 == 54 || j + 1 == dim / 2) {
            std::printf(" %zu:%.3f", j + 1, running / total);
        }
    }
    std::printf("\n");
    return components;
}

void order_clusters(State& s, const float* query, std::size_t nprobe) {
    const IvfData& index = *s.index;
    index.rotator->rotate(query, s.rotated_query.data());
    for (std::size_t c = 0; c < index.num_clusters; ++c) {
        s.centroid_dist[c].id = static_cast<rabitqlib::PID>(c);
        s.centroid_dist[c].distance = std::sqrt(rabitqlib::euclidean_sqr(
            s.rotated_query.data(), index.centroid(c), index.padded_dim
        ));
    }
    std::partial_sort(
        s.centroid_dist.begin(),
        s.centroid_dist.begin() + static_cast<std::ptrdiff_t>(nprobe),
        s.centroid_dist.end()
    );
}

// One query under the rule of `planes` (0: the blocking search; from ex_bits on: the
// control of --dims entry planes - ex_bits, then the --pca-dims entries). The clusters are
// ordered.
void search(
    State& s,
    const Base& base,
    std::size_t k,
    std::size_t nprobe,
    std::size_t planes,
    Counts& counts,
    std::uint32_t* ids
) {
    const IvfData& index = *s.index;
    s.knns = rabitqlib::buffer::SearchBuffer<float>(k);
    s.query.reset(
        s.rotated_query.data(),
        index.padded_dim,
        index.ex_bits,
        s.lut_scratch.data(),
        index.use_hacc ? s.lut_u16_scratch.data() : nullptr,
        rabitqlib::METRIC_L2,
        index.use_hacc
    );
    const float kbxsumq = s.query.kbxsumq();
    std::array<float, kBatchSize> estimate{};
    std::array<float, kBatchSize> lower{};
    std::array<float, kBatchSize> ip_x0_qr{};
    for (std::size_t probe = 0; probe < nprobe; ++probe) {
        const std::size_t cluster = s.centroid_dist[probe].id;
        s.query.set_g_add(s.centroid_dist[probe].distance);
        const float g_add = s.query.g_add();
        const std::size_t num = index.cluster_sizes[cluster];
        const char* batch = index.first_batch_of(cluster);
        for (std::size_t first = 0; first < num; first += kBatchSize) {
            const std::size_t count = std::min(kBatchSize, num - first);
            rabitqlib::split_batch_estdist(
                batch,
                s.query,
                index.padded_dim,
                estimate.data(),
                lower.data(),
                ip_x0_qr.data(),
                index.use_hacc
            );
            float distk = s.knns.top_dist();
            for (std::size_t lane = 0; lane < count; ++lane) {
                if (!(lower[lane] < distk)) {
                    continue;
                }
                ++counts.admitted;
                const auto position =
                    static_cast<std::uint32_t>(index.first_point[cluster] + first + lane);
                const float full = rabitq_cxl::refine_distance(
                    {index.ex_code(position),
                     s.rotated_query.data(),
                     ip_x0_qr[lane],
                     g_add,
                     kbxsumq},
                    index.ip_func,
                    index.padded_dim,
                    index.ex_bits
                );
                auto found = s.memo.find(position);
                if (found == s.memo.end()) {
                    found = s.memo
                                .emplace(
                                    position, prefix_info(s, base, cluster, position, g_add)
                                )
                                .first;
                    const double mine = found->second.estimate[index.ex_bits - 1];
                    const double difference =
                        std::abs(mine - full) / std::max(std::abs(full), 1e-30F);
                    s.check_sum += difference;
                    s.check_max = std::max(s.check_max, difference);
                    ++s.checked;
                    s.check_above_1e3 += static_cast<std::uint64_t>(difference > 1e-3);
                    s.check_above_1e2 += static_cast<std::uint64_t>(difference > 1e-2);
                }
                if (planes >= index.ex_bits + s.dims.size()) {
                    const std::size_t d = planes - index.ex_bits - s.dims.size();
                    if (found->second.pca_bound[d] >= distk) {
                        continue;  // settled by the principal-component prefix
                    }
                } else if (planes >= index.ex_bits) {
                    const PrefixInfo& info = found->second;
                    const std::size_t d = planes - index.ex_bits;
                    if (info.dim_estimate[d] - info.dim_margin[d] >= distk) {
                        continue;  // settled by the dimension prefix
                    }
                } else if (planes > 0) {
                    const PrefixInfo& info = found->second;
                    if (info.estimate[planes - 1] - info.margin[planes - 1] >= distk) {
                        continue;  // settled by the prefix
                    }
                }
                ++counts.full;
                counts.useful += static_cast<std::uint64_t>(full < distk);
                s.knns.insert(*index.id(position), full);
                distk = s.knns.top_dist();
            }
            batch += index.batch_bytes;
        }
    }
    const std::size_t found = s.knns.size();
    std::vector<float> distances(k);
    s.knns.copy_results(ids, distances.data());
    std::fill(ids + found, ids + k, rabitqlib::kPidMax);
}

std::vector<std::size_t> sizes(const std::string& text) {
    std::vector<std::size_t> values;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = std::min(text.find(',', begin), text.size());
        values.push_back(static_cast<std::size_t>(
            rabitq_cxl::bench::parse_integer(text.substr(begin, end - begin), 1, 1 << 20)
        ));
        begin = end + 1;
    }
    return values;
}

int run(int argc, char** argv) {
    std::map<std::string, std::string> options{
        {"--nq", "1000"},
        {"--k", "10,100"},
        {"--nprobe", "16,32,64,128"},
        {"--threads", "32"}
    };
    const std::set<std::string> known{
        "--index", "--base", "--queries", "--gt", "--nq", "--k", "--nprobe", "--threads",
        "--dims", "--pca-dims", "--pca-sample", "--errors"
    };
    for (int i = 1; i < argc; i += 2) {
        if (known.count(argv[i]) == 0 || i + 1 == argc) {
            std::fprintf(stderr, "error: unknown option or missing value: %s\n", argv[i]);
            return 2;
        }
        options[argv[i]] = argv[i + 1];
    }
    for (const char* required : {"--index", "--base", "--queries", "--gt"}) {
        if (options.count(required) == 0) {
            std::fprintf(stderr, "error: %s is required\n", required);
            return 2;
        }
    }
    const std::size_t threads = sizes(options["--threads"]).front();
    std::size_t nq = 0;
    std::size_t dim = 0;
    std::size_t gt_rows = 0;
    std::size_t gt_dim = 0;
    const auto queries = rabitq_cxl::bench::read_matrix<float>(
        options["--queries"], sizes(options["--nq"]).front(), nq, dim
    );
    const auto gt =
        rabitq_cxl::bench::read_matrix<std::int32_t>(options["--gt"], nq, gt_rows, gt_dim);
    const Base base(options["--base"]);
    const auto index =
        rabitq_cxl::TieredIvf::load(options["--index"], rabitq_cxl::Placement{});
    const IvfData& data = index.data();
    if (data.dim != dim || base.dim() != dim || data.ex_bits == 0 ||
        data.ex_bits > kMaxPlanes) {
        throw std::runtime_error("index, base and queries do not fit together");
    }
    std::printf(
        "index=%s points=%zu dim=%zu padded_dim=%zu clusters=%zu ex_bits=%zu ex_bytes=%zu "
        "nq=%zu\n",
        options["--index"].c_str(),
        data.num_points,
        data.dim,
        data.padded_dim,
        data.num_clusters,
        data.ex_bits,
        data.ex_bytes,
        nq
    );
    std::vector<std::size_t> dims;
    if (options.count("--dims") != 0) {
        dims = sizes(options["--dims"]);
        if (dims.size() > kMaxDims) {
            throw std::runtime_error("--dims takes at most 4 entries");
        }
    }
    std::vector<std::size_t> pca_dims;
    std::vector<double> pca;
    if (options.count("--pca-dims") != 0) {
        pca_dims = sizes(options["--pca-dims"]);
        if (pca_dims.size() > kMaxDims) {
            throw std::runtime_error("--pca-dims takes at most 4 entries");
        }
        const std::size_t sample = options.count("--pca-sample") != 0
                                       ? sizes(options["--pca-sample"]).front()
                                       : 200000;
        pca = principal_components(data, base, sample);
    }
    const bool errors = options.count("--errors") != 0 && options["--errors"] == "1";
    const std::size_t rules = data.ex_bits + dims.size() + pca_dims.size();
    std::vector<State> states;
    states.reserve(threads);
    for (std::size_t t = 0; t < threads; ++t) {
        states.emplace_back(data, base.dim());
        states.back().dims = dims;
        states.back().pca_dims = pca_dims;
        states.back().pca = pca.empty() ? nullptr : &pca;
        states.back().errors = errors;
    }
    for (const std::size_t k : sizes(options["--k"])) {
        if (gt_dim < k) {
            throw std::runtime_error("--k exceeds the neighbors per ground-truth row");
        }
        for (const std::size_t nprobe_wanted : sizes(options["--nprobe"])) {
            const std::size_t nprobe = std::min(nprobe_wanted, data.num_clusters);
            // ids[planes][q * k]; planes 0 is the blocking search.
            std::vector<std::vector<std::uint32_t>> ids(
                rules, std::vector<std::uint32_t>(nq * k)
            );
            std::vector<std::vector<Counts>> counts(threads, std::vector<Counts>(rules));
            std::atomic<std::size_t> next{0};
            std::vector<std::thread> pool;
            for (std::size_t t = 0; t < threads; ++t) {
                pool.emplace_back([&, t] {
                    State& s = states[t];
                    for (std::size_t q = next.fetch_add(1); q < nq; q = next.fetch_add(1)) {
                        order_clusters(s, queries.data() + q * dim, nprobe);
                        s.memo.clear();
                        for (std::size_t planes = 0; planes < rules; ++planes) {
                            search(
                                s,
                                base,
                                k,
                                nprobe,
                                planes,
                                counts[t][planes],
                                &ids[planes][q * k]
                            );
                        }
                    }
                });
            }
            for (auto& thread : pool) {
                thread.join();
            }
            for (std::size_t planes = 0; planes < rules; ++planes) {
                Counts total;
                for (std::size_t t = 0; t < threads; ++t) {
                    total.admitted += counts[t][planes].admitted;
                    total.full += counts[t][planes].full;
                    total.useful += counts[t][planes].useful;
                }
                const auto per_query = [nq](std::uint64_t n) {
                    return static_cast<double>(n) / static_cast<double>(nq);
                };
                const bool by_pca = planes >= data.ex_bits + dims.size();
                const bool by_dims = !by_pca && planes >= data.ex_bits;
                std::printf(
                    "k=%zu nprobe=%zu %s=%zu admitted=%.2f full=%.2f useful=%.2f "
                    "full_share=%.4f recall=%.4f changed=%zu\n",
                    k,
                    nprobe,
                    by_pca    ? "pca"
                    : by_dims ? "dims"
                              : "planes",
                    by_pca    ? pca_dims[planes - data.ex_bits - dims.size()]
                    : by_dims ? dims[planes - data.ex_bits]
                              : planes,
                    per_query(total.admitted),
                    per_query(total.full),
                    per_query(total.useful),
                    static_cast<double>(total.full) / static_cast<double>(total.admitted),
                    rabitq_cxl::bench::recall(ids[planes], gt, nq, k, gt_dim),
                    rabitq_cxl::bench::changed_queries(ids[planes], ids[0], k)
                );
            }
            std::fflush(stdout);
        }
    }
    double check_sum = 0;
    double check_max = 0;
    std::uint64_t checked = 0;
    std::uint64_t above_1e3 = 0;
    std::uint64_t above_1e2 = 0;
    for (const State& s : states) {
        check_sum += s.check_sum;
        check_max = std::max(check_max, s.check_max);
        checked += s.checked;
        above_1e3 += s.check_above_1e3;
        above_1e2 += s.check_above_1e2;
    }
    if (errors) {
        ErrorSums total;
        for (const State& s : states) {
            for (std::size_t m = 0; m < kMaxPlanes; ++m) {
                total.own_abs[m] += s.error_sums.own_abs[m];
                total.own_sq[m] += s.error_sums.own_sq[m];
                total.reused_abs[m] += s.error_sums.reused_abs[m];
                total.reused_sq[m] += s.error_sums.reused_sq[m];
            }
            total.points += s.error_sums.points;
        }
        const auto n = static_cast<double>(std::max<std::uint64_t>(total.points, 1));
        for (std::size_t m = 1; m < data.ex_bits; ++m) {
            std::printf(
                "errors planes=%zu points=%llu own_mean_abs=%.4f own_rms=%.4f "
                "reused_mean_abs=%.4f reused_rms=%.4f\n",
                m,
                static_cast<unsigned long long>(total.points),
                total.own_abs[m - 1] / n,
                std::sqrt(total.own_sq[m - 1] / n),
                total.reused_abs[m - 1] / n,
                std::sqrt(total.reused_sq[m - 1] / n)
            );
        }
    }
    std::printf(
        "check points=%llu check_mean=%.3g check_max=%.3g above_1e-3=%llu "
        "above_1e-2=%llu\n",
        static_cast<unsigned long long>(checked),
        checked > 0 ? check_sum / static_cast<double>(checked) : 0.0,
        check_max,
        static_cast<unsigned long long>(above_1e3),
        static_cast<unsigned long long>(above_1e2)
    );
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
