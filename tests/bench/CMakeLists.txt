# The benchmark suite: allocation and instruction budgets, teardown scaling,
# dispatch latency and the table measurements. Built under
# -DMORPH_BUILD_BENCHMARKS=ON or -DMORPH_BUILD_LOAD_TESTS=ON; never part of the
# default unit-test targets or the fast ctest sweep. The count gates registered
# below run in the nightly workflow (.github/workflows/nightly-slow-checks.yml,
# the all-features job), not in ci.yml. See docs/spec/benchmarks.md and
# docs/spec/testing_strategy.md.

# The commit the tree was configured at, stamped on a record when the runner
# does not supply one.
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

# morph_add_benchmark(<target> [ARGS <arg>...])
#
# Registers an already-defined executable target in the manifest the runner
# reads, with the arguments it runs under, and gives it the compile
# definitions the harness stamps records with.
function(morph_add_benchmark target)
    cmake_parse_arguments(PARSE_ARGV 1 BENCH "" "" "ARGS")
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
    set_property(GLOBAL APPEND PROPERTY MORPH_BENCHMARK_TARGETS ${target})
    set_property(GLOBAL PROPERTY MORPH_BENCHMARK_ARGS_${target} "${_args_json}")
endfunction()

add_executable(morph_bench bench_dispatch_latency.cpp)
target_link_libraries(morph_bench PRIVATE morph::morph morph_test_main)
target_include_directories(morph_bench PRIVATE ${CMAKE_SOURCE_DIR}/tests)
morph_add_benchmark(morph_bench)
target_compile_definitions(morph_bench PRIVATE BENCH_ARTIFACT_DIR="${CMAKE_CURRENT_BINARY_DIR}")
apply_warnings(morph_bench)

# Instrumented under the same deliberate decision as tests/soak.
# The numbers a sanitized benchmark reports are not comparable with an
# unsanitized one and are not meant to be: on a sanitizer preset this target is
# a correctness run over the dispatch path, and the throughput figures it
# publishes come from the ordinary presets.
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench ${AF_SANITIZER})
endif()

include(Catch)
catch_discover_tests(morph_bench DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 60 LABELS "bench")

# Allocation census for one local dispatch. A binary of its own,
# not a case in morph_bench, because it replaces the global operator new: the
# replacement is process-wide and would perturb every other measurement in the
# same binary. Run it by hand for the numbers and the per-allocation breakdown:
#   ./build/tests/bench/morph_bench_alloc [--attribute]
# See the file's own header comment for the method, and
# docs/spec/testing_strategy.md.
add_executable(morph_bench_alloc bench_dispatch_allocations.cpp)
target_link_libraries(morph_bench_alloc PRIVATE morph::morph)
morph_suppress_test_dialogs(morph_bench_alloc)
apply_warnings(morph_bench_alloc)
morph_add_benchmark(morph_bench_alloc)
# -Wmismatched-new-delete pairs a `new` the compiler inlined with the
# `std::free` inside the *replaced* `operator delete` and calls it a mismatch.
# It is not one: replacing the global allocation functions is this program's
# entire purpose, and forwarding them to malloc/free is how such a replacement
# is written. Scoped to this one target rather than relaxed anywhere else.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(morph_bench_alloc PRIVATE -Wno-mismatched-new-delete)
endif()
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_alloc ${AF_SANITIZER})
endif()

