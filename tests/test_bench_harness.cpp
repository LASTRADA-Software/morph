// SPDX-License-Identifier: Apache-2.0
//
// The benchmark harness's statistics and its JSON Lines record writer.

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#include "bench/bench_harness.hpp"

namespace {

using Catch::Approx;
using morph::bench::Metric;
using morph::bench::Stamp;

Stamp fixedStamp() {
    return Stamp{.run = "r1",
                 .commit = "abc",
                 .buildType = "Release",
                 .compiler = "clang 22.0.0",
                 .os = "linux",
                 .host = "box",
                 .timestamp = "2026-12-09T10:15:02Z"};
}

Metric timeMetric(std::vector<double> samples) {
    return Metric{.suite = "table",
                  .caseName = "sort",
                  .metric = "wall",
                  .unit = "ms",
                  .kind = "time",
                  .better = "lower",
                  .samples = std::move(samples),
                  .tolerance = std::nullopt,
                  .params = {},
                  .gate = std::nullopt};
}

void setOut(char const* value) {
#ifdef _WIN32
    _putenv_s("MORPH_BENCH_OUT", value);
#else
    // The test cases run on one thread and no other thread reads the environment.
    if (*value == '\0') {
        ::unsetenv("MORPH_BENCH_OUT");  // NOLINT(concurrency-mt-unsafe)
    } else {
        ::setenv("MORPH_BENCH_OUT", value, 1);  // NOLINT(concurrency-mt-unsafe)
    }
#endif
}

std::string slurp(std::filesystem::path const& path) {
    std::ifstream in{path};
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

bool contains(std::string const& text, std::string const& part) { return text.contains(part); }

}  // namespace

TEST_CASE("bench harness: percentiles interpolate linearly between ranks", "[bench_harness]") {
    auto const stats = morph::bench::summarize({10, 9, 8, 7, 6, 5, 4, 3, 2, 1});
    CHECK(stats.n == 10);
    CHECK(stats.min == Approx(1.0));
    CHECK(stats.max == Approx(10.0));
    CHECK(stats.p10 == Approx(1.9));
    CHECK(stats.median == Approx(5.5));
    CHECK(stats.p90 == Approx(9.1));
    CHECK(stats.mean == Approx(5.5));
}

TEST_CASE("bench harness: standard deviation is the sample deviation", "[bench_harness]") {
    auto const stats = morph::bench::summarize({2, 4, 4, 4, 5, 5, 7, 9});
    CHECK(stats.stddev == Approx(2.138089935));
}

TEST_CASE("bench harness: one sample has no spread", "[bench_harness]") {
    auto const stats = morph::bench::summarize({3.5});
    CHECK(stats.n == 1);
    CHECK(stats.median == Approx(3.5));
    CHECK(stats.stddev == Approx(0.0));
    auto const line = morph::bench::toJsonLine(timeMetric({3.5}), fixedStamp());
    CHECK(contains(line, "\"value\":3.5"));
    CHECK(contains(line, "\"n\":1"));
    CHECK_FALSE(contains(line, "\"p10\""));
    CHECK_FALSE(contains(line, "\"stddev\""));
}

TEST_CASE("bench harness: a record carries every required field", "[bench_harness]") {
    auto const line = morph::bench::toJsonLine(timeMetric({1, 2, 3, 4, 5}), fixedStamp());
    for (auto const* field : {"schema", "suite",  "case",       "metric",   "unit", "kind", "better",   "value",
                              "n",      "min",    "p10",        "median",   "p90",  "max",  "mean",     "stddev",
                              "run",    "commit", "build_type", "compiler", "os",   "host", "timestamp"}) {
        CHECK(contains(line, std::string{"\""} + field + "\":"));
    }
    CHECK(contains(line, "\"schema\":1"));
    CHECK(contains(line, "\"value\":3"));
    CHECK(line.front() == '{');
    CHECK(line.back() == '}');
    CHECK_FALSE(line.contains('\n'));
}

TEST_CASE("bench harness: strings are escaped", "[bench_harness]") {
    auto metric = timeMetric({1});
    metric.caseName = "say \"hi\" \\ back\nline\ttab\x01";
    auto const line = morph::bench::toJsonLine(metric, fixedStamp());
    CHECK(contains(line, R"("case":"say \"hi\" \\ back\nline\ttab\u0001")"));
}

TEST_CASE("bench harness: tolerance, params and gate are written when set", "[bench_harness]") {
    auto metric = timeMetric({7});
    metric.kind = "count";
    metric.tolerance = 0.1;
    metric.params = {{"rows", "1000"}, {"body", "\"empty\""}};
    metric.gate = {morph::bench::GateKind::Max, 9.0};
    auto const line = morph::bench::toJsonLine(metric, fixedStamp());
    CHECK(contains(line, "\"tolerance\":0.1"));
    CHECK(contains(line, "\"params\":{\"rows\":1000,\"body\":\"empty\"}"));
    CHECK(contains(line, "\"gate\":{\"max\":9}"));
}

TEST_CASE("bench harness: a case writes one line per metric only when an output file is named", "[bench_harness]") {
    auto const path = std::filesystem::temp_directory_path() / "morph_bench_harness_test.jsonl";
    std::filesystem::remove(path);

    setOut("");
    {
        morph::bench::Case unnamed{"table", "sort"};
        unnamed.time("wall", {1.0, 2.0, 3.0});
    }
    CHECK_FALSE(std::filesystem::exists(path));

    setOut(path.string().c_str());
    {
        morph::bench::Case named{"table", "sort"};
        named.param("rows", 1000).param("shape", "wide");
        named.time("wall", {1.0, 2.0, 3.0});
        named.gateMin(5).rate("throughput", {10.0});
        named.count("allocations", 8, "count", 0.1);
    }
    setOut("");

    auto const text = slurp(path);
    std::filesystem::remove(path);
    CHECK(std::count(text.begin(), text.end(), '\n') == 3);
    CHECK(contains(text, "\"params\":{\"rows\":1000,\"shape\":\"wide\"}"));
    CHECK(contains(text, "\"kind\":\"rate\""));
    CHECK(contains(text, "\"better\":\"higher\""));
    CHECK(contains(text, "\"gate\":{\"min\":5}"));
    CHECK(contains(text, "\"tolerance\":0.1"));
}

TEST_CASE("bench harness: repeat discards warm-up runs", "[bench_harness]") {
    int calls = 0;
    auto const samples = morph::bench::repeat({.warmup = 2, .runs = 5}, [&] { ++calls; });
    CHECK(samples.size() == 5);
    CHECK(calls == 7);
}

#ifndef _WIN32
TEST_CASE("bench harness: an output of `-` writes the record to standard output", "[bench_harness]") {
    auto const path = std::filesystem::temp_directory_path() / "morph_bench_stdout_sink.txt";
    std::filesystem::remove(path);
    static_cast<void>(std::fflush(stdout));
    int const saved = ::dup(STDOUT_FILENO);
    int const target = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    REQUIRE(saved >= 0);
    REQUIRE(target >= 0);
    ::dup2(target, STDOUT_FILENO);
    ::close(target);
    setOut("-");
    morph::bench::Case{"suite", "scenario"}.time("wall", {1.0, 2.0, 3.0});
    setOut("");
    static_cast<void>(std::fflush(stdout));
    ::dup2(saved, STDOUT_FILENO);
    ::close(saved);

    auto const text = slurp(path);
    std::filesystem::remove(path);
    CHECK(text.starts_with("{\"schema\":1,\"suite\":\"suite\""));
    CHECK(text.ends_with("}\n"));
    CHECK(contains(text, "\"median\":2"));
}
#endif
