// SPDX-License-Identifier: Apache-2.0
//
// Retired instructions over a region of a benchmark, from whichever source the process can read.
//
//   perf       the hardware counter (`bench_instruction_counter.hpp`). Needs `perf_event_open`, which a hosted CI
//              runner and most containers refuse. Counts what the CPU retires, so it moves a little with the
//              kernel, the libc and the CPU's microcode.
//   callgrind  Valgrind's guest-instruction count, read when the process runs under
//              `valgrind --tool=callgrind --instr-atstart=no` and `MORPH_BENCH_CALLGRIND_OUT` names the output file
//              pattern the tool was given. The region is bracketed by client requests, so only it is instrumented
//              and attributed. The count is a property of the binary and its inputs, not of the machine, so a
//              hosted runner reproduces it.
//
// The two sources count different things and are never compared with each other: a record carries the source as
// the `counter` parameter, which makes it a series of its own. A benchmark that wants the figures reduces its
// repetitions with `instructionsOnly()`, which is true under Valgrind and when `MORPH_BENCH_INSTRUCTIONS_ONLY` is set,
// because a wall time or an allocation census taken under an instrumenting VM measures the VM.
//
// Valgrind serialises threads, so a region that spins or waits on another thread's progress does not count the same
// instructions twice; only single-threaded regions are measured through it.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>

#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_counter.hpp"

#if defined(__linux__) && __has_include(<valgrind/callgrind.h>)
#include <unistd.h>
#include <valgrind/callgrind.h>

#include <format>
#include <fstream>
#include <sstream>
#define MORPH_BENCH_HAVE_CALLGRIND 1  // NOLINT(cppcoreguidelines-macro-usage): tested by #if
#else
#define MORPH_BENCH_HAVE_CALLGRIND 0  // NOLINT(cppcoreguidelines-macro-usage): tested by #if
#endif

namespace morph::bench {

/// Where a count came from.
enum class InstructionSource : std::uint8_t { Perf, Callgrind };

/// @param source A source.
/// @return The value of the `counter` parameter a record from @p source carries.
[[nodiscard]] constexpr std::string_view sourceName(InstructionSource source) {
    return source == InstructionSource::Perf ? "perf" : "callgrind";
}

/// @return Whether this process runs under Valgrind.
[[nodiscard]] inline bool underValgrind() {
#if MORPH_BENCH_HAVE_CALLGRIND
    return RUNNING_ON_VALGRIND != 0;
#else
    return false;
#endif
}

/// @return Whether the benchmark should measure instructions only, with the repetitions an instrumented run can
///         afford, and leave out the wall times and the allocation censuses.
[[nodiscard]] inline bool instructionsOnly() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any benchmark thread exists.
    auto const* flag = std::getenv("MORPH_BENCH_INSTRUCTIONS_ONLY");
    return underValgrind() || (flag != nullptr && *flag != '\0' && *flag != '0');
}

/// Counts the instructions of one region at a time.
class InstructionMeter {
public:
    /// Opens the source this process can read: Valgrind's when it runs under it, the hardware counter otherwise.
    /// @param why Set to the reason when no source is available.
    /// @return The meter, or nothing.
    static std::optional<InstructionMeter> open(std::string& why) {
        if (underValgrind()) {
#if MORPH_BENCH_HAVE_CALLGRIND
            // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any benchmark thread exists.
            auto const* pattern = std::getenv("MORPH_BENCH_CALLGRIND_OUT");
            if (pattern == nullptr || *pattern == '\0') {
                why = "running under Valgrind, but MORPH_BENCH_CALLGRIND_OUT does not name the callgrind output";
                return std::nullopt;
            }
            return InstructionMeter{std::string{pattern}};
#endif
        }
        auto counter = InstructionCounter::open(why);
        if (!counter) {
            return std::nullopt;
        }
        return InstructionMeter{std::move(*counter)};
    }

    InstructionMeter(InstructionMeter&&) = default;
    InstructionMeter& operator=(InstructionMeter&&) = delete;
    InstructionMeter(InstructionMeter const&) = delete;
    InstructionMeter& operator=(InstructionMeter const&) = delete;
    ~InstructionMeter() = default;

    /// @return Where this meter's counts come from.
    [[nodiscard]] InstructionSource source() const {
        return _perf ? InstructionSource::Perf : InstructionSource::Callgrind;
    }

    /// Begins a region. The caller's executors must exist only after the meter was opened (see
    /// `InstructionCounter`).
    void start() const {
        if (_perf) {
            _perf->start();
            return;
        }
#if MORPH_BENCH_HAVE_CALLGRIND
        CALLGRIND_START_INSTRUMENTATION;
        CALLGRIND_ZERO_STATS;
#endif
    }

