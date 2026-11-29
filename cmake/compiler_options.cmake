include(CheckCXXCompilerFlag)

# ═══════════════════════════════════════════════════════════════════════════
#  Compiler family
# ═══════════════════════════════════════════════════════════════════════════
# CMake reports Apple's bundled toolchain as "AppleClang", never "Clang", so a
# gate written `$<CXX_COMPILER_ID:Clang>` matches nothing on a default macOS
# toolchain. That is not hypothetical: it is how this project's *entire*
# warning set -- -Weverything, every suppression under it, and -Werror --
# can silently stop reaching the compile line on macOS, with no diagnostic of
# any kind. A generator expression that fails to match is
# indistinguishable from one that matches nothing on purpose.
#
# The shape of this file is the fix for that failure mode, not just the extra
# id. The whole flag set is resolved *at configure time* into plain lists, so
# that:
#
#   * exactly one place decides what "clang-family" means
#     (MORPH_COMPILER_FAMILY, below);
#   * an unrecognised compiler id is reported, not silently dropped;
#   * morph_verify_warning_flags() can read the flags back off the targets
#     that apply_warnings() touched and fail the configure if they are not
#     there -- a check the old generator-expression form could not express,
#     because a genex is not evaluated until generate time.
set(MORPH_COMPILER_FAMILY "unknown")
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(MORPH_COMPILER_FAMILY "MSVC")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$")
    # "Clang" (upstream/LLVM, Emscripten's bundled clang, and clang-cl, which
    # also reports "Clang" with MSVC set) and "AppleClang" (Xcode / Command
    # Line Tools).
    set(MORPH_COMPILER_FAMILY "Clang")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(MORPH_COMPILER_FAMILY "GNU")
endif()

# How much debug information Debug builds, and every -g this file adds, emit.
# `full` is the compiler's plain -g. `lines` keeps only line tables
# (-gline-tables-only on Clang, -g1 on GCC): enough for symbolized sanitizer
# and crash stack traces, not for a debugger to show locals. Its objects are
# several times smaller, which is what lets CI keep a whole build's objects
# in its compiler cache. The default comes from the MORPH_DEBUG_INFO
# environment variable when that is set, so CI can choose it once for every
# job.
if(DEFINED ENV{MORPH_DEBUG_INFO})
    set(_morph_debug_info_default "$ENV{MORPH_DEBUG_INFO}")
else()
    set(_morph_debug_info_default "full")
endif()
set(MORPH_DEBUG_INFO "${_morph_debug_info_default}" CACHE STRING "Debug information level: full or lines")
set_property(CACHE MORPH_DEBUG_INFO PROPERTY STRINGS full lines)
unset(_morph_debug_info_default)

