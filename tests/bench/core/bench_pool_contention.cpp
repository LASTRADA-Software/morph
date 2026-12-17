// SPDX-License-Identifier: Apache-2.0

// What `ThreadPoolExecutor` costs per task when its threads contend: producers x workers x task body.
//
// For every row it reports tasks per second and, where the system counts them, voluntary context switches per task:
// how often a thread of the process gave up its core to wait. An uncontended queue needs none. A queue whose workers
// park in the kernel to reach it needs about one per task, and then adding workers makes the pool slower.
//
// The rows are one producer feeding every worker, and as many producers as workers, over an empty body and bodies of
// about 1 us and 5 us.
//
// Throughput is a measurement and not a gate: it depends on the machine. The switch count is gated, with
// `--max-switches=<per task>`, on the empty-body rows with 8 workers. A worker there has work in reach the whole run,
// so every switch is one the pool caused. The binary exits with 77, which ctest reports as skipped, where the count is
// not available.
//
// Build: `-DMORPH_BUILD_BENCHMARKS=ON`, target `morph_bench_pool`. See docs/spec/testing_strategy.md.

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <format>
#include <iostream>
#include <morph/core/executor.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "bench/bench_harness.hpp"

#ifndef _WIN32
#include <sys/resource.h>
#endif

namespace {

constexpr int kExitSkipped = 77;
constexpr int kExitUsage = 2;
constexpr int kTrials = 5;
constexpr std::size_t kGatedWorkers = 8;

struct Body {
    const char* name;
    std::chrono::nanoseconds spin;
    std::size_t total;
};

constexpr std::array<Body, 3> kBodies{{
    {.name = "empty", .spin = std::chrono::nanoseconds{0}, .total = 500'000},
    {.name = "~1 us", .spin = std::chrono::nanoseconds{1000}, .total = 200'000},
    {.name = "~5 us", .spin = std::chrono::nanoseconds{5000}, .total = 50'000},
}};

// Voluntary context switches of the whole process so far; nothing where the system does not count them.
std::optional<double> voluntarySwitches() {
#ifdef _WIN32
    return std::nullopt;
#else
    rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) {
        return std::nullopt;
    }
    // glibc declares the field as a member of an anonymous union.
    return static_cast<double>(usage.ru_nvcsw);  // NOLINT(cppcoreguidelines-pro-type-union-access)
#endif
}

void spinFor(std::chrono::nanoseconds spin) {
    if (spin.count() == 0) {
        return;
    }
    auto const deadline = std::chrono::steady_clock::now() + spin;
    while (std::chrono::steady_clock::now() < deadline) {
    }
}

struct Sample {
    double rate = 0.0;  // tasks per second
    std::optional<double> switchesPerTask;
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): named at every call by the table's loop
Sample measure(std::size_t producers, std::size_t workers, Body const& body) {
    std::atomic<std::size_t> done{0};
    std::size_t const each = body.total / producers;
    std::size_t const expected = each * producers;
    ::morph::exec::ThreadPoolExecutor pool{workers};
    auto const before = voluntarySwitches();
    auto const begin = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    threads.reserve(producers);
    for (std::size_t p = 0; p < producers; ++p) {
        threads.emplace_back([&] {
            for (std::size_t i = 0; i < each; ++i) {
                pool.post([&done, spin = body.spin] {
                    spinFor(spin);
                    done.fetch_add(1, std::memory_order_relaxed);
                });
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    while (done.load(std::memory_order_relaxed) < expected) {
        std::this_thread::yield();
    }
    auto const end = std::chrono::steady_clock::now();
    auto const after = voluntarySwitches();
    Sample sample;
    sample.rate = static_cast<double>(expected) / std::chrono::duration<double>(end - begin).count();
    if (before && after) {
        sample.switchesPerTask = (*after - *before) / static_cast<double>(expected);
    }
    return sample;
}

int run(double maxSwitches) {
    bool counted = true;
    bool ok = true;
    // The gate reads the empty-body rows only, so a gating run measures no others.
    for (auto const& body : std::span{kBodies}.first(maxSwitches > 0.0 ? 1 : kBodies.size())) {
        std::cout << std::format("\ntask body {} ({} tasks, median of {})\n", body.name, body.total, kTrials)
                  << "  producers  workers        tasks/s  switches/task\n";
        for (bool const single : {false, true}) {
            for (std::size_t const workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, kGatedWorkers}) {
                std::size_t const producers = single ? 1 : workers;
                std::vector<double> rates;
                std::vector<double> switches;
                for (int trial = 0; trial < kTrials; ++trial) {
                    auto const sample = measure(producers, workers, body);
                    rates.push_back(sample.rate);
                    if (sample.switchesPerTask) {
                        switches.push_back(*sample.switchesPerTask);
                    }
                }
                counted = counted && !switches.empty();
                double const switched = ::morph::bench::summarize(switches).median;
                std::cout << std::format(
                    "  {:>9}  {:>7}  {:>13.0f}  {}\n", producers, workers, ::morph::bench::summarize(rates).median,
                    switches.empty() ? std::string{"not counted"} : std::format("{:.4f}", switched));
                ::morph::bench::Case{"exec", "pool contention"}
                    .param("producers", producers)
                    .param("workers", workers)
                    .param("body", body.name)
                    .rate("throughput", rates, "tasks/s");
                if (maxSwitches > 0.0 && workers == kGatedWorkers && switched > maxSwitches) {
                    std::cout << std::format("FAIL: {:.4f} voluntary context switches per task exceed {:.4f}\n",
                                             switched, maxSwitches);
                    ok = false;
                }
            }
        }
    }
    if (!ok) {
        return 1;
    }
    if (maxSwitches > 0.0 && !counted) {
        std::cout << "SKIP: this system does not count voluntary context switches, so nothing was checked\n";
        return kExitSkipped;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        double maxSwitches = 0.0;
        std::span<char*> const args{argv, static_cast<std::size_t>(argc)};
        for (std::size_t i = 1; i < args.size(); ++i) {
            std::string_view const arg{args[i]};
            constexpr std::string_view kMaxSwitches = "--max-switches=";
            if (!arg.starts_with(kMaxSwitches)) {
                std::cout << "usage: morph_bench_pool [--max-switches=<voluntary context switches per task>]\n";
                return kExitUsage;
            }
            maxSwitches = std::stod(std::string{arg.substr(kMaxSwitches.size())});
        }
        return run(maxSwitches);
    } catch (const std::exception& exc) {
        std::cout << "FAIL: " << exc.what() << "\n";
        return 1;
    } catch (...) {
        std::cout << "FAIL: unknown exception\n";
        return 1;
    }
}
