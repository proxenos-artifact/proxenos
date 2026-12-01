// build_xy_factors INDEX BASE OUTPUT THREADS. The output stores only three floats
// per point. The bench reuses the pre-existing prefix file for its two bit streams.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

#include "base_file.hpp"
#include "bench_options.hpp"
#include "build_info.hpp"
#include "rabitq_cxl/detail/ivf_data.hpp"
#include "rabitq_cxl/prefix_codes.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"
#include "rabitq_cxl/xy_factors.hpp"
#include "rabitqlib/core/data_layout.hpp"
#include "rabitqlib/core/detail/rabitq_impl.hpp"
#include "rabitqlib/core/pack_excode.hpp"
#include "rabitqlib/fastscan/data_layout.hpp"
#include "rabitqlib/fastscan/pack_codes.hpp"

namespace {
namespace rq = rabitqlib::quant::rabitq_impl;
using rabitq_cxl::XyFactors;
using rabitq_cxl::detail::IvfData;

// Use the sign bits actually kept by FastScan, including coordinates rounded to zero.
// The matched IVF retains both full-code factors. Reproduce those before trusting BASE.
std::size_t encode(
    const IvfData& data,
    const rabitq_cxl::bench::BaseFile& base,
    const rabitq_cxl::PrefixShape& split,
    std::atomic<std::size_t>& next,
    std::vector<XyFactors>& output
) {
    const auto dim = data.padded_dim;
    constexpr auto kBatchSize = rabitqlib::fastscan::kBatchSize;
    const auto full_cb = -static_cast<float>((1U << data.ex_bits) - 0.5);
    const auto base_cb = -static_cast<float>((1U << split.prefix_bits) - 0.5);
    std::vector<float> input(data.dim), rotated(dim), residual(dim);
    std::vector<std::uint8_t> signs(kBatchSize * dim / 8), magnitude(dim);
    std::vector<int> code(dim);
    std::size_t unsettled = 0;
    for (auto c = next.fetch_add(1); c < data.num_clusters; c = next.fetch_add(1)) {
        const auto* centroid = data.centroid(c);
        const char* batch = data.first_batch_of(c);
        for (std::size_t i = 0; i < data.cluster_sizes[c]; i += kBatchSize) {
            const auto count = std::min(kBatchSize, data.cluster_sizes[c] - i);
            rabitqlib::ConstBatchDataMap<float> hot(batch, dim);
            rabitqlib::fastscan::unpack_codes(dim, hot.bin_code(), count, signs.data());
            for (std::size_t lane = 0; lane < count; ++lane) {
                const auto p = data.first_point[c] + i + lane;
                const auto* sign = signs.data() + lane * (dim / 8);
                base.row(*data.id(p), input.data());
                data.rotator->rotate(input.data(), rotated.data());
                const rabitqlib::ConstExDataMap<float> full(
                    data.ex_code(p), dim, data.ex_bits
                );
                rq::ex_bits::unpacking_rabitqplus_code(
                    full.ex_code(), magnitude.data(), dim, data.ex_bits
                );
                double full_ip = 0, base_ip = 0, norm = 0;
                for (std::size_t d = 0; d < dim; ++d) {
                    const auto bit = (sign[d / 8] >> (7 - d % 8)) & 1U;
                    code[d] = static_cast<int>((bit << data.ex_bits) | magnitude[d]);
                    residual[d] = rotated[d] - centroid[d];
                    full_ip += static_cast<double>(residual[d]) *
                               (static_cast<float>(code[d]) + full_cb);
                    base_ip += static_cast<double>(residual[d]) *
                               (static_cast<float>(code[d] >> split.low_bits) + base_cb);
                    norm += static_cast<double>(residual[d]) * residual[d];
                }
                XyFactors check{};
                bool valid = norm == 0 || (full_ip > 0 && base_ip > 0);
                if (valid) {
                    rq::xy_bits::code_factors(
                        residual.data(),
                        centroid,
                        dim,
                        code.data(),
                        full_cb,
                        check.add,
                        check.rescale,
                        check.error
                    );
                    valid = std::abs(check.add - full.f_add_ex()) <=
                                1e-3 * (norm + std::abs(check.add)) &&
                            std::abs(check.rescale - full.f_rescale_ex()) <=
                                1e-3 * std::abs(check.rescale);
                }
                auto& factors = output[p];
                if (valid) {
                    for (int& value : code) {
                        value >>= static_cast<int>(split.low_bits);
                    }
                    rq::xy_bits::code_factors(
                        residual.data(),
                        centroid,
                        dim,
                        code.data(),
                        base_cb,
                        factors.add,
                        factors.rescale,
                        factors.error
                    );
                    valid = std::isfinite(factors.add) && std::isfinite(factors.rescale) &&
                            std::isfinite(factors.error) && factors.error >= 0;
                }
                if (!valid) {
                    factors = {
                        0, 0, -1
                    };  // never prune, still refine from the recorded full code
                    ++unsettled;
                }
            }
            batch += data.batch_bytes;
        }
    }
    return unsettled;
}
}  // namespace

int main(int argc, char** argv) {
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    try {
        if (argc != 5) {
            throw std::invalid_argument("usage: build_xy_factors INDEX BASE OUTPUT THREADS"
            );
        }
        const auto threads =
            static_cast<std::size_t>(rabitq_cxl::bench::parse_integer(argv[4], 1, 256));
        const rabitq_cxl::bench::BaseFile base(argv[2]);
        const auto index = rabitq_cxl::TieredIvf::load(argv[1], {});
        const auto& data = index.data();
        const auto shape = rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits);
        if (!shape || base.dim() != data.dim || base.rows() < data.num_points) {
            throw std::runtime_error("incompatible base file or unsupported prefix shape");
        }
        std::vector<XyFactors> factors(data.num_points);
        std::atomic<std::size_t> next{0}, unsettled{0};
        std::vector<std::exception_ptr> errors(threads);
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (std::size_t t = 0; t < threads; ++t) {
            workers.emplace_back([&, t] {
                try {
                    unsettled.fetch_add(encode(data, base, *shape, next, factors));
                } catch (...) { errors[t] = std::current_exception(); }
            });
        }
        for (auto& worker : workers) {
            worker.join();
        }
        for (const auto& error : errors) {
            if (error) {
                std::rethrow_exception(error);
            }
        }
        rabitq_cxl::XyHeader header{
            {},
            data.num_points,
            data.padded_dim,
            data.ex_bits,
            shape->prefix_bits,
            data.num_clusters,
            unsettled.load()
        };
        std::memcpy(header.magic, rabitq_cxl::kXyMagic, sizeof(header.magic));
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(argv[3], std::ios::binary);
        out.write(reinterpret_cast<const char*>(&header), sizeof(header));
        out.write(
            reinterpret_cast<const char*>(factors.data()),
            static_cast<std::streamsize>(factors.size() * sizeof(XyFactors))
        );
        out.close();
        std::cout << "points=" << header.points << " dim=" << header.dimension
                  << " prefix_bits=" << header.prefix_bits
                  << " unsettled=" << header.unsettled
                  << " bytes_per_point=" << sizeof(XyFactors) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
