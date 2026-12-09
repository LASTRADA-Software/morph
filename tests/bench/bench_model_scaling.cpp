// SPDX-License-Identifier: Apache-2.0

// Throughput of `ModelStrands::post` over a thread pool, as threads are added.
//
// Per-model work is serial and work for different models runs in parallel, so
// with many models and a few threads the strand layer should add capacity
// close to linearly. This measures how close, for three task bodies:
// empty (the strand's own overhead is all there is), about 1 us and about 5 us
// of spinning. The bare pool runs the same bodies for comparison, so the cost
// of the strand layer can be told apart from the cost of the pool.
//
// For each thread count T, T producer threads post `total` tasks between them,
// spread round-robin over `kKeys` keys, to a pool of T workers. The rate is
// tasks completed per second from the first post to the last completion, and
// the efficiency is that rate over `T` times the one-thread rate.
//
// **This is a measurement, not a gate**: wall-clock scaling depends on the core
// count, the scheduler and what else is running, so no ceiling holds across
// machines. It fails only on a gross fault -- a lost or doubled task, counted
// exactly -- or when tasks do not complete within `kTimeout`.
//
// Build: `-DMORPH_BUILD_LOAD_TESTS=ON`, target `morph_bench_scaling`.
// See docs/spec/testing_strategy.md.

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <iostream>
#include <morph/core/executor.hpp>
#include <morph/core/strand.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_counter.hpp"

