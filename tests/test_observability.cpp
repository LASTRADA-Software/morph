// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <latch>
#include <memory>
#include <morph/core/observability.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "test_support.hpp"

// Every case here installs a sink or reads the process-wide state, which a build
// with MORPH_ENABLE_OBSERVABILITY=OFF does not have.
#ifndef MORPH_OBSERVABILITY_DISABLED

using ObserveGuard = morph::observe::ScopedObserveOverride;

// ── morph::observe::setMetricSink / metricsEnabled ────────────────────────────

TEST_CASE("morph::observe::detail::emitRefusal never throws into the refusal path", "[observability]") {
    // Checked at run time rather than with a static assertion, so a throwing declaration fails this test instead of
    // the whole binary's build.
    bool const nothrow = noexcept(morph::observe::detail::emitRefusal(morph::observe::RefusalReason::busy));
    CHECK(nothrow);
}

TEST_CASE("morph::observe::metricsEnabled: false with no sink installed", "[observability]") {
    ObserveGuard guard;
    morph::observe::setMetricSink(nullptr);
    REQUIRE_FALSE(morph::observe::metricsEnabled());
}

TEST_CASE("morph::observe::setMetricSink: installing a sink enables metricsEnabled", "[observability]") {
    ObserveGuard guard;
    morph::observe::setMetricSink([](const morph::observe::MetricEvent&) {});
    REQUIRE(morph::observe::metricsEnabled());
}

TEST_CASE("morph::observe::detail::emitMetric: sink receives metric, value, and tags", "[observability]") {
    ObserveGuard guard;
    morph::observe::Metric capturedMetric = morph::observe::Metric::executeErrors;
    double capturedValue = 0.0;
    std::vector<std::pair<std::string, std::string>> capturedTags;

    morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
        capturedMetric = evt.metric;
        capturedValue = evt.value;
        for (auto& [key, val] : evt.tags) {
            capturedTags.emplace_back(std::string{key}, std::string{val});
        }
    });

    std::array<std::pair<std::string_view, std::string_view>, 1> const tags{{{"modelType", "Account"}}};
    morph::observe::detail::emitMetric(morph::observe::Metric::executeLatencyMs, 12.5, tags);

    REQUIRE(capturedMetric == morph::observe::Metric::executeLatencyMs);
    REQUIRE(capturedValue == 12.5);
    REQUIRE(capturedTags.size() == 1);
    REQUIRE(capturedTags[0].first == "modelType");
    REQUIRE(capturedTags[0].second == "Account");
}

TEST_CASE("morph::observe::detail::emitMetric: no sink installed is a silent no-op", "[observability]") {
    ObserveGuard guard;
    morph::observe::setMetricSink(nullptr);
    morph::observe::detail::emitMetric(morph::observe::Metric::registerCount, 1.0);
    REQUIRE_FALSE(morph::observe::metricsEnabled());
}

// ── morph::observe::setTraceSink / detail::beginSpan / detail::endSpan ───────

TEST_CASE("morph::observe::detail::beginSpan: returns 0 sentinel with no trace sink installed", "[observability]") {
    ObserveGuard guard;
    morph::observe::setTraceSink({});
    REQUIRE(morph::observe::detail::beginSpan("req-1", "Account", "Deposit") == 0);
}

TEST_CASE("morph::observe::setTraceSink: beginSpan/endSpan pair carries id and ok flag", "[observability]") {
    ObserveGuard guard;
    std::string capturedRequestId;
    std::string capturedModelType;
    std::string capturedActionType;
    morph::observe::SpanId endedId = 0;
    bool endedOk = false;

    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan =
            [&](std::string_view requestId, std::string_view modelType, std::string_view actionType) {
                capturedRequestId = requestId;
                capturedModelType = modelType;
                capturedActionType = actionType;
                return morph::observe::SpanId{42};
            },
        .endSpan =
            [&](morph::observe::SpanId id, bool ok) {
                endedId = id;
                endedOk = ok;
            },
    });

    auto const spanId = morph::observe::detail::beginSpan("req-1", "Account", "Deposit");
    REQUIRE(spanId == 42);
    REQUIRE(capturedRequestId == "req-1");
    REQUIRE(capturedModelType == "Account");
    REQUIRE(capturedActionType == "Deposit");

    morph::observe::detail::endSpan(spanId, true);
    REQUIRE(endedId == 42);
    REQUIRE(endedOk);
}

