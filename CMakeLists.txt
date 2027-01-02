cmake_minimum_required(VERSION 3.25)

project(morph
    VERSION 0.1.0
    DESCRIPTION "Bridge/Model/Executor async framework"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Global, build-wide: the Lightweight ORM (fetched into examples/common's
# ladder testkit) includes <Windows.h> from SqlStatement.hpp
# with no NOMINMAX/WIN32_LEAN_AND_MEAN guard of its own, so its `min`/`max`
# macros leak into every translation unit that (transitively) includes it and
# break any later std::min/std::max/std::numeric_limits<T>::min() call in the
# same TU (e.g. examples/common/clock.hpp). Defined here, before any
# subdirectory is added, so it reaches every target that could end up in such
# a TU, not just the ones that call apply_warnings().
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# Links run at most this many at once under Ninja. A debug-info link of a ladder test binary takes several GB, and a
# build parallel to the core count links as many binaries at once, which is what exhausts a 16 GB CI runner; compiles
# keep the full parallelism.
set(MORPH_LINK_JOBS 2 CACHE STRING "Links Ninja runs at once (0: no limit)")
if(CMAKE_GENERATOR MATCHES "Ninja" AND MORPH_LINK_JOBS GREATER 0)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS morph_link=${MORPH_LINK_JOBS})
    set(CMAKE_JOB_POOL_LINK morph_link)
endif()

option(MORPH_BUILD_TESTS         "Build tests"         ON)
# OFF builds no target under tests/ itself: morph_core_tests, morph_runtime_tests, morph_forms_tests, morph_ui_document_tests, morph_ui_shell_tests, morph_ui_table_tests, morph_table_tests and the compile checks. A job that runs only
# the ladder's or a frontend's suites sets it, since those targets are most of its build and another job builds and
# runs them. The suites in tests/<frontend>/ and the ladder's are still built under MORPH_BUILD_TESTS.
option(MORPH_BUILD_UNIT_TESTS    "Build the library's own suites in tests/ (morph_core_tests, morph_runtime_tests, morph_forms_tests, morph_ui_document_tests, morph_ui_shell_tests, morph_ui_table_tests, morph_table_tests, compile checks)" ON)
option(MORPH_BUILD_SHARED        "Build morph::morph as a shared library (MORPH_API marks what it exports; symbols are hidden by default)" OFF)
# A shared morph links a shared core-cpp (CORE_CPP_BUILD_SHARED): core-cpp keeps
# process and thread state of its own, such as the current executor, and a
# static copy in both libmorph and the executable would be two. Static
# libraries this tree links into the shared morph are position-independent.
if(MORPH_BUILD_SHARED)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    # Windows finds a DLL only beside the executable (or on PATH), and a test
    # binary also runs at build time, to list its cases. One flat directory for
    # every executable, morph.dll and core-cpp's DLLs is what makes both work.
    if(WIN32 AND NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
        set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
    endif()
    # An installed libmorph needs core-cpp's libraries, and each of those needs
    # the others; all are installed into one directory. A search path relative
    # to the library itself finds them wherever the prefix lands, instead of
    # relying on the program's own search path, which the loader does not apply
    # to a library's dependencies.
    if(NOT DEFINED CMAKE_INSTALL_RPATH)
        if(APPLE)
            set(CMAKE_INSTALL_RPATH "@loader_path")
        elseif(UNIX)
            set(CMAKE_INSTALL_RPATH "$ORIGIN")
        endif()
    endif()
endif()
option(MORPH_BUILD_EXAMPLES      "Build examples"      ON)
option(MORPH_BUILD_HMAC_EXAMPLES "Build vetted-HMAC adapter examples (libsodium/OpenSSL, heavy deps)" OFF)

# The application ladder (examples/LADDER.md): a shared testkit + GUI
# architecture consumed by every ladder rung. Off by default like the other
# heavy-dependency example options; needs MORPH_BUILD_QT and MORPH_BUILD_TESTS
# (checked inside examples/common/CMakeLists.txt with a clear FATAL_ERROR).
option(MORPH_BUILD_LADDER "Build the application ladder's shared testkit/GUI infrastructure and enabled rungs" OFF)

# Cache list of rungs to build when MORPH_BUILD_LADDER=ON. "all" builds every
# rung with a CMakeLists.txt under examples/<rung>/; a semicolon-separated
# subset (e.g. "bookmarks;lims") builds only those (see examples/TESTING.md,
# "Build system and CI").
set(MORPH_LADDER_RUNGS "all" CACHE STRING "Semicolon-separated list of ladder rungs to build, or \"all\"")

if(MORPH_BUILD_HMAC_EXAMPLES AND NOT MORPH_BUILD_EXAMPLES)
    message(WARNING "MORPH_BUILD_HMAC_EXAMPLES is ignored: it lives under examples/vetted_hmac, "
                    "which needs MORPH_BUILD_EXAMPLES=ON.")
endif()

option(MORPH_BUILD_QT            "Build Qt6 WebSocket backend and tests" OFF)
option(MORPH_BUILD_NET           "Build the morph::net raw-socket WebSocket transport (POSIX only; see docs/spec/core/backend.md)" OFF)
option(MORPH_BUILD_TUI           "Build morph::tui, the terminal frontend over core-cpp's core::tui (a compiled library; fetches libunicode if not installed)" OFF)
# Emscripten aborts on a throw unless catching is enabled, and morph reports refusals, invalid input and failed calls
# as exceptions: a WebAssembly build compiles and links every target with it. `js` is Emscripten's JavaScript-based
# handling, which the Qt for WebAssembly kits are built with; `wasm` is WebAssembly's native exceptions, which every
# object and library of the link must use too, so it only links against libraries built the same way (a build with
# no Qt, such as the table benchmark under Node).
set(MORPH_WASM_EXCEPTIONS "js" CACHE STRING "Exception handling of a WebAssembly build: js (-fexceptions) or wasm (-fwasm-exceptions)")
set_property(CACHE MORPH_WASM_EXCEPTIONS PROPERTY STRINGS js wasm)
if(EMSCRIPTEN)
    if(MORPH_WASM_EXCEPTIONS STREQUAL "wasm")
        add_compile_options(-fwasm-exceptions)
        add_link_options(-fwasm-exceptions)
    elseif(MORPH_WASM_EXCEPTIONS STREQUAL "js")
        add_compile_options(-fexceptions)
        add_link_options(-fexceptions)
    else()
        message(FATAL_ERROR "MORPH_WASM_EXCEPTIONS is '${MORPH_WASM_EXCEPTIONS}'; it is js or wasm")
    endif()
endif()

# core-cpp builds no core::tui under Emscripten, so there is nothing for
# morph::tui to wrap there.
if(MORPH_BUILD_TUI AND EMSCRIPTEN)
    message(WARNING "MORPH_BUILD_TUI is ignored under Emscripten: core-cpp builds no core::tui there.")
    set(MORPH_BUILD_TUI OFF)
endif()
option(MORPH_BUILD_QT_QUICK      "Build morph::qt_quick, the Qt Quick renderer and frontend (a compiled library; needs MORPH_BUILD_QT and Qt 6.5+ Quick)" OFF)
if(MORPH_BUILD_QT_QUICK AND NOT MORPH_BUILD_QT)
    message(FATAL_ERROR "MORPH_BUILD_QT_QUICK=ON needs MORPH_BUILD_QT=ON: morph::qt_quick runs its runtime on morph::qt's QtExecutor.")
endif()
option(MORPH_BUILD_CLIENT        "Build morph::client, the generic client's source and shell (a compiled library; needs only morph)" ON)
if(MORPH_BUILD_EXAMPLES AND NOT MORPH_BUILD_CLIENT)
    message(FATAL_ERROR "MORPH_BUILD_EXAMPLES=ON needs MORPH_BUILD_CLIENT=ON: the examples' client and their screen "
                        "tests run on morph::client.")
endif()
option(MORPH_BUILD_FUZZERS       "Build libFuzzer harnesses over wire::decode/dispatchExecute (Clang only)" OFF)
option(MORPH_BUILD_LOAD_TESTS    "Build the soak + throughput/latency benchmark targets" OFF)
option(MORPH_BUILD_BENCHMARKS    "Build the benchmark suite (tests/bench) and its manifest; see docs/spec/benchmarks.md" OFF)
# Opt-in reference durable IOfflineQueue backed by SQLite (raw sqlite3 C API).
# Resolved via CMake's bundled FindSQLite3 module against a system SQLite3 dev
# package -- deliberately NOT added to vcpkg.json, so vcpkg-toolchain presets
# do not install it unconditionally. Off by default: the standard build tree
# never needs SQLite3 to be present. See docs/spec/offline/offline.md,
# "SqliteOfflineQueue".
option(MORPH_BUILD_OFFLINE_SQLITE "Build the SQLite-backed durable IOfflineQueue reference implementation (needs SQLite3)" OFF)
option(MORPH_BUILD_DOCUMENTATION "Build doxygen docs"  OFF)
option(MORPH_BUILD_CLANG_TIDY   "Enable clang-tidy checks (warnings-as-errors)" OFF)
option(MORPH_ENABLE_STRICT_COMPILATION
    "Enable strict compilation: treat all warnings as errors with extra diagnostics"
    ON
)
# Opt-in production guard: when ON, session_auth.hpp drops the `mac = hmacSha256`
# default argument on TokenIssuer/TokenVerifier/SigningAuthorizer, so any
# construction relying on the reference HMAC's default fails to compile and a
# vetted MacFunction (see examples/vetted_hmac/) must be injected explicitly.
# Keys on a build configuration the deployer chooses, not on CMAKE_BUILD_TYPE,
# so a zero-dependency local/low-stakes deployment can keep the reference impl
# by leaving this off. See docs/spec/security.md, "Recommended production
# wiring". Off by default: the standard build is unaffected.
option(MORPH_REQUIRE_VETTED_HMAC
    "Fail to build if a call site relies on the reference hmacSha256 default; forces an explicit vetted MacFunction"
    OFF
)

# Opt-in linker-footprint guard for a pure client -- one that dispatches every
# action to a remote peer and never constructs a model locally. Registering a
# model normally emits two registrars (registerModelOnce, registerActionOnce)
# whose bodies call the model's constructor and Model::execute -- pulling in
# implementations (a database driver, a native UI framework, an OS-specific
# API) a client target may not even have a link path for, and definitely never
# calls. The third registrar (registerActionExecutorOnce) routes through
# Bridge::executeVia -> IBackend::execute (fully abstract) and needs only the
# action's JSON codecs plus Model::execute's *declaration* -- never its body
# -- so it stays emitted regardless. See docs/spec/core/registry.md,
# "MORPH_CLIENT_ONLY".
#
# PUBLIC on the morph target, not per-consumer: the macro changes
# which registrars a model header emits, so two translation units disagreeing
# about it would violate ODR. Off by default: the standard build is unaffected.
#
# NEVER enable this for a process that hosts models (a server, or any Bridge
# running LocalBackend) -- it would silently register nothing, failing at
# runtime with "unknown model type" instead of at compile/link time.
option(MORPH_CLIENT_ONLY
    "Suppress the model-owning registrars so a pure remote client need not link model constructor/execute bodies. NEVER enable for a process that hosts models."
    OFF
)

# Observability (`morph::observe`: metric and trace sinks) is on by default. OFF
# compiles the emit sites out of the dispatch path -- the clock reads and the
# in-flight counter `LocalBackend` keeps for its metrics included -- and makes
# installing a sink a compile error naming this option. PUBLIC on the morph
# target, not per-consumer: the macro changes what inline functions in the
# public headers are, so two translation units disagreeing about it would
# violate ODR. See docs/spec/core/observability.md.
option(MORPH_ENABLE_OBSERVABILITY
    "Build the metric and trace seams (morph::observe). OFF compiles them out of the dispatch path and makes installing a sink a compile error."
    ON
)

# Both Qt consumers (the WebSocket backend and the Qt Quick frontend) need
# Qt6 auto-detected on Windows before their find_package(Qt6 ...) calls run.
if(WIN32 AND (MORPH_BUILD_QT OR MORPH_BUILD_QT_QUICK))
    include(cmake/FindQt.cmake)
endif()

include(cmake/compiler_options.cmake)

# Compiler-cache launcher selection: pace-cc (when a pace-kv daemon
# answers) -> sccache -> ccache -> none. Included before any target or fetched
# dependency (glaze and core-cpp, through CPM, below) so those get cached too. See
# cmake/CompileCache.cmake for the full selection logic; it declares its own
# USE_COMPILER_CACHE/PACE_ADDR options.
include(cmake/CompileCache.cmake)
include(cmake/MorphBenchmark.cmake)

# ── clang-tidy integration ─────────────────────────────────────────────────
if(MORPH_BUILD_CLANG_TIDY)
    find_program(CLANG_TIDY_BIN clang-tidy REQUIRED)
    set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY_BIN};--warnings-as-errors=*;--header-filter=include/morph/.*")
    message(STATUS "clang-tidy: ${CLANG_TIDY_BIN} (warnings as errors)")
endif()

# Registered before any subdirectory so demo-level add_test calls (examples/
# forms) land in the test set alongside the Catch2 suite.
if(MORPH_BUILD_TESTS)
    enable_testing()
endif()

# ── Dependencies: CPM, over one shared source cache ─────────────────────────
# Every dependency morph fetches goes through CPMAddPackage, and CPM keeps the
# sources it clones in CPM_SOURCE_CACHE, keyed on the package and its revision.
# A second configure -- another preset, another build directory, the install
# check's scratch tree -- then clones nothing, and CI restores the directory
# from actions/cache rather than cloning glaze, Catch2, Lightweight and
# doxygen-awesome-css again on every job: a burst of anonymous clones from one
# egress address is answered with 401 by github.com, which git reports as
# "could not read Username". A cache miss still fetches.
#
# The default is inside the checkout (.cache/ is ignored), so it needs no
# setup and is never shared between checkouts by surprise. An explicit
# -DCPM_SOURCE_CACHE or the environment variable of the same name wins.
if(NOT DEFINED CPM_SOURCE_CACHE AND NOT DEFINED ENV{CPM_SOURCE_CACHE})
    set(CPM_SOURCE_CACHE "${CMAKE_CURRENT_SOURCE_DIR}/.cache/cpm" CACHE PATH
        "Where CPM keeps the sources of every fetched dependency")
endif()

# CPM itself is loaded only when something has to be fetched: its bootstrap
# downloads CPM.cmake, so loading it unconditionally would put the network on
# the path of a configure whose every dependency is already installed -- the
# shape a package-manager build (vcpkg, Conan, a distribution) has, where
# reaching the network is not allowed. Each fetch site calls
# morph_use_cpm(<what> [<why>]) before its CPMAddPackage; the first one to
# load CPM names itself in a STATUS line, so a failed bootstrap download says
# which dependency asked for it. A parent project that has loaded CPM already
# is reused, not loaded again.
#
# A macro, not a function, so CPM's own non-cache variables land in the
# caller's scope rather than vanishing with a function's.
set(MORPH_CPM_BOOTSTRAP "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CPM.cmake")
macro(morph_use_cpm _morph_cpm_for)
    if(NOT COMMAND CPMAddPackage)
        if(${ARGC} GREATER 1)
            set(_morph_cpm_why "${ARGV1}")
        else()
            set(_morph_cpm_why "not found installed (install it and point CMAKE_PREFIX_PATH at it to configure without the network)")
        endif()
        message(STATUS "morph: loading CPM to fetch ${_morph_cpm_for}: ${_morph_cpm_why}")
        unset(_morph_cpm_why)
        include("${MORPH_CPM_BOOTSTRAP}")
    endif()
endmacro()

# ── glaze ────────────────────────────────────────────────────────────────────
# On Windows vcpkg provides glaze. Elsewhere CPM fetches it, so that CI does
# not require vcpkg. The version bound matters: without it an older
# system/user install (e.g. a stray 4.x in ~/.local) silently shadows the
# pinned v7.4.0 and breaks schema generation.
# One place for the bound, because morphConfig.cmake has to state it too: an
# installed morph whose package config asks for a different glaze than the
# build used would resolve a header set the build never compiled against.
#
# find_package first and CPMAddPackage only when it finds nothing, rather than
# CPM_USE_LOCAL_PACKAGES: that option is global, so it would also change how
# Lightweight's own CPM dependencies resolve, and it passes the fetched pin as
# the version it asks find_package for -- which for Catch2 below would refuse
# the distribution's 3.4.0 that the clang-tidy leg is pinned to analyse.
set(MORPH_GLAZE_VERSION 7.4)
find_package(glaze ${MORPH_GLAZE_VERSION} CONFIG QUIET)
if(NOT glaze_FOUND)
    morph_use_cpm(glaze)
    CPMAddPackage(
        NAME glaze
        GITHUB_REPOSITORY stephenberry/glaze
        GIT_TAG v7.4.0
        OPTIONS "glaze_ENABLE_TESTS OFF")
endif()

# ── Tracy (optional) ────────────────────────────────────────────────────────
# MORPH_ENABLE_TRACY turns morph's MORPH_ZONE/MORPH_PLOT/... macros
# (include/morph/core/profiler.hpp) into Tracy calls. Found first, as glaze
# is, and fetched only when no installed Tracy is found.
#
# Before core-cpp, because core-cpp has Tracy instrumentation of its own
# (CORE_CPP_WITH_TRACY) and, with morph passing CORE_CPP_FETCH_DEPS OFF, takes
# the Tracy::TracyClient its parent has already provided. Added after it, a
# build with both on would have no client for core-cpp to find.
#
# The tag and the CPM name are Lightweight's, deliberately: an application
# that links both libraries must end up with exactly one TracyClient, because
# two copies of the client -- let alone two versions -- in one process do not
# work. With the same NAME, whichever of the two adds Tracy first fetches it
# and the other's CPMAddPackage reuses that copy; with the same tag, neither
# side is handed a version it did not ask for. TRACY_ON_DEMAND is
# Lightweight's choice too, and the one a library should make: without it the
# client buffers every event from process start until a profiler connects,
# which in a process nobody profiles is a leak. MORPH_TRACY_ON_DEMAND=OFF is
# for a capture that must see a program from its first zone -- the nightly
# capture job -- and, like the tag, applies only when morph is the one that
# fetches Tracy. It is a morph option rather than TRACY_ON_DEMAND itself
# because CPM passes OPTIONS as normal variables, which a -D on the command
# line cannot override.
#
# The define and the link are PUBLIC: the macros expand in the consumer's own
# translation units as well as in the library's, and every one of them has
# to agree on MORPH_TRACY_ENABLED (see profiler.hpp on why that is an ODR
# matter).
option(MORPH_ENABLE_TRACY "Instrument morph's hot paths with Tracy profiler zones (fetches Tracy if not installed)" OFF)
option(MORPH_TRACY_ON_DEMAND "Build a fetched Tracy client that records only while a profiler is connected" ON)
mark_as_advanced(MORPH_TRACY_ON_DEMAND)
set(MORPH_TRACY_GIT_TAG v0.13.1)
if(MORPH_ENABLE_TRACY)
    find_package(Tracy CONFIG QUIET)
    if(NOT Tracy_FOUND AND NOT TARGET Tracy::TracyClient)
        morph_use_cpm(Tracy)
        CPMAddPackage(
            NAME tracy
            GITHUB_REPOSITORY wolfpld/tracy
            GIT_TAG ${MORPH_TRACY_GIT_TAG}
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
            OPTIONS "TRACY_ENABLE ON" "TRACY_ON_DEMAND ${MORPH_TRACY_ON_DEMAND}")
    endif()
    # A TracyClient built without TRACY_ENABLE compiles every Tracy macro to
    # nothing: the build would report profiling on and record no zone at all.
    get_target_property(_morph_tracy_defs Tracy::TracyClient INTERFACE_COMPILE_DEFINITIONS)
    if(NOT "${_morph_tracy_defs}" MATCHES "TRACY_ENABLE")
        message(FATAL_ERROR
            "MORPH_ENABLE_TRACY=ON, but the Tracy::TracyClient this configure found does not define "
            "TRACY_ENABLE in its interface, so every zone would compile to nothing. Use a Tracy "
            "built with TRACY_ENABLE=ON, or let morph fetch ${MORPH_TRACY_GIT_TAG}.")
    endif()
    unset(_morph_tracy_defs)
endif()

# ── libunicode (MORPH_BUILD_TUI) ────────────────────────────────────────────
# core::tui segments graphemes and measures display widths with libunicode.
# core-cpp is added below with CORE_CPP_FETCH_DEPS OFF, so it takes the
# unicode::unicode target its parent already provides; this block provides it.
# Found first and fetched only when no installed one satisfies the bound, as
# glaze and Tracy are. The version and options are core-cpp's own row for the
# same dependency (its cmake/CoreCppDependencies.cmake), so an application that
# links both libraries gets one libunicode. A fetch runs libunicode's own
# configure, which downloads UCD.zip from www.unicode.org.
set(MORPH_LIBUNICODE_VERSION 0.9.3)
if(MORPH_BUILD_TUI AND NOT TARGET unicode::unicode)
    find_package(libunicode ${MORPH_LIBUNICODE_VERSION} CONFIG QUIET)
    if(NOT libunicode_FOUND)
        morph_use_cpm(libunicode)
        CPMAddPackage(
            NAME libunicode
            VERSION ${MORPH_LIBUNICODE_VERSION}
            GITHUB_REPOSITORY contour-terminal/libunicode
            GIT_TAG v${MORPH_LIBUNICODE_VERSION}
            EXCLUDE_FROM_ALL YES
            SYSTEM YES
            OPTIONS "LIBUNICODE_TESTING OFF" "LIBUNICODE_BENCHMARK OFF" "LIBUNICODE_TOOLS OFF"
                    "LIBUNICODE_EXAMPLES OFF" "PEDANTIC_COMPILER OFF" "PEDANTIC_COMPILER_WERROR OFF"
                    "BUILD_SHARED_LIBS OFF")
    endif()
endif()

# ── core-cpp ────────────────────────────────────────────────────────────────
# The shared C++23 foundation of the Contour Terminal projects: morph takes
# its event loop and timers, base64 and the wakeup primitive from it. Only the
# modules morph links are built (EXCLUDE_FROM_ALL, unless morph installs; see
# below), none of core-cpp's own tests, examples or TLS, and its TUI only with
# MORPH_BUILD_TUI (without image decoding). Its logind sleep/wake notification
# (CORE_CPP_WITH_SYSTEMD) is off: morph does not watch the power state, and on
# Linux it would add libsystemd and pkg-config to the build. With the TUI off core-cpp needs no
# dependency but the thread library and nothing is fetched on its behalf; with
# it on, core::tui needs libunicode, which the block above provides. Under
# Emscripten it builds its single-threaded WebAssembly subset, which is what
# morph uses there. SYSTEM, so morph's warning set does not apply to
# core-cpp's headers.
#
# core::base, core::net and core::platform are static libraries, so every
# consumer of morph builds them -- or links an installed core-cpp's.
#
# Found first, as glaze is, and fetched only when no installed core-cpp
# satisfies the bound. MORPH_CORE_CPP_VERSION is that bound, stated once
# because morphConfig.cmake asks for the same one; core-cpp's package accepts
# only its own minor version while it is 0.x.
#
# Except under a sanitizer: an installed core-cpp was compiled without morph's
# instrumentation, and a ThreadSanitizer that cannot see core::net's side of
# TimeoutScheduler's hand-off reports races that are not there and misses ones
# that are. A sanitizer leg therefore always builds core-cpp in-tree, so the
# block below can instrument it.
#
# morph's install exports morph::morph, which links core-cpp's modules, so an
# install of morph with a fetched core-cpp has to install core-cpp too: CMake
# refuses an export that names a target in no export set. CORE_CPP_INSTALL
# follows MORPH_INSTALL for that, and morphConfig.cmake finds the installed
# core-cpp package in turn. A found core-cpp is already installed, its targets
# are imported, and the export names them without installing anything again.
# MORPH_INSTALL is described with the install rules below. EXCLUDE_FROM_ALL
# is off while morph installs: CMake leaves an excluded subdirectory's install
# rules out of the parent's install, so `cmake --install` would install
# morph's package without the core-cpp package it depends on.
set(MORPH_CORE_CPP_VERSION 0.22)
option(MORPH_INSTALL "Generate morph's install and export rules" ${PROJECT_IS_TOP_LEVEL})
if(NOT DEFINED AF_SANITIZER)
    find_package(core-cpp ${MORPH_CORE_CPP_VERSION} CONFIG QUIET)
endif()
if(NOT core-cpp_FOUND)
    if(MORPH_INSTALL)
        set(_morph_core_cpp_exclude_from_all NO)
    else()
        set(_morph_core_cpp_exclude_from_all YES)
    endif()
    if(DEFINED AF_SANITIZER)
        morph_use_cpm(core-cpp "AF_SANITIZER builds it in-tree so that it can be instrumented")
    else()
        morph_use_cpm(core-cpp)
    endif()
    CPMAddPackage(
        NAME core-cpp
        GITHUB_REPOSITORY contour-terminal/core-cpp
        GIT_TAG v0.22.0
        VERSION 0.22.0
        SYSTEM YES
        EXCLUDE_FROM_ALL ${_morph_core_cpp_exclude_from_all}
        OPTIONS "CORE_CPP_TESTING OFF" "CORE_CPP_BUILD_EXAMPLES OFF"
                "CORE_CPP_WITH_TUI ${MORPH_BUILD_TUI}" "CORE_CPP_WITH_IMAGES OFF"
                "CORE_CPP_WITH_TLS OFF" "CORE_CPP_WITH_SYSTEMD OFF" "CORE_CPP_FETCH_DEPS OFF"
                "CORE_CPP_INSTALL ${MORPH_INSTALL}" "CORE_CPP_BUILD_SHARED ${MORPH_BUILD_SHARED}")
    unset(_morph_core_cpp_exclude_from_all)
endif()

# A shared morph needs a shared core-cpp, and one found installed may be static.
# Linked anyway, libmorph and the executable would each carry core-cpp's state,
# and an executor scope one of them enters would be invisible to the other.
if(MORPH_BUILD_SHARED)
    get_target_property(_morph_core_cpp_type core::base TYPE)
    if(NOT _morph_core_cpp_type STREQUAL "SHARED_LIBRARY")
        if(core-cpp_FOUND)
            set(_morph_core_cpp_from "the installed one at ${core-cpp_DIR}")
        else()
            set(_morph_core_cpp_from "the one fetched into this build")
        endif()
        message(FATAL_ERROR
            "MORPH_BUILD_SHARED=ON needs a shared core-cpp, but ${_morph_core_cpp_from} is ${_morph_core_cpp_type}. "
            "Install a core-cpp built with CORE_CPP_BUILD_SHARED=ON, or take it off CMAKE_PREFIX_PATH so morph "
            "fetches one.")
    endif()
    unset(_morph_core_cpp_type)
endif()

# A core-cpp found installed brings whatever modules it was built with. One
# built with CORE_CPP_WITH_TUI=OFF has no core::tui, and morph::tui would fail
# much later, at link time, naming a target nobody created.
if(MORPH_BUILD_TUI AND NOT TARGET core::tui)
    message(FATAL_ERROR
        "MORPH_BUILD_TUI=ON, but the core-cpp this configure found (${core-cpp_DIR}) was built without "
        "core::tui (CORE_CPP_WITH_TUI=OFF). Install a core-cpp built with CORE_CPP_WITH_TUI=ON, or take "
        "it off CMAKE_PREFIX_PATH so morph fetches one.")
endif()

# A sanitizer leg instruments core-cpp's compiled modules with morph's own
# targets (see above for why). core-cpp lists those targets in the
# CORE_CPP_TARGETS global property for exactly this. The property is set only
# by an in-tree core-cpp; an empty one here means nothing would be
# instrumented while the configure reported success, so it stops instead --
# e.g. a parent project that brought core-cpp in some other way.
if(DEFINED AF_SANITIZER)
    get_property(_morph_core_cpp_targets GLOBAL PROPERTY CORE_CPP_TARGETS)
    if(NOT _morph_core_cpp_targets)
        message(FATAL_ERROR
            "AF_SANITIZER=${AF_SANITIZER} but core-cpp lists no targets to instrument "
            "(the CORE_CPP_TARGETS global property is empty): core-cpp did not come from an "
            "in-tree build, so its compiled modules would run uninstrumented.")
    endif()
    foreach(_morph_core_cpp_target IN LISTS _morph_core_cpp_targets)
        apply_sanitizers(${_morph_core_cpp_target} ${AF_SANITIZER})
    endforeach()
    unset(_morph_core_cpp_targets)
    unset(_morph_core_cpp_target)
endif()

# Emscripten's single-threaded build has no pthreads; requiring Threads there
# would force -pthread (SharedArrayBuffer), which we deliberately avoid so the
# WASM bundle can be served from plain GitHub Pages with no COOP/COEP headers.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    find_package(Threads REQUIRED)
endif()

# ── Library target ───────────────────────────────────────────────────────────
# Static by default, shared with MORPH_BUILD_SHARED: the templates and the
# macro-sensitive core headers stay in headers, and what does not depend on a
# consumer's configuration is compiled once, in src/ui.
include(GenerateExportHeader)
if(MORPH_BUILD_SHARED)
    set(_morph_library_type SHARED)
else()
    set(_morph_library_type STATIC)
endif()
add_library(morph ${_morph_library_type}
    src/ui/process_state.cpp
    src/ui/document.cpp
    src/ui/document_size.cpp
    src/ui/expression.cpp
    src/ui/interpreter.cpp
    src/ui/interpreter_elements.cpp
    src/ui/interpreter_components.cpp
    src/ui/interpreter_lowering.cpp
    src/ui/interpreter_forms.cpp
    src/ui/interpreter_fixed_grid.cpp
    src/ui/interpreter_collections.cpp
    src/ui/interpreter_rows.cpp
    src/ui/tree.cpp
    src/ui/image_regions.cpp
    src/ui/select_list.cpp
    src/ui/interpreter_tree.cpp
    src/ui/interpreter_table_actions.cpp
    src/ui/interpreter_table_layout.cpp
    src/ui/interpreter_table_model.cpp
    src/ui/interpreter_charts.cpp
    src/ui/interpreter_mount.cpp
    src/ui/grid_1.cpp
    src/ui/grid_2.cpp
    src/ui/grid_3.cpp
    src/ui/mount_1.cpp
    src/ui/mount_2.cpp
    src/ui/mount_3.cpp
    src/ui/table_config.cpp
    src/ui/table_dialogs.cpp
    src/ui/table_filter_menu.cpp
    src/ui/table_rows_1.cpp
    src/ui/table_rows_2.cpp
    src/ui/table_state.cpp
    src/ui/table_state_model.cpp
    src/ui/table_views.cpp
    src/forms/field_control.cpp
    src/forms/form_session.cpp
    src/forms/schema_compare.cpp
    src/jobs/job.cpp
    src/jobs/job_store.cpp
    src/jobs/jobs.cpp
    src/jobs/runner.cpp
    src/jobs/schedule.cpp
    src/jobs/step.cpp
    src/table/description.cpp
    src/table/edits.cpp
    src/table/level_cache.cpp
    src/table/query.cpp
    src/table/row_selection.cpp
    src/table/state_store.cpp
    src/table/view_cache.cpp
    src/ui/cell_format.cpp
    src/ui/form_rows.cpp
    src/ui/library.cpp
    src/ui/service.cpp
    src/ui/tour_checks.cpp
    src/ui/tour_registry.cpp
    src/ui/tour_sync.cpp
    src/ui/custom_screen_checks.cpp
    src/ui/custom_screens.cpp
    src/ui/json_source.cpp
    src/ui/json_patch.cpp
    src/ui/custom_screen_sync.cpp
    src/ui/custom_screen_chrome.cpp
    src/ui/custom_screen_controller.cpp
    src/ui/custom_screen_versions.cpp
    src/ui/host.cpp
    src/ui/backend.cpp
    src/ui/explorer.cpp
    src/ui/navigator.cpp
    src/ui/chat_service.cpp
    src/ui/chat_propose_screen.cpp
    src/ui/service_client.cpp
    src/ui/theme.cpp
    src/ui/shell_frame.cpp
    src/ui/framework_messages.cpp
    src/ui/shell_parts_model.cpp
    src/ui/tours.cpp
    src/ui/workspace.cpp
)
add_library(morph::morph ALIAS morph)

target_include_directories(morph PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(morph PUBLIC glaze::glaze core::base core::async core::net)
target_compile_features(morph PUBLIC cxx_std_23)
if(NOT EMSCRIPTEN)
    target_link_libraries(morph PUBLIC core::platform)
endif()
if(NOT WIN32 AND NOT EMSCRIPTEN)
    target_link_libraries(morph PUBLIC Threads::Threads)
endif()
if(MORPH_REQUIRE_VETTED_HMAC)
    target_compile_definitions(morph PUBLIC MORPH_REQUIRE_VETTED_HMAC)
endif()
if(MORPH_CLIENT_ONLY)
    target_compile_definitions(morph PUBLIC MORPH_CLIENT_ONLY)
endif()
if(NOT MORPH_ENABLE_OBSERVABILITY)
    target_compile_definitions(morph PUBLIC MORPH_OBSERVABILITY_DISABLED)
endif()
if(MORPH_ENABLE_TRACY)
    target_compile_definitions(morph PUBLIC MORPH_TRACY_ENABLED)
    target_link_libraries(morph PUBLIC Tracy::TracyClient)
endif()

# MORPH_API marks what a consumer calls into the compiled library. A static
# build defines MORPH_STATIC_DEFINE for the library and its consumers, which
# makes the macro empty. A shared build hides every symbol that MORPH_API does
# not mark, on every platform, so a missing mark is a link error on Linux too
# and not only on Windows.
generate_export_header(morph
    BASE_NAME MORPH
    EXPORT_MACRO_NAME MORPH_API
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/generated/morph/export.hpp"
)
if(MORPH_BUILD_SHARED)
    set_target_properties(morph PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    if(MSVC)
        # C4251 and C4275 fire on an exported class whose member or base is a
        # standard-library type. Those types are header-defined and compiled
        # identically on both sides under one toolchain version, which is the
        # only combination a DLL and its consumer are supported in, so the
        # warning reports nothing actionable.
        target_compile_options(morph PUBLIC /wd4251 /wd4275)
    endif()
else()
    target_compile_definitions(morph PUBLIC MORPH_STATIC_DEFINE)
endif()
apply_warnings(morph)
# Every consumer of this archive carries an AF_SANITIZER block of its own, which is what makes instrumenting a static
# library safe: the link options are PRIVATE and do not propagate out of a static library.
if(DEFINED AF_SANITIZER)
    apply_sanitizers(morph ${AF_SANITIZER})
endif()
if(AF_COVERAGE)
    apply_coverage(morph)
endif()

target_sources(morph
    PUBLIC
    FILE_SET morph_generated_headers TYPE HEADERS
    BASE_DIRS ${CMAKE_CURRENT_BINARY_DIR}/generated
    FILES ${CMAKE_CURRENT_BINARY_DIR}/generated/morph/export.hpp
)

set_target_properties(morph PROPERTIES
    VERIFY_INTERFACE_HEADER_SETS ON
)

target_sources(morph
    PUBLIC
    FILE_SET HEADERS
    BASE_DIRS include
    FILES
        include/morph/version.hpp
        include/morph/attributes.hpp
        include/morph/core/logger.hpp
        include/morph/core/observability.hpp
        include/morph/core/profiler.hpp
        include/morph/core/executor.hpp
        include/morph/core/strand.hpp
        include/morph/core/owner_strand.hpp
        include/morph/core/completion.hpp
        include/morph/core/coroutine.hpp
        include/morph/core/callback_scope.hpp
        include/morph/core/host_call.hpp
        include/morph/core/async.hpp
        include/morph/core/io_loop.hpp
        include/morph/core/timeout_scheduler.hpp
        include/morph/core/model.hpp
        include/morph/core/action_guard.hpp
        include/morph/core/action_refusal.hpp
        include/morph/core/boxed.hpp
        include/morph/core/confirmation.hpp
        include/morph/core/confirmed_call.hpp
        include/morph/core/registry.hpp
        include/morph/core/record_info.hpp
        include/morph/core/records.hpp
        include/morph/core/effects.hpp
        include/morph/core/change_types.hpp
        include/morph/core/changes.hpp
        include/morph/core/backend.hpp
        include/morph/core/envelope_transport.hpp
        include/morph/core/connection_writer.hpp
        include/morph/core/release.hpp
        include/morph/core/remote.hpp
        include/morph/core/bridge.hpp
        include/morph/core/wire.hpp
        include/morph/journal/action_log.hpp
        include/morph/journal/action_log_json.hpp
        include/morph/journal/journal.hpp
        include/morph/journal/file_action_log.hpp
        include/morph/offline/network_monitor.hpp
        include/morph/offline/offline_queue.hpp
        include/morph/offline/sync_worker.hpp
        include/morph/offline/file_offline_queue.hpp
        include/morph/offline/replay_ledger.hpp
        include/morph/offline/apply_once.hpp
        include/morph/session/session.hpp
        include/morph/forms/derive.hpp
        include/morph/forms/field_errors.hpp
        include/morph/forms/forms.hpp
        include/morph/forms/blank_as.hpp
        include/morph/forms/schema_compare.hpp
        include/morph/forms/version.hpp
        include/morph/forms/choice.hpp
        include/morph/forms/i18n.hpp
        include/morph/util/rational.hpp
        include/morph/util/quantity.hpp
        include/morph/util/datetime.hpp
        include/morph/reactive/runtime.hpp
        include/morph/reactive/signal.hpp
        include/morph/reactive/scope.hpp
        include/morph/reactive/store.hpp
        include/morph/reactive/scheduler.hpp
        include/morph/reactive/testing/manual_scheduler.hpp
        include/morph/reactive/control.hpp
        include/morph/ui/view.hpp
        include/morph/ui/backend.hpp
        include/morph/ui/mount.hpp
        include/morph/ui/frontend.hpp
        include/morph/ui/value.hpp
        include/morph/ui/locale_table.hpp
        include/morph/ui/stretch_columns.hpp
        include/morph/ui/table_config.hpp
        include/morph/ui/table_dialogs.hpp
        include/morph/ui/table_filter_menu.hpp
        include/morph/ui/measure.hpp
        include/morph/ui/refetch_hold.hpp
        include/morph/ui/table_rows.hpp
        include/morph/ui/form_rows.hpp
        include/morph/ui/grid.hpp
        include/morph/ui/grid_sources.hpp
        include/morph/ui/cell_format.hpp
        include/morph/ui/page_layout.hpp
        include/morph/ui/message.hpp
        include/morph/ui/expression.hpp
        include/morph/ui/document.hpp
        include/morph/ui/document_size.hpp
        include/morph/ui/interpreter.hpp
        include/morph/ui/confirming_dispatcher.hpp
        include/morph/ui/queueing_dispatcher.hpp
        include/morph/ui/author.hpp
        include/morph/ui/author_forms.hpp
        include/morph/ui/author_jobs.hpp
        include/morph/ui/bundle.hpp
        include/morph/ui/base64.hpp
        include/morph/ui/alignment.hpp
        include/morph/ui/date_pattern.hpp
        include/morph/ui/input_emphasis.hpp
        include/morph/ui/hex_color.hpp
        include/morph/ui/text_align.hpp
        include/morph/ui/text_cursor.hpp
        include/morph/ui/tree.hpp
        include/morph/ui/image_regions.hpp
        include/morph/ui/select_list.hpp
        include/morph/ui/select_search.hpp
        include/morph/ui/button_emphasis.hpp
        include/morph/ui/control_shape.hpp
        include/morph/ui/banner_action_style.hpp
        include/morph/ui/badge_style.hpp
        include/morph/ui/button_style.hpp
        include/morph/ui/service.hpp
        include/morph/ui/custom_screens.hpp
        include/morph/ui/json_source.hpp
        include/morph/ui/json_patch.hpp
        include/morph/ui/custom_screen_sync.hpp
        include/morph/ui/custom_screen_chrome.hpp
        include/morph/ui/custom_screen_controller.hpp
        include/morph/ui/custom_screen_versions.hpp
        include/morph/ui/file_store.hpp
        include/morph/ui/host.hpp
        include/morph/ui/dev_reload.hpp
        include/morph/ui/dev_tools.hpp
        include/morph/ui/inspector.hpp
        include/morph/ui/workspace.hpp
        include/morph/ui/workspace_model.hpp
        include/morph/ui/navigator.hpp
        include/morph/ui/route.hpp
        include/morph/ui/route_history.hpp
        include/morph/ui/served_document.hpp
        include/morph/ui/client_ids.hpp
        include/morph/ui/tour_registry.hpp
        include/morph/ui/tour_sync.hpp
        include/morph/ui/service_client.hpp
        include/morph/ui/shell_frame.hpp
        include/morph/ui/shell_parts.hpp
        include/morph/ui/shell_parts_binding.hpp
        include/morph/ui/framework_messages.hpp
        include/morph/ui/shell_parts_model.hpp
        include/morph/ui/shell_parts_view.hpp
        include/morph/ui/tours.hpp
        include/morph/ui/tour_card.hpp
        include/morph/ui/explorer.hpp
        include/morph/ui/agent.hpp
        include/morph/ui/chat/client.hpp
        include/morph/ui/chat/config.hpp
        include/morph/ui/chat/conversations.hpp
        include/morph/ui/chat/dictation.hpp
        include/morph/ui/chat/elapsed.hpp
        include/morph/ui/chat/extra_tool.hpp
        include/morph/ui/chat/panel.hpp
        include/morph/ui/chat/panel_id.hpp
        include/morph/ui/chat/protocol.hpp
        include/morph/ui/chat/propose_screen.hpp
        include/morph/ui/chat/provider.hpp
        include/morph/ui/chat/screen_tools.hpp
        include/morph/ui/chat/service.hpp
        include/morph/ui/chat/transcriber.hpp
        include/morph/ui/preferences.hpp
        include/morph/ui/preference_sync.hpp
        include/morph/ui/table_state_model.hpp
        include/morph/ui/table_state.hpp
        include/morph/ui/table_views.hpp
        include/morph/ui/host_vocabulary.hpp
        include/morph/ui/catalogue.hpp
        include/morph/ui/chart_scale.hpp
        include/morph/ui/chart_type.hpp
        include/morph/ui/theme.hpp
        include/morph/ui/testing/memory_history.hpp
        include/morph/ui/testing/recording_backend.hpp
        include/morph/ui/testing/fake_chat_provider.hpp
        include/morph/ui/testing/fake_dictation_recorder.hpp
        include/morph/ui/testing/fake_transcriber.hpp
        include/morph/ui/testing/backend_conformance.hpp
        include/morph/ui/testing/keyboard_walk.hpp
        include/morph/render/i18n.hpp
        include/morph/render/locale_format.hpp
        include/morph/core/file_io_ops.hpp
        include/morph/core/model_key.hpp
        include/morph/core/model_facts.hpp
        include/morph/core/procedure.hpp
        include/morph/core/procedure_types.hpp
        include/morph/core/payload_schema.hpp
        include/morph/core/payload_shape_tag.hpp
        include/morph/testing/job_store_conformance.hpp
        include/morph/testing/release_pair.hpp
        include/morph/testing/step_executor.hpp
        include/morph/testing/owner_probe_recorder.hpp
        include/morph/forms/app.hpp
        include/morph/forms/flows.hpp
        include/morph/forms/layout.hpp
        include/morph/forms/sections.hpp
        include/morph/forms/views.hpp
        include/morph/forms/widget_hints.hpp
        include/morph/jobs/job.hpp
        include/morph/jobs/job_store.hpp
        include/morph/jobs/jobs.hpp
        include/morph/jobs/jobs_config.hpp
        include/morph/jobs/jobs_control.hpp
        include/morph/jobs/schedule.hpp
        include/morph/journal/event_router.hpp
        include/morph/journal/outbox.hpp
        include/morph/offline/reconnect_coordinator.hpp
        include/morph/session/session_auth.hpp
        include/morph/util/tagged.hpp
        include/morph/util/secret.hpp
        include/morph/core/redaction.hpp
        include/morph/util/json_write.hpp
        include/morph/forms/instance_constraints.hpp
        include/morph/forms/definition_values.hpp
        include/morph/forms/definition_check.hpp
        include/morph/forms/engine/field_model.hpp
        include/morph/forms/engine/rules.hpp
        include/morph/forms/engine/values.hpp
        include/morph/forms/engine/form_session.hpp
        include/morph/forms/engine/handler_submitter.hpp
        include/morph/forms/engine/typed_form.hpp
        include/morph/forms/engine/overrides.hpp
        include/morph/forms/engine/field_layout.hpp
        include/morph/forms/engine/form_view.hpp
        include/morph/forms/engine/field_control.hpp
        include/morph/forms/engine/collection.hpp
        include/morph/forms/engine/wizard.hpp
        include/morph/forms/engine/collection_view.hpp
        include/morph/forms/engine/wizard_view.hpp
        include/morph/table/data_source.hpp
        include/morph/table/sort.hpp
        include/morph/table/filter.hpp
        include/morph/table/view_change.hpp
        include/morph/table/engine.hpp
        include/morph/table/query.hpp
        include/morph/table/record_name.hpp
        include/morph/table/row_selection.hpp
        include/morph/table/runtime.hpp
        include/morph/table/bands.hpp
        include/morph/table/description.hpp
        include/morph/table/level_cache.hpp
        include/morph/table/view_cache.hpp
        include/morph/table/selection.hpp
        include/morph/table/edits.hpp
        include/morph/table/state_store.hpp
)

# The detail/ headers that public headers include. They are not public surface
# and are deliberately outside the verified set -- standalone compilation is a
# promise made about morph's public headers, and a detail/ header is free to be
# a fragment included partway down the one that owns it -- but they must still
# ship, or an installed morph/util/quantity.hpp cannot find fixed_string.hpp
# and the install compiles nowhere (morph#232). A second FILE_SET gets them
# installed without adding them to what is standalone-compiled;
# INTERFACE_HEADER_SETS_TO_VERIFY, which otherwise defaults to *every*
# interface header set, keeps the verification list exactly as it was.
#
# As it happens every detail/ header compiles standalone today (morph#574 made
# the last one that did not, quantity_equation.hpp, self-contained). That is a
# convenience, not the rule this exclusion encodes, which is why
# scripts/test_check_install_export.sh plants its own broken header rather than
# leaning on one of these staying broken.
#
# Adding a detail/ header here is easy to forget, and forgetting is silent:
# `cmake --install` still exits 0, and the drift guard above skips detail/ by
# design. That is how morph#540 shipped -- `forms/detail/session_common.hpp`
# was added with morph#515 and never listed, so an installed
# `morph/forms/app.hpp`, `flows.hpp` and `sections.hpp` could not be compiled
# at all. What catches it now is not vigilance here but
# scripts/check_install_export.sh, whose consumer TU includes every installed
# *public* header generated from the prefix: a public header that needs an
# uninstalled detail/ header fails to compile there, whatever this list says.
target_sources(morph
    PUBLIC
    FILE_SET morph_detail_headers TYPE HEADERS
    BASE_DIRS include
    FILES
        include/morph/detail/fixed_string.hpp
        include/morph/detail/quantity_equation.hpp
        include/morph/detail/reflected_member.hpp
        include/morph/jobs/detail/desk.hpp
        include/morph/jobs/detail/runner.hpp
        include/morph/core/detail/completion_awaiter.hpp
        include/morph/core/detail/task_handler.hpp
        include/morph/core/detail/instance_directory.hpp
        include/morph/core/detail/procedure_host.hpp
        include/morph/core/detail/owned_state.hpp
        include/morph/core/detail/owner_affinity.hpp
        include/morph/reactive/detail/graph.hpp
        include/morph/core/detail/owner_probe.hpp
        include/morph/core/detail/reply_router.hpp
        include/morph/core/detail/protocol_client.hpp
        include/morph/core/detail/subscription_registry.hpp
        include/morph/core/detail/task_queue.hpp
        include/morph/core/detail/action_guard_core.hpp
        include/morph/core/detail/client_only_mismatch.hpp
        include/morph/core/detail/result_walker.hpp
        include/morph/core/detail/watch_table.hpp
        include/morph/core/detail/change_coalescer.hpp
        include/morph/core/detail/saturating_deadline.hpp
        include/morph/core/detail/utf8_validator.hpp
        include/morph/forms/detail/session_common.hpp
        include/morph/forms/detail/schema_name.hpp
        include/morph/forms/engine/detail/text.hpp
)
set_target_properties(morph PROPERTIES INTERFACE_HEADER_SETS_TO_VERIFY HEADERS)

# ── morph::tui terminal frontend (optional, compiled) ───────────────────────
# A STATIC library, unlike every other morph component: its widgets are
# core::tui components, compiled once here rather than in every consumer.
# Created before the public-header guard below, so include/morph/tui/ is
# checked whenever the option is on. Its tests are added after the Tests
# section, which provides Catch2.
if(MORPH_BUILD_TUI)
    add_library(morph_tui STATIC
        src/tui/backend.cpp
        src/tui/chord.cpp
        src/tui/chord.hpp
        src/tui/container_widgets.cpp
        src/tui/container_widgets.hpp
        src/tui/context.cpp
        src/tui/context.hpp
        src/tui/display_widgets.cpp
        src/tui/display_widgets.hpp
        src/tui/drag.cpp
        src/tui/drag.hpp
        src/tui/field_widgets.cpp
        src/tui/field_widgets.hpp
        src/tui/frontend.cpp
        src/tui/layout.cpp
        src/tui/layout.hpp
        src/tui/leaf_widgets.cpp
        src/tui/leaf_widgets.hpp
        src/tui/list_widgets.cpp
        src/tui/list_widgets.hpp
        src/tui/loop_executor.cpp
        src/tui/region_widgets.cpp
        src/tui/region_widgets.hpp
        src/tui/scheduler.cpp
        src/tui/scheduler.hpp
        src/tui/session.cpp
        src/tui/session.hpp
        src/tui/table_widget.cpp
        src/tui/table_widget.hpp
        src/tui/widget.cpp
        src/tui/widget.hpp
    )
    add_library(morph::tui ALIAS morph_tui)
    target_sources(morph_tui
        PUBLIC
        FILE_SET HEADERS
        BASE_DIRS include
        FILES
            include/morph/tui/backend.hpp
            include/morph/tui/frontend.hpp
            include/morph/tui/loop_executor.hpp
    )
    # Same standalone-compile check the core target gets.
    set_target_properties(morph_tui PROPERTIES VERIFY_INTERFACE_HEADER_SETS ON)
    target_include_directories(morph_tui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(morph_tui PUBLIC morph core::tui)
    apply_warnings(morph_tui)
    # Every consumer of this archive (tests/tui, the examples that choose a
    # frontend) carries an AF_SANITIZER block of its own, which is what makes
    # instrumenting a static library safe (see morph_qt_impl below).
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_tui ${AF_SANITIZER})
    endif()
    if(AF_COVERAGE)
        apply_coverage(morph_tui)
    endif()
endif()

# ── morph::qt_quick, the Qt Quick renderer and frontend (optional, compiled) ──
# A STATIC library over Qt Quick: its widgets are QML components compiled into
# the private MorphUi module. Created before the public-header guard below, so
# include/morph/qt_quick/ is checked whenever the option is on. It links
# morph_qt (for QtExecutor), which is created further down in the
# MORPH_BUILD_QT block and named by its plain target name, resolved at
# generate time. Its tests are added after that block.
if(MORPH_BUILD_QT_QUICK)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2)
    add_subdirectory(src/qt_quick)
endif()

# ── Guard: every public header must belong to some target's FILE_SET ─────────
#
# VERIFY_INTERFACE_HEADER_SETS compiles each *listed* header standalone and is
# silent about the rest, so a header omitted from a FILE_SET is not checked
# loosely -- it is not checked at all, while the target keeps reporting success.
# That is the "control that reports success while measuring nothing" shape
# AGENTS.md names, and it had already happened here: 13 public headers were
# unlisted when morph#230 was filed, and a 14th (payload_schema.hpp) was added
# and left unlisted before the issue was worked. A hand-maintained list drifts;
# this turns the drift into a configure error.
#
# Two kinds of header are deliberately out of scope:
#   * anything under a detail/ directory -- not public surface;
#   * headers owned by an optional component whose target this configuration
#     did not create (morph::net, morph::qt,
#     morph::offline_sqlite, morph::tui, morph::qt_quick). Those have their own FILE_SETs and
#     now carry VERIFY_INTERFACE_HEADER_SETS themselves, so they are genuinely
#     checked whenever their option is ON -- they were not before morph#230,
#     which is the same blindness one level down. The mapping below is by
#     *component*, not by header, so adding a header to an existing component
#     still gets caught -- which is the drift that actually happens.
set(_morph_optional_components
    "include/morph/net/:morph_net"
    "include/morph/qt/:morph_qt"
    "include/morph/offline/sqlite_offline_queue.hpp:morph_offline_sqlite"
    "include/morph/tui/:morph_tui"
    "include/morph/qt_quick/:morph_qt_quick"
    "include/morph/client/:morph_client")

file(GLOB_RECURSE _morph_public_headers
     RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
     CONFIGURE_DEPENDS "include/morph/*.hpp")

# Union of every header set this configuration actually created.
set(_morph_listed_headers "")
foreach(_morph_target IN ITEMS morph morph_net morph_qt morph_offline_sqlite morph_tui morph_qt_quick morph_client)
    if(TARGET ${_morph_target})
        get_target_property(_morph_target_headers ${_morph_target} HEADER_SET)
        if(_morph_target_headers)
            list(APPEND _morph_listed_headers ${_morph_target_headers})
        endif()
    endif()
endforeach()

set(_morph_unlisted_headers "")
foreach(_morph_header IN LISTS _morph_public_headers)
    if(_morph_header MATCHES "(^|/)detail/")
        continue()
    endif()
    # Skip a header whose optional component was not configured.
    set(_morph_skip FALSE)
    foreach(_morph_entry IN LISTS _morph_optional_components)
        string(REGEX REPLACE "^(.*):([^:]+)$" "\\1" _morph_prefix "${_morph_entry}")
        string(REGEX REPLACE "^(.*):([^:]+)$" "\\2" _morph_owner "${_morph_entry}")
        if(_morph_header MATCHES "^${_morph_prefix}" AND NOT TARGET ${_morph_owner})
            set(_morph_skip TRUE)
            break()
        endif()
    endforeach()
    if(_morph_skip)
        continue()
    endif()
    if(NOT "${CMAKE_CURRENT_SOURCE_DIR}/${_morph_header}" IN_LIST _morph_listed_headers)
        list(APPEND _morph_unlisted_headers "${_morph_header}")
    endif()
endforeach()

if(_morph_unlisted_headers)
    string(REPLACE ";" "\n    " _morph_unlisted_pretty "${_morph_unlisted_headers}")
    message(FATAL_ERROR
        "morph: these public headers belong to no target's FILE_SET HEADERS, so "
        "VERIFY_INTERFACE_HEADER_SETS never compiles them standalone and would keep "
        "passing if they stopped being self-contained (morph#230):\n    "
        "${_morph_unlisted_pretty}\n"
        "Add each to the FILES list of the target that owns it, or move it under a "
        "detail/ directory if it is not public surface.")
endif()

unset(_morph_public_headers)
unset(_morph_listed_headers)
unset(_morph_unlisted_headers)
unset(_morph_target_headers)
unset(_morph_optional_components)

# ── SQLite-backed durable offline queue: library target (optional) ──────────
# Only the morph::offline_sqlite target itself is created here, ahead of the
# examples: a namespaced target must already exist where it is named. The
# tests/offline_sqlite subdirectory
# that also depends on MORPH_BUILD_OFFLINE_SQLITE stays deferred to its
# original spot, after the "Tests" section, since it links
# Catch2::Catch2WithMain and that target only exists once Catch2 has been
# found/fetched there.
if(MORPH_BUILD_OFFLINE_SQLITE)
    find_package(SQLite3 REQUIRED)

    # CMake's FindSQLite3 locates the header by searching for sqlite3.h, and on
    # macOS finds it in the SDK's *bare* /usr/include -- the whole C library's
    # include directory, not a SQLite-specific prefix. Propagating that through
    # an imported target's INTERFACE_INCLUDE_DIRECTORIES turns it into
    # `-isystem <sdk>/usr/include`, which puts it *ahead of libc++* in the
    # search order. Every translation unit that reaches a SQLite header then
    # compiles the C library's own headers without their prerequisites:
    #
    #     .../MacOSX.sdk/usr/include/_types.h:46:9:
    #         error: unknown type name '__uint32_t'
    #
    # AppleClang is unaffected, because that directory is already where it
    # looks; only a non-Apple clang breaks -- which is the compiler this
    # project's own -Weverything guidance points at, so `morph_offline_sqlite`
    # could not be built by the developers most likely to build it (morph#172).
    #
    # The repair is to *drop* the directory, not to relocate it: sqlite3.h is
    # already on the compiler's default search path via -isysroot, at the
    # correct position, so it resolves with no flag at all. Measured both ways
    # on Homebrew clang 22 -- the same TU compiles clean with no flag and
    # produces 20 errors with the -isystem.
    #
    # Scoped to a directory that is a C-library catch-all (detected by stdio.h
    # living in it), so a real SQLite prefix -- Homebrew's, MacPorts', or one
    # given explicitly via -DSQLite3_INCLUDE_DIR -- is still honoured.
    function(_morph_strip_catchall_includes in_var out_var)
        set(_kept "")
        foreach(_dir IN LISTS ${in_var})
            if(APPLE AND EXISTS "${_dir}/stdio.h" AND EXISTS "${_dir}/sqlite3.h")
                message(STATUS
                    "morph: dropping catch-all SQLite3 include dir '${_dir}' -- it is the C library's own "
                    "include directory, and forcing it ahead of libc++ breaks every TU that reaches a "
                    "SQLite header (morph#172). sqlite3.h still resolves via the SDK default search path.")
            else()
                list(APPEND _kept "${_dir}")
            endif()
        endforeach()
        set(${out_var} "${_kept}" PARENT_SCOPE)
    endfunction()

    _morph_strip_catchall_includes(SQLite3_INCLUDE_DIRS _morph_sqlite_includes)

    # FindSQLite3 reports success but does not always leave `SQLite3::SQLite3`
    # resolvable at generate time (observed on the ubuntu-24.04 runner, which
    # fails with "the link interface ... contains SQLite3::SQLite3 but the
    # target was not found" while printing "Found SQLite3" moments earlier).
    # Synthesise the target from the variables the module *does* set, and
    # promote it to GLOBAL either way so every subdirectory that consumes
    # morph::offline_sqlite can see it.
    if(NOT TARGET SQLite3::SQLite3)
        add_library(SQLite3::SQLite3 UNKNOWN IMPORTED GLOBAL)
        set_target_properties(SQLite3::SQLite3 PROPERTIES
            IMPORTED_LOCATION "${SQLite3_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${_morph_sqlite_includes}")
        # IMPORTED_LOCATION takes exactly one path to a library file, which is
        # what SQLite3_LIBRARY (singular) is. SQLite3_LIBRARIES (plural) is
        # FindSQLite3's link-requirements variable and can carry extra
        # entries beyond the library itself (e.g. `dl` on platforms where
        # SQLite needs libdl) -- a shape that only INTERFACE_LINK_LIBRARIES
        # accepts. Thread anything beyond the library path itself through
        # there instead of concatenating it into IMPORTED_LOCATION, which
        # only resolves a single file (morph#440).
        set(_morph_sqlite_extra_libs "${SQLite3_LIBRARIES}")
        if(_morph_sqlite_extra_libs)
            list(REMOVE_ITEM _morph_sqlite_extra_libs "${SQLite3_LIBRARY}")
        endif()
        if(_morph_sqlite_extra_libs)
            set_target_properties(SQLite3::SQLite3 PROPERTIES
                INTERFACE_LINK_LIBRARIES "${_morph_sqlite_extra_libs}")
        endif()
    else()
        set_target_properties(SQLite3::SQLite3 PROPERTIES IMPORTED_GLOBAL TRUE)
        # The module built the target itself, so strip the same directory from
        # the interface it populated -- otherwise the filter above only covers
        # the branch where we synthesise the target.
        get_target_property(_morph_sqlite_target_includes SQLite3::SQLite3 INTERFACE_INCLUDE_DIRECTORIES)
        if(_morph_sqlite_target_includes)
            _morph_strip_catchall_includes(_morph_sqlite_target_includes _morph_sqlite_target_kept)
            set_target_properties(SQLite3::SQLite3 PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${_morph_sqlite_target_kept}")
        endif()
    endif()

    add_library(morph_offline_sqlite INTERFACE)
    add_library(morph::offline_sqlite ALIAS morph_offline_sqlite)
    # Same standalone-compile check the core target gets: a listed header that
    # stops being self-contained must fail here, not silently pass (morph#230).
    set_target_properties(morph_offline_sqlite PROPERTIES VERIFY_INTERFACE_HEADER_SETS ON)
    target_link_libraries(morph_offline_sqlite INTERFACE morph SQLite3::SQLite3)
    target_sources(morph_offline_sqlite
        INTERFACE
        FILE_SET HEADERS
        BASE_DIRS include
        FILES
            include/morph/offline/sqlite_offline_queue.hpp
    )
endif()

# ── Demo executable ──────────────────────────────────────────────────────────
if(MORPH_BUILD_EXAMPLES)
    # The console demo uses the thread-pool executor; skip it for the
    # single-threaded WASM build.
    if(NOT EMSCRIPTEN)
        add_executable(morph_example src/main.cpp)
        target_link_libraries(morph_example PRIVATE morph)
        apply_warnings(morph_example)

        if(DEFINED AF_SANITIZER)
            apply_sanitizers(morph_example ${AF_SANITIZER})
        endif()
        if(AF_COVERAGE)
            apply_coverage(morph_example)
        endif()

        add_subdirectory(examples/forms)
        add_subdirectory(examples/concepts)
    endif()

    if(MORPH_BUILD_HMAC_EXAMPLES)
        add_subdirectory(examples/vetted_hmac)
    endif()
endif()

# ── Tests ────────────────────────────────────────────────────────────────────
if(MORPH_BUILD_TESTS)
    find_package(Catch2 CONFIG QUIET)
    if(NOT Catch2_FOUND)
        morph_use_cpm(Catch2)
        CPMAddPackage(
            NAME Catch2
            GITHUB_REPOSITORY catchorg/Catch2
            GIT_TAG v3.8.1)
        # Catch2 hands its `extras/` (Catch.cmake, catch_discover_tests) to
        # its parent scope, which under CPM is the CPMAddPackage function
        # rather than this directory; tests/ includes Catch from here.
        list(APPEND CMAKE_MODULE_PATH "${Catch2_SOURCE_DIR}/extras")
    endif()

    # ── The `--log-level` gate, shared by every Catch2 suite ────────────────
    #
    # morph::log used to default to LogLevel::debug, so a plain `morph_core_tests`
    # run wrote 2,949 lines of framework tracing to stderr against 23 lines of
    # actual Catch2 output. The library default is now `warn`; these two targets
    # are what take a *test* run down to silent while keeping the stream one
    # switch away.
    #
    # A Catch2 event listener would have been less machinery, but listeners are
    # constructed after the command line is parsed and cannot add an option to
    # it. So every suite owns its `main` (morph_test_main, or its own
    # QCoreApplication-owning one) and routes through the same helper.
    #
    # Defined here rather than in tests/CMakeLists.txt because
    # examples/{concepts,vetted_hmac} are add_subdirectory()'d *above*,
    # before this Tests block runs, and link these targets;
    # target_link_libraries() resolution is deferred to generate time, which is
    # the same property those directories already rely on for
    # Catch2::Catch2WithMain (see the note in examples/concepts/CMakeLists.txt).
    add_library(morph_test_log_level INTERFACE)
    target_include_directories(morph_test_log_level INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(morph_test_log_level INTERFACE morph::morph Catch2::Catch2)

    # On Windows a failed assert(), an abort() or a crash in a test opens a
    # modal dialog (CRT assert, abort, Windows Error Reporting) and waits for a
    # click: under ctest nobody clicks, so the test holds the run until its
    # timeout, and on a desktop it lands on the user's screen. core-cpp's
    # core::testing_dialogs is one object whose static initialiser calls
    # core::testing::suppressWindowsDialogs() before main() runs: CRT reports
    # and abort()'s message go to stderr, abort() asks for no fault report,
    # Windows Error Reporting shows no UI, and the process exits, so the test
    # fails loudly instead. It is linked into test executables only, never into
    # morph or the example applications.
    #
    # Every Catch2 suite reaches it through morph_test_log_level, which each of
    # them links (through morph_test_main or directly, for the ones that own a
    # QCoreApplication main). An OBJECT library's objects reach only the target
    # that links it directly, so they are named as an interface link item too,
    # as core-cpp's own core::testing_main does. Test executables without
    # Catch2 call morph_suppress_test_dialogs() themselves.
    function(morph_suppress_test_dialogs target)
        if(WIN32 AND TARGET core-cpp-testing_dialogs)
            target_link_libraries(${target} PRIVATE core::testing_dialogs)
        endif()
    endfunction()
    if(WIN32 AND TARGET core-cpp-testing_dialogs)
        target_link_libraries(morph_test_log_level INTERFACE
            core::testing_dialogs "$<TARGET_OBJECTS:core-cpp-testing_dialogs>")
    endif()

    # STATIC, not OBJECT: the only symbol it carries is `main`, which is always
    # an undefined symbol in the linking executable, so the archive member is
    # always extracted. (An OBJECT library would work too; a listener-based
    # design would have *needed* one, since a static initializer with nothing
    # referencing it is exactly what a linker is free to drop.)
    add_library(morph_test_main STATIC tests/testkit/catch_main.cpp)
    target_link_libraries(morph_test_main PUBLIC morph_test_log_level)
    apply_warnings(morph_test_main)
    # Deliberately NOT apply_sanitizers(). That helper adds -fsanitize to both
    # compile *and* link options as PRIVATE, and PRIVATE link options do not
    # propagate out of a static library -- so instrumenting this one left
    # `__asan_init`/`__ubsan_handle_type_mismatch_v1` undefined in every
    # consumer that is not itself sanitized, which is how the ladder's ASan leg
    # failed to link. A partially-instrumented binary is fine (no system
    # library is instrumented either), and an eight-line `main` is not where a
    # sanitizer finding was ever going to come from. Catch2::Catch2WithMain,
    # which this replaced, was likewise an uninstrumented prebuilt archive.

    add_subdirectory(tests)
endif()

# ── Application ladder (optional) ───────────────────────────────────────────
# Deferred to here (after the Tests section above):
# examples/common/CMakeLists.txt calls find_package(Catch2 3 CONFIG QUIET) and
# treats "not found" as a hard FATAL_ERROR (its own Catch2 does not get
# fetched -- it relies on MORPH_BUILD_TESTS=ON having already resolved one).
# Adding examples/ before this point would let that find_package() run before
# the Tests section's CPM fallback ever executes, breaking the
# no-system-Catch2 case even though MORPH_BUILD_TESTS=ON.
if(MORPH_BUILD_LADDER)
    add_subdirectory(examples)
endif()

# ── Fuzz harnesses (optional) ────────────────────────────────────────────────
if(MORPH_BUILD_FUZZERS)
    add_subdirectory(tests/fuzz)
endif()

# ── Soak + load/latency benchmark targets (optional) ─────────────────────────
if(MORPH_BUILD_LOAD_TESTS OR MORPH_BUILD_BENCHMARKS)
    if(NOT MORPH_BUILD_TESTS)
        message(FATAL_ERROR
            "MORPH_BUILD_LOAD_TESTS and MORPH_BUILD_BENCHMARKS require MORPH_BUILD_TESTS=ON (the soak/bench "
            "targets link Catch2, fetched under that option).")
    endif()
    if(MORPH_BUILD_LOAD_TESTS)
        add_subdirectory(tests/soak)
    endif()
    add_subdirectory(tests/bench)
endif()

# ── Qt WebSocket backend (optional) ─────────────────────────────────────────
if(MORPH_ENABLE_DICTATION AND NOT MORPH_BUILD_QT)
    message(FATAL_ERROR "MORPH_ENABLE_DICTATION=ON needs MORPH_BUILD_QT=ON: the recorder is part of morph_qt.")
endif()
if(MORPH_BUILD_QT)
    find_package(Qt6 COMPONENTS Network WebSockets REQUIRED)

    # The chat's dictation recorder needs Qt Multimedia's audio input (QMediaDevices, Qt 6.2 and later); everything else
    # about dictation does not.
    find_package(Qt6 COMPONENTS Multimedia QUIET)
    set(_morph_dictation_default OFF)
    if(NOT EMSCRIPTEN AND TARGET Qt6::Multimedia AND Qt6Multimedia_VERSION VERSION_GREATER_EQUAL 6.2)
        set(_morph_dictation_default ON)
    endif()
    option(MORPH_ENABLE_DICTATION "Build the chat's dictation recorder (needs Qt6::Multimedia 6.2 or later)"
           ${_morph_dictation_default})
    if(MORPH_ENABLE_DICTATION AND NOT _morph_dictation_default)
        message(FATAL_ERROR "MORPH_ENABLE_DICTATION=ON needs Qt6::Multimedia 6.2 or later, which was not found.")
    endif()

    # Header-only interface for consumers
    add_library(morph_qt INTERFACE)
    add_library(morph::qt ALIAS morph_qt)
    # Same standalone-compile check the core target gets: a listed header that
    # stops being self-contained must fail here, not silently pass (morph#230).
    set_target_properties(morph_qt PROPERTIES VERIFY_INTERFACE_HEADER_SETS ON)
    target_link_libraries(morph_qt INTERFACE morph Qt6::Network Qt6::WebSockets)
    target_sources(morph_qt
        INTERFACE
        FILE_SET HEADERS
        BASE_DIRS include
        FILES
            include/morph/qt/qt_chat_provider.hpp
            include/morph/qt/qt_executor.hpp
            include/morph/qt/qt_tls.hpp
            include/morph/qt/qt_transcriber.hpp
            include/morph/qt/qt_websocket_server.hpp
            include/morph/qt/qt_websocket_backend.hpp
            include/morph/qt/detail/outbound_ledger.hpp
    )

    # Compiled implementation (QObject subclass needs MOC via a .cpp file)
    add_library(morph_qt_impl STATIC
        src/qt/qt_chat_provider.cpp
        src/qt/qt_transcriber.cpp
        src/qt/qt_websocket_server.cpp
        src/qt/qt_websocket_backend.cpp
        include/morph/qt/qt_websocket_server.hpp
    )
    target_link_libraries(morph_qt_impl PUBLIC morph_qt)
    set_target_properties(morph_qt_impl PROPERTIES AUTOMOC ON)
    # An MSVC debug build of the server has more sections than a plain object file holds.
    apply_bigobj(morph_qt_impl)

    if(MORPH_ENABLE_DICTATION)
        target_sources(morph_qt
            INTERFACE
            FILE_SET HEADERS
            BASE_DIRS include
            FILES include/morph/qt/qt_dictation_recorder.hpp)
        target_sources(morph_qt_impl PRIVATE src/qt/qt_dictation_recorder.cpp)
        target_link_libraries(morph_qt_impl PUBLIC Qt6::Multimedia)
        target_compile_definitions(morph_qt_impl PUBLIC MORPH_ENABLE_DICTATION=1)
    endif()

    # The Qt WebSocket server and backend are the only *compiled* translation
    # units in morph's own transport: everything else a Qt test exercises is
    # header-only and so gets instrumented with the test target. Left out, a
    # sanitizer leg watched every caller of this code and none of the code
    # (morph#542).
    #
    # Safe here, unlike morph_test_main above, because every consumer of this
    # archive is itself instrumented on a sanitizer preset -- the ladder
    # targets, examples/common, tests/qt,
    # tests/net_qt_interop and examples/qt_tls_client all carry an
    # AF_SANITIZER block. apply_sanitizers()'s link options are PRIVATE and do
    # not propagate out of a static library, so a consumer that did not would
    # fail to link with `__asan_init` undefined rather than quietly lose its
    # instrumentation. (The WASM spike links it too and is never built with
    # AF_SANITIZER defined -- Emscripten has no such preset here.)
    if(DEFINED AF_SANITIZER)
        apply_sanitizers(morph_qt_impl ${AF_SANITIZER})
    endif()

    if(MORPH_BUILD_TESTS)
        add_subdirectory(tests/qt)
    endif()

    # The servers a WebAssembly client is tested against in a headless browser.
    if(MORPH_BUILD_TESTS AND NOT EMSCRIPTEN)
        add_subdirectory(tests/browser)
    endif()

    if(MORPH_BUILD_QT_QUICK AND MORPH_BUILD_TESTS AND NOT EMSCRIPTEN)
        add_subdirectory(tests/qt_quick)
        if(MORPH_BUILD_BENCHMARKS OR MORPH_BUILD_LOAD_TESTS)
            add_subdirectory(tests/bench/qt_quick)
        endif()
    endif()

    # The browser's frontend baseline: one Qt for WebAssembly executable, run by hand under a headless browser.
    if(EMSCRIPTEN AND MORPH_BUILD_QT_QUICK AND MORPH_BUILD_TESTS)
        add_subdirectory(tests/qt_quick/wasm)
    endif()

    # Qt for WebAssembly has no TLS sockets: a browser's WebSocket carries the TLS.
    if(MORPH_BUILD_EXAMPLES AND NOT EMSCRIPTEN)
        add_subdirectory(examples/qt_tls_client)
    endif()
endif()

# ── morph::net raw-socket WebSocket transport (optional, POSIX only) ───────
if(MORPH_BUILD_NET)
    if(WIN32)
        message(WARNING "MORPH_BUILD_NET is ignored on Windows: morph::net is POSIX-only "
                        "(BSD sockets) today; Winsock2 support is documented future work.")
    else()
        add_library(morph_net INTERFACE)
        add_library(morph::net ALIAS morph_net)
        # Same standalone-compile check the core target gets: a listed header that
        # stops being self-contained must fail here, not silently pass (morph#230).
        set_target_properties(morph_net PROPERTIES VERIFY_INTERFACE_HEADER_SETS ON)
        target_link_libraries(morph_net INTERFACE morph)
        target_sources(morph_net
            INTERFACE
            FILE_SET HEADERS
            BASE_DIRS include
            FILES
                include/morph/net/detail/sha1.hpp
                include/morph/net/detail/ws_handshake.hpp
                include/morph/net/detail/ws_connection.hpp
                include/morph/net/detail/ws_frame.hpp
                include/morph/net/socket_server.hpp
                include/morph/net/socket_backend.hpp
        )

        if(MORPH_BUILD_TESTS)
            add_subdirectory(tests/net)
            if(MORPH_BUILD_BENCHMARKS OR MORPH_BUILD_LOAD_TESTS)
                add_subdirectory(tests/bench/net)
            endif()
            if(MORPH_BUILD_QT)
                add_subdirectory(tests/net_qt_interop)
            endif()
        endif()
    endif()
endif()

# ── morph::tui tests (optional) ─────────────────────────────────────────────
# The target itself is created before the public-header guard; its suite is
# added here, after the Tests section has provided Catch2 and morph_test_main.
if(MORPH_BUILD_TUI AND MORPH_BUILD_TESTS)
    add_subdirectory(tests/tui)
endif()

# ── SQLite-backed durable offline queue: tests (optional) ───────────────────
# The morph::offline_sqlite target itself is created much earlier (see
# "SQLite-backed durable offline queue: library target" above, before
# "Application ladder"'s add_subdirectory(examples)) -- only this suite's own
# subdirectory stays deferred to here, since it links Catch2::Catch2WithMain
# and Catch2 is only found/fetched in the "Tests" section just above.
if(MORPH_BUILD_OFFLINE_SQLITE AND MORPH_BUILD_TESTS)
    add_subdirectory(tests/offline_sqlite)
endif()
if(MORPH_BUILD_OFFLINE_SQLITE AND MORPH_BUILD_TESTS AND (MORPH_BUILD_BENCHMARKS OR MORPH_BUILD_LOAD_TESTS) AND UNIX)
    add_subdirectory(tests/bench/offline)
endif()

# ── morph::client, the generic client's source and shell (optional, compiled) ──
# Here, after every optional component and the Tests section: the library links
# the transports that were built (morph_qt_impl, morph::net), and its tests use
# Catch2 and morph_test_main. Under Emscripten too: the generic client runs in
# the browser.
if(MORPH_BUILD_CLIENT)
    add_subdirectory(src/client)
    if(MORPH_BUILD_TESTS)
        add_subdirectory(tests/client)
    endif()
endif()

# ── Examples on server-defined screens (spec 4) ─────────────────────────────
# The gallery, the forms example's screens, and the generic client,
# all over morph::client. The client is built when a frontend is (Qt
# Quick or the terminal).
if(MORPH_BUILD_EXAMPLES)
    add_subdirectory(examples/gallery)
    add_subdirectory(examples/forms/screens)
    if(MORPH_BUILD_QT_QUICK OR MORPH_BUILD_TUI)
        add_subdirectory(examples/client)
    endif()
endif()

# ── Documentation ───────────────────────────────────────────────────────────
if(MORPH_BUILD_DOCUMENTATION)
    add_subdirectory(docs)
endif()

# ── Warning-set guard ───────────────────────────────────────────────────────
# Must run after every add_subdirectory() above, so it sees every target that
# went through apply_warnings(). Fails the configure if the project's warning
# flags did not actually reach one of them — the class of silent failure that
# hid -Weverything from every macOS build (issue #298).
morph_verify_warning_flags()

# ── Install & export: find_package(morph CONFIG REQUIRED) ───────────────────
#
# Before this section existed, `cmake --install` on a morph build **exited 0**
# and installed Glaze's headers plus a working glazeConfig.cmake -- Glaze
# carries its own install/export rules and gets them for free through
# FetchContent or CPM -- while installing zero morph headers and no
# morphConfig.cmake. A consumer running the standard CMake install workflow
# got a prefix silently holding someone else's dependency and none of the
# library they meant to install, with nothing to flag it (morph#232). Every
# interface target already declares FILE_SET HEADERS, which
# install(TARGETS ... FILE_SET HEADERS) consumes directly, so the rules below
# are mechanical rather than a retrofit.
#
# Off when morph is a subproject: a parent that fetches (CPM, FetchContent) or
# add_subdirectory's morph installs its own artefacts, and inheriting ours
# would put morph's headers and package config into that project's prefix
# uninvited -- which is the mirror image of the bug above.
#
# MORPH_INSTALL itself is declared above, before core-cpp is added, because
# core-cpp's own install rules follow it.

if(MORPH_INSTALL)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    set(MORPH_CMAKE_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/morph")

    # Both header sets: HEADERS is the public surface, morph_detail_headers is
    # what that surface #includes. Omitting the second installs a header tree
    # that resolves in the build directory and nowhere else.
    install(TARGETS morph
        EXPORT morphTargets
        FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILE_SET morph_detail_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILE_SET morph_generated_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )

    # Optional components ship only when this configuration actually created
    # them, and morphConfig.cmake is told which ones did, so
    # find_package(morph COMPONENTS qt REQUIRED) against an install built
    # without MORPH_BUILD_QT fails at find_package time rather than at link
    # time.
    #
    # EXPORT_NAME, not just NAMESPACE: install(EXPORT NAMESPACE morph::)
    # prefixes the *target* name, so morph_net would arrive at the consumer as
    # morph::morph_net while every in-tree ALIAS and every line of
    # documentation says morph::net. The two names must be the same one.
    set(MORPH_INSTALLED_COMPONENTS "")
    foreach(_morph_component IN ITEMS offline_sqlite qt net)
        if(TARGET morph_${_morph_component})
            set_target_properties(morph_${_morph_component} PROPERTIES
                EXPORT_NAME ${_morph_component})
            install(TARGETS morph_${_morph_component}
                EXPORT morphTargets
                FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
            )
            list(APPEND MORPH_INSTALLED_COMPONENTS ${_morph_component})
        endif()
    endforeach()
    unset(_morph_component)

    # morph::qt's headers declare QObject subclasses whose definitions live in
    # morph_qt_impl (a MOC'd static library), so installing the interface
    # without it would export a component that finds but does not link.
    if(TARGET morph_qt_impl)
        set_target_properties(morph_qt_impl PROPERTIES EXPORT_NAME qt_impl)
        install(TARGETS morph_qt_impl
            EXPORT morphTargets
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        )
    endif()

    # morph::tui is a compiled archive, like morph_qt_impl: it installs its
    # headers and its library. It links core::tui, which core-cpp installs only
    # when libunicode was found rather than fetched -- a fetched dependency is in
    # no export set, so core-cpp leaves core::tui out of its package and says
    # why. Exporting morph::tui then would name a target no installed package
    # provides, so it is left out too, and says so.
    if(TARGET morph_tui)
        get_target_property(_morph_core_tui_imported core::tui IMPORTED)
        get_target_property(_morph_unicode_imported unicode::unicode IMPORTED)
        if(_morph_core_tui_imported OR _morph_unicode_imported)
            set_target_properties(morph_tui PROPERTIES EXPORT_NAME tui)
            install(TARGETS morph_tui
                EXPORT morphTargets
                FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
                ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            )
            list(APPEND MORPH_INSTALLED_COMPONENTS tui)
        else()
            message(STATUS
                "morph: the tui component is not installed: libunicode was fetched, so core-cpp cannot "
                "install core::tui for it to link. Install libunicode ${MORPH_LIBUNICODE_VERSION} and put "
                "it on CMAKE_PREFIX_PATH to install morph::tui.")
        endif()
        unset(_morph_core_tui_imported)
        unset(_morph_unicode_imported)
    endif()

    # morph::qt_quick is a compiled archive with a static QML module beside it:
    # the module's resource object libraries carry the MorphUi components, and
    # without them an installed renderer links but finds no component to load.
    if(TARGET morph_qt_quick)
        set_target_properties(morph_qt_quick PROPERTIES EXPORT_NAME qt_quick)
        set_target_properties(morph_qt_quick_qml PROPERTIES EXPORT_NAME qt_quick_qml)
        foreach(_morph_qq_target IN LISTS MORPH_QT_QUICK_QML_OUTPUT_TARGETS)
            string(REGEX REPLACE "^morph_" "" _morph_qq_export_name "${_morph_qq_target}")
            set_target_properties(${_morph_qq_target} PROPERTIES EXPORT_NAME ${_morph_qq_export_name})
        endforeach()
        install(TARGETS morph_qt_quick morph_qt_quick_qml ${MORPH_QT_QUICK_QML_OUTPUT_TARGETS}
            EXPORT morphTargets
            FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            OBJECTS DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        )
        list(APPEND MORPH_INSTALLED_COMPONENTS qt_quick)
        unset(_morph_qq_target)
        unset(_morph_qq_export_name)
    endif()

    # morph::client is a compiled archive like morph::tui: its headers and its library. It links the transports
    # that were built PRIVATE, so the export names them only as link dependencies, which are installed above.
    if(TARGET morph_client)
        set_target_properties(morph_client PROPERTIES EXPORT_NAME client)
        install(TARGETS morph_client
            EXPORT morphTargets
            FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        )
        list(APPEND MORPH_INSTALLED_COMPONENTS client)
    endif()

    install(EXPORT morphTargets
        FILE morphTargets.cmake
        NAMESPACE morph::
        DESTINATION "${MORPH_CMAKE_INSTALL_DIR}"
    )

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/morphConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/morphConfig.cmake"
        INSTALL_DESTINATION "${MORPH_CMAKE_INSTALL_DIR}"
    )

    # SameMajorVersion follows docs/spec/VERSIONING.md, which is what decides
    # this: there, minor releases are "additive and source-compatible" and
    # only a major breaks the stable surface, so an install of 0.2 does
    # satisfy a consumer asking for 0.1. Not ARCH_INDEPENDENT: the package
    # holds a compiled archive (morph::morph), which is built for one
    # pointer size.
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/morphConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/morphConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/morphConfigVersion.cmake"
        DESTINATION "${MORPH_CMAKE_INSTALL_DIR}"
    )
endif()
