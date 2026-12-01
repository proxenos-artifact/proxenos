#pragma once

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

namespace rabitq_cxl::bench {

// A big-ann-benchmarks base file (.fbin, .u8bin or .i8bin: uint32 rows and columns, then
// the values row by row), mapped read-only; rows are read as float.
class BaseFile {
   public:
    explicit BaseFile(const std::string& path) {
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
        if (fstat(fd, &st) != 0 || st.st_size < 8) {
            close(fd);
            throw std::runtime_error("cannot read " + path);
        }
        bytes_ = static_cast<std::size_t>(st.st_size);
        void* map = mmap(nullptr, bytes_, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (map == MAP_FAILED) {
            throw std::runtime_error("cannot map " + path);
        }
        map_ = static_cast<const char*>(map);
        std::uint32_t header[2];
        std::memcpy(header, map_, sizeof(header));
        rows_ = header[0];
        dim_ = header[1];
        if (bytes_ < 8 + rows_ * dim_ * width_) {
            munmap(map, bytes_);
            throw std::runtime_error(path + ": shorter than its header says");
        }
    }
    BaseFile(const BaseFile&) = delete;
    BaseFile& operator=(const BaseFile&) = delete;
    ~BaseFile() { munmap(const_cast<char*>(map_), bytes_); }

    [[nodiscard]] std::size_t rows() const { return rows_; }
    [[nodiscard]] std::size_t dim() const { return dim_; }

    // Row `id` as dim() floats.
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

}  // namespace rabitq_cxl::bench
