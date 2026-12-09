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

# The frame codec's own cost, no sockets. It replaces the global allocation functions to count (bench_alloc_counter.hpp);
# GCC's -Wmismatched-new-delete calls the forwarding to malloc/free a mismatch, so it is relaxed on this target only.
add_executable(morph_bench_ws_frame bench_ws_frame.cpp)
target_link_libraries(morph_bench_ws_frame PRIVATE morph::net morph_test_main)
target_include_directories(morph_bench_ws_frame PRIVATE ${CMAKE_SOURCE_DIR}/tests)
apply_warnings(morph_bench_ws_frame)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(morph_bench_ws_frame PRIVATE -Wno-mismatched-new-delete)
endif()
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_ws_frame ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_ws_frame ARGS "[.benchmark]" VALGRIND_ARGS "[instructions]")

# One small request and its reply over a loopback WebSocket, call by call.
add_executable(morph_bench_ws_roundtrip bench_ws_roundtrip.cpp)
target_link_libraries(morph_bench_ws_roundtrip PRIVATE morph::net morph_test_main)
target_include_directories(morph_bench_ws_roundtrip PRIVATE ${CMAKE_SOURCE_DIR}/tests)
apply_warnings(morph_bench_ws_roundtrip)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_ws_roundtrip ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_ws_roundtrip ARGS "[.benchmark]")
