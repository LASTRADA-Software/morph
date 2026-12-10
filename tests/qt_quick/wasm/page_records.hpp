// SPDX-License-Identifier: Apache-2.0
//
// What the benchmark pages share: where their records go and the time to the first frame.
//
// A page cannot write a file, so its records go to the console, one JSON object per line (the harness's `-` sink,
// docs/spec/benchmarks.md, "WebAssembly"). scripts/bench/wasm_run.py reads them from there.

#pragma once

#include <emscripten/emscripten.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <utility>

#include "bench/bench_harness.hpp"

namespace wasm_page {

inline constexpr char const* kSuite = "qt-quick-wasm";

/// Points the harness at the console. Call before the first record is written.
inline void useConsoleSink() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe) -- single-threaded WebAssembly build, called once at start-up
    setenv("MORPH_BENCH_OUT", "-", 1);
}

/// Runs @p body and turns an exception that escapes it into a line starting `failed:`, the line the driver reads as a
/// page's failure; the browser shows an escaped C++ exception only as a pointer.
/// @param body The page's main.
/// @return The body's result, or 1 after an exception.
template <typename Body>
int guarded(Body&& body) {
    try {
        return std::forward<Body>(body)();
    } catch (std::exception const& error) {
        std::puts((std::string{"failed: exception: "} + error.what()).c_str());
        static_cast<void>(std::fflush(stdout));
        return 1;
    }
}

/// Milliseconds since the browser began navigating to the page.
inline double sinceNavigation() { return emscripten_get_now(); }

/// Records the time from navigation start, which includes fetching, compiling and instantiating the module, and
/// the time from `main`, to the first frame the page's window swapped.
/// @param page The page's name, the case of both records.
/// @param mainAt The value of sinceNavigation() when `main` began.
inline void recordFirstFrame(std::string const& page, double mainAt) {
    double const now = sinceNavigation();
    morph::bench::Case bench{kSuite, "first frame: " + page};
    bench.time("since_navigation", {now});
    bench.time("since_main", {now - mainAt});
}

}  // namespace wasm_page