namespace {

constexpr std::uint64_t kKeys = 1024;
constexpr int kTrials = 5;
constexpr std::array<std::size_t, 4> kThreadCounts{1, 2, 4, 8};
constexpr std::chrono::seconds kTimeout{120};
using ::morph::bench::InstructionCounter;

struct Body {
    const char* name;
    std::chrono::nanoseconds spin;
    std::size_t total;
};

constexpr std::array<Body, 3> kBodies{{
    {.name = "empty", .spin = std::chrono::nanoseconds{0}, .total = 2'000'000},
    {.name = "~1 us", .spin = std::chrono::nanoseconds{1000}, .total = 400'000},
    {.name = "~5 us", .spin = std::chrono::nanoseconds{5000}, .total = 100'000},
}};

// The band of an instructions-per-task record, from the spread of the median over 20 runs of this binary on the
// hardware counter: the bare pool and the strands on one thread move by at most 1.4% with an empty body; the strands
// on two or more threads by up to 12% (which worker claims a strand, and how often the claim is retried); a body that
// spins on the clock by up to 4.7%, because the number of clock reads follows the clock.
double instructionBand(std::string_view label, Body const& body, std::size_t threads) {
    if (body.spin.count() != 0) {
        return 0.1;
    }
    return label == "strands" && threads > 1 ? 0.25 : 0.05;
}

void spinFor(std::chrono::nanoseconds spin) {
    if (spin.count() == 0) {
        return;
    }
    auto const deadline = std::chrono::steady_clock::now() + spin;
    while (std::chrono::steady_clock::now() < deadline) {
    }
}

struct Result {
    double rate = 0.0;  // tasks per second
    bool exact = true;  // every task ran exactly once, in time
    // User instructions retired by every thread of the process from the first post to the last completion, per task;
    // zero where no counter could be opened.
    double instructionsPerTask = 0.0;
};

// Posts `body.total` tasks from `threads` producers via @p post(key, task) and
// waits for them all.
template <typename PostFn>
Result measure(std::size_t threads, Body const& body, PostFn post, InstructionCounter const* counter) {
    std::atomic<std::size_t> done{0};
    std::atomic<std::size_t> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> producers;
    producers.reserve(threads);
    std::size_t const perProducer = body.total / threads;
    std::size_t const expected = perProducer * threads;
    for (std::size_t p = 0; p < threads; ++p) {
        producers.emplace_back([&, p] {
            ready.fetch_add(1);
            while (!go.load()) {
                std::this_thread::yield();
            }
            for (std::size_t i = 0; i < perProducer; ++i) {
                std::uint64_t const key = (((p * perProducer) + i) % kKeys) + 1;
                post(key, [&done, spin = body.spin] {
                    spinFor(spin);
                    done.fetch_add(1, std::memory_order_relaxed);
                });
            }
        });
    }
    while (ready.load() < threads) {
        std::this_thread::yield();
    }
    auto const begin = std::chrono::steady_clock::now();
    if (counter != nullptr) {
        counter->start();
    }
    go.store(true);
    for (auto& producer : producers) {
        producer.join();
    }
    while (done.load() < expected && std::chrono::steady_clock::now() - begin < kTimeout) {
        std::this_thread::sleep_for(std::chrono::microseconds{200});
    }
    auto const end = std::chrono::steady_clock::now();
    Result result;
    if (counter != nullptr) {
        result.instructionsPerTask = static_cast<double>(counter->stop()) / static_cast<double>(expected);
    }
    result.exact = done.load() == expected;
    // A doubled task would push the count past `expected` by the time of this
    // read at the latest; a short settle makes that visible.
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    result.exact = result.exact && done.load() == expected;
    result.rate = static_cast<double>(expected) / std::chrono::duration<double>(end - begin).count();
    return result;
}

// The counter follows only threads created after it is opened, so each measurement opens its own before the pool and
// the producers exist.
Result measureStrands(std::size_t threads, Body const& body) {
    std::string why;
    auto const counter = InstructionCounter::open(why);
    ::morph::exec::ThreadPoolExecutor pool{threads};
    ::morph::exec::detail::ModelStrands strands{pool};
    auto result = measure(
        threads, body,
        [&strands](std::uint64_t key, auto task) {
            strands.post(::morph::exec::detail::ModelId{key}, std::move(task));
        },
        counter ? &*counter : nullptr);
    strands.drain();
    return result;
}

Result measurePool(std::size_t threads, Body const& body) {
    std::string why;
    auto const counter = InstructionCounter::open(why);
    ::morph::exec::ThreadPoolExecutor pool{threads};
    return measure(
        threads, body, [&pool](std::uint64_t /*key*/, auto task) { pool.post(std::move(task)); },
        counter ? &*counter : nullptr);
}

int run() {
    bool ok = true;
    std::cout << std::format("{} producer threads and {} workers per row; {} keys; median of {} trials\n", "T", "T",
                             kKeys, kTrials);
    for (auto const& body : kBodies) {
        std::cout << std::format("\ntask body {} ({} tasks)\n", body.name, body.total)
                  << "  T   strands tasks/s  eff     bare pool tasks/s  eff\n";
        double strandBase = 0.0;
        double poolBase = 0.0;
        for (std::size_t const threads : kThreadCounts) {
            // Each point is repeated so a record carries a spread: one sample of a
            // scheduler-bound rate cannot be told from noise.
            std::vector<double> strandRates;
            std::vector<double> poolRates;
            std::vector<double> strandInstructions;
            std::vector<double> poolInstructions;
            bool strandExact = true;
            bool poolExact = true;
            for (int trial = 0; trial < kTrials; ++trial) {
                auto const strand = measureStrands(threads, body);
                auto const bare = measurePool(threads, body);
                strandRates.push_back(strand.rate);
                poolRates.push_back(bare.rate);
                if (strand.instructionsPerTask > 0.0 && bare.instructionsPerTask > 0.0) {
                    strandInstructions.push_back(strand.instructionsPerTask);
                    poolInstructions.push_back(bare.instructionsPerTask);
                }
                strandExact = strandExact && strand.exact;
                poolExact = poolExact && bare.exact;
            }
            auto const strandRate = ::morph::bench::summarize(strandRates).median;
            auto const poolRate = ::morph::bench::summarize(poolRates).median;
            if (threads == 1) {
                strandBase = strandRate;
                poolBase = poolRate;
            }
            for (auto const& [label, rates] :
                 {std::pair{"strands", &strandRates}, std::pair{"bare pool", &poolRates}}) {
                ::morph::bench::Case{"exec", std::format("{} scaling", label)}
                    .param("threads", threads)
                    .param("body", body.name)
                    .rate("throughput", *rates, "tasks/s");
            }
            for (auto const& [label, counts] :
                 {std::pair{"strands", &strandInstructions}, std::pair{"bare pool", &poolInstructions}}) {
                if (counts->empty()) {
                    continue;
                }
                auto const stats = ::morph::bench::summarize(*counts);
                std::cout << std::format("      {} instructions per task: median {:.0f}, min {:.0f}, max {:.0f}\n",
                                         label, stats.median, stats.min, stats.max);
                ::morph::bench::Case{"exec", std::format("{} scaling", label)}
                    .param("threads", threads)
                    .param("body", body.name)
                    .instructions("instructions per task", stats.median, "perf",
                                  instructionBand(label, body, threads));
            }
            auto const width = static_cast<double>(threads);
            std::cout << std::format("  {}   {:>14.0f}  {:5.1f}%   {:>14.0f}  {:5.1f}%\n", threads, strandRate,
                                     100.0 * strandRate / (width * strandBase), poolRate,
                                     100.0 * poolRate / (width * poolBase));
            if (!strandExact || !poolExact) {
                std::cout << std::format(
                    "FAIL: T={} body {}: a task was lost, doubled or late (strands {}, pool {})\n", threads, body.name,
                    strandExact ? "exact" : "WRONG", poolExact ? "exact" : "WRONG");
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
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
