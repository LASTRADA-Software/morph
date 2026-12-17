// SPDX-License-Identifier: Apache-2.0
//
// What the reactive graph allocates, and what is left when an allocation fails. In the suite that links
// `oom_injector.cpp`; every case names OomInjector, which is how the sanitizer legs leave them out.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <morph/testing/step_executor.hpp>
#include <optional>
#include <vector>

#include "oom_injector.hpp"

namespace {

using morph::reactive::Computed;
using morph::reactive::Effect;
using morph::reactive::Runtime;
using morph::reactive::Signal;
using Owner = morph::testing::StepExecutor;

std::vector<std::unique_ptr<Signal<int>>> makeSignals(Runtime& runtime, std::size_t count) {
    std::vector<std::unique_ptr<Signal<int>>> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(std::make_unique<Signal<int>>(runtime, 1));
    }
    return out;
}

}  // namespace

// Armed at size zero, so the first allocation of any size would throw into the read. Mutation: adoptSources without
// its early return for unchanged sources, or a frame that keeps its reads in a vector of its own.
TEST_CASE("reactive::Computed: OomInjector: recomputing over the same sources allocates nothing",
          "[reactive][oom-injector]") {
    constexpr int kSources = 1000;
    Owner owner;
    Runtime runtime{owner};
    auto const signals = makeSignals(runtime, kSources);
    Computed<int> const sum{runtime, [&] {
                                int total = 0;
                                for (auto const& signal : signals) {
                                    total += signal->get();
                                }
                                return total;
                            }};
    REQUIRE(sum.get() == kSources);
    signals.front()->set(2);
    signals.back()->set(2);
    std::optional<int> recomputed;
    {
        morph::testkit::OomInjector const none{0};
        recomputed = sum.get();
    }
    CHECK(recomputed == kSources + 2);
}

// A run reads a source it keeps, one it is new to, and then one whose observer list cannot grow. Mutation:
// adoptSources not undoing the links it made: `fresh` would then wake an Effect that does not list it, and dropping
// that Effect would leave it a dangling observer.
TEST_CASE("reactive::Effect: OomInjector: a run whose sources cannot be linked keeps the links it had",
          "[reactive][oom-injector]") {
    Owner owner;
    morph::testing::OwnerProbeRecorder const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    Signal<int> dropped{runtime, 0};
    Signal<int> kept{runtime, 0};
    Signal<int> fresh{runtime, 0};
    Signal<int> crowded{runtime, 0};
    Signal<bool> second{runtime, false};
    int runs = 0;
    auto effect = std::make_unique<Effect>(runtime, [&] {
        ++runs;
        if (second.get()) {
            static_cast<void>(fresh.get());
            static_cast<void>(kept.get());
            static_cast<void>(crowded.get());
        } else {
            static_cast<void>(dropped.get());
            static_cast<void>(kept.get());
        }
    });
    // A list this long is the only one whose growth asks for this much; it fills to a power of two or to a step of
    // half its length, so the crowd grows until the next link has no room.
    constexpr std::size_t kBig = 2048;
    std::vector<std::unique_ptr<Effect>> crowd;
    crowd.reserve(4096);
    bool failed = false;
    auto const probes = [&] { return runtime.core()->misuses(); };
    while (!failed && crowd.size() < 4096) {
        crowd.push_back(std::make_unique<Effect>(runtime, [&] { static_cast<void>(crowded.get()); }));
        if (crowd.size() < 256) {
            continue;
        }
        auto const before = probes();
        second.set(true);
        {
            morph::testkit::OomInjector const big{kBig};
            owner.runAll();
        }
        failed = probes() != before;
        if (!failed) {
            second.set(false);
            owner.runAll();
        }
    }
    REQUIRE(failed);

    // The links are those of the last run that linked: dropped, kept and second.
    auto const runsAfter = [&](Signal<int>& signal, int value) {
        int const before = runs;
        signal.set(value);
        owner.runAll();
        return runs - before;
    };
    CHECK(runsAfter(fresh, 1) == 0);
    CHECK(runsAfter(dropped, 1) == 1);  // and this run links the new sources
    CHECK(runsAfter(dropped, 2) == 0);
    CHECK(runsAfter(fresh, 2) == 1);
    CHECK(runsAfter(kept, 1) == 1);
    CHECK(runsAfter(crowded, 1) == 1);
    effect.reset();
    CHECK(runsAfter(fresh, 3) == 0);
    CHECK(runsAfter(kept, 2) == 0);
    CHECK(runsAfter(crowded, 2) == 0);
}

// An Effect's first run reads one source and then one whose observer list cannot grow. Mutation: the first run's
// linking not undoing the link it made: `fresh` would then wake an Effect that lists no sources.
TEST_CASE("reactive::Effect: OomInjector: a first run whose sources cannot be linked links none",
          "[reactive][oom-injector]") {
    Owner owner;
    morph::testing::OwnerProbeRecorder const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    Signal<int> fresh{runtime, 0};
    Signal<int> crowded{runtime, 0};
    int runs = 0;
    auto const body = [&] {
        ++runs;
        static_cast<void>(fresh.get());
        static_cast<void>(crowded.get());
    };
    // The crowd grows until linking one more observer to `crowded` asks for at least kBig bytes; see the case above.
    constexpr std::size_t kBig = 2048;
    std::vector<std::unique_ptr<Effect>> crowd;
    crowd.reserve(4096);
    std::unique_ptr<Effect> first;
    while (crowd.size() < 4096) {
        crowd.push_back(std::make_unique<Effect>(runtime, [&] { static_cast<void>(crowded.get()); }));
        if (crowd.size() < 256) {
            continue;
        }
        auto const before = runtime.core()->misuses();
        {
            morph::testkit::OomInjector const big{kBig};
            first = std::make_unique<Effect>(runtime, body);
        }
        if (runtime.core()->misuses() != before) {
            break;
        }
        first.reset();
    }
    REQUIRE(first != nullptr);

    int const before = runs;
    fresh.set(1);
    owner.runAll();
    CHECK(runs == before);
    crowded.set(1);
    owner.runAll();
    CHECK(runs == before);
    first.reset();
    fresh.set(2);
    crowded.set(2);
    owner.runAll();
    CHECK(runs == before);
}
