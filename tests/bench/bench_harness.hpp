// SPDX-License-Identifier: Apache-2.0
//
// The benchmark harness: warm-up and repetition, summary statistics, and one
// JSON Lines record per metric. The record format is docs/spec/benchmarks.md.
//
// Standard library only. Some benchmarks replace the global operator new, so
// this header pulls in nothing that allocates behind their back at load time.
//
// A record is written only when MORPH_BENCH_OUT names a file, or is `-`, which
// writes the record to standard output (a WebAssembly page has no file to
// write; the browser console carries it). The benchmark's own text output is
// unchanged either way.

#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#ifndef MORPH_BENCH_CONFIGURE_COMMIT
#define MORPH_BENCH_CONFIGURE_COMMIT "unknown"  // NOLINT(cppcoreguidelines-macro-usage): CMake overrides it with -D
#endif
#ifndef MORPH_BENCH_BUILD_TYPE
#define MORPH_BENCH_BUILD_TYPE "unknown"  // NOLINT(cppcoreguidelines-macro-usage): CMake overrides it with -D
#endif

namespace morph::bench {

/// Distribution of one metric's samples.
struct Stats {
    std::size_t n = 0;
    double min = 0;
    double p10 = 0;
    double median = 0;
    double p90 = 0;
    double max = 0;
    double mean = 0;
    double stddev = 0;  ///< Sample standard deviation (n-1); 0 for a single sample.
};

/// Quantile `q` in [0,1] of sorted samples, interpolating linearly between the two nearest ranks.
/// @param sorted Samples in ascending order; must not be empty.
/// @param q Quantile, 0 to 1.
/// @return The interpolated value.
inline double quantileSorted(std::vector<double> const& sorted, double q) {
    auto const h = q * static_cast<double>(sorted.size() - 1);
    auto const lo = static_cast<std::size_t>(std::floor(h));
    auto const hi = static_cast<std::size_t>(std::ceil(h));
    return sorted[lo] + ((h - static_cast<double>(lo)) * (sorted[hi] - sorted[lo]));
}

/// Summarises samples: type-7 percentiles and the sample standard deviation.
/// @param samples The measurements, in any order; an empty vector yields all zeros.
/// @return The distribution.
inline Stats summarize(std::vector<double> samples) {
    Stats out;
    if (samples.empty()) {
        return out;
    }
    std::ranges::sort(samples);
    out.n = samples.size();
    out.min = samples.front();
    out.max = samples.back();
    out.p10 = quantileSorted(samples, 0.1);
    out.median = quantileSorted(samples, 0.5);
    out.p90 = quantileSorted(samples, 0.9);
    double sum = 0;
    for (auto const v : samples) {
        sum += v;
    }
    out.mean = sum / static_cast<double>(out.n);
    if (out.n > 1) {
        double squares = 0;
        for (auto const v : samples) {
            squares += (v - out.mean) * (v - out.mean);
        }
        out.stddev = std::sqrt(squares / static_cast<double>(out.n - 1));
    }
    return out;
}

/// Warm-up and timed repetition counts.
struct RepeatOptions {
    int warmup = 1;
    int runs = 10;
};

/// Runs `fn` `warmup` times unmeasured, then `runs` times measured.
/// @param options Repetition counts.
/// @param fn The work to time.
/// @return Milliseconds per measured run.
inline std::vector<double> repeat(RepeatOptions options, std::function<void()> const& fn) {
    for (int i = 0; i < options.warmup; ++i) {
        fn();
    }
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(std::max(options.runs, 0)));
    for (int i = 0; i < options.runs; ++i) {
        auto const began = std::chrono::steady_clock::now();
        fn();
        samples.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
    }
    return samples;
}

