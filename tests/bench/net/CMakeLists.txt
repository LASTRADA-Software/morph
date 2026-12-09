# SPDX-License-Identifier: Apache-2.0
#
# Table measurements over the `net` transport: a server on a socket and real clients. Added by the top-level directory
# beside tests/net, so morph::net exists. The cases are hidden, selected by the tag the runner passes; the fixtures are
# the ones tests/net's cases use.

add_executable(morph_bench_table_net bench_table_net.cpp)
target_link_libraries(morph_bench_table_net PRIVATE morph::net morph_test_main
                      "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>")
target_include_directories(morph_bench_table_net PRIVATE ${CMAKE_SOURCE_DIR}/tests)
apply_warnings(morph_bench_table_net)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_table_net ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_table_net ARGS "[.benchmark]")
