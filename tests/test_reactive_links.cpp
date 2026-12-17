// SPDX-License-Identifier: Apache-2.0
//
// The links between nodes as they are made, replaced and dropped: each end of a link knows its place at the other
// end, so these cases move those places about and check that every later write still reaches exactly the Effects it
// should, in flush order.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/signal.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "test_support.hpp"

namespace {

using morph::reactive::Computed;
using morph::reactive::Effect;
using morph::reactive::Runtime;
using morph::reactive::Signal;
using Owner = morph::testing::StepExecutor;

// How many sources the innermost run has recorded so far.
std::size_t recorded(Runtime& runtime) {
    auto const* const frame = runtime.core()->tracking();
    return frame == nullptr ? 0 : frame->reads().size();
}

}  // namespace

// The read mark is one per source and every open run uses it, so a nested run that reads the same source replaces it.
// Mutation: ~TrackingFrame leaving the nested run's mark in place, or resetting it to zero: the third read records the
// source a second time.
TEST_CASE("reactive::TrackingFrame: a nested run reading the same source leaves the outer run's record",
          "[reactive]") {
    Owner owner;
    Runtime runtime{owner};
    Signal<int> filler{runtime, 0};
    Signal<int> shared{runtime, 1};
    Signal<bool> reading{runtime, true};
    std::size_t innerRecorded = 0;
    Computed<int> const inner{runtime, [&] {
                                  int const value = shared.get() + shared.get();
                                  innerRecorded = recorded(runtime);
                                  return value;
                              }};
    std::size_t outerRecorded = 0;
    int runs = 0;
    Effect const outer{runtime, [&] {
                           ++runs;
                           if (!reading.get()) {
                               return;
                           }
                           static_cast<void>(filler.get());
                           static_cast<void>(shared.get());
                           static_cast<void>(inner.get());
                           static_cast<void>(shared.get());
                           static_cast<void>(runtime.untracked([&] { return shared.get(); }));
                           static_cast<void>(shared.get());
                           outerRecorded = recorded(runtime);
                       }};
    CHECK(innerRecorded == 1);
    CHECK(outerRecorded == 4);  // reading, filler, shared, inner
    CHECK(recorded(runtime) == 0);

    shared.set(2);
    owner.runAll();
    CHECK(runs == 2);
    CHECK(outerRecorded == 4);

    reading.set(false);
    owner.runAll();
    CHECK(runs == 3);
    shared.set(3);  // nothing of the outer run's record is left on it
    owner.runAll();
    CHECK(runs == 3);
    CHECK(inner.get() == 6);  // and the inner run's is
}

// A Computed's first run, nested in an Effect's, reads a source the Effect reads only afterwards. The Computed hands
// that source back its read mark as it links it, and the Effect's later read must record it. The Computed's value does
// not change with the source, so only the Effect's own link wakes it. Mutation: the first run's linking leaving the
// nested mark in place: the Effect then never links the source.
TEST_CASE("reactive::TrackingFrame: a source a nested first run read is recorded by the run around it afterwards",
          "[reactive]") {
    Owner owner;
    Runtime runtime{owner};
    Signal<int> shared{runtime, 1};
    Computed<bool> const large{runtime, [&] { return shared.get() > 100; }};
    std::size_t outerRecorded = 0;
    int runs = 0;
    Effect const outer{runtime, [&] {
                           ++runs;
                           static_cast<void>(large.get());
                           static_cast<void>(shared.get());
                           outerRecorded = recorded(runtime);
                       }};
    CHECK(outerRecorded == 2);  // large, shared
    CHECK(recorded(runtime) == 0);

    shared.set(2);
    owner.runAll();
    CHECK(runs == 2);
    CHECK(outerRecorded == 2);
    CHECK_FALSE(large.get());
}