set(MORPH_DEBUG_INFO_FLAG "-g")
if(MORPH_DEBUG_INFO STREQUAL "lines")
    if(MORPH_COMPILER_FAMILY STREQUAL "Clang" AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        set(MORPH_DEBUG_INFO_FLAG "-gline-tables-only")
    elseif(MORPH_COMPILER_FAMILY STREQUAL "GNU")
        set(MORPH_DEBUG_INFO_FLAG "-g1")
    else()
        message(FATAL_ERROR "MORPH_DEBUG_INFO=lines is supported on GCC and Clang only, not ${CMAKE_CXX_COMPILER_ID}")
    endif()
    # A plain -g in the Debug flags would come first on the command line and be
    # overridden; replacing it keeps the dependencies' objects small too.
    foreach(_lang C CXX)
        string(REGEX REPLACE "(^| )-g( |$)" "\\1${MORPH_DEBUG_INFO_FLAG}\\2"
            CMAKE_${_lang}_FLAGS_DEBUG "${CMAKE_${_lang}_FLAGS_DEBUG}")
    endforeach()
elseif(NOT MORPH_DEBUG_INFO STREQUAL "full")
    message(FATAL_ERROR "MORPH_DEBUG_INFO must be full or lines, not '${MORPH_DEBUG_INFO}'")
endif()

set(MORPH_WARNING_FLAGS "")          # applied to every apply_warnings() target
set(MORPH_DROPPED_WARNING_FLAGS "")  # probed for, not supported here; reported
set(MORPH_WARNING_SENTINEL "")       # the one flag morph_verify_warning_flags()
                                     # asserts actually reached each target

# Probe a Clang suppression instead of assuming every Clang snapshot has it.
# These are recent enough additions to Clang's -Weverything set that some of
# the compilers this project builds with reject them outright under -Werror
# with "unknown warning option", turning a *suppression* flag into the very
# error it exists to silence: Emscripten's bundled clang (pinned to an older
# release than the Linux/Windows Clang this project otherwise builds with --
# see .github/workflows/wasm-demo.yml's EMSDK_VERSION) for most of them, and
# Apple clang 17 (the stock macOS toolchain, LLVM 19-era) for -Wno-nrvo. A
# version-number cutoff would be equally correct but more fragile (would need
# updating every time any of those toolchains moves); probing the actual
# compiler is the standard, self-maintaining way to make -Weverything portable
# across Clang releases.
#
# CMake caches each check_cxx_compiler_flag() result in CMakeCache.txt keyed by
# the result variable, so each is probed once per build directory. Anything
# dropped lands in MORPH_DROPPED_WARNING_FLAGS and is named in the configure
# summary below -- a suppression may go missing, but never quietly.
macro(_morph_clang_suppression_if_supported flag)
    string(MAKE_C_IDENTIFIER "MORPH_CLANG_HAS_${flag}" _morph_probe_var)
    string(TOUPPER "${_morph_probe_var}" _morph_probe_var)
    check_cxx_compiler_flag("${flag}" ${_morph_probe_var})
    if(${_morph_probe_var})
        list(APPEND MORPH_WARNING_FLAGS "${flag}")
    else()
        list(APPEND MORPH_DROPPED_WARNING_FLAGS "${flag}")
    endif()
endmacro()

# ═══════════════════════════════════════════════════════════════════════════
#  MSVC
# ═══════════════════════════════════════════════════════════════════════════
if(MORPH_COMPILER_FAMILY STREQUAL "MSVC")
    set(MORPH_WARNING_SENTINEL "/W4")
    list(APPEND MORPH_WARNING_FLAGS
        /bigobj     # heavy template instantiation (BRIDGE_REGISTER_ACTION chains,
                    # examples/forms/main.cpp) exceeds the default object-file
                    # section limit (C1128) without this
        /utf-8      # source files are UTF-8 without a BOM; without this, MSVC reads them
                    # as the active code page and a universal-character-name a narrow
                    # string literal cannot represent there (C4566) becomes an error under /WX
        /W4
        /permissive-
        /w14062     # enumerator not handled in switch
        /w14165     # HRESULT converted to bool
        /w14242     # narrowing conversion
        /w14254     # operator narrowing
        /w14263     # member function does not override base class
        /w14265     # class has virtual functions but destructor is not virtual
        /w14287     # unsigned/negative constant mismatch
        /w14296     # expression is always false/true
        /w14311     # pointer truncation
        /w14545     # expression before comma has no effect
        /w14546     # function call before comma missing argument list
        /w14547     # operator before comma has no effect
        /w14549     # operator before comma has no effect
        /w14555     # expression has no effect
        /w14619     # pragma warning: no warning number
        /w14640     # thread-unsafe static member initialization
        /w14826     # conversion is sign-extended
        /w14905     # wide string literal cast to LPSTR
        /w14906     # string literal cast to LPWSTR
        /w14928     # illegal copy-initialization
        /wd4068     # suppress: unknown pragma (e.g. clang pragmas in shared headers)
        /wd4702     # suppress: unreachable code (a false positive inside Qt's qvariant.h
                    # QVariant::fromValue, whose if constexpr chain's branches all return)
    )

# ═══════════════════════════════════════════════════════════════════════════
#  Clang / AppleClang / clang-cl: -Weverything, then subtract the noise
# ═══════════════════════════════════════════════════════════════════════════
# Enable every warning Clang has (Linux clang, AppleClang and clang-cl alike),
# so a compiler upgrade opts us into new diagnostics automatically. The
# suppressions below are the *only* categories we turn back off; anything not
# listed stays an error under -Werror.
elseif(MORPH_COMPILER_FAMILY STREQUAL "Clang")
    set(MORPH_WARNING_SENTINEL "-Weverything")
    list(APPEND MORPH_WARNING_FLAGS
        -Weverything
        # (a) Back-compat warnings — irrelevant: we target C++23, so being
        #     "incompatible with C++98/14/17/20" is the whole point.
        -Wno-c++98-compat
        -Wno-c++98-compat-pedantic
        -Wno-pre-c++14-compat
        -Wno-pre-c++17-compat
        -Wno-pre-c++17-compat-pedantic
        -Wno-pre-c++20-compat
        -Wno-pre-c++20-compat-pedantic
        # -Wc++20-compat is the sibling of -Wpre-c++20-compat for a
        # narrower set of syntax (consteval, implicit `typename` in alias
        # templates) that only some Clang builds separate out from the
        # pre-c++20-compat umbrella above — same "we target C++23"
        # rationale, added once the WASM leg's Emscripten-bundled clang
        # (older than the Linux/Windows clang this project otherwise
        # builds with) was the first to actually split it out and fire it
        # on model_key.hpp/quantity.hpp/forms.hpp/bridge.hpp. Apple clang 17
        # splits it out too, and fires it ~740 times on the same headers.
        -Wno-c++20-compat
        # (b) Inherent to a header-only, templated library.
        -Wno-weak-vtables               # vtable emitted per TU for inline-virtual classes
        -Wno-ctad-maybe-unsupported     # CTAD on types without explicit deduction guides
        -Wno-padded                     # struct tail/inter-member padding
        -Wno-exit-time-destructors      # function-local statics with non-trivial dtors
        -Wno-global-constructors        # non-trivial namespace-scope initializers
        # Emscripten's sysroot stdio.h defines `#define stderr (stderr)`
        # (a legal, intentional self-referential object-like macro used
        # to make `stderr` a valid preprocessor token while still
        # resolving to the libc symbol) -- logger.hpp's
        # std::println(stderr, ...) call trips -Wdisabled-macro-expansion
        # on that expansion. Not fixable in logger.hpp itself: the macro
        # is the *platform's*, not this codebase's, and every other
        # target's libc either doesn't define stderr as a macro at all or
        # doesn't self-reference it this way.
        -Wno-disabled-macro-expansion
        # (c) Stylistic / opinionated noise, not defects.
        -Wno-missing-noreturn
    )
    # Deliberately-partial designated initialization of DTO/config-style
    # aggregates (morph::session::Context{.principal = ...} and its many
    # siblings across the ladder rungs) is this codebase's normal way to
    # construct one with everything else left at its member default -- not an
    # oversight this warning should flag.
    _morph_clang_suppression_if_supported(-Wno-missing-designated-field-initializers)
    _morph_clang_suppression_if_supported(-Wno-nrvo)  # not eliding a trivial-type copy on return
    # -Wshadow-uncaptured-local does NOT mean "a lambda parameter shadowing an
    # uncaptured local", which is the obvious reading and the wrong one. It is
    # clang's group for *any* declaration inside a lambda with no
    # capture-default that shadows an enclosing local the lambda did not
    # capture — the parameter case is one of four. Measured on clang 22.1.8,
    # `clang++ -std=c++23 -fsyntax-only -Weverything`, one construct per
    # function:
    #
    #   [](int value) { ... }                 shadows a local variable [-Wshadow-uncaptured-local]
    #   [] { int value = 2; ... }             shadows a local variable [-Wshadow-uncaptured-local]
    #   [value = 7] { ... }                   shadows a local variable [-Wshadow-uncaptured-local]
    #   [first = first + 1] { ... }           shadows a structured binding [-Wshadow-uncaptured-local]
    #   { int value = 2; }   (no lambda)      shadows a local variable [-Wshadow]
    #   [value] { int value = inner; ... }    shadows a local variable [-Wshadow]
    #
    # So the init-capture cases — including the `[x = std::move(x)]` idiom this
    # codebase uses throughout to move state into a continuation — are
    # suppressed here, and the last two rows show what is still enforced:
    # -Wshadow (GCC list below, and via -Weverything here) keeps every shadow
    # that is not inside an uncapturing lambda.
    #
    # The group cannot be narrowed to the one construct the old comment named;
    # clang has no finer flag, so the alternatives are all-or-nothing plus
    # per-site suppressions. Dropping it entirely is a real cleanup, not a
    # one-line diff: measured on this tree with every optional feature
    # configured (clang 22.1.8, clang-debug + NET/QT/OFFLINE_SQLITE/
    # LOAD_TESTS/HMAC_EXAMPLES/LADDER/BANK_EXAMPLE, -Werror off), removing this
    # line yields **4856 diagnostics over 41 distinct sites in 16 first-party
    # files** — the emission count is that much larger than the site count
    # because 35 of the 41 are in headers, re-reported once per translation
    # unit that includes them. By file: 8 each in core/backend.hpp and
    # core/remote.hpp, 4 each in core/bridge.hpp and core/completion.hpp, 1
    # each in core/registry.hpp, core/callback_scope.hpp, offline/
    # sync_worker.hpp and qt/qt_executor.hpp, 3 across two tests/ files and 10
    # across six examples/ files. No dependency is affected (they arrive via
    # -isystem). That cleanup is tracked separately; do not fold it into an
    # unrelated change.
    #
    # One consequence is recorded rather than fixed here: emsdk 3.1.56's older
    # clang files `declaration shadows a structured binding` under plain
    # -Wshadow instead, so the WASM leg is the only leg that enforces that one
    # row of the table above. That statement is read off a CI log, not
    # reproduced locally — no emsdk toolchain is available here. It also
    # enforces nothing in practice: the measurement above finds zero
    # structured-binding shadows left in the tree.
    list(APPEND MORPH_WARNING_FLAGS
        -Wno-shadow-uncaptured-local
        -Wno-documentation-unknown-command
        -Wno-unsafe-buffer-usage        # flags all pointer arithmetic; needs a hardened API
    )
    _morph_clang_suppression_if_supported(-Wno-unsafe-buffer-usage-in-libc-call)
    list(APPEND MORPH_WARNING_FLAGS
        -Wno-float-equal                # exact == is intentional in the value/rational tests
        # (d) Conflicts with a warning we deliberately keep.
        -Wno-covered-switch-default     # collides with -Wswitch-enum + -Wswitch-default
    )
    # (e) Third-party test macros.
    _morph_clang_suppression_if_supported(-Wno-c2y-extensions)  # Catch2 TEST_CASE expands __COUNTER__
    list(APPEND MORPH_WARNING_FLAGS
        -Wno-unused-member-function     # Catch2/test-fixture helper members
        -Wno-unneeded-member-function
        # (f) Clang 22 (Homebrew, macOS libc++) added thread-safety-analysis
        #     annotations to std::mutex itself, so -Weverything's
        #     -Wthread-safety-negative now fires on every *plain*,
        #     unannotated std::mutex use (e.g. core/executor.hpp,
        #     core/completion.hpp) even though nothing in this codebase
        #     opts into GUARDED_BY/clang::thread_safety attributes. Until we
        #     annotate the mutex-guarded members throughout, suppress the
        #     diagnostic rather than let an unrelated libc++ upgrade break
        #     every downstream target that transitively includes these
        #     headers.
        -Wno-thread-safety-negative
    )
    #     Clang 23's lifetime-safety analysis, which -Weverything enables. It
    #     raises three kinds of diagnostic here, none a defect: suggestions to
    #     annotate a declaration (including in Qt's generated moc code, which
    #     we cannot annotate), reports that an existing MORPH_LIFETIMEBOUND
    #     cannot be verified, and false invalidations -- `out.push_back(...)`
    #     on a `std::vector<T>& out` parameter is reported as using `out`
    #     after invalidating it. The analysis is new and does not yet follow
    #     this code; MORPH_LIFETIMEBOUND keeps stating the contracts for the
    #     call-site checks that predate it. Older clang has none of these
    #     groups. -Wno-lifetime-safety alone is not enough: the suggestions
    #     and the lifetimebound check are separate groups under -Weverything.
    _morph_clang_suppression_if_supported(-Wno-lifetime-safety)
    _morph_clang_suppression_if_supported(-Wno-lifetime-safety-suggestions)
    _morph_clang_suppression_if_supported(-Wno-lifetime-safety-lifetimebound-violation)
    #     A WebAssembly build links statically, so an object a hidden-visibility
    #     target (Qt builds its QML modules that way) shares with the rest of
    #     the program cannot be duplicated across shared libraries, which is all
    #     -Wunique-object-duplication guards against.
    if(EMSCRIPTEN)
        _morph_clang_suppression_if_supported(-Wno-unique-object-duplication)
    endif()

    # (g) AppleClang only, deliberately: the one place where the macOS
    #     toolchain's -Weverything set diverges from the Clang the CI legs use,
    #     and scoping it here keeps CI's set exactly as it was.
    #
    #     Xcode's driver puts /usr/local/include on the default header search
    #     path while also passing a -isysroot, and -Wpoison-system-directories
    #     then fires once per translation unit — "include location
    #     '/usr/local/include' is unsafe for cross-compilation" — before any
    #     source is read. It is a statement about the toolchain's own defaults,
    #     not about this project: nothing here adds that directory, no compile
    #     depends on anything in it, and no other platform's Clang emits it.
    #     Suppressing it project-wide would instead switch a real diagnostic
    #     off for the Linux and Windows legs.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        list(APPEND MORPH_WARNING_FLAGS -Wno-poison-system-directories)
    endif()

    # clang-cl only: driver noise from the MSVC-mode command line. ${MSVC} is
    # true for any compiler targeting the MSVC runtime, which clang-cl does and
    # AppleClang never does.
    if(MSVC)
        list(APPEND MORPH_WARNING_FLAGS
            -Wno-unique-object-duplication
            -Wno-unused-command-line-argument
        )
    endif()

# ═══════════════════════════════════════════════════════════════════════════
#  GCC
# ═══════════════════════════════════════════════════════════════════════════
elseif(MORPH_COMPILER_FAMILY STREQUAL "GNU")
    set(MORPH_WARNING_SENTINEL "-Wall")
    list(APPEND MORPH_WARNING_FLAGS
        -Wall
        -Wextra
        # GCC's -Wextra implies -Wmissing-field-initializers, which (unlike
        # Clang's narrower -Wmissing-designated-field-initializers, already
        # suppressed above for the identical reason) fires on every field a
        # designated initializer leaves unset -- flagging the same
        # deliberately-partial DTO/config-style construction
        # (morph::session::Context{.principal = ...} and its many
        # siblings) as a defect, one diagnostic per omitted field.
        -Wno-missing-field-initializers
        -Wpedantic
        -Wshadow
        -Wnon-virtual-dtor
        -Wold-style-cast
        -Wcast-align
        -Wunused
        -Woverloaded-virtual
        -Wconversion
        -Wsign-conversion
        -Wmisleading-indentation
        -Wimplicit-fallthrough
    )
    # -Wnull-dereference: Clang gets it free via -Weverything. On GCC the
    # optimizer emits false positives from inside libstdc++ (std::function)
    # at -O2+, and the diagnostic leaks out of the system header (it runs
    # post-inlining) where -isystem cannot suppress it, and it is a no-op at
    # -O0 — so it is left off for GCC entirely.
endif()

# ═══════════════════════════════════════════════════════════════════════════
#  Strict mode: warnings-as-errors + maximum diagnostics
# ═══════════════════════════════════════════════════════════════════════════
# Controlled by MORPH_ENABLE_STRICT_COMPILATION (default ON in CI).
if(MORPH_ENABLE_STRICT_COMPILATION)
    if(MORPH_COMPILER_FAMILY STREQUAL "MSVC")
        list(APPEND MORPH_WARNING_FLAGS /WX)
    elseif(MORPH_COMPILER_FAMILY STREQUAL "Clang")
        # Clang needs no extra named flags here — -Weverything (above) already
        # supersets every one of the GCC list below.
        list(APPEND MORPH_WARNING_FLAGS -Werror)
    elseif(MORPH_COMPILER_FAMILY STREQUAL "GNU")
        # The GCC equivalent of "-Weverything": the widest practical set, since
        # GCC has no such flag.
        list(APPEND MORPH_WARNING_FLAGS
            -Werror
            # Diagnostics also carried on Clang via -Weverything.
            -Wcast-qual
            -Wformat=2
            -Wredundant-decls
            -Winit-self
            -Wmissing-include-dirs
            -Wundef
            -Wswitch-default
            -Wswitch-enum
            -Wctor-dtor-privacy
            -Wpacked
            -Wdouble-promotion
            -Wformat-security
            -Wformat-nonliteral
            -Wmissing-declarations
            -Warray-bounds
            # GCC-specific analyses.
            -Wduplicated-cond
            -Wduplicated-branches
            -Wlogical-op
            -Wuseless-cast
            -Walloc-zero
            -Wstringop-truncation
            -Wsuggest-override
            -Wsubobject-linkage
            -Wtrampolines
            -Wconditionally-supported
            # Widened set (max diagnostics).
            -Wstrict-overflow=2
            -Wformat-overflow=2
            -Wformat-truncation=2
            -Wformat-signedness
            -Wshift-overflow=2
            -Wstringop-overflow=4
            # -Wnoexcept is intentionally omitted: it leaks out of libstdc++
            # <type_traits> when Catch2's (potentially-throwing) test lambdas
            # are passed to std::is_nothrow_invocable, which is noise from
            # third-party code, not a defect in ours.
            -Wnoexcept-type
            -Wredundant-tags
            -Wmismatched-tags
            -Wvolatile
            -Wzero-as-null-pointer-constant
            -Wextra-semi
            -Wsign-promo
            -Wcatch-value=3
            -Wplacement-new=2
            -Wunused-const-variable=2
            -Wdisabled-optimization
            -Wenum-conversion
            -Warith-conversion
            -Wdate-time
            -Wattribute-alias=2
            -Wcast-align=strict
            -Wunsafe-loop-optimizations
        )
    endif()
endif()

# ═══════════════════════════════════════════════════════════════════════════
#  Configure-time report
# ═══════════════════════════════════════════════════════════════════════════
# The signal that was missing when -Weverything evaporated on macOS. Printed
# unconditionally so anyone reading the configure output can see which compiler
# was detected and whether the warning set applied to it.
list(LENGTH MORPH_WARNING_FLAGS _morph_warning_flag_count)
if(MORPH_COMPILER_FAMILY STREQUAL "unknown")
    # MORPH_ENABLE_STRICT_COMPILATION is a promise the build cannot keep on a
    # compiler nothing here recognises: strict mode means warnings-as-errors,
    # and there are no warnings to make errors of. Refuse rather than configure
    # a build that reports strict and enforces nothing. Turning strict off
    # downgrades this to a warning.
    set(_morph_unknown_id_message
        "morph: warnings: CMAKE_CXX_COMPILER_ID='${CMAKE_CXX_COMPILER_ID}' matches no "
        "warning set in cmake/compiler_options.cmake, so this build would get the "
        "compiler's own defaults and no warnings-as-errors. Add the id to "
        "MORPH_COMPILER_FAMILY there if it is a compiler this project should support")
    if(MORPH_ENABLE_STRICT_COMPILATION)
        message(FATAL_ERROR ${_morph_unknown_id_message}
            ", or configure with -DMORPH_ENABLE_STRICT_COMPILATION=OFF to build without "
            "the project's diagnostics.")
    else()
        message(WARNING ${_morph_unknown_id_message} ".")
    endif()
elseif(_morph_warning_flag_count EQUAL 0)
    message(FATAL_ERROR
        "morph: warnings: compiler family '${MORPH_COMPILER_FAMILY}' produced an empty "
        "flag list — cmake/compiler_options.cmake is inconsistent.")
else()
    message(STATUS
        "morph: warnings: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} "
        "-> ${MORPH_COMPILER_FAMILY} set applied "
        "(${_morph_warning_flag_count} flags, ${MORPH_WARNING_SENTINEL}, "
        "strict=${MORPH_ENABLE_STRICT_COMPILATION})")
endif()
if(MORPH_DROPPED_WARNING_FLAGS)
    message(STATUS
        "morph: warnings: not supported by this compiler, omitted: "
        "${MORPH_DROPPED_WARNING_FLAGS}")
endif()

# ═══════════════════════════════════════════════════════════════════════════
#  AUTOMOC-generated translation units
# ═══════════════════════════════════════════════════════════════════════════
# Every flag above is worthless on a target that cannot be compiled at all,
# and without this setting the AUTOMOC targets are exactly that in one very
# ordinary layout.
#
# By default moc writes the include for the class's own header as a path
# relative to the generated file, climbing back out of the build tree with a
# run of "..":
#
#     #include "../../../../../../examples/<rung>/<dir>/<class>.hpp"
#
# A quoted include is resolved against the including file's directory *and*
# against every -I entry, so that climb is attempted from each of the target's
# include directories too. Whether the escaped path resolves to a second,
# different file is pure arithmetic on how deep the source tree happens to sit
# inside its parent directories -- and when a git worktree is placed inside the
# repository it checks out (.claude/worktrees/<name>/, which is where the agent
# harness puts them), it does: six levels up from
# <worktree>/examples/<rung>/include lands back in the outer checkout, where
# examples/<rung>/<dir>/<same name>.hpp really exists. Clang then reports
#
#     error: multiple candidates for header '...' found; ... ignoring others
#     including '<worktree>/examples/<rung>/include' [-Werror,-Wshadow-header]
#
# once per moc'd class, and -Werror (above) turns every AUTOMOC target in the
# project into a build failure.
#
# AUTOMOC_PATH_PREFIX makes moc emit the header path relative to the include
# directory it was found under instead ("<class>.hpp",
# "ledger/app/app.hpp"), so the generated include resolves through the target's
# own -I set and never ascends out of the build tree. That removes the
# ambiguity rather than the diagnostic: -Wno-shadow-header would silence this
# case, but it is also the only thing that reports a genuine cross-checkout
# header pickup, which in this layout is a reachable state: with the diagnostic
# suppressed, a moc TU has been observed compiling against the *outer*
# checkout's header. scripts/check_automoc_includes.sh is the
# regression gate: it fails on any generated moc include that ascends.
#
# It only reaches headers that actually sit under one of their target's
# INCLUDE_DIRECTORIES, which every Q_OBJECT header in the tree does today. For
# one that does not, CMake finds no directory to make the path relative to,
# passes moc no -p, and moc falls back to the ascending path with no warning --
# so a new QObject header in a directory the target does not -I (a rung's
# tests/, say, which morph_add_rung.cmake puts on no include path) reappears as
# a gate failure rather than a silent regression. The fix there is to put the
# header's directory on the target's include path, not to unset this.
#
# Set as a normal variable in the top-level scope, so it initialises
# AUTOMOC_PATH_PREFIX on every target created by this directory and every
# add_subdirectory() below it. It is deliberately not an option(): a build that
# cannot compile its own moc output is not a configuration anyone wants.
set(CMAKE_AUTOMOC_PATH_PREFIX ON)

# ═══════════════════════════════════════════════════════════════════════════
#  Public functions
# ═══════════════════════════════════════════════════════════════════════════

# @brief Apply the project's warning set (and -Werror in strict mode) to a target.
function(apply_warnings target)
    target_compile_options(${target} PRIVATE ${MORPH_WARNING_FLAGS})
    # ${MSVC} is true for both cl and clang-cl (any compiler targeting the MSVC
    # runtime), so clang-cl also gets _CRT_SECURE_NO_WARNINGS — its
    # CXX_COMPILER_ID is "Clang", which an MSVC-only gate would miss, leaving
    # CRT functions like fopen flagged as deprecated under -Werror.
    if(MSVC)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    set_property(GLOBAL APPEND PROPERTY MORPH_WARNED_TARGETS ${target})
endfunction()

# @brief Assert the warning set actually reached every apply_warnings() target.
#
# Call once from the top-level CMakeLists.txt, after every add_subdirectory().
# The failure this guards is *silent*, so naming every compiler id correctly is
# not enough on its own: "the flags did not arrive" has to be a configure-time
# failure. Reads COMPILE_OPTIONS back off
# each target rather than trusting that apply_warnings() did what it looks
# like it does.
function(morph_verify_warning_flags)
    get_property(_targets GLOBAL PROPERTY MORPH_WARNED_TARGETS)
    if(NOT _targets)
        # Nothing to check: a configure with tests and examples off builds only
        # the INTERFACE library, which carries no compile options of its own.
        return()
    endif()
    list(REMOVE_DUPLICATES _targets)
    if(NOT MORPH_WARNING_SENTINEL)
        return()  # unknown compiler; already reported above
    endif()
    foreach(_target IN LISTS _targets)
        get_target_property(_opts ${_target} COMPILE_OPTIONS)
        if(NOT _opts OR NOT "${MORPH_WARNING_SENTINEL}" IN_LIST _opts)
            message(FATAL_ERROR
                "morph: warnings: target '${_target}' went through apply_warnings() but "
                "its COMPILE_OPTIONS do not contain '${MORPH_WARNING_SENTINEL}'. The "
                "warning set is not reaching the compile line — see "
                "cmake/compiler_options.cmake.")
        endif()
    endforeach()
    list(LENGTH _targets _morph_target_count)
    message(STATUS
        "morph: warnings: '${MORPH_WARNING_SENTINEL}' verified on "
        "${_morph_target_count} target(s)")
endfunction()

# `-fno-sanitize-recover=undefined` is load-bearing, not tuning.
# UndefinedBehaviorSanitizer *recovers* by default: it prints the diagnostic
# and lets the program carry on to exit 0, so a job that judges a run by its
# exit status reports success over a build full of undefined behaviour.
# Measured: a TU constructing `Rational{INT64_MIN, DecimalPlaces{2}}` printed
# three `runtime error: negation of -9223372036854775808` lines on the
# `clang-ubsan` leg and exited 0 -- which is how a real defect survives a
# sanitizer job that is green throughout.
#
# It belongs here rather than in a per-job `UBSAN_OPTIONS=halt_on_error=1`
# because the asan arm is `-fsanitize=address,undefined` and so carries
# recovering UBSan too: one place, both legs, and no job can forget it.
# AddressSanitizer already halts on its own findings, so only the UB half
# needs saying. `tsan` carries no UB checks and is left alone.
#
# a gate removed on 2026-09-23 drives this function and asserts the
# behaviour end to end, so a flag that stops reaching the compile line is
# caught rather than assumed.
function(apply_sanitizers target mode)
    if(mode STREQUAL "asan")
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer ${MORPH_DEBUG_INFO_FLAG})
        target_link_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-sanitize-recover=undefined)
    elseif(mode STREQUAL "tsan")
        target_compile_options(${target} PRIVATE
            -fsanitize=thread -fno-omit-frame-pointer ${MORPH_DEBUG_INFO_FLAG})
        target_link_options(${target} PRIVATE
            -fsanitize=thread)
    elseif(mode STREQUAL "ubsan")
        target_compile_options(${target} PRIVATE
            -fsanitize=undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer ${MORPH_DEBUG_INFO_FLAG})
        target_link_options(${target} PRIVATE
            -fsanitize=undefined -fno-sanitize-recover=undefined)
    else()
        # No silent fall-through. Without this arm, -DAF_SANITIZER=msan,
        # =ASAN or a typo produces a *fully uninstrumented* build that configures,
        # compiles and runs the entire suite green -- a sanitizer job reporting
        # success having sanitized nothing, which is the failure mode this
        # repository has hit most often. A configure-time error is the only place
        # the mistake is still cheap: by build time every binary looks normal, and
        # scripts/check_sanitizer_instrumentation.sh is the only thing that would
        # notice, and only on the legs that run it.
        message(FATAL_ERROR
            "morph: apply_sanitizers(${target}): unknown sanitizer mode '${mode}'. "
            "AF_SANITIZER must be one of: asan, tsan, ubsan (lower case). An "
            "unrecognised value would otherwise leave this target uninstrumented "
            "while the job that asked for a sanitizer reported success.")
    endif()