    /// Ends the region.
    /// @return The instructions retired since `start()`, or nothing when Valgrind's output could not be read.
    [[nodiscard]] std::optional<std::uint64_t> stop() {
        if (_perf) {
            return _perf->stop();
        }
#if MORPH_BENCH_HAVE_CALLGRIND
        auto const dump = ++dumps();
        auto const label = std::to_string(dump);
        CALLGRIND_DUMP_STATS_AT(label.c_str());
        CALLGRIND_STOP_INSTRUMENTATION;
        return readDump(dump);
#else
        return std::nullopt;
#endif
    }

private:
    explicit InstructionMeter(InstructionCounter perf) : _perf{std::move(perf)} {}
    explicit InstructionMeter(std::string pattern) : _pattern{std::move(pattern)} {}

#if MORPH_BENCH_HAVE_CALLGRIND
    // Dumps made by this process, over every meter: the tool numbers them in one sequence.
    static int& dumps() {
        static int count = 0;
        return count;
    }

    // The tool names the n-th dump of a process `<out-file>.<n>`, with `%p` in the out-file replaced by the pid.
    [[nodiscard]] std::optional<std::uint64_t> readDump(int dump) const {
        std::string path = _pattern;
        if (auto const at = path.find("%p"); at != std::string::npos) {
            path.replace(at, 2, std::to_string(::getpid()));
        }
        path += std::format(".{}", dump);
        std::ifstream in{path};
        std::string line;
        std::optional<std::uint64_t> total;
        while (std::getline(in, line)) {
            if (line.starts_with("totals:")) {
                total = std::stoull(line.substr(7));
            }
        }
        in.close();
        static_cast<void>(std::remove(path.c_str()));
        return total;
    }
#endif

    std::optional<InstructionCounter> _perf;
    std::string _pattern;
};

/// The relative band within which a change of an instruction count is not a regression, per source. The defaults
/// cover the single-threaded regions that reproduce to the instruction under Valgrind and to a fraction of a percent
/// on the hardware; a region whose figure moves more between runs of one binary (a thread pool's wake-ups, the
/// alignment of a heap block a string routine copies from) names the band its measured spread needs.
struct InstructionTolerance {
    double perf = 0.02;
    double callgrind = 0.005;
};

/// The tolerance of a region whose figure reproduces.
inline constexpr InstructionTolerance kDefaultInstructionTolerance{};

/// What a region cost and which counter said so.
struct InstructionResult {
    double perOperation = 0.0;
    InstructionSource source = InstructionSource::Perf;
    double tolerance = 0.0;
};

/// Counts @p run once, over state @p prepare built, and records the instructions per operation as @p metric. One
/// uncounted pass over fresh state comes first, so lazy initialisation and first-touch work are not in the figure.
///
/// A region that frees and allocates blocks too large for the allocator's per-thread cache costs more on some passes:
/// the heap that building the state left behind decides whether every free merges with its neighbours. Such a region
/// asks for several @p passes, each over fresh state, and the lowest is its figure. Work added to the region is in
/// every pass, so it raises the lowest too.
/// @param bench The case the record belongs to.
/// @param metric Metric name, "instructions per ...".
/// @param ops How many operations one call of @p run performs.
/// @param tolerance The band to record, per source.
/// @param prepare Builds what @p run works on and returns it; it is not counted.
/// @param run The region, called with the state @p prepare returned.
/// @param passes How many counted passes the lowest is taken from, at least 1.
/// @return The figure that was recorded; nothing when no counter could be read here.
template <typename Prepare, typename Run>
std::optional<InstructionResult> recordInstructions(Case& bench, std::string const& metric, double ops,
                                                    InstructionTolerance tolerance, Prepare prepare, Run run,
                                                    int passes = 1) {
    std::string why;
    auto meter = InstructionMeter::open(why);
    if (!meter) {
        std::println("{} not measured: {}", metric, why);
        return std::nullopt;
    }
    {
        // Not const: `run` may take its state by non-const reference.
        auto warm = prepare();  // NOLINT(misc-const-correctness)
        run(warm);
    }
    std::uint64_t lowest = std::numeric_limits<std::uint64_t>::max();
    for (int pass = 0; pass < passes; ++pass) {
        auto state = prepare();  // NOLINT(misc-const-correctness)
        meter->start();
        run(state);
        auto const retired = meter->stop();
        if (!retired) {
            std::println("{} not measured: the {} counter produced no figure", metric, sourceName(meter->source()));
            return std::nullopt;
        }
        lowest = std::min(lowest, *retired);
    }
    auto const band = meter->source() == InstructionSource::Perf ? tolerance.perf : tolerance.callgrind;
    auto const perOperation = static_cast<double>(lowest) / ops;
    bench.instructions(metric, perOperation, sourceName(meter->source()), band);
    return InstructionResult{.perOperation = perOperation, .source = meter->source(), .tolerance = band};
}

/// @overload For a region with no state to build: @p body runs twice, once uncounted.
template <typename Body>
std::optional<InstructionResult> recordInstructions(Case& bench, std::string const& metric, double ops,
                                                    InstructionTolerance tolerance, Body body) {
    return recordInstructions(bench, metric, ops, tolerance, [] { return 0; }, [&body](int) { body(); });
}

}  // namespace morph::bench
