# SPDX-License-Identifier: Apache-2.0
#
# Benchmark registration. A benchmark target is any executable that calls morph_add_benchmark(); the runner
# (scripts/bench/run.py) reads the manifest generated at the end of the top-level directory, so a target defined in
# tests/bench, in an example or anywhere else registers the same way. See docs/spec/benchmarks.md.

# The commit the tree was configured at, stamped on a record when the runner does not supply one.
find_package(Git QUIET)
set(_morph_bench_commit "unknown")
if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse HEAD
                    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                    OUTPUT_VARIABLE _morph_bench_git_head
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _morph_bench_git_status
                    ERROR_QUIET)
    if(_morph_bench_git_status EQUAL 0 AND NOT _morph_bench_git_head STREQUAL "")
        set(_morph_bench_commit "${_morph_bench_git_head}")
    endif()
endif()

set_property(GLOBAL PROPERTY MORPH_BENCHMARK_TARGETS "")

# morph_add_benchmark(<target> [ARGS <arg>...] [VALGRIND_ARGS <arg>...])
#
# Registers an already-defined executable target in the manifest the runner
# reads, with the arguments it runs under, and gives it the compile
# definitions the harness stamps records with. VALGRIND_ARGS are the arguments of the run that
# `run.py --valgrind` makes under callgrind (the cases that count instructions); a benchmark without them is not
# in that run.
function(morph_add_benchmark target)
    cmake_parse_arguments(PARSE_ARGV 1 BENCH "" "" "ARGS;VALGRIND_ARGS")
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_definitions(${target} PRIVATE
        MORPH_BENCH_CONFIGURE_COMMIT="${_morph_bench_commit}"
        MORPH_BENCH_BUILD_TYPE="$<CONFIG>")
    set(_args "")
    foreach(_arg IN LISTS BENCH_ARGS)
        string(REPLACE "\\" "\\\\" _arg "${_arg}")
        string(REPLACE "\"" "\\\"" _arg "${_arg}")
        list(APPEND _args "\"${_arg}\"")
    endforeach()
    list(JOIN _args "," _args_json)
    set(_valgrind_json "")
    if(BENCH_VALGRIND_ARGS)
        set(_valgrind_args "")
        foreach(_arg IN LISTS BENCH_VALGRIND_ARGS)
            string(REPLACE "\\" "\\\\" _arg "${_arg}")
            string(REPLACE "\"" "\\\"" _arg "${_arg}")
            list(APPEND _valgrind_args "\"${_arg}\"")
        endforeach()
        list(JOIN _valgrind_args "," _valgrind_args_json)
        set(_valgrind_json ",\"valgrind_args\":[${_valgrind_args_json}]")
    endif()
    set_property(GLOBAL APPEND PROPERTY MORPH_BENCHMARK_TARGETS ${target})
    set_property(GLOBAL PROPERTY MORPH_BENCHMARK_ARGS_${target} "${_args_json}")
    set_property(GLOBAL PROPERTY MORPH_BENCHMARK_VALGRIND_${target} "${_valgrind_json}")
endfunction()

# One manifest entry per registered benchmark: its name, the absolute path of its binary and the arguments it runs
# under. Written when the top-level directory has finished configuring, so every registration is in it.
function(_morph_write_benchmark_manifest)
    get_property(_targets GLOBAL PROPERTY MORPH_BENCHMARK_TARGETS)
    set(_entries "")
    foreach(_target IN LISTS _targets)
        get_property(_args_json GLOBAL PROPERTY MORPH_BENCHMARK_ARGS_${_target})
        get_property(_valgrind_json GLOBAL PROPERTY MORPH_BENCHMARK_VALGRIND_${_target})
        list(APPEND _entries
             "{\"name\":\"${_target}\",\"path\":\"$<TARGET_FILE:${_target}>\",\"args\":[${_args_json}]${_valgrind_json}}")
    endforeach()
    list(JOIN _entries "," _entries_json)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/tests/bench/bench_manifest.json"
         CONTENT "{\"benchmarks\":[${_entries_json}]}\n")
endfunction()

# Deferred calls run in the order they were queued, and a benchmark target may itself be created by a call deferred
# later than this file is included (an example's, which waits for a library the top-level directory defines last).
# The writer is therefore queued from inside a deferred call, which puts it behind everything queued so far.
function(_morph_queue_benchmark_manifest)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _morph_write_benchmark_manifest)
endfunction()

if(MORPH_BUILD_BENCHMARKS OR MORPH_BUILD_LOAD_TESTS)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _morph_queue_benchmark_manifest)
endif()