namespace detail {

// The one place the environment is read.
// NOLINTNEXTLINE(concurrency-mt-unsafe)
inline char const* envRaw(char const* name) { return std::getenv(name); }

inline std::string envOr(char const* name, std::string fallback) {
    auto const* raw = envRaw(name);
    return (raw != nullptr && *raw != '\0') ? std::string{raw} : std::move(fallback);
}

inline std::string hostName() {
    if (auto const* raw = envRaw("MORPH_BENCH_HOST"); raw != nullptr && *raw != '\0') {
        return raw;
    }
#ifdef _WIN32
    return envOr("COMPUTERNAME", "unknown");
#else
    std::string buffer(256, '\0');
    if (::gethostname(buffer.data(), buffer.size() - 1) == 0) {
        buffer.resize(std::char_traits<char>::length(buffer.c_str()));
        if (!buffer.empty()) {
            return buffer;
        }
    }
    return envOr("HOSTNAME", "unknown");
#endif
}

// `#elifdef` is C++23 preprocessor syntax the rest of the tree avoids, so these chains keep `#elif defined`.
// NOLINTBEGIN(readability-use-concise-preprocessor-directives)
inline std::string compilerString() {
#if defined(__clang__)
    return "clang " + std::to_string(__clang_major__) + "." + std::to_string(__clang_minor__) + "." +
           std::to_string(__clang_patchlevel__);
#elif defined(__GNUC__)
    return "gcc " + std::to_string(__GNUC__) + "." + std::to_string(__GNUC_MINOR__) + "." +
           std::to_string(__GNUC_PATCHLEVEL__);
#elif defined(_MSC_VER)
    return "msvc " + std::to_string(_MSC_VER);
#else
    return "unknown";
#endif
}

inline char const* osName() {
#if defined(__EMSCRIPTEN__)
    return "wasm";
#elif defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
}
// NOLINTEND(readability-use-concise-preprocessor-directives)

inline std::string timestampUtc() {
    auto const now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[32];
    auto const written = std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string{buffer, written};
}

/// Appends `text` to `out` as the body of a JSON string.
inline void escapeInto(std::string& out, std::string_view text) {
    for (auto const raw : text) {
        auto const c = static_cast<unsigned char>(raw);
        switch (c) {
            case '"':
                out += R"(\")";
                break;
            case '\\':
                out += R"(\\)";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    out += std::format("\\u{:04x}", static_cast<unsigned>(c));
                } else {
                    out += raw;
                }
        }
    }
}

inline void appendString(std::string& out, std::string_view text) {
    out += '"';
    escapeInto(out, text);
    out += '"';
}

/// A finite number in the shortest form that reads back exactly; JSON has no NaN or infinity, so those become 0.
inline void appendNumber(std::string& out, double value) {
    if (!std::isfinite(value)) {
        out += '0';
        return;
    }
    std::array<char, 32> buffer{};
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    auto const [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    out.append(buffer.data(), error == std::errc{} ? end : buffer.data());
}

}  // namespace detail

/// What a record's gate bounds.
enum class GateKind : std::uint8_t { Max, Min };

/// One metric's identity and everything about it that is not the samples.
struct Metric {
    std::string suite;
    std::string caseName;
    std::string metric;
    std::string unit;
    std::string kind;    ///< count, time, rate or size
    std::string better;  ///< lower or higher
    std::vector<double> samples;
    std::optional<double> tolerance;
    std::vector<std::pair<std::string, std::string>> params;  ///< value already JSON-encoded
    std::optional<std::pair<GateKind, double>> gate;
};

/// Stamp fields written on every line.
struct Stamp {
    std::string run;
    std::string commit;
    std::string buildType;
    std::string compiler;
    std::string os;
    std::string host;
    std::string timestamp;
};

/// The stamp for the current process: environment overrides, then the values compiled in.
/// @return The stamp.
inline Stamp currentStamp() {
    return Stamp{.run = detail::envOr("MORPH_BENCH_RUN", "adhoc"),
                 .commit = detail::envOr("MORPH_BENCH_COMMIT", MORPH_BENCH_CONFIGURE_COMMIT),
                 .buildType = MORPH_BENCH_BUILD_TYPE,
                 .compiler = detail::compilerString(),
                 .os = detail::osName(),
                 .host = detail::hostName(),
                 .timestamp = detail::timestampUtc()};
}