// Mutation: RuntimeCore::forget clearing only the topmost entry of a destroyed source: the outer run then links to it.
TEST_CASE("reactive::TrackingFrame: a source destroyed while two open runs have read it leaves both", "[reactive]") {
    Owner owner;
    Runtime runtime{owner};
    auto doomed = std::make_unique<Signal<int>>(runtime, 1);
    Signal<int> kept{runtime, 1};
    Computed<int> const inner{runtime, [&] {
                                  int const value = (doomed ? doomed->get() : 0) + kept.get();
                                  doomed.reset();
                                  return value;
                              }};
    int runs = 0;
    std::vector<bool> alive;  // per source the first run recorded
    Effect const outer{runtime, [&] {
                           ++runs;
                           if (doomed) {
                               static_cast<void>(doomed->get());
                           }
                           static_cast<void>(inner.get());
                           if (runs == 1) {
                               for (auto const& read : runtime.core()->tracking()->reads()) {
                                   alive.push_back(read.source != nullptr);
                               }
                           }
                       }};
    CHECK(runs == 1);
    CHECK(alive == std::vector<bool>{false, true});  // doomed, inner
    CHECK(doomed == nullptr);
    kept.set(5);
    owner.runAll();
    CHECK(runs == 2);
    CHECK(inner.get() == 5);
}

// The order a pull visits sources in is the order the last run read them in, whatever was destroyed since.
// Mutation: ~Node filling a source's slot with the observer's last one, as it does an observer's.
TEST_CASE("reactive::Computed: destroying one source keeps the order the others are pulled in", "[reactive]") {
    constexpr std::size_t kSources = 5;
    auto const victim = static_cast<std::size_t>(GENERATE(Catch::Generators::range(0, static_cast<int>(kSources))));
    Owner owner;
    Runtime runtime{owner};
    Signal<int> root{runtime, 0};
    std::vector<std::size_t> pulled;
    std::vector<std::unique_ptr<Computed<int>>> sources;
    sources.reserve(kSources);
    for (std::size_t i = 0; i < kSources; ++i) {
        sources.push_back(std::make_unique<Computed<int>>(runtime, [&, i] {
            pulled.push_back(i);
            return root.get() * 0;  // never changes, so the pull visits every source
        }));
    }
    int runs = 0;
    Effect const effect{runtime, [&] {
                            ++runs;
                            for (auto const& source : sources) {
                                static_cast<void>(source->get());
                            }
                        }};
    sources.at(victim).reset();
    pulled.clear();
    root.set(1);
    owner.runAll();
    std::vector<std::size_t> expected;
    for (std::size_t i = 0; i < kSources; ++i) {
        if (i != victim) {
            expected.push_back(i);
        }
    }
    CHECK(pulled == expected);
    CHECK(runs == 1);
}

// Mutation: RuntimeCore::unqueue moving the last node into the hole without sifting it up, or without sifting it down.
TEST_CASE("reactive::Runtime: many queued Effects destroyed by one leave the rest in flush order", "[reactive]") {
    constexpr std::size_t kEffects = 64;
    int const seed = GENERATE(Catch::Generators::range(0, 50));
    // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp) -- fixed seeds keep it reproducible
    std::mt19937 rng{static_cast<unsigned>(seed)};
    Owner owner;
    Runtime runtime{owner};
    Signal<int> value{runtime, 0};
    std::vector<std::pair<std::size_t, std::size_t>> ran;  // depth, then creation
    std::vector<std::pair<std::size_t, std::size_t>> expected;
    std::vector<std::unique_ptr<Effect>> effects(kEffects);
    std::vector<std::size_t> victims;
    Effect const killer{runtime, [&] {
                            if (value.get() != 0) {
                                for (auto const victim : victims) {
                                    effects.at(victim).reset();
                                }
                            }
                        }};
    for (std::size_t i = 0; i < kEffects; ++i) {
        std::size_t const depth = rng() % 8;
        effects.at(i) = std::make_unique<Effect>(
            runtime,
            [&, i, depth] {
                if (value.get() != 0) {
                    ran.emplace_back(depth, i);
                }
            },
            depth);
        if (rng() % 2 == 0) {
            victims.push_back(i);
        } else {
            expected.emplace_back(depth, i);
        }
    }
    std::ranges::shuffle(victims, rng);
    std::ranges::sort(expected);
    value.set(1);
    owner.runAll();
    CHECK(ran == expected);
}

