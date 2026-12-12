# The benchmark suite: allocation and instruction budgets, teardown scaling,
# dispatch latency, the table measurements and the ui layer's (the interpreter and the mount; the socket and Qt Quick
# ones are in the net and qt_quick subdirectories, added by the top-level directory beside the tests they share
# fixtures with). Built under
# -DMORPH_BUILD_BENCHMARKS=ON or -DMORPH_BUILD_LOAD_TESTS=ON; never part of the
# default unit-test targets or the fast ctest sweep. The ceilings registered
# below (allocation and instruction budgets, teardown scaling) are ctest cases
# labelled `bench`. They run in ci.yml's benchmark-gate job on every pull
# request and in nightly-slow-checks.yml's benchmarks job, as `ctest -L bench`
# on the bench preset, and in the nightly all-features job's full ctest run.
# The relative gate, a pull request's counts against the newest nightly result,
# is scripts/bench/pr_gate.py in benchmark-gate. See docs/spec/benchmarks.md
# ("In CI") and docs/spec/testing_strategy.md.

# morph_add_benchmark() and the manifest are defined in cmake/MorphBenchmark.cmake, so a target defined anywhere
# (examples/lims/bench, for one) can register.

# ── morph::table measurements ────────────────────────────────────────────────
#
# Every case is tagged [.benchmark] (hidden, so no ctest registration): the
# runner passes the tag. The same fixtures the table unit tests use, so the
# wide-table source is linked whole.
#
# Defined first because a WebAssembly build stops after it: the table module needs no Qt and no threads, so it runs
# under Node, while the other benchmarks here need a thread pool. The heap must be allowed to grow (the default is a
# fixed 16 MiB and the 100,000 x 300 column store does not fit), and NODERAWFS lets the harness append its records
# to the file MORPH_BENCH_OUT names on the real file system.
if(TARGET morph_wide_table_model)
    add_executable(morph_bench_table table/bench_table.cpp)
    target_link_libraries(morph_bench_table PRIVATE morph::morph morph_test_main
                          "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>")
    target_include_directories(morph_bench_table PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_options(morph_bench_table PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)
    set(_morph_bench_table_filter "[.benchmark]")
    if(EMSCRIPTEN)
        # A WebAssembly build is single-threaded: the cases tagged [threads] start a worker and are left out.
        # The pre-js copies Node's environment into the program's, which getenv does not see otherwise.
        target_link_options(morph_bench_table PRIVATE -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sNODERAWFS=1
                            --pre-js ${CMAKE_CURRENT_SOURCE_DIR}/table/node_environment.js)
        set_property(TARGET morph_bench_table APPEND PROPERTY LINK_DEPENDS
                     ${CMAKE_CURRENT_SOURCE_DIR}/table/node_environment.js)
        set(_morph_bench_table_filter "[.benchmark]~[threads]")
    endif()
    apply_warnings(morph_bench_table)
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_bench_table ${AF_SANITIZER})
    endif()
    morph_add_benchmark(morph_bench_table ARGS "${_morph_bench_table_filter}" VALGRIND_ARGS "[instructions]")
else()
    message(WARNING "morph_bench_table is not built: it needs the table test fixtures (MORPH_BUILD_UNIT_TESTS=ON).")
endif()

if(EMSCRIPTEN)
    return()
endif()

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
# The figure is 7.00 on libstdc++, which is why the ceiling below is 7.5. 20 processes per
# configuration, plus one run of 24 concurrent processes on twelve cores, read 7.06 in every
# process:
#
#   clang 22.1.8 / libstdc++ 16.2.1, Release, idle       : 7.06, 20 of 20
#   clang 22.1.8 / libstdc++ 16.2.1, Debug,   idle       : 7.06, 20 of 20
#   clang 22.1.8 / libstdc++ 16.2.1, Debug,   24-way     : 7.06, 24 of 24
#   gcc 16.2.1   / libstdc++ 16.2.1, Debug,   idle       : 7.06, 20 of 20
#
# Those 0.06 were the benchmark's own worker queue, a `std::deque` that allocated a 512-byte
# node every 16 tasks: 12 nodes over 200 calls, and 30.72 of the 886.72 bytes per call. The
# queue is a fixed ring now, so 7.00 is that measurement less the queue (inferred, not re-run
# on these toolchains).
#
# The CI legs that build this target are Linux `clang-debug` and `gcc-debug`
# (.github/workflows/nightly-slow-checks.yml, the "all optional features" job), so the Debug
# rows are the ones the default has to hold for.
#
# **There is no spread to leave headroom for.** The benchmark gates the pool
# worker before the caller attaches its handlers, so every call takes the same
# `CompletionState` path and the figure is exact under load as well as idle.
# Without that gate the figure is bimodal -- which side of the race wins decides
# the path -- and no single ceiling separates a regression from a busy runner.
# So 7.5 is not a tolerance band: one more allocation per call reads 8.00 and fails,
# the smallest regression worth a red build, and the half allocation below it
# only keeps the ceiling off a figure that was inferred rather than re-measured.
# A ceiling of 8.0 would pass that regression, since the gate fails only above it. Whoever lowers the
# figure moves this constant in the same commit; a ceiling above the figure by
# more than one allocation lets a regression through without a word.
#
# **Shown firing, not assumed to.** Adding a single `new char[8]` to
# `Bridge::executeVia`'s steady-state path (gcc-debug) took the census one
# allocation per call above the figure and failed the gate; the case's own
# output, from a build whose worker queue still added 0.06:
#
#   heap allocations total     : 1612 (8.06 per call)
#   FAIL: 8.06 allocations per call exceeds --budget=8.00
#
# With the injection removed the same binary passed.
#
# MSVC's STL is excluded by default rather than guessed at: nothing in CI
# measures it, and a ceiling nobody has measured is exactly the kind of control
# this gate exists to be the opposite of.
if(MSVC)
    set(_morph_alloc_budget_default 0)