TEST_CASE("morph::observe::setTraceSink: a sink missing either callback stays disabled", "[observability]") {
    ObserveGuard guard;
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{7}; },
        .endSpan = nullptr,
    });
    REQUIRE(morph::observe::detail::beginSpan("req", "M", "A") == 0);
}

TEST_CASE("morph::observe::detail::endSpan: a span that outlives its sink ends nowhere", "[observability]") {
    ObserveGuard const guard;
    int ended = 0;
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{3}; },
        .endSpan = [&ended](morph::observe::SpanId, bool) { ++ended; },
    });
    auto const span = morph::observe::detail::beginSpan("req", "M", "A");
    REQUIRE(span == 3);
    morph::observe::setTraceSink({});
    REQUIRE_NOTHROW(morph::observe::detail::endSpan(span, true));
    CHECK(ended == 0);
}

TEST_CASE("morph::observe::detail::endSpan: sentinel id 0 is always a no-op", "[observability]") {
    ObserveGuard guard;
    bool endCalled = false;
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{1}; },
        .endSpan = [&](morph::observe::SpanId, bool) { endCalled = true; },
    });
    morph::observe::detail::endSpan(0, true);
    REQUIRE_FALSE(endCalled);
}

// ── morph::observe::ScopedObserveOverride ─────────────────────────────────────

TEST_CASE("morph::observe::ScopedObserveOverride: restores previous sinks on scope exit", "[observability]") {
    morph::observe::setMetricSink(nullptr);
    morph::observe::setTraceSink({});
    REQUIRE_FALSE(morph::observe::metricsEnabled());
    {
        ObserveGuard guard;
        morph::observe::setMetricSink([](const morph::observe::MetricEvent&) {});
        morph::observe::setTraceSink(morph::observe::TraceSink{
            .beginSpan = [](std::string_view, std::string_view,
                            std::string_view) { return morph::observe::SpanId{1}; },
            .endSpan = [](morph::observe::SpanId, bool) {},
        });
        REQUIRE(morph::observe::metricsEnabled());
    }
    REQUIRE_FALSE(morph::observe::metricsEnabled());
    REQUIRE(morph::observe::detail::beginSpan("r", "m", "a") == 0);
}

// Mutation: skip saving an installed sink (the guard's exit leaves no sink instead of the outer one).
TEST_CASE("morph::observe::ScopedObserveOverride: hands back the sinks installed before it", "[observability]") {
    ObserveGuard outer;
    int outerMetrics = 0;
    morph::observe::setMetricSink([&outerMetrics](const morph::observe::MetricEvent&) { ++outerMetrics; });
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{7}; },
        .endSpan = [](morph::observe::SpanId, bool) {},
    });
    {
        ObserveGuard inner;
        morph::observe::setMetricSink(nullptr);
        morph::observe::setTraceSink({});
        REQUIRE_FALSE(morph::observe::metricsEnabled());
    }
    morph::observe::detail::emitMetric(morph::observe::Metric::executeErrors, 1.0);
    CHECK(outerMetrics == 1);
    CHECK(morph::observe::detail::beginSpan("r", "m", "a") == 7);
}

TEST_CASE("morph::observe::ScopedObserveOverride: works in a process that never installed a sink", "[observability]") {
    // No sink and a removed sink are the same state, so removing them reaches the one a process starts in.
    morph::observe::setMetricSink(nullptr);
    morph::observe::setTraceSink({});
    {
        ObserveGuard const guard;
        morph::observe::setMetricSink([](const morph::observe::MetricEvent&) {});
        morph::observe::setTraceSink(morph::observe::TraceSink{
            .beginSpan = [](std::string_view, std::string_view,
                            std::string_view) { return morph::observe::SpanId{1}; },
            .endSpan = [](morph::observe::SpanId, bool) {},
        });
        REQUIRE(morph::observe::metricsEnabled());
    }
    CHECK_FALSE(morph::observe::metricsEnabled());
    CHECK(morph::observe::detail::beginSpan("r", "m", "a") == 0);
}