// Signals, Computeds over them and Effects over both, whose reads change on every run, are made and destroyed at
// random, some of them by a running Effect. After each write the Effects that ran must be exactly those whose last run
// read what was written, in creation order: a link whose two ends disagree loses a run, adds one, or crashes.
// Mutations: dropObserver not telling the moved link its new slot; adoptSources not re-slotting a link it keeps.
TEST_CASE("reactive::Runtime: random links, unlinks and destructions reach exactly the last readers", "[reactive]") {
    constexpr std::size_t kSignals = 12;
    constexpr std::size_t kComputeds = 8;
    constexpr std::size_t kEffects = 24;
    int const seed = GENERATE(Catch::Generators::range(0, 40));
    // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp) -- fixed seeds keep it reproducible
    std::mt19937 rng{static_cast<unsigned>(seed)};
    auto const below = [&rng](std::size_t bound) { return static_cast<std::size_t>(rng()) % bound; };

    Owner owner;
    Runtime runtime{owner};
    struct ComputedSlot {
        std::unique_ptr<Computed<int>> node;
        std::size_t over = 0;  // the signal it reads
    };
    struct EffectSlot {
        std::unique_ptr<Effect> node;
        std::size_t made = 0;
        std::set<std::size_t> signals;  // what its last run read, through a Computed or not
    };
    std::vector<std::unique_ptr<Signal<int>>> signals(kSignals);
    std::vector<ComputedSlot> computeds(kComputeds);
    std::vector<EffectSlot> effects(kEffects);
    std::vector<std::size_t> ran;
    std::optional<std::size_t> destroyInRun;
    std::size_t made = 0;
    int written = 0;

    auto const makeEffect = [&](std::size_t at) {
        auto& slot = effects.at(at);
        slot.node.reset();
        slot.made = ++made;
        slot.node = std::make_unique<Effect>(runtime, [&, at, id = slot.made] {
            ran.push_back(id);
            effects.at(at).signals.clear();
            if (auto const victim = std::exchange(destroyInRun, std::nullopt); victim && *victim != at) {
                effects.at(*victim).node.reset();
            }
            for (std::size_t reads = below(6); reads > 0; --reads) {
                if (auto const& signal = signals.at(below(kSignals)); below(2) == 0 && signal) {
                    static_cast<void>(signal->get());
                    effects.at(at).signals.insert(
                        static_cast<std::size_t>(std::ranges::find(signals, signal) - signals.begin()));
                } else if (auto const& computed = computeds.at(below(kComputeds)); computed.node) {
                    static_cast<void>(computed.node->get());
                    if (signals.at(computed.over)) {
                        effects.at(at).signals.insert(computed.over);
                    }
                }
            }
        });
    };

    for (int step = 0; step < 400; ++step) {
        switch (below(6)) {
            case 0: {
                auto const at = below(kSignals);
                if (signals.at(at)) {
                    signals.at(at).reset();
                    for (auto& effect : effects) {
                        effect.signals.erase(at);
                    }
                    for (auto& computed : computeds) {
                        if (computed.over == at) {
                            computed.node.reset();
                        }
                    }
                } else {
                    signals.at(at) = std::make_unique<Signal<int>>(runtime, 0);
                }
                break;
            }
            case 1: {
                auto& computed = computeds.at(below(kComputeds));
                if (computed.node) {
                    // An Effect that read the signal only through it no longer hears that signal; re-run every
                    // Effect's bookkeeping by rebuilding those that read that signal.
                    computed.node.reset();
                    for (std::size_t i = 0; i < kEffects; ++i) {
                        if (effects.at(i).node && effects.at(i).signals.contains(computed.over)) {
                            makeEffect(i);
                        }
                    }
                } else if (auto const over = below(kSignals); signals.at(over)) {
                    computed.over = over;
                    computed.node = std::make_unique<Computed<int>>(
                        runtime, [source = signals.at(over).get()] { return source->get(); });
                }
                break;
            }
            case 2:
                makeEffect(below(kEffects));
                break;
            case 3:
                effects.at(below(kEffects)).node.reset();
                break;
            default: {
                auto const at = below(kSignals);
                if (!signals.at(at)) {
                    break;
                }
                std::vector<std::pair<std::size_t, std::size_t>> due;  // made, place
                for (std::size_t i = 0; i < kEffects; ++i) {
                    if (effects.at(i).node && effects.at(i).signals.contains(at)) {
                        due.emplace_back(effects.at(i).made, i);
                    }
                }
                std::ranges::sort(due);
                if (below(3) == 0) {
                    destroyInRun = below(kEffects);
                    if (!due.empty() && due.front().second != *destroyInRun) {
                        std::erase_if(due, [&](auto const& entry) { return entry.second == *destroyInRun; });
                    }
                }
                ran.clear();
                signals.at(at)->set(++written);
                owner.runAll();
                destroyInRun.reset();
                std::vector<std::size_t> expected;
                expected.reserve(due.size());
                for (auto const& [id, place] : due) {
                    expected.push_back(id);
                }
                REQUIRE(ran == expected);
                break;
            }
        }
    }
    effects.clear();
    computeds.clear();
    signals.clear();
    CHECK(runtime.core()->liveNodes() == 0);
}