endfunction()

# ── A coverage build does not share a compiler cache ─────────────────────────
#
# Set before cmake/CompileCache.cmake is included, so its option() -- which
# honours a normal variable of the same name under CMP0077 -- picks this up as
# the default. `NOT DEFINED` rather than an unconditional set: an explicit
# -DUSE_COMPILER_CACHE=ON is still honoured, because on a single-checkout CI
# runner the cache is safe and worth having, and the decision belongs to
# whoever knows whether their cache is shared.
#
# What goes wrong without this. A cache entry is keyed on content; the object
# it returns embeds absolute source paths, because nothing here passes
# -ffile-prefix-map / -fcoverage-prefix-map. So a hit served across two
# worktrees of this repository yields an object whose *coverage mapping* names
# the other worktree. Demonstrated directly by compiling one translation unit
# in worktree A through the launcher and then the byte-identical unit in
# worktree B: B's binary exports `SF:/.../wtA/lib.hpp`, and the same unit
# compiled with no launcher exports B's own path, which is what identifies the
# launcher rather than the compiler as the cause.
#
# The damage is not mis-attribution. scripts/coverage.sh filters by *relative*
# path, so a record rooted in another worktree matches no filter and is
# dropped: in the run that found this, 246 of 688 records were foreign and all
# eight of one rung's src/models/*.cpp appeared only under the foreign root,
# so that rung's entire codecov.yml src component was missing from the report while
# its tests ran and passed. llvm-cov additionally discards function records it
# cannot reconcile, because the same header arriving under two roots hashes two
# ways.
#
# The alternative fix, rejected with reasons. Adding -fcoverage-prefix-map so
# the recorded paths are worktree-independent does produce correct paths
# (measured: `SF:lib.hpp`), but it does not keep the cache hits it was supposed
# to buy -- the flag carries the absolute source root, so the launcher keys the
# two worktrees differently and misses anyway (measured: the mapped object
# built in a third worktree carries that worktree's own paths, i.e. it
# compiled locally). It also breaks the report it was meant to fix: with
# relative recorded paths, llvm-cov's positional source filters match nothing,
# and llvm-cov's behaviour when a filter matches nothing is to emit *every*
# file -- so coverage.sh would silently widen to include demos, `gui/` shells,
# fetched _deps and the test files it deliberately excludes. Correct paths at
# the cost of rewriting the filter mechanism whose silent shrinkage this issue
# is about was the worse trade.
#
# The same trade, on the same flag family, for __FILE__. `__FILE__`
# is expanded at compile time and baked into the object, Catch2 records it per
# TEST_CASE, and a cache hit served across worktrees therefore reports failures
# against a directory that may hold a different revision of the file or no
# longer exist at all. Not reachable in CI -- one checkout per runner -- but a
# real hazard in the several-worktrees-one-daemon configuration this repository
# is developed in. -ffile-prefix-map (or -fmacro-prefix-map for __FILE__ alone)
# is the obvious remedy and it is NOT applied here, for the measured reason
# above rather than an assumed one. Two directories holding byte-identical
# sources, compiled through `pace-cc clang++` with PACE_SOURCE_DIR set
# to each in turn, second compile is the measurement:
#
#   no flag                         wtA MISS, wtB HIT   <- the cache works
#                                   wtB's object bakes in ".../wtA/src/tu.cpp"
#   -ffile-prefix-map=<root>=.      wtA MISS, wtB MISS  <- the cache is gone
#                                   wtB's object bakes in "src/tu.cpp"
#
# Two distinct keys for identical sources (fc776d3b… vs d43ea282…), because the
# flag carries the absolute source root and pace-cc's path canonicalisation
# does not normalise an arbitrary command-line argument the way it normalises
# the source operand. Reproduced twice. So the flag fixes the paths by
# destroying the cross-worktree hit rate that is the whole reason
# cmake/CompileCache.cmake prefers pace-cc over ccache here -- a worse
# trade than the defect. Treat an absolute path in a multi-lane test failure as
# untrusted instead; CONTRIBUTING.md's "Quality gates" says how.
#
# scripts/check_coverage_roots.sh is the second half of this, and is not
# redundant with it: the default above is overridable, and the failure is a
# silence that no exit code reports.
if(AF_COVERAGE)
    if(DEFINED CMAKE_CXX_COMPILER_LAUNCHER OR DEFINED CMAKE_C_COMPILER_LAUNCHER)
        # cmake/CompileCache.cmake returns early when a launcher is already set,
        # so USE_COMPILER_CACHE decides nothing on this path and setting it here
        # would print "cache disabled" over a build that is still caching. CI's
        # linux-coverage job takes exactly this route: it passes
        # -DCMAKE_C[XX]_COMPILER_LAUNCHER=sccache on its configure line. That is
        # safe there -- one checkout, so there is no second worktree for a path
        # to come from -- and it is the caller's decision either way, so this
        # says what is true rather than overriding it.
        message(STATUS
            "morph: coverage: a compiler launcher is set externally "
            "(CXX='${CMAKE_CXX_COMPILER_LAUNCHER}'), so this build caches "
            "regardless of USE_COMPILER_CACHE. Safe on a single checkout; on a "
            "machine with several worktrees of this repository a cache hit can "
            "carry another worktree's source paths into the coverage mapping, "
            "which scripts/check_coverage_roots.sh will catch.")
    elseif(NOT DEFINED USE_COMPILER_CACHE)
        set(USE_COMPILER_CACHE OFF)
        message(STATUS
            "morph: coverage: compiler cache disabled by default -- a shared cache "
            "can serve objects built in another worktree, whose absolute source "
            "paths then match none of scripts/coverage.sh's filters. "
            "Pass -DUSE_COMPILER_CACHE=ON to override where the cache is known "
            "not to be shared across checkouts.")
    elseif(USE_COMPILER_CACHE)
        # DEFINED is true for a value the *previous* configure left in the cache,
        # not only for one someone passed. A tree first configured without
        # AF_COVERAGE carries USE_COMPILER_CACHE:BOOL=ON from CompileCache.cmake's
        # own option(), so reconfiguring it with -DAF_COVERAGE=ON would take the
        # default above and skip it -- silently, which is the failure mode this
        # block exists to prevent. It cannot be distinguished from a deliberate
        # -DUSE_COMPILER_CACHE=ON, so it is not overridden; it is said out loud,
        # and scripts/check_coverage_roots.sh is what turns it into an error if
        # the cache did in fact lend this build another worktree's paths.
        message(WARNING
            "morph: coverage: USE_COMPILER_CACHE is ON for a coverage build. If it "
            "is shared across checkouts it can serve objects compiled in another "
            "worktree, whose absolute source paths match none of "
            "scripts/coverage.sh's filters and are dropped from the report. "
            "This is expected on a single-checkout CI runner; on a "
            "developer machine with several worktrees, reconfigure with "
            "-DUSE_COMPILER_CACHE=OFF, or delete this build tree so the coverage "
            "default applies.")
    endif()