/// Renders one record as a single JSON object (no trailing newline).
/// @param metric The metric; its samples must not be empty.
/// @param stamp Where and when it was measured.
/// @return The JSON text.
inline std::string toJsonLine(Metric const& metric, Stamp const& stamp) {
    using detail::appendNumber;
    using detail::appendString;
    auto const stats = summarize(metric.samples);
    bool const single = stats.n <= 1;
    std::string out = R"({"schema":1,"suite":)";
    appendString(out, metric.suite);
    out += ",\"case\":";
    appendString(out, metric.caseName);
    out += ",\"metric\":";
    appendString(out, metric.metric);
    out += ",\"unit\":";
    appendString(out, metric.unit);
    out += ",\"kind\":";
    appendString(out, metric.kind);
    out += ",\"better\":";
    appendString(out, metric.better);
    out += ",\"value\":";
    double const firstSample = metric.samples.empty() ? 0.0 : metric.samples.front();
    appendNumber(out, single ? firstSample : stats.median);
    out += ",\"n\":" + std::to_string(stats.n);
    if (!single) {
        auto const field = [&](char const* name, double v) {
            out += ",\"";
            out += name;
            out += "\":";
            appendNumber(out, v);
        };
        field("min", stats.min);
        field("p10", stats.p10);
        field("median", stats.median);
        field("p90", stats.p90);
        field("max", stats.max);
        field("mean", stats.mean);
        field("stddev", stats.stddev);
    }
    if (metric.tolerance) {
        out += ",\"tolerance\":";
        appendNumber(out, *metric.tolerance);
    }
    if (!metric.params.empty()) {
        out += ",\"params\":{";
        bool first = true;
        for (auto const& [key, encoded] : metric.params) {
            if (!first) {
                out += ',';
            }
            first = false;
            appendString(out, key);
            out += ':';
            out += encoded;
        }
        out += '}';
    }
    if (metric.gate) {
        out += metric.gate->first == GateKind::Max ? R"(,"gate":{"max":)" : R"(,"gate":{"min":)";
        appendNumber(out, metric.gate->second);
        out += '}';
    }
    out += ",\"run\":";
    appendString(out, stamp.run);
    out += ",\"commit\":";
    appendString(out, stamp.commit);
    out += ",\"build_type\":";
    appendString(out, stamp.buildType);
    out += ",\"compiler\":";
    appendString(out, stamp.compiler);
    out += ",\"os\":";
    appendString(out, stamp.os);
    out += ",\"host\":";
    appendString(out, stamp.host);
    out += ",\"timestamp\":";
    appendString(out, stamp.timestamp);
    out += '}';
    return out;
}

/// Appends one line to the file named by MORPH_BENCH_OUT, or prints it to standard output when that is `-`; does
/// nothing when it is unset.
/// @param line The JSON text, without a newline.
inline void appendToOut(std::string const& line) {
    auto const* path = detail::envRaw("MORPH_BENCH_OUT");
    if (path == nullptr || *path == '\0') {
        return;
    }
    if (std::string_view{path} == "-") {
        static_cast<void>(std::fputs((line + '\n').c_str(), stdout));
        static_cast<void>(std::fflush(stdout));
        return;
    }
    std::ofstream file{path, std::ios::app};
    file << line << '\n';
}

/// One scenario; each `time`/`rate`/`count`/`size` call writes one record.
class Case {
public:
    /// @param suite The subsystem: dispatch, table, exec, ...
    /// @param caseName The scenario; stable between commits, it is the comparison key.
    Case(std::string suite, std::string caseName) : _suite{std::move(suite)}, _case{std::move(caseName)} {
#ifdef __EMSCRIPTEN__
        // A WebAssembly series is the native scenario on another platform: the param keeps the two apart, and a
        // native record, which has none, keeps the identity it always had.
        param("platform", "wasm");
#endif
    }

    /// Adds a numeric parameter (the scenario's size or shape) to every later record.
    /// @param key Parameter name.
    /// @param value Parameter value.
    /// @return This case.
    Case& param(std::string const& key, double value) {
        std::string encoded;
        detail::appendNumber(encoded, value);
        _params.emplace_back(key, std::move(encoded));
        return *this;
    }