# ── The allocation budget, as a ctest gate ───────────────────────────────────
#
# A benchmark has to *fail* when the budget regresses:
# `tests/bench/bench_dispatch_latency.json` produced and never
# diffed is the "control that measures nothing" failure AGENTS.md warns
# about. A census nobody compares is the same thing with extra steps, so the
# census is compared here.
#
# **The ceiling is a per-toolchain figure, and that is why it is a cache
# variable rather than a constant.** An allocation count depends on the
# standard library's small-object thresholds, not only on morph's code: a
# number that is right on libstdc++ can be wrong on MSVC's STL, where
# `std::function`'s inline buffer is larger. So the default below is the
# figure measured on the toolchains that actually run this target in CI, and
# anything else can set its own. Setting it to 0 disables the gate.
#
# Measured on this tree at 8.06, which is why the ceiling below is 9.0. 20 processes per
# configuration, plus one run of 24 concurrent processes on twelve cores:
#
#   clang 22.1.8 / libstdc++ 16.2.1, Release, idle       : 8.06, 20 of 20
#   clang 22.1.8 / libstdc++ 16.2.1, Debug,   idle       : 8.06, 20 of 20
#   clang 22.1.8 / libstdc++ 16.2.1, Debug,   24-way     : 8.06, 24 of 24
#   gcc 16.2.1   / libstdc++ 16.2.1, Debug,   idle       : 8.06, 20 of 20
#
# The CI legs that build this target are Linux `clang-debug` and `gcc-debug`
# (.github/workflows/nightly-slow-checks.yml, the "all optional features" job), so the Debug
# rows are the ones the default has to hold for.
#
# **There is no spread to leave headroom for, and that is recent.** Before the
# worker gate this file's benchmark now uses, the figure was bimodal -- ~17 on
# an idle machine and ~13 on a loaded one, for the same binary -- because
# whether the caller beat the pool thread to attaching its handlers decided
# which `CompletionState` path they took. A ceiling over an unpinned race is
# either flaky or blind: the unpinned loaded mode
# (13.06) sits *below* the pinned idle mode (14.06), so no single number
# could have separated a regression from a busy runner. With the race pinned
# the figure is exact, so 9.0 is not a tolerance band -- it is "one more
# allocation per call than we spend now", which is the smallest regression
# worth a red build.
#
# **Why this number was moved rather than left alone.** 15.0 was set against a
# 14.06 figure; once Part B took the figure to 8.06 the same constant tolerated
# a complete regression back to the pre-Part-B path without a word, which is a
# gate holding a line nobody is standing on any more. Whoever next reduces the
# figure should move this constant in the same commit, for the same reason.
#
# **Shown firing, not assumed to.** Adding a single `new char[8]` to
# `Bridge::executeVia`'s steady-state path (clang-debug,
# MORPH_BUILD_LOAD_TESTS=ON) takes the census to 9.06 and turns
# `bench.alloc_budget` red -- ctest exit 8, and from the case's own output:
#
#   heap allocations total     : 1812 (9.06 per call)
#   FAIL: 9.06 allocations per call exceeds --budget=9.00
#
# With the injection removed the same ctest case passes at 8.06. One extra
# allocation per call is therefore the resolution of this gate, which is what
# "one more allocation than we spend now" is meant to mean -- and note that the
# same 9.06 passed silently under the 15.0 this replaces.
#
# MSVC's STL is excluded by default rather than guessed at: nothing in CI
# measures it, and a ceiling nobody has measured is exactly the kind of control
# this gate exists to be the opposite of.
if(MSVC)
    set(_morph_alloc_budget_default 0)
else()
    set(_morph_alloc_budget_default 9.0)
endif()
set(MORPH_ALLOC_BUDGET_PER_CALL "${_morph_alloc_budget_default}" CACHE STRING
    "Ceiling, in heap allocations per local execute round trip, that morph_bench_alloc enforces as a ctest case. 0 disables the gate. See tests/bench/CMakeLists.txt for how the default was measured.")

if(NOT MORPH_ALLOC_BUDGET_PER_CALL EQUAL 0)
    # --lookup-budget=0 is exact, not a ceiling with headroom: transparent keys
    # make `ActionDispatcher`'s key lookups and
    # `journal::PayloadMigrationRegistry::find` allocate nothing at all, for
    # ids of any length. "Nothing at all" is a property that either holds or
    # has regressed. There is no toolchain on which a transparent lookup
    # allocates, so this half needs no per-toolchain default.
    #
    # --id-length-budget covers the third registry,
    # `ActionExecuteRegistry`, which cannot be probed on its own -- it
    # dispatches whatever it finds -- so what is gated is the gap between an
    # `executeJson` over ids past libstdc++'s SSO buffer and one over ids
    # inside it. 0.5 rather than 0 is measured, not padded: the figure reads
    # 0.01 because of a deterministic two-allocation one-off that follows
    # census order rather than id length, and making either half of that key
    # opaque again takes it to 3.00. The binary's own comment at the check
    # carries the measurement. Like the lookup half it is toolchain-independent
    # -- it is a difference between two runs of the same build.
    add_test(NAME bench.alloc_budget
             COMMAND morph_bench_alloc "--budget=${MORPH_ALLOC_BUDGET_PER_CALL}" "--lookup-budget=0"
                     "--id-length-budget=0.5")
    set_tests_properties(bench.alloc_budget PROPERTIES TIMEOUT 120 LABELS "bench")
