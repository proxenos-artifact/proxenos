# RaBitQ-Library provides the RaBitQ quantization (rabitqlib::core). The pin is the v0.7.0
# release, which introduced the stable core API v1 (rabitqlib/core/api.hpp). The programs'
# build info names the RaBitQ-Library sources of a build by their hash (rabitqlib);
# the pin's is 9da015e0a9310639.
# To build against a local checkout instead of cloning, configure with
#   -DFETCHCONTENT_SOURCE_DIR_RABITQLIB=<path-to-RaBitQ-Library>
include(FetchContent)

FetchContent_Declare(
    rabitqlib
    GIT_REPOSITORY https://github.com/VectorDB-NTU/RaBitQ-Library.git
    GIT_TAG de793e8a978a51a7031efefe96573043e8251bb7  # v0.7.0
)

# The library scans with FastScan; tests and apps also build and query RaBitQ-Library's
# IVF index as the reference. Its samples are not needed. Normal variables take precedence
# over its option() defaults and over cache entries of an existing build tree (CMP0077).
set(RABITQ_BUILD_FASTSCAN ON)
if(RABITQ_CXL_BUILD_TESTS OR RABITQ_CXL_BUILD_APPS)
    set(RABITQ_BUILD_INDEX ON)
else()
    set(RABITQ_BUILD_INDEX OFF)
endif()
set(RABITQ_BUILD_SAMPLES OFF)

FetchContent_MakeAvailable(rabitqlib)