    /// Adds a string parameter to every later record.
    /// @param key Parameter name.
    /// @param value Parameter value.
    /// @return This case.
    Case& param(std::string const& key, std::string_view value) {
        std::string encoded;
        detail::appendString(encoded, value);
        _params.emplace_back(key, std::move(encoded));
        return *this;
    }

    /// @overload
    Case& param(std::string const& key, char const* value) { return param(key, std::string_view{value}); }

    /// Adds an integer parameter to every later record.
    /// @param key Parameter name.
    /// @param value Parameter value.
    /// @return This case.
    template <std::integral T>
        requires(!std::same_as<T, bool>)
    Case& param(std::string const& key, T value) {
        return param(key, static_cast<double>(value));
    }

    /// Makes the next record carry a ceiling the binary enforces itself.
    /// @param max The ceiling.
    /// @return This case.
    Case& gateMax(double max) {
        _gate = {GateKind::Max, max};
        return *this;
    }

    /// Makes the next record carry a floor the binary enforces itself.
    /// @param min The floor.
    /// @return This case.
    Case& gateMin(double min) {
        _gate = {GateKind::Min, min};
        return *this;
    }

    /// Records a duration distribution; lower is better.
    /// @param metric Metric name.
    /// @param samples One value per repetition.
    /// @param unit Unit of the samples.
    void time(std::string const& metric, std::vector<double> samples, std::string const& unit = "ms") {
        write(metric, unit, "time", "lower", std::move(samples), std::nullopt);
    }

    /// Records a throughput distribution; higher is better.
    /// @param metric Metric name.
    /// @param samples One value per repetition.
    /// @param unit Unit of the samples.
    void rate(std::string const& metric, std::vector<double> samples, std::string const& unit = "ops/s") {
        write(metric, unit, "rate", "higher", std::move(samples), std::nullopt);
    }

    /// Records an exact count; lower is better.
    /// @param metric Metric name.
    /// @param value The figure.
    /// @param unit Unit of the figure.
    /// @param tolerance Relative band within which a change is not a regression.
    void count(std::string const& metric, double value, std::string const& unit = "count",
               std::optional<double> tolerance = std::nullopt) {
        write(metric, unit, "count", "lower", {value}, tolerance);
    }

    /// Records retired instructions per operation as a count, tagged with the counter that produced them.
    /// @param metric Metric name.
    /// @param value Instructions per operation.
    /// @param source The counter's name (`perf` or `callgrind`), carried as the `counter` parameter of this record
    ///        alone: counts from two counters are different series.
    /// @param tolerance Relative band within which a change is not a regression.
    void instructions(std::string const& metric, double value, std::string_view source,
                      std::optional<double> tolerance = std::nullopt) {
        std::string encoded;
        detail::appendString(encoded, source);
        _params.emplace_back("counter", std::move(encoded));
        write(metric, "instructions", "count", "lower", {value}, tolerance);
        _params.pop_back();
    }

    /// Records a size; lower is better.
    /// @param metric Metric name.
    /// @param value The figure.
    /// @param unit Unit of the figure.
    /// @param tolerance Relative band within which a change is not a regression.
    void size(std::string const& metric, double value, std::string const& unit = "bytes",
              std::optional<double> tolerance = std::nullopt) {
        write(metric, unit, "size", "lower", {value}, tolerance);
    }

private:
    void write(std::string const& metric, std::string const& unit, char const* kind, char const* better,
               std::vector<double> samples, std::optional<double> tolerance) {
        auto const gate = std::exchange(_gate, std::nullopt);
        if (samples.empty()) {
            return;
        }
        auto const* path = detail::envRaw("MORPH_BENCH_OUT");
        if (path == nullptr || *path == '\0') {
            return;
        }
        Metric const record{.suite = _suite,
                            .caseName = _case,
                            .metric = metric,
                            .unit = unit,
                            .kind = kind,
                            .better = better,
                            .samples = std::move(samples),
                            .tolerance = tolerance,
                            .params = _params,
                            .gate = gate};
        appendToOut(toJsonLine(record, currentStamp()));
    }

    std::string _suite;
    std::string _case;
    std::vector<std::pair<std::string, std::string>> _params;
    std::optional<std::pair<GateKind, double>> _gate;
};

}  // namespace morph::bench