endif()

# @brief Instrument a target for llvm-cov coverage; `TEST` also registers it
#        as a binary scripts/coverage.sh must map profile data through.
#
# Instrumentation alone is not enough to be counted. llvm-cov resolves the
# counters in a .profraw through a *binary*'s coverage mapping, so a test
# executable that is instrumented, runs, and writes profile data still
# contributes nothing unless that same executable is handed to llvm-cov --
# positionally or via -object. scripts/coverage.sh used to name those binaries
# by hand, and four of them were never added: morph_net_tests wrote profile
# data that was merged and then dropped on the floor, and morph_qt_tests,
# morph_offline_sqlite_tests and morph_net_qt_interop_tests were not even
# instrumented, so include/morph/net contributed zero files to the uploaded
# report while eight test files drove it.
#
# A hand-maintained list in scripts/coverage.sh has rotted three times this way
# -- rungs never added, a rung list drifting behind examples/rungs.txt, and this
# one -- and each time the repair was to delete the copy and derive the list
# instead. This is that fix for the
# test-executable list: the build system already knows which binaries it
# instrumented, so it writes them out (see
# morph_write_coverage_object_manifest below) and coverage.sh reads them. A
# binary registered here cannot be forgotten by a script in another directory.
#
# Not every apply_coverage() target belongs on that list. The function is also
# called on libraries (ladder_<rung>_lib), on GUI shells (ladder_<rung>_gui,
# morph_ladder_app) and on demos (morph_example, morph_forms_demo). Handing
# llvm-cov a demo binary would add the template instantiations only that demo
# has and score them as uncovered, moving the number for a reason unrelated to
# what any test checks -- so registration is not simply "everything
# instrumented".
#
# The classifier is the repository's own naming convention, which every test
# executable already follows: an EXECUTABLE whose name ends in `_tests`
# (morph_core_tests, morph_ui_table_tests, morph_net_tests, morph_qt_tests, morph_offline_sqlite_tests,
# morph_net_qt_interop_tests, ladder_common_tests, ladder_<rung>_tests) is a
# test binary. Deriving it from the name rather than from a per-call flag is
# the same move: a new test executable is registered by
# being named like one, with nothing to remember and nothing to forget.
#
# `TEST` forces registration for a binary the convention cannot reach, and the
# case it exists for is the one the convention is structurally blind to: a
# process a test *spawns*. tests/qt's qt_test_server and qt_test_client are the
# far end of the process-separation tests, so the include/morph/qt code
# exercised across that OS boundary lives only in their coverage mapping -- and
# they are named for their role rather than as suites, because that is what
# they are.
#
# The convention is not left to trust: scripts/check_coverage_objects.sh
# cross-checks the manifest against the binaries ctest actually runs and fails
# when one of them is unprofiled and unexplained. What it cannot check is the
# spawned kind, which appears in no ctest command -- so `TEST` is exactly the
# obligation that gate cannot enforce, and is documented at both ends.
function(apply_coverage target)
    cmake_parse_arguments(PARSE_ARGV 1 _morph_cov "TEST" "" "")
    if(_morph_cov_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR
            "apply_coverage(${target}): unexpected argument(s) "
            "'${_morph_cov_UNPARSED_ARGUMENTS}'. The only option is TEST.")
    endif()

    # -fcoverage-mcdc is deliberately absent, and this is the record of that
    # decision.
    #
    # It works. Measured on clang 22.1.8 against tests/test_bridge_local.cpp,
    # compiled with this exact flag set plus -fcoverage-mcdc: the compile takes
    # 17.3s against 16.4s (+5.5%), the object grows from 15,064,616 to
    # 15,324,288 bytes (+1.7%), and clang emits **no diagnostics at all** --
    # in particular none of the "maximum number of conditions" warnings that
    # LLVM's implementation issues for a decision with too many conditions, so
    # morph's decisions all fit the cap on this compiler. `llvm-cov report
    # --show-mcdc-summary` then prints an MC/DC Conditions column.
    #
    # It is not adopted yet, for two reasons that are about sequence rather
    # than cost.
    #
    # First, MC/DC has nowhere to go. llvm-cov's LCOV export carries no MC/DC
    # records -- only its report and JSON output do -- and Codecov has no MC/DC
    # concept, so the number cannot ride the upload path this repository
    # already has. It would need a second gate of its own, reading the JSON.
    #
    # Second, and the real reason: MC/DC is strictly stronger than branch
    # coverage, and branch coverage is not yet at its ceiling. There are 179
    # lines in include/morph where a decision has been evaluated and only ever
    # come out one way (scripts/check_branch_coverage.py prints them per file).
    # Every one of those is an MC/DC failure too, so turning MC/DC on today
    # would produce a large number that says exactly what the branch number
    # already says, in a form nobody can act on independently. The order that
    # buys something is: dispose of the partial branches first, then measure
    # MC/DC against what is left.
    #
    # The flag is available on the pin: CI pins clang 22 and this was measured
    # on clang 22.1.8, and -fcoverage-mcdc landed in LLVM 18. So adopting it is
    # a question of the two reasons above, not of toolchain availability.
    # `-fprofile-update=atomic` is not a tuning knob here -- without it the
    # branch numbers this build produces over multithreaded code are wrong,
    # and wrong in the direction that reports coverage nobody has.
    #
    # llvm-cov does not count the second operand of a short-circuit `||`
    # directly. It *derives* that arm by subtracting one counter from another,
    # and clang's default profile counters are plain non-atomic increments. Two
    # threads executing the same line therefore lose updates, the subtraction
    # goes negative, and the u64 it lands in wraps: a disjunct nothing ever
    # took prints as taken, with a nonsense count. That is not a hypothesis --
    # a 12-thread probe over `if (flag.load() || !alwaysTrue())` reported
    # `Branch True: 18.4E` for the never-taken arm in 8 runs out of 8, while
    # the same binary single-threaded, and the same 12 threads built with this
    # flag, reported `True: 0` in 3 runs out of 3 each.
    #
    # It cost morph a real disposition: `socket_server.hpp:224`'s allowlist
    # entry was deleted on 2026-09-23 because one `clang-coverage` run saw its
    # `!socket.valid()` disjunct "taken" (CI job 107031243709), while the four
    # neighbouring runs of the same code -- and every local run since -- report
    # it untaken.
    #
    # The cost is wall clock on the coverage leg only; no other preset is
    # instrumented. It is real but it is not pinned down: `ctest --preset
    # clang-coverage` over the same 2953 tests measured 270.21s without the
    # flag, and 361.72s then 279.18s with it, on this machine. So the honest
    # statement is "between a few percent and a third, and the run-to-run
    # spread on an unquiet box is wider than one pair of runs can separate" --
    # not the 34% the first comparison alone would have claimed. Three runs are
    # not a distribution; if this number starts mattering, take it from
    # `linux-coverage`'s own history rather than from here.
    #
    # What is not ambiguous is the effect: the first atomic run moved
    # `socket_server.hpp` from 11 partial lines to 12. The non-atomic build was
    # reporting an arm as covered that nothing takes, which is the direction
    # that matters.
    target_compile_options(${target} PRIVATE
        -fprofile-instr-generate -fcoverage-mapping -fprofile-update=atomic ${MORPH_DEBUG_INFO_FLAG} -O0)
    target_link_options(${target} PRIVATE
        -fprofile-instr-generate)

    get_target_property(_morph_cov_type ${target} TYPE)
    if(_morph_cov_TEST AND NOT _morph_cov_type STREQUAL "EXECUTABLE")
        message(FATAL_ERROR
            "apply_coverage(${target} TEST): TEST names a binary llvm-cov is "
            "handed as -object, so it is only meaningful for an executable; "
            "'${target}' is a ${_morph_cov_type}.")
    endif()

    if(_morph_cov_TEST OR (_morph_cov_type STREQUAL "EXECUTABLE"
                           AND "${target}" MATCHES "_tests$"))
        # $<TARGET_FILE:> rather than a composed path: the manifest is written
        # at generate time, when the real output name (and any multi-config
        # subdirectory) is known, so nothing here has to reproduce CMake's
        # naming rules the way the hand-written list in coverage.sh did.
        set_property(GLOBAL APPEND PROPERTY MORPH_COVERAGE_TEST_OBJECTS
                     "$<TARGET_FILE:${target}>")
    endif()
