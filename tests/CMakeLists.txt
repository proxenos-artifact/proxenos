find_package(Threads REQUIRED)

# The C++ tests use Catch2 v2.13.10, whose single header third_party/catch2/catch.hpp is
# vendored with its license (BSL-1.0). catch2_main compiles it once, with the main of every
# test (catch2_main.cpp); as a system include it draws no warnings or clang-tidy diagnostics.
add_library(catch2_main STATIC catch2_main.cpp)
target_include_directories(catch2_main SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# One executable per <name>.cpp, with any further sources, linked with Catch2's main and the
# library. A test that the machine cannot run in full exits with status 77 (not_run.hpp), which
# CTest reports as skipped, not passed.
function(catch2_test name)
    add_executable(${name} ${name}.cpp ${ARGN})
    target_link_libraries(${name} PRIVATE catch2_main rabitq_cxl::rabitq_cxl)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77)
endfunction()

catch2_test(rabitqlib_core_test)

catch2_test(numa_buffer_test)

catch2_test(xy16_test)

catch2_test(bench_options_test ${PROJECT_SOURCE_DIR}/apps/bench_options.cpp)
target_include_directories(bench_options_test PRIVATE ${PROJECT_SOURCE_DIR}/apps)
catch2_test(bench_report_test ${PROJECT_SOURCE_DIR}/apps/bench_report.cpp)
target_include_directories(bench_report_test PRIVATE ${PROJECT_SOURCE_DIR}/apps)
target_link_libraries(bench_report_test PRIVATE rabitqlib::index)
catch2_test(bench_round_test)
target_include_directories(bench_round_test PRIVATE ${PROJECT_SOURCE_DIR}/apps)
catch2_test(vecs_test)
target_include_directories(vecs_test PRIVATE ${PROJECT_SOURCE_DIR}/apps)

# mem_bench's own numbers: one beyond its option's range is a usage error, not another value.
# Only a usage error, which exits with status 2, prints the usage hint.
if(RABITQ_CXL_BUILD_APPS)
    add_test(NAME mem_bench_node_range
        COMMAND mem_bench --cpus 0 --node 4294967296 --mib 2 --warmup 0 --rounds 1
    )
    add_test(NAME mem_bench_negative_seconds
        COMMAND mem_bench --cpus 0 --node 0 --mib 2 --seconds " -1" --warmup 0 --rounds 1
    )
    add_test(NAME mem_bench_unknown_option
        COMMAND mem_bench --cpus 0 --node 0 --mib 2 --no-such-option 1 --warmup 0 --rounds 1
    )
    set_tests_properties(
        mem_bench_node_range mem_bench_negative_seconds mem_bench_unknown_option
        PROPERTIES PASS_REGULAR_EXPRESSION "see the header of mem_bench.cpp for usage"
    )
    # Sequential reads of a small buffer: one line with every key, the buffer on its node.
    add_test(NAME mem_bench_sequential
        COMMAND mem_bench --cpus 0 --node 0 --mib 4 --seconds 1 --warmup 0 --rounds 1
    )
    set_tests_properties(mem_bench_sequential PROPERTIES PASS_REGULAR_EXPRESSION
        "^mem access=sequential node=0 cpus=0 threads=1 mib=4 on_node=1.000 thp=[0-9.]+ round_gbps=[0-9.]+ gbps=[0-9.]+ sampled=[0-9]+ misplaced=0"
    )
    # The programs' build info against this tree and the RaBitQ-Library checkout of the build.
    add_test(NAME build_info_test
        COMMAND bash tests/build_info_test.sh ${CMAKE_BINARY_DIR}/bin ${rabitqlib_SOURCE_DIR}
            ${CMAKE_COMMAND}
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    )
endif()

catch2_test(tiered_ivf_test)
target_link_libraries(tiered_ivf_test PRIVATE rabitqlib::index)

catch2_test(prefix_codes_test)
target_link_libraries(prefix_codes_test PRIVATE rabitqlib::index)

catch2_test(concurrent_search_test)
target_link_libraries(concurrent_search_test PRIVATE rabitqlib::index Threads::Threads)

# The delegation protocol with the worker's passes in the test's hands, through detail/'s
# internal headers. Without worker threads, a request that the worker never answers would
# hang the test rather than fail it, hence the timeout.
catch2_test(delegation_test)
target_link_libraries(delegation_test PRIVATE rabitqlib::index)
set_tests_properties(delegation_test PROPERTIES TIMEOUT 60)

# Python and shell tests of the analysis, the downloader, the vector tools, the dataset and
# runner scripts and the entry points' options, run from the source tree: the standard library,
# bash and curl suffice.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
foreach(test analysis_test fetch_ranges_test vector_tools_test options_test)
    add_test(NAME ${test} COMMAND ${Python3_EXECUTABLE} tests/${test}.py
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endforeach()
# The paper's headline numbers, recomputed from results/ (CLAIMS.md).
add_test(NAME claims COMMAND ${Python3_EXECUTABLE} scripts/claims.py
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
add_test(NAME scripts_test COMMAND bash tests/scripts_test.sh
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