else()
    set(_morph_alloc_budget_default 7.5)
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

# ── The ui layer on the recording backend ────────────────────────────────────
#
# The interpreter (a `ui/1` document with a table, a rows table, a collection, the engine behind a rows table) and the
# table mount, with no toolkit under them, so the figures are the view tree's own cost. Hidden cases, selected by the
# tag the runner passes. The interpreter's fixtures are the wide-table model's, linked whole.
add_executable(morph_bench_mount ui/bench_mount.cpp)
target_link_libraries(morph_bench_mount PRIVATE morph::morph morph_test_main)
target_include_directories(morph_bench_mount PRIVATE ${CMAKE_SOURCE_DIR}/tests)
apply_warnings(morph_bench_mount)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_mount ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_mount ARGS "[.benchmark]" VALGRIND_ARGS "[instructions]")

if(TARGET morph_wide_table_model)
    add_executable(morph_bench_interpreter ui/bench_interpreter.cpp)
    target_link_libraries(morph_bench_interpreter PRIVATE morph::morph morph_test_main
                          "$<LINK_LIBRARY:WHOLE_ARCHIVE,morph_wide_table_model>")
    target_include_directories(morph_bench_interpreter PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_options(morph_bench_interpreter PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)
    apply_warnings(morph_bench_interpreter)
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_bench_interpreter ${AF_SANITIZER})
    endif()
    morph_add_benchmark(morph_bench_interpreter ARGS "[.benchmark]" VALGRIND_ARGS "[instructions]")
else()
    message(WARNING "morph_bench_interpreter is not built: it needs the table test fixtures (MORPH_BUILD_UNIT_TESTS=ON).")
endif()

# ── The reactive graph ───────────────────────────────────────────────────────
#
# Dependency tracking over k sources and the teardown of N observers of one signal: the totals and the time per source
# and per observer, which is flat down a sweep when the cost is linear. Hidden cases, selected by the tag the runner
# passes.
add_executable(morph_bench_reactive reactive/bench_reactive.cpp)
target_link_libraries(morph_bench_reactive PRIVATE morph::morph morph_test_main)
target_include_directories(morph_bench_reactive PRIVATE ${CMAKE_SOURCE_DIR}/tests)
apply_warnings(morph_bench_reactive)
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph_bench_reactive ${AF_SANITIZER})
endif()
morph_add_benchmark(morph_bench_reactive ARGS "[.benchmark]" VALGRIND_ARGS "[instructions]")

# ── The terminal frontend ────────────────────────────────────────────────────
#
# One frame (fit, then draw) over a widget tree of growing size, with the widgets that were measured counted from
# outside. Built only where morph::tui is (MORPH_BUILD_TUI). The widgets are private to morph_tui, so the target
# includes src, as the tui tests do.
if(TARGET morph_tui)
    add_executable(morph_bench_tui_frame tui/bench_tui_frame.cpp)
    target_link_libraries(morph_bench_tui_frame PRIVATE morph::tui morph_test_main)
    target_include_directories(morph_bench_tui_frame PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tests
                                                             ${CMAKE_SOURCE_DIR}/tests/tui)
    apply_warnings(morph_bench_tui_frame)
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_bench_tui_frame ${AF_SANITIZER})
    endif()
    morph_add_benchmark(morph_bench_tui_frame ARGS "[.benchmark]")
endif()

# ── A client's startup ───────────────────────────────────────────────────────
#
# A local source opened and a shell mounted on the recording backend, with the loader of screen documents counted.
# The count wraps that one symbol at link time (GNU ld and lld, so Linux), which leaves the library uninstrumented;
# the binary is not built where the linker has no `--wrap`.
if(MORPH_BUILD_CLIENT AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(morph_bench_startup ui/bench_startup.cpp)
    target_link_libraries(morph_bench_startup PRIVATE morph::client morph_test_main)
    target_include_directories(morph_bench_startup PRIVATE ${CMAKE_SOURCE_DIR}/tests ${CMAKE_SOURCE_DIR}/examples/common)
    target_link_options(morph_bench_startup PRIVATE
        "LINKER:--wrap=_ZN5morph2ui16loadDocumentTextESt17basic_string_viewIcSt11char_traitsIcEERKNS0_11LoadOptionsE")
    apply_warnings(morph_bench_startup)
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_bench_startup ${AF_SANITIZER})
    endif()
    morph_add_benchmark(morph_bench_startup ARGS "[.benchmark]")
endif()

# Core measurements that need no transport, and the session benchmark.
add_subdirectory(core)
add_subdirectory(session)