endif()

# ── Instructions per local call ──────────────────────────────────────────────
#
# User-space retired instructions per local `execute` round trip, from Linux
# `perf_event_open`. The allocation gate above cannot see a cost that
# allocates nothing and a wall-clock gate cannot be tight on a shared runner;
# an instruction count moves with the code and not with the machine's load.
# A binary of its own because the counter has to be opened before the pool's
# threads exist, so that they inherit it.
add_executable(morph_bench_instr bench_dispatch_instructions.cpp)
target_link_libraries(morph_bench_instr PRIVATE morph::morph)
morph_suppress_test_dialogs(morph_bench_instr)
apply_warnings(morph_bench_instr)
morph_add_benchmark(morph_bench_instr)

# Exit code 77 is "the counter could not be opened" (containers,
# `perf_event_paranoid` above 2, non-Linux). It is registered as ctest's skip
# return code so such a runner shows `Skipped` instead of a pass that measured
# nothing.
#
# **The ceiling is per toolchain and per build type**, hence a cache variable:
# an instruction count is a property of the compiler, the optimizer and the
# standard library. 0 disables the gate. It is not registered at all under a
# sanitizer, whose instrumentation changes the count by an order of magnitude.
# Measured on this tree, 12 processes per row, user-space instructions per
# local round trip (min / median / max); a bare cross-thread round trip with no
# morph in it costs 0.8k (Release) to 1.1k (Debug) of that:
#
#   gcc 16.2.1   / libstdc++ 16.2.1, Release : 6345 / 7019 / 7587 (12 runs while
#                                               the machine was compiling); 7443 / 7445 /
#                                               7445 (10 runs, idle)
#   gcc 16.2.1   / libstdc++ 16.2.1, Debug   : 54863 / 57978 / 59229
#   clang 22.1.8 / libstdc++ 16.2.1, Debug   : 54155 / 57005 / 57474
#
# **The figure is not exact, unlike the allocation count**, and the spread is
# the reason for the headroom: it moves by about +-10% between processes,
# because whether a reply beats its `.then` to being attached, and how often a
# thread goes to sleep on a futex, differ from run to run. The defaults are
# therefore the worst figure seen plus a margin a regression has to exceed:
# Debug (what CI builds: Linux `clang-debug` and `gcc-debug`) 65000, 10% over
# the maximum; Release and the other optimized types 9000, 19% over it. A
# regression has to cost more than that margin -- about 6000 instructions in
# Debug, 1400 in Release -- to turn this red, which is a lock, a growing scan
# or a payload copy, not a stray branch. The allocation gate above is the
# fine-grained one.
#
# **Shown firing, not assumed to**: a loop of volatile operations inside the
# model's action, the sole change, turns `bench.instr_budget` red:
#
#   Debug,   gcc:    FAIL: 67238 instructions per call exceeds --budget=65000
#   Release, gcc:    FAIL: 10449 instructions per call exceeds --budget=9000
#
# (1000 iterations of a volatile counter in the action: +8000 and +3000
# instructions per call.)
#
# and the unmodified tree passes again. Where the counter cannot be opened the
# case reports `Skipped` instead; see the SKIP_RETURN_CODE note above.
if(MSVC OR DEFINED AF_SANITIZER)
    set(_morph_instr_budget_default 0)
