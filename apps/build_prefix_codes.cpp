// build_prefix_codes: the prefix file of an index, for tiered_ivf_bench --prefix.
//
// Usage: build_prefix_codes --index FILE --base FILE --out FILE [--prefix-bits M]
//                           [--threads 32]
//        build_prefix_codes --build-info
//
// Writes the progressive layout of the index's extended codes (prefix_codes.hpp): every
// point's first part (the M most significant extended bits of each dimension and the
// factors of that prefix) and low part (the other bits). Without --prefix-bits the split is
// the one with one line per part, which short codes have; --prefix-bits M splits after M
// bits, each part in as few lines as hold it. The prefix's factors need each point's
// residual, which the index does not keep, so the program reads the point's vector from the
// base file (.fbin, .u8bin or .i8bin, the file the index was built from). Prints the layout
// and the number of points whose vector did not reproduce the index's factors of the full
// code; their first parts never settle a point, so a search reads their low parts when it
// would have read their codes.
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "base_file.hpp"
#include "bench_options.hpp"
#include "build_info.hpp"
#include "rabitq_cxl/detail/ivf_data.hpp"
#include "rabitq_cxl/prefix_codes.hpp"
#include "rabitq_cxl/tiered_ivf.hpp"

namespace {

using rabitq_cxl::kPrefixHeaderBytes;
using rabitq_cxl::detail::IvfData;

// The output file, sized and mapped for writing.
class Output {
   public:
    Output(const std::string& path, std::size_t bytes) : bytes_(bytes) {
        const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd < 0 || ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
            if (fd >= 0) {
                close(fd);
            }
            throw std::runtime_error("cannot create " + path);
        }
        void* map = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (map == MAP_FAILED) {
            throw std::runtime_error("cannot map " + path);
        }
        data_ = static_cast<char*>(map);
    }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    ~Output() { munmap(data_, bytes_); }

    [[nodiscard]] char* data() { return data_; }
    void sync() {
        if (msync(data_, bytes_, MS_SYNC) != 0) {
            throw std::runtime_error("cannot write the prefix file");
        }
    }

   private:
    char* data_ = nullptr;
    std::size_t bytes_;
};

int run(int argc, char** argv) {
    std::map<std::string, std::string> options{{"--threads", "32"}};
    for (int i = 1; i + 1 < argc; i += 2) {
        options[argv[i]] = argv[i + 1];
    }
    for (const char* required : {"--index", "--base", "--out"}) {
        if (options.count(required) == 0) {
            std::fprintf(stderr, "error: %s is required\n", required);
            return 2;
        }
    }
    const auto threads = static_cast<std::size_t>(
        rabitq_cxl::bench::parse_integer(options["--threads"], 1, 4096)
    );
    const rabitq_cxl::bench::BaseFile base(options["--base"]);
    const auto index =
        rabitq_cxl::TieredIvf::load(options["--index"], rabitq_cxl::Placement{});
    const IvfData& data = index.data();
    const std::size_t prefix_bits =
        options.count("--prefix-bits") == 0
            ? 0
            : static_cast<std::size_t>(
                  rabitq_cxl::bench::parse_integer(options["--prefix-bits"], 1, 8)
              );
    const auto shape =
        prefix_bits == 0
            ? rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits)
            : rabitq_cxl::prefix_shape(data.padded_dim, data.ex_bits, prefix_bits);
    if (!shape) {
        throw std::runtime_error(
            prefix_bits == 0
                ? "the index's extended codes are too long for one line per "
                  "part: give --prefix-bits"
                : "the index's extended codes have no split of these prefix bits"
        );
    }
    if (base.dim() != data.dim || base.rows() < data.num_points) {
        throw std::runtime_error("the base file does not fit the index");
    }
    const std::size_t first_bytes = shape->first_part_bytes();
    const std::size_t low_bytes = shape->low_part_bytes();
    Output output(
        options["--out"], kPrefixHeaderBytes + (data.num_points * (first_bytes + low_bytes))
    );
    char* first_parts = output.data() + kPrefixHeaderBytes;
    char* low_parts = first_parts + (data.num_points * first_bytes);

    std::atomic<std::size_t> next{0};
    std::atomic<std::uint64_t> unsettled{0};
    std::vector<std::exception_ptr> errors(threads);
    std::vector<std::thread> pool;
    for (std::size_t t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            try {
                rabitq_cxl::PrefixScratch scratch(data);
                std::vector<float> vector(data.dim);
                std::uint64_t mine = 0;
                for (std::size_t c = next.fetch_add(1); c < data.num_clusters;
                     c = next.fetch_add(1)) {
                    const std::size_t first = data.first_point[c];
                    for (std::size_t p = first; p < first + data.cluster_sizes[c]; ++p) {
                        base.row(*data.id(p), vector.data());
                        mine += static_cast<std::uint64_t>(!rabitq_cxl::encode_prefix_lines(
                            data,
                            *shape,
                            c,
                            p,
                            vector.data(),
                            first_parts + (p * first_bytes),
                            low_parts + (p * low_bytes),
                            scratch
                        ));
                    }
                }
                unsettled.fetch_add(mine);
            } catch (...) { errors[t] = std::current_exception(); }
        });
    }
    for (auto& thread : pool) {
        thread.join();
    }
    for (const auto& error : errors) {
        if (error) {
            std::rethrow_exception(error);
        }
    }
    rabitq_cxl::PrefixFileHeader header{};
    std::memcpy(header.magic, rabitq_cxl::kPrefixMagic, sizeof(header.magic));
    header.num_points = data.num_points;
    header.padded_dim = data.padded_dim;
    header.ex_bits = data.ex_bits;
    header.prefix_bits = shape->prefix_bits;
    header.unsettled = unsettled.load();
    header.first_lines = shape->first_lines;
    header.low_lines = shape->low_lines;
    std::memcpy(output.data(), &header, sizeof(header));
    output.sync();
    std::printf(
        "prefix=%s points=%zu padded_dim=%zu ex_bits=%zu prefix_bits=%zu low_bits=%zu "
        "prefix_bytes=%zu low_bytes=%zu first_lines=%zu low_lines=%zu unsettled=%llu\n",
        options["--out"].c_str(),
        data.num_points,
        data.padded_dim,
        data.ex_bits,
        shape->prefix_bits,
        shape->low_bits,
        shape->prefix_bytes,
        shape->low_bytes,
        shape->first_lines,
        shape->low_lines,
        static_cast<unsigned long long>(header.unsettled)
    );
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (rabitq_cxl::bench::print_build_info(argc, argv)) {
        return 0;
    }
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