// ── Thread safety ─────────────────────────────────────────────────────────────

TEST_CASE("concurrent metric emission is thread-safe", "[observability]") {
    ObserveGuard guard;
    std::atomic<int> count{0};
    morph::observe::setMetricSink(
        [&](const morph::observe::MetricEvent&) { count.fetch_add(1, std::memory_order_relaxed); });

    constexpr int numThreads = 8;
    constexpr int emitsPerThread = 200;
    std::vector<std::thread> threads;
    threads.reserve(numThreads);
    for (int i = 0; i < numThreads; ++i) {
        threads.emplace_back([&] {
            for (int j = 0; j < emitsPerThread; ++j) {
                morph::observe::detail::emitMetric(morph::observe::Metric::executeLatencyMs, 1.0);
            }
        });
    }
    for (auto& thr : threads) {
        thr.join();
    }
    REQUIRE(count.load() == numThreads * emitsPerThread);
}

// ── Sinks are host code: they must not be able to break the framework ────────

TEST_CASE("morph::observe::detail::emitMetric: a throwing sink is contained", "[observability]") {
    ObserveGuard const guard;
    bool called = false;
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent&) {
        called = true;
        throw std::runtime_error("sink blew up");
    });
    // Must not propagate. LocalBackend::execute emits metrics *before* it
    // settles the caller's Completion, so an escaping exception would skip
    // setValue/setException entirely and hang that caller forever.
    REQUIRE_NOTHROW(morph::observe::detail::emitMetric(morph::observe::Metric::executeErrors, 1.0));
    REQUIRE(called);
}

TEST_CASE("morph::observe::detail::beginSpan/endSpan: a throwing sink is contained", "[observability]") {
    ObserveGuard const guard;
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) -> morph::observe::SpanId {
            throw std::runtime_error("begin blew up");
        },
        .endSpan = [](morph::observe::SpanId, bool) { throw std::runtime_error("end blew up"); },
    });
    morph::observe::SpanId span{99};
    REQUIRE_NOTHROW(span = morph::observe::detail::beginSpan("req", "M", "A"));
    // A failed beginSpan degrades to the sentinel every call site already handles.
    REQUIRE(span == 0);
    REQUIRE_NOTHROW(morph::observe::detail::endSpan(1, true));
}

TEST_CASE("morph::observe::detail::emitMetric: a re-entrant sink does not self-deadlock", "[observability]") {
    ObserveGuard const guard;
    // The sink used to be invoked while holding the state mutex, so a sink that
    // emitted a metric of its own deadlocked on a non-recursive std::mutex.
    std::atomic<int> depth{0};
    std::atomic<int> calls{0};
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent&) {
        calls.fetch_add(1);
        if (depth.fetch_add(1) == 0) {
            morph::observe::detail::emitMetric(morph::observe::Metric::registerCount, 1.0);
        }
        depth.fetch_sub(1);
    });
    REQUIRE_NOTHROW(morph::observe::detail::emitMetric(morph::observe::Metric::executeErrors, 1.0));
    REQUIRE(calls.load() == 2);
}

TEST_CASE("morph::observe: a sink that reinstalls itself does not self-deadlock", "[observability]") {
    ObserveGuard const guard;
    // setMetricSink takes the same mutex emitMetric used to hold across the call.
    std::atomic<int> calls{0};
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent&) {
        if (calls.fetch_add(1) == 0) {
            morph::observe::setMetricSink(nullptr);
        }
    });
    REQUIRE_NOTHROW(morph::observe::detail::emitMetric(morph::observe::Metric::executeErrors, 1.0));
    REQUIRE(calls.load() == 1);
    REQUIRE_FALSE(morph::observe::metricsEnabled());
}

