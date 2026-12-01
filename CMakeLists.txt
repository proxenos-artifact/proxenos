cmake_minimum_required(VERSION 3.20)

project(RaBitQ-CXL VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(RABITQ_CXL_BUILD_TESTS "Build C++ tests" OFF)
option(RABITQ_CXL_BUILD_APPS "Build the command-line programs in apps/" OFF)

include(cmake/RaBitQLib.cmake)

# Warnings for first-party targets only, so add third-party dependencies above this line.
add_compile_options(-Wall -Wextra)
# RaBitQ-Library's inline estimators compile into our objects; use its native tuning so that
# they compile as in its own search. tests/tiered_ivf_test.cpp checks the results bit for bit.
if(RABITQ_ENABLE_NATIVE_OPTIMIZATION)
    add_compile_options(-march=native)
endif()

add_library(rabitq_cxl STATIC
    src/rabitq_cxl/detail/delegation.cpp
    src/rabitq_cxl/detail/delegation_worker.cpp
    src/rabitq_cxl/detail/refine.cpp
    src/rabitq_cxl/detail/remote_refiner.cpp
    src/rabitq_cxl/numa_buffer.cpp
    src/rabitq_cxl/prefix_codes.cpp
    src/rabitq_cxl/searcher.cpp
    src/rabitq_cxl/tiered_ivf.cpp
)
add_library(rabitq_cxl::rabitq_cxl ALIAS rabitq_cxl)
target_include_directories(rabitq_cxl PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(rabitq_cxl PUBLIC rabitqlib::fastscan)

if(RABITQ_CXL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(RABITQ_CXL_BUILD_APPS)
    add_subdirectory(apps)
endif()
