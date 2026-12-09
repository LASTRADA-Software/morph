// SPDX-License-Identifier: Apache-2.0
//
// Reactive graph measurements: how the cost of dependency tracking and of teardown grows with the number of
// sources a computation reads and the number of observers one signal has. Hidden, so ctest never runs it; run it
// by tag on a Release build:
//
//   morph_bench_reactive "[.benchmark]"
//
// Both costs are meant to be linear. A cost that is linear shows as a flat time per source (or per observer) down a
// sweep; one that is quadratic shows as a time per source that grows in step with the count. Each case therefore
// records the total and the time per source or per observer, derived from the same samples. The counts a case
// records (sources read, computations run, nodes alive and left) are exact and reproduce between runs of one build.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/scope.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/testing/step_executor.hpp>
#include <print>
#include <string>
#include <utility>
#include <vector>

#include "bench/bench_harness.hpp"
#include "bench/bench_instruction_meter.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using morph::reactive::Computed;
using morph::reactive::Effect;
using morph::reactive::Runtime;
using morph::reactive::Scope;
using morph::reactive::Signal;
using Owner = morph::testing::StepExecutor;

double millisSince(Clock::time_point began) {
    return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
}

// The samples divided by `divisor`, in `unit` times the original's milliseconds.
std::vector<double> perUnit(std::vector<double> const& millis, double divisor, double unitsPerMilli) {
    std::vector<double> out;
    out.reserve(millis.size());
    for (double const sample : millis) {
        out.push_back(sample * unitsPerMilli / divisor);
    }
    return out;
}

void printRow(std::string const& scenario, std::size_t size, std::vector<double> const& millis) {
    auto const stats = morph::bench::summarize(millis);
    auto const per = stats.median * 1e6 / static_cast<double>(size);
    std::println("| {} | {} | {:.3f} | {:.3f}-{:.3f} | {:.1f} |", scenario, size, stats.median, stats.p10, stats.p90,
                 per);
    static_cast<void>(std::fflush(stdout));
}

void printHeader(char const* title, char const* per) {
    std::println("\n{}\n\n| scenario | size | median ms | p10-p90 ms | ns per {} |\n|---|---:|---:|---:|---:|", title,
                 per);
}

int runsFor(std::size_t size) {
    if (size >= 100000) {
        return 5;
    }
    return size >= 10000 ? 9 : 21;
}

struct Sources {
    explicit Sources(Runtime& runtime, std::size_t count) {
        signals.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            signals.push_back(std::make_unique<Signal<int>>(runtime, 1));
        }
    }
    std::vector<std::unique_ptr<Signal<int>>> signals;
};

}  // namespace

