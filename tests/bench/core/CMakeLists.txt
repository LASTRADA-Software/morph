# SPDX-License-Identifier: Apache-2.0
#
# Core measurements that need no transport: the wire envelope's cost around a table page, change fan-out across
# connections and the cost of a remote execute. Added by tests/bench/CMakeLists.txt. The cases are hidden, selected by
# the tag the runner passes.

# A binary that counts allocations replaces the global allocation functions (bench_alloc_counter.hpp). GCC's
# -Wmismatched-new-delete pairs an inlined `new` with the `std::free` inside the replaced `operator delete` and calls it
# a mismatch; forwarding to malloc/free is how such a replacement is written, so it is relaxed on these targets only.
# A target given VALGRIND_INSTRUCTIONS has cases tagged [instructions], which `run.py --valgrind` runs under callgrind.
function(morph_bench_core_target target source)
    cmake_parse_arguments(PARSE_ARGV 2 CORE "VALGRIND_INSTRUCTIONS" "" "")
    set(_valgrind_args "")
    if(CORE_VALGRIND_INSTRUCTIONS)
        set(_valgrind_args VALGRIND_ARGS "[instructions]")
    endif()
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE morph::morph morph_test_main)
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    apply_warnings(${target})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wno-mismatched-new-delete)
    endif()
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(${target} ${AF_SANITIZER})
    endif()
    morph_add_benchmark(${target} ARGS "[.benchmark]" ${_valgrind_args})
endfunction()

morph_bench_core_target(morph_bench_wire bench_wire_envelope.cpp VALGRIND_INSTRUCTIONS)
morph_bench_core_target(morph_bench_exec bench_exec_instructions.cpp VALGRIND_INSTRUCTIONS)
morph_bench_core_target(morph_bench_fanout bench_fanout.cpp VALGRIND_INSTRUCTIONS)
morph_bench_core_target(morph_bench_remote bench_remote_execute.cpp)
