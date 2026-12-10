# SPDX-License-Identifier: Apache-2.0
#
# Offline queue measurements: what draining a backlog costs. Added by the top-level directory beside tests/offline_sqlite,
# after the Tests section has provided Catch2, and only where the SQLite queue is built. POSIX only: the benchmark counts
# `fsync` by defining it. The cases are hidden, selected by the tag the runner passes.

add_executable(morph_bench_offline_drain bench_offline_drain.cpp)
target_link_libraries(morph_bench_offline_drain PRIVATE morph::offline_sqlite morph_test_main)
target_include_directories(morph_bench_offline_drain PRIVATE ${CMAKE_SOURCE_DIR}/tests)
apply_warnings(morph_bench_offline_drain)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_offline_drain ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_offline_drain ARGS "[.benchmark]" VALGRIND_ARGS "[instructions]")