// One Computed that reads `k` signals. The first read tracks every source (each read searches the list built so
// far for a duplicate), and a recomputation after one source changed tracks them all again and then reconciles the
// new source list with the old one.
TEST_CASE("reactive benchmark: one computed over k sources", "[.benchmark][reactive]") {
    printHeader("One computed over k sources: first read (construct and evaluate)", "source");
    constexpr std::array<std::size_t, 4> kSources{10, 100, 1000, 10000};
    struct Counts {
        std::size_t readsPerRun = 0;
        std::size_t runs = 0;
        std::size_t liveBefore = 0;
        std::size_t liveAfter = 0;
    };
    std::vector<std::pair<std::size_t, std::vector<double>>> firsts;
    std::vector<std::pair<std::size_t, std::vector<double>>> recomputes;
    std::vector<std::pair<std::size_t, Counts>> counts;
    for (std::size_t const k : kSources) {
        std::vector<double> first;
        std::vector<double> again;
        Counts seen;
        // Several evaluations in one timed block at the small sizes, so the clock reads more than its own tick.
        std::size_t const inner = std::max<std::size_t>(1, 20000 / k);
        for (int run = 0; run < runsFor(k) + 1; ++run) {
            Owner owner;
            Runtime runtime{owner};
            Sources const sources{runtime, k};
            std::size_t runs = 0;
            std::size_t reads = 0;
            auto began = Clock::now();
            for (std::size_t i = 0; i < inner; ++i) {
                Computed<std::int64_t> const sum{runtime, [&] {
                                                     ++runs;
                                                     reads = 0;
                                                     std::int64_t total = 0;
                                                     for (auto const& signal : sources.signals) {
                                                         total += signal->get();
                                                         ++reads;
                                                     }
                                                     return total;
                                                 }};
                REQUIRE(sum.get() == static_cast<std::int64_t>(k));
            }
            double const firstMs = millisSince(began) / static_cast<double>(inner);

            Computed<std::int64_t> const sum{runtime, [&] {
                                                 ++runs;
                                                 reads = 0;
                                                 std::int64_t total = 0;
                                                 for (auto const& signal : sources.signals) {
                                                     total += signal->get();
                                                     ++reads;
                                                 }
                                                 return total;
                                             }};
            REQUIRE(sum.get() == static_cast<std::int64_t>(k));
            std::size_t const runsBefore = runs;
            seen.liveBefore = runtime.core()->liveNodes();
            began = Clock::now();
            for (std::size_t i = 0; i < inner; ++i) {
                sources.signals.front()->set(static_cast<int>(i) + 2);
                static_cast<void>(sum.get());
            }
            double const againMs = millisSince(began) / static_cast<double>(inner);
            REQUIRE(runs - runsBefore == inner);
            seen.readsPerRun = reads;
            seen.runs = runs;
            if (run > 0) {  // the first pass is warm-up
                first.push_back(firstMs);
                again.push_back(againMs);
            }
        }
        {
            Owner owner;
            Runtime runtime{owner};
            {
                Sources const sources{runtime, k};
                Computed<int> const probe{runtime, [&] { return sources.signals.front()->get(); }};
                static_cast<void>(probe.get());
            }
            seen.liveAfter = runtime.core()->liveNodes();
        }
        firsts.emplace_back(k, std::move(first));
        recomputes.emplace_back(k, std::move(again));
        counts.emplace_back(k, seen);
    }
    for (auto const& [k, samples] : firsts) {
        printRow("first read", k, samples);
    }
    printHeader("One computed over k sources: recompute after one source changed", "source");
    for (auto const& [k, samples] : recomputes) {
        printRow("recompute after one write", k, samples);
    }
    for (std::size_t i = 0; i < kSources.size(); ++i) {
        std::size_t const k = kSources.at(i);
        for (auto const& [name, samples] : {std::pair{"first read", &firsts.at(i).second},
                                            std::pair{"recompute after one write", &recomputes.at(i).second}}) {
            morph::bench::Case bench{"reactive", std::string{"one computed over k sources: "} + name};
            bench.param("sources", k);
            bench.time("wall", *samples, "ms");
            bench.time("wall per source", perUnit(*samples, static_cast<double>(k), 1e6), "ns");
            bench.count("sources read per run", static_cast<double>(counts.at(i).second.readsPerRun));
        }
        morph::bench::Case bench{"reactive", "one computed over k sources: nodes"};
        bench.param("sources", k);
        bench.count("nodes alive while read", static_cast<double>(counts.at(i).second.liveBefore));
        bench.count("nodes alive after teardown", static_cast<double>(counts.at(i).second.liveAfter));
    }
}

// N effects reading one signal, destroyed one by one: oldest first (the order a vector of them is cleared in) and
// newest first (the order `Scope::clear` destroys what it owns, which is how a closing screen tears its observers
// down). Each destructor removes the node from the signal's observer list, so the position it holds there decides
// what the removal costs.
TEST_CASE("reactive benchmark: teardown of N observers of one signal", "[.benchmark][reactive]") {
    constexpr std::array<std::size_t, 3> kObservers{1000, 10000, 100000};
    enum class Order : std::uint8_t { OldestFirst, NewestFirst };
    for (auto const order : {Order::OldestFirst, Order::NewestFirst}) {
        std::string const name = order == Order::OldestFirst ? "oldest first" : "newest first";
        printHeader(("Teardown of N observers of one signal, " + name).c_str(), "observer");
        std::vector<std::pair<std::size_t, std::vector<double>>> subscribes;
        std::vector<std::pair<std::size_t, std::vector<double>>> teardowns;
        std::vector<std::array<std::size_t, 3>> counts;
        for (std::size_t const n : kObservers) {
            std::vector<double> subscribe;
            std::vector<double> teardown;
            std::array<std::size_t, 3> seen{};
            for (int run = 0; run < (runsFor(n) / 2) + 1; ++run) {
                Owner owner;
                Runtime runtime{owner};
                Signal<int> shared{runtime, 0};
                std::size_t reads = 0;
                std::vector<std::unique_ptr<Effect>> held;
                Scope scope{runtime};
                auto began = Clock::now();
                if (order == Order::OldestFirst) {
                    held.reserve(n);
                    for (std::size_t i = 0; i < n; ++i) {
                        held.push_back(std::make_unique<Effect>(runtime, [&] {
                            static_cast<void>(shared.get());
                            ++reads;
                        }));
                    }
                } else {
                    for (std::size_t i = 0; i < n; ++i) {
                        scope.effect([&] {
                            static_cast<void>(shared.get());
                            ++reads;
                        });
                    }
                }
                double const subscribeMs = millisSince(began);
                seen = {reads, runtime.core()->liveNodes(), 0};
                began = Clock::now();
                if (order == Order::OldestFirst) {
                    for (auto& effect : held) {
                        effect.reset();
                    }
                } else {
                    scope.clear();
                }
                double const teardownMs = millisSince(began);
                seen.at(2) = runtime.core()->liveNodes();
                if (run > 0) {  // the first pass is warm-up
                    subscribe.push_back(subscribeMs);
                    teardown.push_back(teardownMs);
                }
            }
            subscribes.emplace_back(n, std::move(subscribe));
            teardowns.emplace_back(n, std::move(teardown));
            counts.push_back(seen);
        }
        for (auto const& [n, samples] : teardowns) {
            printRow("teardown, " + name, n, samples);
        }
        for (std::size_t i = 0; i < kObservers.size(); ++i) {
            std::size_t const n = kObservers.at(i);
            morph::bench::Case bench{"reactive", "teardown of N observers of one signal"};
            bench.param("observers", n);
            bench.param("order", name);
            bench.time("subscribe wall", subscribes.at(i).second, "ms");
            bench.time("subscribe wall per observer", perUnit(subscribes.at(i).second, static_cast<double>(n), 1e6),
                       "ns");
            bench.time("teardown wall", teardowns.at(i).second, "ms");
            bench.time("teardown wall per observer", perUnit(teardowns.at(i).second, static_cast<double>(n), 1e6),
                       "ns");
            bench.count("observer runs", static_cast<double>(counts.at(i).at(0)));
            bench.count("nodes alive before teardown", static_cast<double>(counts.at(i).at(1)));
            bench.count("nodes alive after teardown", static_cast<double>(counts.at(i).at(2)));
        }
    }
}