endfunction()

# @brief Write the list of coverage-instrumented test binaries for coverage.sh.
#
# Deferred to the end of the top-level directory (see the cmake_language(DEFER)
# at the bottom of this file) so it runs after every add_subdirectory() has had
# its chance to call apply_coverage(... TEST) -- the same "must see every
# target" requirement morph_verify_warning_flags() has, solved without needing
# a call site in CMakeLists.txt.
#
# A non-coverage configure writes nothing: it instruments nothing, so there is
# no manifest to write. A coverage configure always writes the file, even when
# the list is empty -- `file(GENERATE)` is what makes the previous configure's
# manifest go away, and a build tree reconfigured from "tests on" to "tests
# off" must not be left holding a stale list of binaries that happen to still
# exist on disk. An AF_COVERAGE build that *does* build the test suite and
# still registered nothing is a configuration error rather than an empty
# report, because an object list with nothing in it is exactly the
# silently-shrinking figure this manifest exists to prevent.
function(morph_write_coverage_object_manifest)
    if(NOT AF_COVERAGE)
        return()
    endif()
    get_property(_morph_cov_objects GLOBAL PROPERTY MORPH_COVERAGE_TEST_OBJECTS)
    if(NOT _morph_cov_objects AND TARGET morph_core_tests)
        message(FATAL_ERROR
            "morph: coverage: AF_COVERAGE is ON and the test suite is being "
            "built, but no target was registered as a coverage object. "
            "scripts/coverage.sh would then have no binary to map profile "
            "data through and would report coverage over nothing. "
            "A test executable registers itself by being named <name>_tests, "
            "or explicitly with apply_coverage(<target> TEST).")
    endif()
    list(REMOVE_DUPLICATES _morph_cov_objects)
    list(JOIN _morph_cov_objects "\n" _morph_cov_content)

    # $<CONFIG> in the output name under a multi-config generator, and not
    # otherwise. The content is a join of $<TARGET_FILE:> expressions, which
    # resolve per configuration; CMake refuses to write one file from
    # content that differs between configurations and fails the *generate*
    # step outright --
    #
    #     Evaluation file to be written multiple times with different content
    #     CMake Generate step failed.  Build files cannot be regenerated correctly.
    #
    # -- so `cmake -G "Ninja Multi-Config" -DAF_COVERAGE=ON` would not
    # configure at all, which is a much worse failure than the coverage
    # report this file exists for. scripts/coverage.sh reads the plain name
    # because the clang-coverage preset is single-config Ninja; a
    # multi-config coverage build gets one manifest per configuration and
    # would need the script taught which one, but it configures rather than
    # dying, which is the point.
    get_property(_morph_cov_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(_morph_cov_multi_config)
        set(_morph_cov_manifest "${CMAKE_BINARY_DIR}/coverage_objects-$<CONFIG>.txt")
    else()
        set(_morph_cov_manifest "${CMAKE_BINARY_DIR}/coverage_objects.txt")
    endif()
    file(GENERATE OUTPUT "${_morph_cov_manifest}" CONTENT "${_morph_cov_content}\n")
    list(LENGTH _morph_cov_objects _morph_cov_count)
    cmake_path(RELATIVE_PATH _morph_cov_manifest
               BASE_DIRECTORY "${CMAKE_BINARY_DIR}"
               OUTPUT_VARIABLE _morph_cov_manifest_name)
    message(STATUS
        "morph: coverage: ${_morph_cov_count} test binary/binaries will be "
        "profiled (${_morph_cov_manifest_name})")
endfunction()

function(apply_bigobj target)
    # Demo/example/test binaries that instantiate schema, rule, or form
    # templates over many action types push their .obj's COFF section count
    # past the 32-bit SN_LOFF format's limit under MSVC Debug (no /Og
    # folding, full /Zi debug info), aborting with C1128 ("number of
    # sections exceeded object file format limit"). Several unrelated
    # targets have hit this independently as they grew (morph_forms_demo,
    # lab_forms_demo_module, the morph_*_tests unit suites) -- call this on any target built
    # from demo/example/ladder sources instead of waiting for it to recur.
    # /bigobj switches to the extended section-count format; harmless on
    # Release and on other compilers.
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/bigobj>
    )
