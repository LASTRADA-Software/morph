// SPDX-License-Identifier: Apache-2.0

// What an installed metric and trace sink cost when several threads reach them at once.
//
// Two measurements, each for 1, 2, 4 and 8 threads:
//   * the emit calls alone: every thread emits what one local call emits -- a span and three metrics -- in a loop, to
//     sinks that do nothing. This is the cost of reaching a sink, and its growth with the threads is contention.
//   * local calls: as many pool workers as threads run strand tasks around the same emits and about 1 us of work, with
//     and without sinks. This is what the contention takes from a busy backend.
//
// A measurement, not a gate: the figures depend on the machine. The instructions of one call with sinks are
// `morph_bench_instr --with-sink`.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_observe`.

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <format>
#include <iostream>
#include <latch>
#include <morph/core/executor.hpp>
#include <morph/core/observability.hpp>
#include <morph/core/strand.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"

#ifndef MORPH_OBSERVABILITY_DISABLED

namespace {

namespace observe = ::morph::observe;

constexpr int kTrials = 7;
constexpr std::array<std::size_t, 4> kThreadCounts{1, 2, 4, 8};
constexpr std::size_t kCallsPerThread = 200'000;
constexpr std::size_t kStrandTasks = 200'000;
constexpr std::uint64_t kKeys = 64;

void installEmptySinks() {
    observe::setMetricSink([](const observe::MetricEvent&) {});
    observe::setTraceSink(observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) { return observe::SpanId{1}; },
        .endSpan = [](observe::SpanId, bool) {},
    });
}

void removeSinks() {
    observe::setMetricSink(nullptr);
    observe::setTraceSink({});
}

// What `LocalBackend` emits for one successful call.
template <typename Work>
void emitOneCall(Work&& work) {
    std::array<std::pair<std::string_view, std::string_view>, 2> const tags{
        {{"modelType", "Sample"}, {"actionType", "Rename"}}};
    observe::detail::emitMetric(observe::Metric::executeInFlight, 1.0);
    auto const span = observe::detail::beginSpan("request", "Sample", "Rename");
    std::forward<Work>(work)();
    observe::detail::endSpan(span, true);
    observe::detail::emitMetric(observe::Metric::executeLatencyMs, 1.0, tags);
    observe::detail::emitMetric(observe::Metric::executeInFlight, 0.0);
}

double secondsSince(std::chrono::steady_clock::time_point begin) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
}

// Nanoseconds of one thread's time per call's worth of emits, with `threads` threads emitting at once.
double emitNanoseconds(std::size_t threads) {
    std::latch start{static_cast<std::ptrdiff_t>(threads) + 1};
    std::vector<std::thread> emitters;
    emitters.reserve(threads);
    for (std::size_t t = 0; t < threads; ++t) {
        emitters.emplace_back([&start] {
            start.arrive_and_wait();
            for (std::size_t i = 0; i < kCallsPerThread; ++i) {
                emitOneCall([] {});
            }
        });
    }
    start.arrive_and_wait();
    auto const begin = std::chrono::steady_clock::now();
    for (auto& emitter : emitters) {
        emitter.join();
    }
    return secondsSince(begin) * 1e9 / static_cast<double>(kCallsPerThread);
}

// Strand tasks per second, each with one call's emits around about 1 us of work.
double strandRate(std::size_t workers) {
    ::morph::exec::ThreadPoolExecutor pool{workers};
    ::morph::exec::detail::ModelStrands strands{pool};
    auto const begin = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < kStrandTasks; ++i) {
        strands.post(::morph::exec::detail::ModelId{(i % kKeys) + 1}, [] {
            emitOneCall([] {
                auto const until = std::chrono::steady_clock::now() + std::chrono::microseconds{1};
                while (std::chrono::steady_clock::now() < until) {
                }
            });
        });
    }
    strands.drain();
    return static_cast<double>(kStrandTasks) / secondsSince(begin);
}

int run() {
    std::cout << std::format(
        "median of {} trials\nthreads  emits of one call (ns)  strand tasks/s: no sink   with sinks\n", kTrials);
    for (auto const threads : kThreadCounts) {
        std::vector<double> emits;
        std::vector<double> plain;
        std::vector<double> observed;
        // Interleaved, so that whatever else the machine does falls on both.
        for (int trial = 0; trial < kTrials; ++trial) {
            plain.push_back(strandRate(threads));
            installEmptySinks();
            emits.push_back(emitNanoseconds(threads));
            observed.push_back(strandRate(threads));
            removeSinks();
        }
        std::cout << std::format("{:>7}  {:>22.0f}  {:>23.0f}  {:>11.0f}\n", threads,
                                 ::morph::bench::summarize(emits).median, ::morph::bench::summarize(plain).median,
                                 ::morph::bench::summarize(observed).median);
        for (auto const& [sinks, rates] : {std::pair{"none", &plain}, std::pair{"empty", &observed}}) {
            ::morph::bench::Case{"exec", "strand tasks around emits"}
                .param("threads", threads)
                .param("sinks", sinks)
                .rate("throughput", *rates, "tasks/s");
        }
    }
    return 0;
}

}  // namespace

int main() {
    try {
        return run();
    } catch (const std::exception& exc) {
        std::cout << "FAIL: " << exc.what() << "\n";
        return 1;
    } catch (...) {
        std::cout << "FAIL: unknown exception\n";
        return 1;
    }
}

#else  // MORPH_OBSERVABILITY_DISABLED

int main() {
    std::cout << "SKIP: observability is compiled out of this build\n";
    return 77;
}

#endif  // MORPH_OBSERVABILITY_DISABLED