// ── Many threads, and the life of a replaced sink ────────────────────────────

namespace {

// Counts how many of its kind exist, so a test can see when a sink dies. Copies count too: a sink is copied into its
// `std::function`.
struct Alive {
    explicit Alive(std::atomic<int>& counter) : count{&counter} { counter.fetch_add(1); }
    Alive(Alive const& other) : count{other.count} { count->fetch_add(1); }
    Alive(Alive&& other) noexcept : count{other.count} { count->fetch_add(1); }
    Alive& operator=(Alive const&) = delete;
    Alive& operator=(Alive&&) = delete;
    ~Alive() { count->fetch_sub(1); }
    std::atomic<int>* count;
};

void emitOne() { morph::observe::detail::emitMetric(morph::observe::Metric::executeErrors, 1.0); }

}  // namespace

// Two threads that emit at once must not write one lock or one reference count. The count is what a test can see: the
// reference one thread holds must not show in the count of the other's.
// Mutation: one shard.
TEST_CASE("morph::observe: two threads hold separate references to one sink", "[observability]") {
    ObserveGuard const guard;
    morph::observe::setMetricSink([](const morph::observe::MetricEvent&) {});
    auto const& slot = morph::observe::detail::observeState().metrics;
    std::shared_ptr<const morph::observe::MetricSink> first;
    std::shared_ptr<const morph::observe::MetricSink> second;
    // Threads take the shards in turn, so two started one after the other have different ones.
    std::thread{[&] { first = slot.acquire(); }}.join();
    REQUIRE(first != nullptr);
    long const alone = first.use_count();
    std::thread{[&] { second = slot.acquire(); }}.join();
    CHECK(second.get() == first.get());
    CHECK(first.use_count() == alone);
    CHECK(second.use_count() == alone);
}

TEST_CASE("morph::observe: after a sink is installed every thread reaches it and none the old one",
          "[observability]") {
    ObserveGuard const guard;
    using Slot = std::remove_reference_t<decltype(morph::observe::detail::observeState().metrics)>;
    std::atomic<int> first{0};
    std::atomic<int> second{0};
    // More threads than shards, alive at the same time across the replacement.
    constexpr std::size_t kThreads = Slot::kShards + 4;
    std::barrier step{static_cast<std::ptrdiff_t>(kThreads) + 1};
    morph::observe::setMetricSink([&first](const morph::observe::MetricEvent&) { first.fetch_add(1); });
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (std::size_t i = 0; i < kThreads; ++i) {
        threads.emplace_back([&step] {
            for (int round = 0; round < 3; ++round) {
                step.arrive_and_wait();
                emitOne();
                step.arrive_and_wait();
            }
        });
    }
    auto const round = [&step] {
        step.arrive_and_wait();
        step.arrive_and_wait();
    };
    round();
    CHECK(first.load() == static_cast<int>(kThreads));
    morph::observe::setMetricSink([&second](const morph::observe::MetricEvent&) { second.fetch_add(1); });
    round();
    CHECK(first.load() == static_cast<int>(kThreads));
    CHECK(second.load() == static_cast<int>(kThreads));
    morph::observe::setMetricSink(nullptr);
    round();
    CHECK(second.load() == static_cast<int>(kThreads));
    for (auto& thread : threads) {
        thread.join();
    }
}

