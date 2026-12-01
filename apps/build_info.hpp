#pragma once

#include <cstdio>
#include <cstring>

// The build info that every program prints with --build-info: one line of key=value
// pairs on the sources, RaBitQ-Library, compiler and flags it was built from, defined by
// cmake/BuildInfo.cmake at every build.

namespace rabitq_cxl::bench {

const char* build_info();

// Prints the build info if --build-info is the only argument; returns whether it did.
inline bool print_build_info(int argc, char** argv) {
    if (argc != 2 || std::strcmp(argv[1], "--build-info") != 0) {
        return false;
    }
    std::puts(build_info());
    return true;
}

}  // namespace rabitq_cxl::bench
