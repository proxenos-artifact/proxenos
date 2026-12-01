find_package(Threads REQUIRED)

# Every program lands in <build>/bin, where the scripts look for them.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Every program embeds the build info (build_info.hpp). The script runs at every build and
# rewrites build_info.cpp only when the info changes.
string(TOUPPER "${CMAKE_BUILD_TYPE}" build_config)
add_custom_target(build_info_source
    COMMAND ${CMAKE_COMMAND}
        -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/build_info.cpp
        -DSOURCES=${PROJECT_SOURCE_DIR}
        -DRABITQLIB=${rabitqlib_SOURCE_DIR}
        -DVERSION=${PROJECT_VERSION}
        -DCOMPILER=${CMAKE_CXX_COMPILER}
        -DCOMPILER_ID=${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}
        -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
        "-DFLAGS=${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${build_config}}"
        -DNATIVE=${RABITQ_ENABLE_NATIVE_OPTIMIZATION}
        -P ${PROJECT_SOURCE_DIR}/cmake/BuildInfo.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/build_info.cpp
    VERBATIM
)
add_library(build_info STATIC ${CMAKE_CURRENT_BINARY_DIR}/build_info.cpp)
target_include_directories(build_info PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_dependencies(build_info build_info_source)

add_executable(tiered_ivf_bench
    bench_deployment.cpp
    bench_options.cpp
    bench_report.cpp
    bench_residency.cpp
    tiered_ivf_bench.cpp
)
target_link_libraries(tiered_ivf_bench PRIVATE
    rabitq_cxl::rabitq_cxl rabitqlib::index Threads::Threads build_info
)

add_executable(chase_probe chase_probe.cpp)
target_link_libraries(chase_probe PRIVATE rabitq_cxl::rabitq_cxl Threads::Threads build_info)

add_executable(mem_bench bench_options.cpp mem_bench.cpp)
target_link_libraries(mem_bench PRIVATE rabitq_cxl::rabitq_cxl Threads::Threads build_info)

add_executable(remote_lines bench_options.cpp remote_lines.cpp)
target_link_libraries(remote_lines PRIVATE rabitq_cxl::rabitq_cxl Threads::Threads build_info)

add_executable(build_ivf_index build_ivf_index.cpp)
target_link_libraries(build_ivf_index PRIVATE rabitqlib::index build_info)

add_executable(cluster_vectors cluster_vectors.cpp)
target_link_libraries(cluster_vectors PRIVATE rabitqlib::index build_info)

# A micro-experiment, not a measurement: what a prefix of the extended code would settle.
add_executable(prefix_probe bench_options.cpp bench_report.cpp prefix_probe.cpp)
target_link_libraries(prefix_probe PRIVATE
    rabitq_cxl::rabitq_cxl rabitqlib::index Threads::Threads build_info
)

# The prefix file of an index, for the progressive mode of tiered_ivf_bench.
add_executable(build_prefix_codes bench_options.cpp build_prefix_codes.cpp)
target_link_libraries(build_prefix_codes PRIVATE
    rabitq_cxl::rabitq_cxl rabitqlib::index Threads::Threads build_info
)

add_executable(build_xy_factors bench_options.cpp build_xy_factors.cpp)
target_link_libraries(build_xy_factors PRIVATE
    rabitq_cxl::rabitq_cxl rabitqlib::index Threads::Threads build_info
)
