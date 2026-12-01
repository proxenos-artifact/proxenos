// Checks apps/vecs.hpp's read_matrix on the big-ann-benchmarks binary formats: signed int8
// (.i8bin, SPACEV) keeps its negative values, uint8 (.u8bin, BIGANN and DINO) its values
// above 127, a prefix of the rows reads only those rows, and an unknown extension is
// refused.
#include "vecs.hpp"

#include <stdlib.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "catch2/catch.hpp"

namespace {

using rabitq_cxl::bench::read_matrix;

// A directory of its own, removed with its files at the end of the test.
class TempDir {
   public:
    TempDir() {
        std::string pattern = "/tmp/vecs_test.XXXXXX";
        REQUIRE(mkdtemp(pattern.data()) != nullptr);
        path_ = pattern;
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        for (const auto& file : files_) {
            unlink(file.c_str());
        }
        rmdir(path_.c_str());
    }

    std::string file(const std::string& name) {
        files_.push_back(path_ + "/" + name);
        return files_.back();
    }

   private:
    std::string path_;
    std::vector<std::string> files_;
};

// Writes a big-ann-benchmarks binary file: uint32 rows and columns, then the values.
template <typename Stored>
void write_bin(
    const std::string& path,
    std::uint32_t rows,
    std::uint32_t dim,
    const std::vector<Stored>& values
) {
    std::ofstream out(path, std::ios::binary);
    const std::uint32_t header[2] = {rows, dim};
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(
        reinterpret_cast<const char*>(values.data()),
        static_cast<std::streamsize>(values.size() * sizeof(Stored))
    );
    REQUIRE(out.good());
}

}  // namespace

TEST_CASE(".i8bin values keep their sign") {
    TempDir dir;
    const std::string path = dir.file("base.i8bin");
    write_bin<std::int8_t>(path, 2, 3, {-128, -1, 0, 1, 127, -7});
    std::size_t rows = 0;
    std::size_t dim = 0;
    const std::vector<float> values = read_matrix<float>(path, 0, rows, dim);
    CHECK(rows == 2);
    CHECK(dim == 3);
    CHECK(values == std::vector<float>{-128, -1, 0, 1, 127, -7});
}

TEST_CASE(".u8bin values above 127 stay positive") {
    TempDir dir;
    const std::string path = dir.file("base.u8bin");
    write_bin<std::uint8_t>(path, 1, 4, {0, 127, 128, 255});
    std::size_t rows = 0;
    std::size_t dim = 0;
    CHECK(read_matrix<float>(path, 0, rows, dim) == std::vector<float>{0, 127, 128, 255});
}

TEST_CASE("a prefix of the rows reads only those rows") {
    TempDir dir;
    const std::string path = dir.file("query.i8bin");
    write_bin<std::int8_t>(path, 3, 2, {-1, -2, -3, -4, -5, -6});
    std::size_t rows = 0;
    std::size_t dim = 0;
    CHECK(read_matrix<float>(path, 2, rows, dim) == std::vector<float>{-1, -2, -3, -4});
    CHECK(rows == 2);
    CHECK(dim == 2);
}

TEST_CASE("an unknown extension is refused") {
    TempDir dir;
    const std::string path = dir.file("base.u16bin");
    write_bin<std::uint16_t>(path, 1, 1, {1});
    std::size_t rows = 0;
    std::size_t dim = 0;
    CHECK_THROWS_AS(read_matrix<float>(path, 0, rows, dim), std::runtime_error);
}