// Three Computeds linked in a ring, which the refusal of self-reads allows to form: `last` reads `first`, which reads
// `middle`, which reads `last`. The pull of `last` reruns `first`, whose read of `middle` pulls `last` again, and that
// pull reruns it. So `last` takes new sources while its outer pull is still walking the old ones.
// Mutation: Node::pull walking `_sources` by iterator, a use after free that AddressSanitizer reports here.
TEST_CASE("reactive::Computed: a pull that reaches itself through a ring survives its sources being replaced",
          "[reactive]") {
    constexpr int kFresh = 100;
    Owner owner;
    morph::testing::OwnerProbeRecorder const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    Signal<int> base{runtime, 0};
    Signal<int> other{runtime, 0};
    std::vector<std::unique_ptr<Signal<int>>> fresh;
    fresh.reserve(kFresh);
    for (int i = 0; i < kFresh; ++i) {
        fresh.push_back(std::make_unique<Signal<int>>(runtime, 1));
    }
    auto const readIfAllowed = [](Computed<int> const& source) {
        try {
            static_cast<void>(source.get());
        } catch (std::logic_error const&) {  // NOLINT(bugprone-empty-catch)
            // The read that would close the ring is refused; the links of the runs before it stay.
        }
    };
    bool replaced = false;
    int lastRuns = 0;
    Computed<int> const* firstPtr = nullptr;
    Computed<int> const last{runtime, [&] {
                                 ++lastRuns;
                                 if (!replaced) {
                                     int const own = firstPtr->get();
                                     return own + other.get();  // a source the outer walk has yet to reach
                                 }
                                 int total = 0;
                                 for (auto const& signal : fresh) {
                                     total += signal->get();
                                 }
                                 return total;
                             }};
    Computed<int> const middle{runtime, [&] {
                                   readIfAllowed(last);
                                   return 0;
                               }};
    Computed<int> const first{runtime, [&] {
                                  readIfAllowed(middle);
                                  return base.get();
                              }};
    firstPtr = &first;
    REQUIRE(first.get() == 0);
    REQUIRE(last.get() == 0);
    REQUIRE(first.get() == 0);
    replaced = true;
    lastRuns = 0;
    base.set(1);
    CHECK(last.get() == kFresh);
    CHECK(lastRuns == 1);
    fresh.back()->set(5);  // the new links are the ones in force
    CHECK(last.get() == kFresh + 4);
}

// A run that throws keeps its old sources too. They are added to what it read, so a source in both is linked once and
// every link survives the next successful run.
TEST_CASE("reactive::Effect: a failed run's sources are each linked once", "[reactive]") {
    Owner owner;
    morph::testing::OwnerProbeRecorder const probe{owner.coreExecutor()};
    Runtime runtime{owner};
    std::array<std::unique_ptr<Signal<int>>, 4> signals;
    for (auto& signal : signals) {
        signal = std::make_unique<Signal<int>>(runtime, 0);
    }
    bool fail = false;
    std::size_t runs = 0;
    Effect const effect{runtime, [&] {
                            ++runs;
                            if (fail) {
                                static_cast<void>(signals.at(3)->get());
                                static_cast<void>(signals.at(1)->get());
                                throw std::runtime_error{"refused"};
                            }
                            for (std::size_t i = 0; i < 3; ++i) {
                                if (signals.at(i)) {
                                    static_cast<void>(signals.at(i)->get());
                                }
                            }
                        }};
    fail = true;
    signals.at(0)->set(1);
    owner.runAll();
    REQUIRE(runs == 2);
    fail = false;
    signals.at(1).reset();  // one link each: no second one is left to write through
    for (std::size_t const i : {std::size_t{0}, std::size_t{2}}) {
        std::size_t const before = runs;
        signals.at(i)->set(5);
        owner.runAll();
        CHECK(runs == before + 1);
    }
    std::size_t const before = runs;
    signals.at(3)->set(5);  // read only by the failed run, which a good one has replaced
    owner.runAll();
    CHECK(runs == before);
}
