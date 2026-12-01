#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace rabitq_cxl::bench {

// Reads up to max_rows rows (0: all) of a .fvecs or .ivecs file, in which every row is an
// int32 dimension followed by that many 4-byte values. All rows must share one dimension.
template <typename T>
std::vector<T> read_vecs(
    const std::string& path, std::size_t max_rows, std::size_t& rows, std::size_t& dim
) {
    static_assert(sizeof(T) == 4, "vecs files hold 4-byte values");
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        throw std::runtime_error("cannot open " + path);
    }
    input.seekg(0, std::ios::end);
    const auto bytes = static_cast<std::size_t>(input.tellg());
    input.seekg(0);
    std::int32_t first = 0;
    input.read(reinterpret_cast<char*>(&first), sizeof(first));
    if (!input || first <= 0) {
        throw std::runtime_error(path + ": invalid vecs header");
    }
    dim = static_cast<std::size_t>(first);
    const std::size_t row_bytes = sizeof(std::int32_t) + dim * sizeof(T);
    if (bytes % row_bytes != 0) {
        throw std::runtime_error(path + ": size is not a whole number of rows");
    }
    rows = bytes / row_bytes;
    if (max_rows != 0 && max_rows < rows) {
        rows = max_rows;
    }
    std::vector<T> values(rows * dim);
    input.seekg(0);
    for (std::size_t r = 0; r < rows; ++r) {
        std::int32_t row_dim = 0;
        input.read(reinterpret_cast<char*>(&row_dim), sizeof(row_dim));
        if (row_dim != first) {
            throw std::runtime_error(path + ": rows differ in dimension");
        }
        input.read(
            reinterpret_cast<char*>(values.data() + r * dim),
            static_cast<std::streamsize>(dim * sizeof(T))
        );
    }
    if (!input) {
        throw std::runtime_error("cannot read " + path);
    }
    return values;
}

// Reads up to max_rows rows (0: all) of a big-ann-benchmarks binary file: uint32 rows and
// columns, then the values row by row as Stored, converted to T. Only the leading rows are
// read, so a prefix of a larger file works, and so does an .ibin ground truth, whose IDs
// are followed by distances.
template <typename T, typename Stored>
std::vector<T> read_bin(
    const std::string& path, std::size_t max_rows, std::size_t& rows, std::size_t& dim
) {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        throw std::runtime_error("cannot open " + path);
    }
    std::uint32_t header[2] = {0, 0};
    input.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!input || header[0] == 0 || header[1] == 0) {
        throw std::runtime_error(path + ": invalid bin header");
    }
    rows = header[0];
    dim = header[1];
    if (max_rows != 0 && max_rows < rows) {
        rows = max_rows;
    }
    if (dim > (std::numeric_limits<std::size_t>::max() - sizeof(header)) / sizeof(Stored) /
                  rows) {
        throw std::runtime_error(path + ": invalid bin header");
    }
    input.seekg(0, std::ios::end);
    const auto bytes = static_cast<std::size_t>(input.tellg());
    if (bytes < sizeof(header) + rows * dim * sizeof(Stored)) {
        throw std::runtime_error(path + ": file is shorter than its rows");
    }
    input.seekg(sizeof(header));
    std::vector<T> values(rows * dim);
    std::vector<Stored> chunk(std::min<std::size_t>(values.size(), std::size_t{1} << 24));
    for (std::size_t done = 0; done < values.size(); done += chunk.size()) {
        const std::size_t count = std::min(chunk.size(), values.size() - done);
        input.read(
            reinterpret_cast<char*>(chunk.data()),
            static_cast<std::streamsize>(count * sizeof(Stored))
        );
        if (!input) {
            throw std::runtime_error("cannot read " + path);
        }
        std::copy_n(
            chunk.begin(), count, values.begin() + static_cast<std::ptrdiff_t>(done)
        );
    }
    return values;
}

// Reads up to max_rows rows (0: all) of a matrix by file extension: float data from .fvecs,
// .fbin, .u8bin (uint8) or .i8bin (int8), int32 data from .ivecs or .ibin.
template <typename T>
std::vector<T> read_matrix(
    const std::string& path, std::size_t max_rows, std::size_t& rows, std::size_t& dim
) {
    static_assert(std::is_same_v<T, float> || std::is_same_v<T, std::int32_t>);
    const auto has_suffix = [&path](const std::string& suffix) {
        return path.size() >= suffix.size() &&
               path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if constexpr (std::is_same_v<T, float>) {
        if (has_suffix(".fvecs")) {
            return read_vecs<float>(path, max_rows, rows, dim);
        }
        if (has_suffix(".fbin")) {
            return read_bin<float, float>(path, max_rows, rows, dim);
        }
        if (has_suffix(".u8bin")) {
            return read_bin<float, std::uint8_t>(path, max_rows, rows, dim);
        }
        if (has_suffix(".i8bin")) {
            return read_bin<float, std::int8_t>(path, max_rows, rows, dim);
        }
        throw std::runtime_error(path + ": expected .fvecs, .fbin, .u8bin or .i8bin");
    } else {
        if (has_suffix(".ivecs")) {
            return read_vecs<std::int32_t>(path, max_rows, rows, dim);
        }
        if (has_suffix(".ibin")) {
            return read_bin<std::int32_t, std::int32_t>(path, max_rows, rows, dim);
        }
        throw std::runtime_error(path + ": expected .ivecs or .ibin");
    }
}

}  // namespace rabitq_cxl::bench
