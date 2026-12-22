# Building and installing morph

## Requirements

- **A C++23 compiler and standard library.** morph is developed against recent
  Clang and GCC on Linux and MSVC/clang-cl on Windows. The default logger uses
  `std::println`, so the standard library must be C++23 as well.
- **CMake and Ninja.** `CMakePresets.json` carries the supported configurations.
- **[Glaze](https://github.com/stephenberry/glaze) 7.4** for JSON reflection,
  found with `find_package` (for example from the `vcpkg.json` manifest) or
  fetched through CPM.
- **[core-cpp](https://github.com/contour-terminal/core-cpp) 0.22**, fetched
  through CPM. morph's timers run on its event loop, coroutines build on its
  `Task<T>`, and `morph::net` takes its base64 and wakeup primitive from it.
  `morph::morph` is a static library by default, or a shared one with
  `MORPH_BUILD_SHARED=ON` (templates and the macro-sensitive core
  headers stay in headers), and `core::base`, `core::net` and
  `core::platform` are static libraries too, so a project that links
  `morph::morph` builds them too.
- **Optional:** Qt 6 (WebSocket transport, Qt Quick frontend), libunicode
  (terminal frontend, fetched if not installed), SQLite3 (durable offline
  queue), and the dependencies of individual examples.

Fetched dependencies are cached in CPM's source cache, `.cache/cpm` by default
(`CPM_SOURCE_CACHE` overrides it), so a second configure clones nothing.

## Building the tests

On Linux the presets fetch what they need; no package manager is required:

```sh
cmake --preset clang-release
cmake --build build/clang-release --target morph_core_tests morph_runtime_tests morph_forms_tests morph_ui_document_tests morph_ui_shell_tests morph_ui_table_tests
./build/clang-release/tests/morph_core_tests
```

`gcc-release`, `clang-debug` and the sanitizer presets (`clang-asan`,
`clang-tsan`, `clang-ubsan`) work the same way. `linux-everything` turns every
optional feature on. The Windows presets (`cl-*`, `clangcl-*`) use vcpkg and
need `VCPKG_ROOT` set.

## CMake options

| Option | Default | What it builds |
|---|---|---|
| `MORPH_BUILD_TESTS` | `ON` | The unit tests |
| `MORPH_BUILD_UNIT_TESTS` | `ON` | With `MORPH_BUILD_TESTS`, the library's own suites in `tests/` (`morph_core_tests`, `morph_runtime_tests`, `morph_forms_tests`, `morph_ui_document_tests`, `morph_ui_shell_tests`, `morph_ui_table_tests`, `morph_table_tests`, the compile checks); a job running only the ladder or a frontend suite turns it off |
| `MORPH_BUILD_SHARED` | `OFF` | Build `morph::morph` as a shared library. Every symbol is hidden unless `MORPH_API` marks it, on every platform; see below |
| `MORPH_BUILD_EXAMPLES` | `ON` | The dependency-free examples (forms, concepts, gallery); the generic client when a frontend is on |
| `MORPH_BUILD_CLIENT` | `ON` | `morph::client`, the generic client's source and shell |
| `MORPH_BUILD_QT` | `OFF` | The Qt 6 WebSocket transport and executor |
| `MORPH_BUILD_QT_QUICK` | `OFF` | The Qt Quick frontend (needs `MORPH_BUILD_QT`, Qt 6.5+) |
| `MORPH_BUILD_TUI` | `OFF` | The terminal frontend |
| `MORPH_BUILD_NET` | `OFF` | `morph::net`, the raw-socket WebSocket transport (POSIX only) |
| `MORPH_BUILD_OFFLINE_SQLITE` | `OFF` | The SQLite-backed durable offline queue |
| `MORPH_BUILD_LADDER` | `OFF` | The application ladder; `MORPH_LADDER_RUNGS` picks the rungs |
| `MORPH_BUILD_HMAC_EXAMPLES` | `OFF` | The libsodium/OpenSSL HMAC adapter examples |
| `MORPH_BUILD_FUZZERS` | `OFF` | libFuzzer harnesses (Clang only) |
| `MORPH_BUILD_LOAD_TESTS` | `OFF` | Soak and throughput/latency benchmarks |
| `MORPH_BUILD_BENCHMARKS` | `OFF` | The benchmark suite in `tests/bench`; see [`spec/benchmarks.md`](spec/benchmarks.md) |
| `MORPH_BUILD_DOCUMENTATION` | `OFF` | The Doxygen reference (`--target doc`) |
| `MORPH_ENABLE_TRACY` | `OFF` | Tracy profiler zones on morph's hot paths; `MORPH_TRACY_ON_DEMAND` (`ON`) records only while a profiler is connected |
| `MORPH_ENABLE_STRICT_COMPILATION` | `ON` | Warnings as errors, with extra diagnostics |
| `MORPH_BUILD_CLANG_TIDY` | `OFF` | clang-tidy during the build, warnings as errors |
| `MORPH_ENABLE_DICTATION` | `ON` when found | With `MORPH_BUILD_QT`, the chat's dictation recorder; needs Qt Multimedia 6.2+, and is off for WebAssembly |
| `MORPH_DEBUG_INFO` | `full` | Debug information: `full`, or `lines` for line tables only; the environment variable of the same name sets the default |
| `MORPH_LINK_JOBS` | `2` | Links Ninja runs at once; `0` removes the limit |
| `MORPH_WASM_EXCEPTIONS` | `js` | Exception handling of a WebAssembly build: `js` or `wasm` |
| `MORPH_INSTALL` | top-level project | Install and export rules |

Three options change what the library itself compiles, for deployments that need
them:

- **`MORPH_CLIENT_ONLY`** (`OFF`) suppresses the registrars that construct and
  run models, so a pure remote client need not link the models' implementations.
  Never enable it in a process that hosts models: it would register nothing, and
  every call would fail at run time with "unknown model type". See
  [`spec/core/registry.md`](spec/core/registry.md), "`MORPH_CLIENT_ONLY`".
- **`MORPH_REQUIRE_VETTED_HMAC`** (`OFF`) removes the default reference HMAC from
  the token signer and verifier, so every call site must pass a vetted MAC
  function. See [`spec/security.md`](spec/security.md).
- **`MORPH_ENABLE_OBSERVABILITY`** (`ON`) builds the metric and trace seams.
  `OFF` compiles them out of the dispatch path (the clock reads and in-flight
  counter a local call keeps for its metrics included) and makes installing a
  sink (`setMetricSink`, `setTraceSink`, `ScopedObserveOverride`) a compile
  error. See [`spec/core/observability.md`](spec/core/observability.md),
  "Compile-time switch".

## Using morph in your own project

### Install it, then `find_package` (supported)

```sh
cmake -S . -B build-min -G Ninja -DMORPH_BUILD_TESTS=OFF -DMORPH_BUILD_EXAMPLES=OFF
cmake --build build-min
cmake --install build-min --prefix /your/prefix
```

```cmake
find_package(morph CONFIG REQUIRED)
target_link_libraries(your_app PRIVATE morph::morph)
```

Put the prefix on `CMAKE_PREFIX_PATH`. `morph::morph` carries the include path,
Glaze, core-cpp, Threads and morph's compile definitions. Glaze and core-cpp are
installed alongside morph when the build fetched them, and `morphConfig.cmake`
finds them with `find_dependency`, so a missing dependency fails at
`find_package` rather than at compile time. The build step must run before the
install because core-cpp's static libraries are part of it.

Optional components install only when their build option was on, and are
requested by name:

```cmake
find_package(morph CONFIG REQUIRED COMPONENTS net offline_sqlite)
target_link_libraries(your_app PRIVATE morph::net morph::offline_sqlite)
```

| Component | Build option | Notes |
|---|---|---|
| `net` | `MORPH_BUILD_NET` | POSIX only |
| `tui` | `MORPH_BUILD_TUI` | Installed only when libunicode was found rather than fetched |
| `offline_sqlite` | `MORPH_BUILD_OFFLINE_SQLITE` | |
| `qt` | `MORPH_BUILD_QT` | |
| `qt_quick` | `MORPH_BUILD_QT_QUICK` | Needs `qt` |

Asking for a component that was not installed fails at `find_package` and names
it. An install that carries `tui` needs libunicode findable by every consumer,
even one that does not ask for `tui`, because the core-cpp package installed
with it was built with its TUI: put libunicode's prefix on `CMAKE_PREFIX_PATH`
next to morph's.

### Vendor the repository

`add_subdirectory(morph)` or `FetchContent` gives you the same `morph::morph`
target. `MORPH_INSTALL` defaults to `PROJECT_IS_TOP_LEVEL`, so a vendored morph
adds nothing to your project's install.

### Building morph as a shared library

`-DMORPH_BUILD_SHARED=ON` builds `morph::morph` as a shared library (`libmorph.so`, `morph.dll`). The library is
compiled with hidden symbol visibility, so what a consumer can call is exactly what `MORPH_API`
(`<morph/export.hpp>`) marks, on Linux and Windows alike. The process-wide state that header code reaches through a
function (the registries, the logger, the thread-local dispatch slots) is defined in the library, so the library and
the executable share one copy. core-cpp is built shared too (`CORE_CPP_BUILD_SHARED`), for the same reason: it keeps
process and thread state of its own, such as the current executor. A configure that finds an installed static core-cpp
stops and says so. On Windows every executable, `morph.dll` and core-cpp's DLLs go to `<build>/bin`, because Windows loads a DLL only from beside the
executable. `find_package(morph CONFIG)` works in both modes; an installed shared `morph` is found with its
`libmorph.so` or `morph.dll`.

### A bare include path (not supported)

`-I<repo>/include` is not enough: morph::morph is a compiled static library, and
a bare include path neither links it nor supplies what the target carries: the
generated `morph/export.hpp`, Glaze at the pinned version, core-cpp and its
static libraries, a C++23 standard library, the thread library, and each
optional subsystem's own dependencies. Link `morph::morph`, through
`find_package` or `add_subdirectory`.

## API reference

```sh
cmake -S . -B build-doc -G Ninja -DMORPH_BUILD_DOCUMENTATION=ON \
      -DMORPH_BUILD_TESTS=OFF -DMORPH_BUILD_EXAMPLES=OFF
cmake --build build-doc --target doc
```

Doxygen runs with warnings as errors: every public symbol carries complete
`@param`/`@tparam`/`@return` documentation.