namespace {

// A runtime and what is built on it, at stable addresses: the computations read the signals by reference.
struct ReactiveRig {
    Owner owner;
    Runtime runtime{owner};
    Signal<int> shared{runtime, 0};
    std::unique_ptr<Sources> sources;
    std::unique_ptr<Computed<std::int64_t>> sum;
    std::vector<std::unique_ptr<Effect>> effects;
    std::size_t reads = 0;
};

std::int64_t totalOf(Sources const& sources) {
    std::int64_t total = 0;
    for (auto const& signal : sources.signals) {
        total += signal->get();
    }
    return total;
}

}  // namespace

// Retired instructions of the reactive graph: a computed over 1,000 sources read for the first time and recomputed
// after one source changed, one write reaching 10,000 observers, and the teardown of those observers. The rigs are
// built before the counted region.
TEST_CASE("reactive benchmark: instructions per source read and per observer notified",
          "[.benchmark][reactive][instructions]") {
    constexpr std::size_t kSources = 1000;
    constexpr std::size_t kObservers = 10000;
    morph::bench::Case bench{"reactive", "instructions of the reactive graph"};
    auto const withSources = [&] {
        auto rig = std::make_unique<ReactiveRig>();
        rig->sources = std::make_unique<Sources>(rig->runtime, kSources);
        return rig;
    };
    auto const makeSum = [](ReactiveRig& rig) {
        rig.sum = std::make_unique<Computed<std::int64_t>>(rig.runtime, [&rig] { return totalOf(*rig.sources); });
    };
    morph::bench::recordInstructions(bench, "instructions per source, first read", kSources,
                                     morph::bench::kDefaultInstructionTolerance, withSources,
                                     [&](std::unique_ptr<ReactiveRig>& rig) {
                                         makeSum(*rig);
                                         if (std::cmp_not_equal(rig->sum->get(), kSources)) {
                                             std::abort();
                                         }
                                     });
    morph::bench::recordInstructions(
        bench, "instructions per source, recompute after one write", kSources,
        morph::bench::kDefaultInstructionTolerance,
        [&] {
            auto rig = withSources();
            makeSum(*rig);
            static_cast<void>(rig->sum->get());
            return rig;
        },
        [](std::unique_ptr<ReactiveRig>& rig) {
            rig->sources->signals.front()->set(2);
            static_cast<void>(rig->sum->get());
        });
    auto const withObservers = [&] {
        auto rig = std::make_unique<ReactiveRig>();
        rig->effects.reserve(kObservers);
        for (std::size_t i = 0; i < kObservers; ++i) {
            rig->effects.push_back(std::make_unique<Effect>(rig->runtime, [r = rig.get()] {
                static_cast<void>(r->shared.get());
                ++r->reads;
            }));
        }
        return rig;
    };
    morph::bench::recordInstructions(bench, "instructions per observer notified by one write", kObservers,
                                     morph::bench::kDefaultInstructionTolerance, withObservers,
                                     [](std::unique_ptr<ReactiveRig>& rig) {
                                         rig->shared.set(1);
                                         rig->owner.runAll(1'000'000);
                                         if (rig->reads < 2 * kObservers) {
                                             std::abort();
                                         }
                                     });
    morph::bench::recordInstructions(bench, "instructions per observer torn down", kObservers,
                                     morph::bench::kDefaultInstructionTolerance, withObservers,
                                     [](std::unique_ptr<ReactiveRig>& rig) {
                                         for (auto& effect : rig->effects) {
                                             effect.reset();
                                         }
                                     });
}
