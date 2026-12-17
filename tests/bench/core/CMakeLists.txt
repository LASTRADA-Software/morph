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

# The thread pool under contention. A binary with its own main rather than hidden cases, because its count is a gate.
add_executable(morph_bench_pool bench_pool_contention.cpp)
target_link_libraries(morph_bench_pool PRIVATE morph::morph)
target_include_directories(morph_bench_pool PRIVATE ${CMAKE_SOURCE_DIR}/tests)
morph_suppress_test_dialogs(morph_bench_pool)
apply_warnings(morph_bench_pool)
morph_add_benchmark(morph_bench_pool)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_pool ${AF_SANITIZER})
endif()

# Voluntary context switches per empty task with 8 workers. Posting and taking a task use no lock, so the figure is a
# few per thousand tasks (0.02 at most): the wakes with which the workers start. A queue behind one mutex costs 0.12 to
# 0.92, because a worker that loses the race for the lock parks in the kernel. The ceiling lies between the two. It is
# a count and not a time, so load and build type move it little. 0 disables the gate. A sanitizer
# changes how long every step takes and is left out; exit code 77 is a system that does not count switches (Windows).
set(_morph_pool_switches_default 0.05)
if(DEFINED AF_SANITIZER)
    set(_morph_pool_switches_default 0)
endif()
set(MORPH_POOL_MAX_SWITCHES "${_morph_pool_switches_default}" CACHE STRING
    "Ceiling, in voluntary context switches per empty task with 8 workers, that morph_bench_pool enforces as a ctest case. 0 disables the gate.")
if(NOT MORPH_POOL_MAX_SWITCHES EQUAL 0)
    add_test(NAME bench.pool_switches COMMAND morph_bench_pool "--max-switches=${MORPH_POOL_MAX_SWITCHES}")
    set_tests_properties(bench.pool_switches PROPERTIES TIMEOUT 300 LABELS "bench" SKIP_RETURN_CODE 77)
endif()

# Reaching the metric and trace sinks from several threads at once. A measurement, with a main of its own.
add_executable(morph_bench_observe bench_observe.cpp)
target_link_libraries(morph_bench_observe PRIVATE morph::morph)
target_include_directories(morph_bench_observe PRIVATE ${CMAKE_SOURCE_DIR}/tests)
morph_suppress_test_dialogs(morph_bench_observe)
apply_warnings(morph_bench_observe)
morph_add_benchmark(morph_bench_observe)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_observe ${AF_SANITIZER})
endif()