elseif(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$")
    set(_morph_instr_budget_default 9000)
else()
    # Debug, and a multi-config generator, which has no single build type to
    # read: the Debug figure is the one CI measured.
    set(_morph_instr_budget_default 65000)
endif()
set(MORPH_INSTR_BUDGET_PER_CALL "${_morph_instr_budget_default}" CACHE STRING
    "Ceiling, in user-space retired instructions per local execute round trip, that morph_bench_instr enforces as a ctest case. 0 disables the gate. See tests/bench/CMakeLists.txt for how the default was measured.")

if(NOT MORPH_INSTR_BUDGET_PER_CALL EQUAL 0)
    add_test(NAME bench.instr_budget
             COMMAND morph_bench_instr "--budget=${MORPH_INSTR_BUDGET_PER_CALL}")
    set_tests_properties(bench.instr_budget PROPERTIES TIMEOUT 120 LABELS "bench" SKIP_RETURN_CODE 77)
endif()

# ── Handler teardown scaling ─────────────────────────────────────────────────
#
# Per-handler destroy cost at 32000 live handlers over the cost at 2000. The
# gate is the RATIO, so machine speed, build type and scheduler cancel: a
# constant-cost teardown reads about 1, a teardown that scans every live
# handler reads about 16 (the count ratio). MORPH_TEARDOWN_MAX_RATIO is the
# ceiling; 0 disables the gate. Nothing in it is toolchain-specific, so the
# default is the same everywhere, Windows included.
#
# TEARDOWN-MEASUREMENTS
add_executable(morph_bench_teardown bench_handler_teardown.cpp)
target_link_libraries(morph_bench_teardown PRIVATE morph::morph)
morph_suppress_test_dialogs(morph_bench_teardown)
apply_warnings(morph_bench_teardown)
morph_add_benchmark(morph_bench_teardown)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_teardown ${AF_SANITIZER})
endif()
set(MORPH_TEARDOWN_MAX_RATIO 7.0 CACHE STRING
    "Ceiling on per-handler destroy cost at 32000 live handlers over the cost at 2000, enforced by morph_bench_teardown as a ctest case. 0 disables the gate.")
if(NOT MORPH_TEARDOWN_MAX_RATIO EQUAL 0)
    add_test(NAME bench.teardown_scaling
             COMMAND morph_bench_teardown "--max-ratio=${MORPH_TEARDOWN_MAX_RATIO}")
    set_tests_properties(bench.teardown_scaling PROPERTIES TIMEOUT 300 LABELS "bench")
endif()

# ── Multi-model scaling (report only) ────────────────────────────────────────
#
# `ModelStrands::post` throughput over 1, 2, 4 and 8 threads and 1024 keys,
# against the bare pool, for empty, ~1 us and ~5 us task bodies. Deliberately
# NOT a budget and not a ctest case: wall-clock scaling depends on the core
# count, the scheduler and whatever else shares the machine, so no ceiling
# would hold from one runner to the next, and a ceiling loose enough to hold
# would catch nothing. Run it by hand and read the table:
#   ./build/tests/bench/morph_bench_scaling
# It exits non-zero on a gross fault (a task lost or run twice), which is
# machine-independent.
add_executable(morph_bench_scaling bench_model_scaling.cpp)
target_link_libraries(morph_bench_scaling PRIVATE morph::morph)
morph_suppress_test_dialogs(morph_bench_scaling)
apply_warnings(morph_bench_scaling)
morph_add_benchmark(morph_bench_scaling)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_scaling ${AF_SANITIZER})
endif()

# ── morph::table measurements ────────────────────────────────────────────────
#
# Every case is tagged [.benchmark] (hidden, so no ctest registration): the
# runner passes the tag. The same fixtures the table unit tests use, so the
# wide-table source is linked whole.
if(TARGET morph_wide_table_model)
    add_executable(morph_bench_table table/bench_table.cpp)
    target_link_libraries(morph_bench_table PRIVATE morph::morph morph_test_main
                          "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>")
    target_include_directories(morph_bench_table PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_options(morph_bench_table PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)
    apply_warnings(morph_bench_table)
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_bench_table ${AF_SANITIZER})
    endif()
    morph_add_benchmark(morph_bench_table ARGS "[.benchmark]")
else()
    message(WARNING "morph_bench_table is not built: it needs the table test fixtures (MORPH_BUILD_UNIT_TESTS=ON).")
endif()

# ── The manifest ─────────────────────────────────────────────────────────────
#
# One entry per registered benchmark: its name, the absolute path of its
# binary and the arguments it runs under. scripts/bench/run.py reads it.
get_property(_morph_bench_targets GLOBAL PROPERTY MORPH_BENCHMARK_TARGETS)
set(_morph_bench_entries "")
foreach(_target IN LISTS _morph_bench_targets)
    get_property(_args_json GLOBAL PROPERTY MORPH_BENCHMARK_ARGS_${_target})
    list(APPEND _morph_bench_entries
         "{\"name\":\"${_target}\",\"path\":\"$<TARGET_FILE:${_target}>\",\"args\":[${_args_json}]}")
endforeach()
list(JOIN _morph_bench_entries "," _morph_bench_entries_json)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bench_manifest.json"
     CONTENT "{\"benchmarks\":[${_morph_bench_entries_json}]}\n")