endfunction()

function(apply_fuzzer target)
    # tests/fuzz/*: libFuzzer harnesses over morph::wire::decode and
    # RemoteServer::dispatchMessage. Only meaningful on Clang (libFuzzer ships
    # with the Clang runtime via -fsanitize=fuzzer). Combined with
    # AddressSanitizer so a fuzzer-found crash is also a memory-safety finding.
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer,address -fno-omit-frame-pointer ${MORPH_DEBUG_INFO_FLAG} -O1)
    target_link_options(${target} PRIVATE -fsanitize=fuzzer,address)
endfunction()

# Registered here rather than called from CMakeLists.txt so the manifest and the
# function that fills it stay in one file: a writer that has to be invoked by
# hand from another directory is the same coupling that lets the object list
# shrink unnoticed.
# DEFER on this directory runs the call after every add_subdirectory() of the
# scope that included this file completes. Deferred calls run in the order they
# were registered, and this one is registered early, so other deferred calls
# that make test targets (a rung's screen tests, which wait for
# examples/common) would run after it and be left out. The first deferred call
# therefore defers the write once more, which queues it behind every call
# registered during configure: it runs when the last apply_coverage() has.
function(_morph_defer_coverage_manifest)
    cmake_language(DEFER DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" CALL morph_write_coverage_object_manifest)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
               CALL _morph_defer_coverage_manifest)