TEST_CASE("morph::observe: a replaced sink is destroyed by the replacement when no call is inside it",
          "[observability]") {
    ObserveGuard const guard;
    std::atomic<int> alive{0};
    morph::observe::setMetricSink([probe = Alive{alive}](const morph::observe::MetricEvent&) {});
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [probe = Alive{alive}](std::string_view, std::string_view,
                                            std::string_view) { return morph::observe::SpanId{1}; },
        .endSpan = [probe = Alive{alive}](morph::observe::SpanId, bool) {},
    });
    REQUIRE(alive.load() == 3);
    // A thread that has used the sinks, is still alive and emits no more must not keep them.
    std::latch used{1};
    std::latch finish{1};
    std::thread bystander{[&] {
        emitOne();
        morph::observe::detail::endSpan(morph::observe::detail::beginSpan("r", "m", "a"), true);
        used.count_down();
        finish.wait();
    }};
    used.wait();
    for (int i = 0; i < 100; ++i) {
        // A host that toggles its sink keeps one at a time.
        morph::observe::setMetricSink([probe = Alive{alive}](const morph::observe::MetricEvent&) {});
        CHECK(alive.load() == 3);
    }
    morph::observe::setMetricSink(nullptr);
    CHECK(alive.load() == 2);
    morph::observe::setTraceSink({});
    CHECK(alive.load() == 0);
    finish.count_down();
    bystander.join();
}

TEST_CASE("morph::observe: a sink replaced while a call is inside it lives until that call returns",
          "[observability]") {
    ObserveGuard const guard;
    std::atomic<int> alive{0};
    std::latch inside{1};
    std::latch leave{1};
    std::atomic<int> aliveAtReturn{-1};
    morph::observe::setMetricSink([&, probe = Alive{alive}](const morph::observe::MetricEvent&) {
        inside.count_down();
        leave.wait();
        aliveAtReturn.store(probe.count->load());
    });
    std::thread emitter{[] { emitOne(); }};
    inside.wait();
    morph::observe::setMetricSink(nullptr);  // does not wait for the call
    CHECK(alive.load() == 1);
    leave.count_down();
    emitter.join();
    CHECK(aliveAtReturn.load() == 1);
    CHECK(alive.load() == 0);
}

TEST_CASE("morph::observe: a sink whose destructor emits and installs does not deadlock", "[observability]") {
    ObserveGuard const guard;
    std::atomic<int> reached{0};
    auto onDestroy = std::shared_ptr<void>{nullptr, [&reached](void*) {
                                               emitOne();  // reaches the sink that replaced this one
                                               morph::observe::setMetricSink(nullptr);
                                               reached.fetch_add(10);
                                           }};
    morph::observe::setMetricSink([held = std::move(onDestroy)](const morph::observe::MetricEvent&) {});
    morph::observe::setMetricSink([&reached](const morph::observe::MetricEvent&) { reached.fetch_add(1); });
    CHECK(reached.load() == 11);
    CHECK_FALSE(morph::observe::metricsEnabled());
}

TEST_CASE("morph::observe: sinks are replaced and removed while threads emit", "[observability][stress]") {
    ObserveGuard const guard;
    std::atomic<int> alive{0};
    std::atomic<bool> stop{false};
    std::atomic<int> dead{0};
    auto const install = [&] {
        morph::observe::setMetricSink([&dead, probe = Alive{alive}](const morph::observe::MetricEvent&) {
            // A sink called after its destruction would find its count gone.
            dead.fetch_add(probe.count->load() > 0 ? 0 : 1);
        });
    };
    install();
    std::vector<std::thread> threads;
    threads.reserve(6);
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&stop] {
            while (!stop.load()) {
                emitOne();
                // An emitter that never lets go starves the installers where one thread runs at a time (memcheck).
                std::this_thread::yield();
            }
        });
    }
    // Fewer rounds where each costs that many times more: they explore the same interleavings.
    int const rounds = std::max(1, 500 / morph::testing::timeoutScale());
    for (int i = 0; i < 2; ++i) {
        threads.emplace_back([&] {
            for (int round = 0; round < rounds; ++round) {
                round % 5 == 4 ? morph::observe::setMetricSink(nullptr) : install();
            }
        });
    }
    threads[4].join();
    threads[5].join();
    stop.store(true);
    for (int i = 0; i < 4; ++i) {
        threads[static_cast<std::size_t>(i)].join();
    }
    CHECK(dead.load() == 0);
    // The two installers ran at once; whichever came last, every thread must agree on it.
    morph::observe::setMetricSink(nullptr);
    CHECK(alive.load() == 0);
}

#endif  // MORPH_OBSERVABILITY_DISABLED
