// SPDX-License-Identifier: Apache-2.0
//
// Tests for instance subscriptions (F3).
//
// `subscribe<R>(cb)` is keyed on the **result/state type** and fires whenever an
// `R` is produced on the instance the handler is attached to — by this handler,
// by another handler sharing the instance, or by another screen entirely. It
// replaces the reactive-draft mechanism (`set<&A::field>`, `reset<A>`, and an
// action-keyed `subscribe`), whose job a stateful model does better by holding
// the draft itself; see docs/planned/instance_subscriptions.md.
//
// The subscriber names *what it renders*, not what somebody else must call to
// produce it, so adding an action that also yields an `R` never breaks an
// existing subscriber.

#include <any>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/callback_scope.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <typeindex>
#include <utility>

#include "test_support.hpp"

// ── Fixture: a stateful counter, so a subscription reports real shared state ──

/// The state type subscribers name. Produced by more than one action, which is
// Model, action and result types need **external** linkage: glaze's
// plain-aggregate reflection cannot see into an anonymous namespace, and the
// BRIDGE_REGISTER_* macros specialise templates at global scope.
// NOLINTBEGIN(misc-use-internal-linkage)
/// exactly the case result-keyed subscription exists to serve.
struct SubCounterState {
    std::int64_t value = 0;
};

/// A second, unrelated state type — used to prove types do not cross-talk.
struct SubLabelState {
    std::string text;
};

struct SubBump {
    std::int64_t id = 0;
    std::int64_t by = 0;
};

struct SubRead {
    std::int64_t id = 0;
};

struct SubLabel {
    std::int64_t id = 0;
};

struct SubExplode {
    std::int64_t id = 0;
};

struct SubCounterModel {
    std::int64_t value = 0;

    SubCounterState execute(const SubBump& act) {
        value += act.by;
        return {.value = value};
    }
    [[nodiscard]] SubCounterState execute(const SubRead& /*act*/) const { return {.value = value}; }
    [[nodiscard]] static SubLabelState execute(const SubLabel& /*act*/) { return {.text = "label"}; }
    static SubCounterState execute(const SubExplode& /*act*/) { throw std::runtime_error{"boom"}; }
};

BRIDGE_REGISTER_MODEL(SubCounterModel, "SUB_CounterModel")
BRIDGE_REGISTER_ACTION(SubCounterModel, SubBump, "SUB_Bump")
BRIDGE_REGISTER_ACTION(SubCounterModel, SubRead, "SUB_Read")
BRIDGE_REGISTER_ACTION(SubCounterModel, SubLabel, "SUB_Label")
BRIDGE_REGISTER_ACTION(SubCounterModel, SubExplode, "SUB_Explode")

BRIDGE_MODEL_KEY(SubCounterModel, SubBump, &SubBump::id);
BRIDGE_KEY_FROM(SubRead, &SubRead::id);
BRIDGE_KEY_FROM(SubLabel, &SubLabel::id);
BRIDGE_KEY_FROM(SubExplode, &SubExplode::id);
// NOLINTEND(misc-use-internal-linkage)

namespace {

using morph::bridge::AllowShared;
using morph::bridge::Bridge;
using morph::bridge::BridgeHandler;

/// Runs a completion to resolution, ignoring its value.
template <typename T>
void drain(morph::async::Completion<T> comp) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::move(comp).then([done](const T&) { done->store(true); }).onError([done](const std::exception_ptr&) {
        done->store(true);
    });
    REQUIRE(morph::testing::waitUntil([&] { return done->load(); }));
}

std::unique_ptr<morph::backend::detail::IBackend> makeLocal(morph::exec::IExecutor& pool) {
    return std::make_unique<morph::backend::LocalBackend>(pool);
}

}  // namespace

TEST_CASE("a subscriber hears results produced by its own handler", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> handler{bridge, &exec};

    std::int64_t seen = 0;
    int fires = 0;
    handler.subscribe<SubCounterState>([&](SubCounterState state) {
        seen = state.value;
        ++fires;
    });

    drain(handler.execute(SubBump{.id = 1, .by = 7}));
    REQUIRE(fires == 1);
    REQUIRE(seen == 7);
}

TEST_CASE("a subscriber hears another handler's work on the shared instance", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<SubCounterModel, AllowShared> watcher{bridge, &exec};
    BridgeHandler<SubCounterModel, AllowShared> actor{bridge, &exec};

    watcher.attach(10);
    std::int64_t seen = -1;
    watcher.subscribe<SubCounterState>([&](SubCounterState state) { seen = state.value; });

    // A different handler, on the same instance: the watcher does not need to
    // know that SubBump exists, only that SubCounterState is what it renders.
    drain(actor.execute(SubBump{.id = 10, .by = 3}));
    REQUIRE(seen == 3);
}

TEST_CASE("a subscriber hears nothing from a different instance", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<SubCounterModel, AllowShared> watcher{bridge, &exec};
    BridgeHandler<SubCounterModel, AllowShared> elsewhere{bridge, &exec};

    watcher.attach(20);
    bool fired = false;
    watcher.subscribe<SubCounterState>([&](SubCounterState) { fired = true; });

    drain(elsewhere.execute(SubBump{.id = 21, .by = 1}));
    REQUIRE_FALSE(fired);
}

TEST_CASE("a subscription follows its handler when it re-points", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<SubCounterModel, AllowShared> watcher{bridge, &exec};
    BridgeHandler<SubCounterModel, AllowShared> actor{bridge, &exec};

    watcher.attach(30);
    std::int64_t seen = -1;
    watcher.subscribe<SubCounterState>([&](SubCounterState state) { seen = state.value; });

    // "Tell me about the account I am looking at" must keep working when the
    // user switches accounts, so the subscription moves with the handler.
    watcher.attach(31);
    drain(actor.execute(SubBump{.id = 31, .by = 5}));
    REQUIRE(seen == 5);

    seen = -1;
    drain(actor.execute(SubBump{.id = 30, .by = 9}));
    REQUIRE(seen == -1);  // the instance it left behind is no longer its business
}

TEST_CASE("distinct result types do not interfere", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(40);

    int counters = 0;
    int labels = 0;
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++counters; });
    handler.subscribe<SubLabelState>([&](const SubLabelState&) { ++labels; });

    drain(handler.execute(SubBump{.id = 40, .by = 1}));
    REQUIRE(counters == 1);
    REQUIRE(labels == 0);

    drain(handler.execute(SubLabel{.id = 40}));
    REQUIRE(counters == 1);
    REQUIRE(labels == 1);
}

TEST_CASE("every action producing the type notifies the subscriber", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(50);

    int fires = 0;
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++fires; });

    drain(handler.execute(SubBump{.id = 50, .by = 1}));
    drain(handler.execute(SubRead{.id = 50}));  // a different action, same state type
    REQUIRE(fires == 2);
}

TEST_CASE("subscribing again replaces the previous callback", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(60);

    int first = 0;
    int second = 0;
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++first; });
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++second; });

    drain(handler.execute(SubBump{.id = 60, .by = 1}));
    REQUIRE(first == 0);
    REQUIRE(second == 1);
}

TEST_CASE("unsubscribe stops further delivery", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(70);

    int fires = 0;
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++fires; });
    drain(handler.execute(SubBump{.id = 70, .by = 1}));
    REQUIRE(fires == 1);

    handler.unsubscribe<SubCounterState>();
    drain(handler.execute(SubBump{.id = 70, .by = 1}));
    REQUIRE(fires == 1);
}

TEST_CASE("a failed action notifies nobody", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(80);

    bool fired = false;
    handler.subscribe<SubCounterState>([&](SubCounterState) { fired = true; });

    drain(handler.execute(SubExplode{.id = 80}));
    REQUIRE_FALSE(fired);
}

TEST_CASE("delivery stops once the subscribing handler is destroyed", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<SubCounterModel, AllowShared> actor{bridge, &exec};
    actor.attach(90);

    int fires = 0;
    {
        BridgeHandler<SubCounterModel, AllowShared> watcher{bridge, &exec};
        watcher.attach(90);
        watcher.subscribe<SubCounterState>([&](SubCounterState) { ++fires; });
        drain(actor.execute(SubBump{.id = 90, .by = 1}));
        REQUIRE(fires == 1);
    }

    drain(actor.execute(SubBump{.id = 90, .by = 1}));
    REQUIRE(fires == 1);
}

TEST_CASE("a private handler's results stay private", "[bridge][subscription]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<SubCounterModel, AllowShared> watcher{bridge, &exec};
    BridgeHandler<SubCounterModel> priv{bridge, &exec};

    watcher.attach(100);
    bool fired = false;
    watcher.subscribe<SubCounterState>([&](SubCounterState) { fired = true; });

    // The plain handler has its own instance, so nothing it does is on the
    // instance the watcher is attached to.
    drain(priv.execute(SubBump{.id = 100, .by = 1}));
    REQUIRE_FALSE(fired);
}

TEST_CASE("SubscriptionRegistry prunes a subscription whose handler was destroyed without unsubscribing",
          "[bridge][subscription][subscription-registry]") {
    // The Bridge-level "delivery stops once the subscribing handler is
    // destroyed" test above proves the *observable* behaviour (no more
    // callbacks fire), but a `BridgeHandler`'s destructor never calls
    // `unsubscribe()` -- deregisterHandler only removes the binding from
    // `Bridge::_handlers`, not from the subscription list -- so that test
    // cannot tell "the stale entry was actually erased" apart from "the
    // entry is still sitting there, silently skipped forever because its
    // weak_ptr is expired". Driving `SubscriptionRegistry` directly, with no
    // `Bridge`/`BridgeHandler`/action round trip at all, lets us assert the
    // erasure itself via `size()`.
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const type = std::type_index{typeid(SubCounterState)};

    {
        auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
        binding->currentId.store(123);
        registry.addSubscription(binding, type, [](const std::any&) {}, nullptr);
        REQUIRE(registry.size() == 1);
        // `binding` is destroyed here, without any call to removeSubscription
        // -- exactly the "handler destroyed without unsubscribing" case.
    }

    // The stale entry is not erased just by its binding dying: nothing prunes
    // the list until the next publishResult() walks it.
    REQUIRE(registry.size() == 1);

    registry.publishResult(morph::exec::detail::ModelId{123}, type, std::any{});
    REQUIRE(registry.size() == 0);
}

TEST_CASE("addSubscription scans past an expired entry and a different binding without disturbing them",
          "[bridge][subscription][subscription-registry]") {
    // addSubscription's dedup loop (`owner && owner.get() == binding.get() &&
    // entry.type == type`) has three sub-conditions; only `entry.type ==
    // type` was exercised both ways before this test. This drives the other
    // two: `owner` false (an expired binding still sitting in the vector --
    // addSubscription itself never prunes, only publishResult does) and
    // `owner.get() == binding.get()` false (a different, still-alive
    // binding occupying a slot the loop must scan past).
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const typeA = std::type_index{typeid(SubCounterState)};

    {
        auto expired = std::make_shared<morph::bridge::detail::HandlerBinding>();
        registry.addSubscription(expired, typeA, [](const std::any&) {}, nullptr);
        // `expired` dies here, without removeSubscription -- its slot stays
        // in the vector (addSubscription never prunes) but its weak_ptr is
        // now expired, so the next addSubscription's scan must step over it
        // via the `owner` false arm.
    }
    REQUIRE(registry.size() == 1);

    auto bindingA = std::make_shared<morph::bridge::detail::HandlerBinding>();
    registry.addSubscription(bindingA, typeA, [](const std::any&) {}, nullptr);
    REQUIRE(registry.size() == 2);  // scanned past the expired slot, appended a new one

    // A second, live binding subscribing to the *same* type: the scan must
    // step over bindingA's live-but-different entry via the
    // `owner.get() == binding.get()` false arm before appending its own.
    auto bindingB = std::make_shared<morph::bridge::detail::HandlerBinding>();
    registry.addSubscription(bindingB, typeA, [](const std::any&) {}, nullptr);
    REQUIRE(registry.size() == 3);

    // Neither existing entry was mismatched or clobbered: re-subscribing
    // bindingA replaces its own entry only, still leaving 3.
    registry.addSubscription(bindingA, typeA, [](const std::any&) {}, nullptr);
    REQUIRE(registry.size() == 3);
}

TEST_CASE("removeSubscription leaves entries for a different binding or type untouched",
          "[bridge][subscription][subscription-registry]") {
    // removeSubscription's erase_if predicate (`!owner || (owner.get() ==
    // binding.get() && entry.type == type)`) had never observed its "keep
    // this one" arm: every prior call's vector held only entries that
    // matched. This registers three entries -- two for the same binding
    // under different types, one for a different binding under the removed
    // type -- so removing one specific (binding, type) pair must survive
    // both the type-mismatch and the binding-mismatch arm.
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const typeX = std::type_index{typeid(SubCounterState)};
    auto const typeY = std::type_index{typeid(SubLabelState)};

    auto bindingA = std::make_shared<morph::bridge::detail::HandlerBinding>();
    auto bindingB = std::make_shared<morph::bridge::detail::HandlerBinding>();
    registry.addSubscription(bindingA, typeX, [](const std::any&) {}, nullptr);
    registry.addSubscription(bindingA, typeY, [](const std::any&) {}, nullptr);
    registry.addSubscription(bindingB, typeX, [](const std::any&) {}, nullptr);
    REQUIRE(registry.size() == 3);

    registry.removeSubscription(bindingA, typeX);
    // (bindingA, typeY) survives via the type-mismatch arm; (bindingB,
    // typeX) survives via the binding-mismatch arm. Only (bindingA, typeX)
    // is gone.
    REQUIRE(registry.size() == 2);
}

TEST_CASE("publishResult skips an entry with no sink without disturbing other subscribers",
          "[bridge][subscription][subscription-registry]") {
    // publishResult's delivery guard (`owner && entry.type == type &&
    // owner->currentId.load() == mid.v && entry.sink`) had never observed
    // `entry.sink` false: nothing in the public API path constructs an
    // entry with an empty sink except calling addSubscription directly with
    // a default-constructed std::function, which is exactly what this does.
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const type = std::type_index{typeid(SubCounterState)};

    auto silent = std::make_shared<morph::bridge::detail::HandlerBinding>();
    silent->currentId.store(200);
    registry.addSubscription(silent, type, std::function<void(const std::any&)>{}, nullptr);

    auto loud = std::make_shared<morph::bridge::detail::HandlerBinding>();
    loud->currentId.store(200);
    int fires = 0;
    registry.addSubscription(loud, type, [&](const std::any&) { ++fires; }, nullptr);

    // Neither entry is pruned (both bindings are alive) and both match on
    // type/instance; only `loud`'s non-empty sink actually fires. If the
    // `entry.sink` guard were absent, the empty std::function would be
    // invoked and throw std::bad_function_call.
    REQUIRE_NOTHROW(registry.publishResult(morph::exec::detail::ModelId{200}, type, std::any{}));
    REQUIRE(fires == 1);
    REQUIRE(registry.size() == 2);
}

TEST_CASE("instance subscriptions work under SimulatedRemoteBackend", "[bridge][subscription][remote]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);
    Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};

    BridgeHandler<SubCounterModel, AllowShared> watcher{bridge, &exec};
    BridgeHandler<SubCounterModel, AllowShared> actor{bridge, &exec};
    watcher.attach(110);

    auto seen = std::make_shared<std::atomic<std::int64_t>>(-1);
    watcher.subscribe<SubCounterState>([seen](SubCounterState state) { seen->store(state.value); });

    // The reply settles on the server's pool; the fan-out runs on the owner.
    actor.execute(SubBump{.id = 110, .by = 4});
    REQUIRE(morph::testing::pumpOwnerUntil(exec, [&] { return seen->load() == 4; }));
}

// ── What a result costs when no subscriber matches it ────────────────────────

namespace {

/// Runs every queued task of @p exec and says how many there were.
int runAll(morph::exec::MainThreadExecutor& exec) {
    int ran = 0;
    while (exec.runOnce()) {
        ++ran;
    }
    return ran;
}

/// A bridge whose owner and callback executor are two queues pumped by the test
/// thread, so a task on `owner` is bridge-side work and nothing else.
struct HopRig {
    morph::exec::MainThreadExecutor owner;
    morph::exec::MainThreadExecutor gui;
    // One worker: a task posted after a result settled runs after that settle.
    morph::exec::ThreadPoolExecutor pool{1};
    Bridge bridge{makeLocal(pool), owner};

    /// Waits until every call made so far has settled, and its settle returned.
    void settle() {
        REQUIRE(morph::testing::waitUntil([&] { return bridge.pendingCalls() == 0; }));
        auto passed = std::make_shared<std::atomic<bool>>(false);
        pool.post([passed] { passed->store(true); });
        REQUIRE(morph::testing::waitUntil([&] { return passed->load(); }));
    }
};

}  // namespace

TEST_CASE("a result no subscriber matches takes no owner hop", "[bridge][subscription][hops]") {
    HopRig rig;
    BridgeHandler<SubCounterModel, AllowShared> caller{rig.bridge, &rig.gui};
    BridgeHandler<SubCounterModel, AllowShared> watcher{rig.bridge, &rig.gui};
    int heard = 0;
    int answered = 0;
    auto const hops = [&](auto action) {
        runAll(rig.owner);
        caller.execute(action).then([&](const auto&) { ++answered; });
        rig.settle();
        return runAll(rig.owner);
    };
    caller.attach(std::int64_t{1});
    runAll(rig.owner);
    runAll(rig.gui);

    SECTION("a subscriber to the same type on another instance") {
        watcher.attach(std::int64_t{2});
        watcher.subscribe<SubCounterState>([&](SubCounterState) { ++heard; });
        CHECK(hops(SubBump{.id = 1, .by = 1}) == 0);
        runAll(rig.gui);
        CHECK(answered == 1);
        CHECK(heard == 0);

        // Re-pointed at the caller's instance it matches, and away again it does not.
        watcher.attach(std::int64_t{1});
        CHECK(hops(SubBump{.id = 1, .by = 1}) == 1);
        runAll(rig.gui);
        CHECK(heard == 1);
        watcher.attach(std::int64_t{2});
        CHECK(hops(SubBump{.id = 1, .by = 1}) == 0);
        runAll(rig.gui);
        CHECK(heard == 1);
    }

    SECTION("a subscriber to another type on the same instance") {
        watcher.attach(std::int64_t{1});
        watcher.subscribe<SubLabelState>([&](const SubLabelState&) { ++heard; });
        CHECK(hops(SubBump{.id = 1, .by = 1}) == 0);
        CHECK(hops(SubLabel{.id = 1}) == 1);
        runAll(rig.gui);
        CHECK(answered == 2);
        CHECK(heard == 1);
    }
}

TEST_CASE("results of one instance reach their callers in order whether or not a subscriber matches",
          "[bridge][subscription][hops]") {
    HopRig rig;
    BridgeHandler<SubCounterModel> handler{rig.bridge, &rig.gui};
    runAll(rig.owner);
    runAll(rig.gui);
    handler.subscribe<SubCounterState>([](SubCounterState) {});
    std::string order;
    handler.execute(SubBump{.id = 1, .by = 1}).then([&](const SubCounterState&) { order += 'a'; });
    handler.execute(SubLabel{.id = 1}).then([&](const SubLabelState&) { order += 'b'; });
    handler.execute(SubRead{.id = 1}).then([&](const SubCounterState&) { order += 'c'; });
    rig.settle();

    // The first waits for the owner, so the two behind it do too.
    runAll(rig.gui);
    CHECK(order.empty());
    CHECK(runAll(rig.owner) == 3);
    runAll(rig.gui);
    CHECK(order == "abc");

    // Nothing is queued any more: the next unmatched one is direct again.
    handler.execute(SubLabel{.id = 1}).then([&](const SubLabelState&) { order += 'd'; });
    rig.settle();
    CHECK(runAll(rig.owner) == 0);
    runAll(rig.gui);
    CHECK(order == "abcd");
}

TEST_CASE("a subscription changed while a result waits for the owner decides at delivery",
          "[bridge][subscription][hops]") {
    HopRig rig;
    BridgeHandler<SubCounterModel> handler{rig.bridge, &rig.gui};
    runAll(rig.owner);
    runAll(rig.gui);
    int first = 0;
    int second = 0;
    int answered = 0;
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++first; });
    handler.execute(SubBump{.id = 1, .by = 1}).then([&](const SubCounterState&) { ++answered; });
    rig.settle();

    SECTION("removed: nobody is told, and the caller still gets its value") {
        handler.unsubscribe<SubCounterState>();
        CHECK(runAll(rig.owner) == 1);
        runAll(rig.gui);
        CHECK(first == 0);
    }
    SECTION("replaced: the callback in place at delivery is told") {
        handler.subscribe<SubCounterState>([&](SubCounterState) { ++second; });
        CHECK(runAll(rig.owner) == 1);
        runAll(rig.gui);
        CHECK(first == 0);
        CHECK(second == 1);
    }
    CHECK(answered == 1);
}

TEST_CASE("a subscription added after a result settled does not hear it", "[bridge][subscription][hops]") {
    HopRig rig;
    BridgeHandler<SubCounterModel> handler{rig.bridge, &rig.gui};
    runAll(rig.owner);
    runAll(rig.gui);
    int heard = 0;
    int answered = 0;
    handler.execute(SubBump{.id = 1, .by = 1}).then([&](const SubCounterState&) { ++answered; });
    rig.settle();
    handler.subscribe<SubCounterState>([&](SubCounterState) { ++heard; });
    runAll(rig.owner);
    runAll(rig.gui);
    CHECK(answered == 1);
    CHECK(heard == 0);
    handler.execute(SubBump{.id = 1, .by = 1});
    rig.settle();
    runAll(rig.owner);
    runAll(rig.gui);
    CHECK(heard == 1);
}

TEST_CASE("a callback may subscribe and unsubscribe while it is being told", "[bridge][subscription]") {
    HopRig rig;
    BridgeHandler<SubCounterModel> handler{rig.bridge, &rig.gui};
    runAll(rig.owner);
    runAll(rig.gui);
    auto states = std::make_shared<int>(0);
    auto labels = std::make_shared<int>(0);
    handler.subscribe<SubCounterState>([&handler, states, labels](SubCounterState) {
        ++*states;
        auto* const self = &handler;
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization): unsubscribing destroys this closure and `labels`
        auto const heard = labels;
        self->unsubscribe<SubCounterState>();
        self->subscribe<SubLabelState>([heard](const SubLabelState&) { ++*heard; });
    });
    auto const run = [&](auto action) {
        handler.execute(action);
        rig.settle();
        runAll(rig.owner);
        runAll(rig.gui);
    };
    run(SubBump{.id = 1, .by = 1});
    run(SubBump{.id = 1, .by = 1});
    run(SubLabel{.id = 1});
    CHECK(*states == 1);
    CHECK(*labels == 1);
}

TEST_CASE("a destroyed handler leaves no subscription behind", "[bridge][subscription]") {
    HopRig rig;
    auto leaving = std::make_unique<BridgeHandler<SubCounterModel>>(rig.bridge, &rig.gui);
    auto staying = std::make_unique<BridgeHandler<SubCounterModel>>(rig.bridge, &rig.gui);
    leaving->subscribe<SubCounterState>([](SubCounterState) {});
    leaving->subscribe<SubLabelState>([](const SubLabelState&) {});
    staying->subscribe<SubLabelState>([](const SubLabelState&) {});
    leaving.reset();
    CHECK(rig.bridge.hasSubscribers());
    staying.reset();
    CHECK_FALSE(rig.bridge.hasSubscribers());
}

TEST_CASE("a dropped callback's destructor may change the subscriptions", "[bridge][subscription]") {
    HopRig rig;
    BridgeHandler<SubCounterModel> handler{rig.bridge, &rig.gui};
    runAll(rig.owner);
    runAll(rig.gui);
    int captured = 0;
    auto const subscribeGuarded = [&] {
        // Stands for what a host captures: its last copy going runs code that comes back to the bridge.
        std::shared_ptr<int> const guard{&captured, [&](int*) { handler.unsubscribe<SubLabelState>(); }};
        handler.subscribe<SubLabelState>([](const SubLabelState&) {});
        handler.subscribe<SubCounterState>([guard](SubCounterState) {});
    };
    subscribeGuarded();
    handler.unsubscribe<SubCounterState>();
    CHECK_FALSE(rig.bridge.hasSubscribers());

    subscribeGuarded();
    handler.subscribe<SubCounterState>([](SubCounterState) {});
    handler.unsubscribe<SubCounterState>();
    CHECK_FALSE(rig.bridge.hasSubscribers());
}

namespace {
/// Counts its own copies.
struct CopyCounted {
    explicit CopyCounted(int& counter) : copies{&counter} {}
    CopyCounted(const CopyCounted& other) : copies{other.copies} { ++*copies; }
    CopyCounted(CopyCounted&&) noexcept = default;
    CopyCounted& operator=(const CopyCounted&) = delete;
    CopyCounted& operator=(CopyCounted&&) = delete;
    ~CopyCounted() = default;
    int* copies;
};
}  // namespace

TEST_CASE("publishResult shares one boxed result between its subscribers",
          "[bridge][subscription][subscription-registry]") {
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const type = std::type_index{typeid(CopyCounted)};
    morph::testing::InlineExecutor exec;
    int told = 0;
    auto first = std::make_shared<morph::bridge::detail::HandlerBinding>();
    auto second = std::make_shared<morph::bridge::detail::HandlerBinding>();
    first->currentId.store(7);
    second->currentId.store(7);
    registry.addSubscription(first, type, [&](const std::any&) { ++told; }, &exec);
    registry.addSubscription(second, type, [&](const std::any&) { ++told; }, &exec);
    int copies = 0;
    std::any boxed{CopyCounted{copies}};
    copies = 0;
    registry.publishResult(morph::exec::detail::ModelId{7}, type, std::move(boxed));
    CHECK(told == 2);
    CHECK(copies == 0);
}

TEST_CASE("a result that cannot be copied is offered to nobody and takes no owner hop",
          "[bridge][subscription][hops]") {
    // Driven through the sink: an action's registration needs a result it can copy, so no call produces one.
    using MoveOnly = std::unique_ptr<int>;
    using Registry = morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding>;
    morph::exec::MainThreadExecutor owner;
    auto const registry = std::make_shared<Registry>();
    auto const binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->currentId.store(7);
    int heard = 0;
    registry->addSubscription(binding, std::type_index{typeid(MoveOnly)}, [&](const std::any&) { ++heard; }, nullptr);
    auto const pending = std::make_shared<std::atomic<std::size_t>>(1);
    morph::async::CallbackScope const bridge;
    auto const sink = std::make_shared<morph::bridge::detail::BridgeSink<MoveOnly>>(
        std::function<void(const MoveOnly&)>{}, pending, registry, bridge.token(),
        morph::exec::detail::OwnerAffinity{owner});
    sink->target(morph::exec::detail::ModelId{7});
    std::thread{[&] { sink->settleValue(std::make_shared<MoveOnly>(std::make_unique<int>(3))); }}.join();
    CHECK(runAll(owner) == 0);
    CHECK(heard == 0);
    REQUIRE(sink->ready.load());
    REQUIRE(sink->value.has_value());
    CHECK(**sink->value == 3);
}

TEST_CASE("queueForOwner queues what the owner has work for, and what follows it on the same instance",
          "[bridge][subscription][subscription-registry]") {
    using morph::exec::detail::ModelId;
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const type = std::type_index{typeid(SubCounterState)};
    auto const other = std::type_index{typeid(SubLabelState)};
    auto const binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->currentId.store(7);
    CHECK_FALSE(registry.queueForOwner(ModelId{7}, &type, false));  // nobody is subscribed
    registry.addSubscription(binding, type, [](const std::any&) {}, nullptr);
    CHECK_FALSE(registry.queueForOwner(ModelId{7}, &other, false));
    CHECK_FALSE(registry.queueForOwner(ModelId{8}, &type, false));
    CHECK_FALSE(registry.queueForOwner(ModelId{7}, nullptr, false));  // a raw call's reply is offered to nobody

    CHECK(registry.queueForOwner(ModelId{7}, &type, false));
    CHECK(registry.queueForOwner(ModelId{7}, nullptr, false));  // behind the first
    CHECK(registry.queueForOwner(ModelId{9}, nullptr, true));   // the owner has other work for it
    CHECK_FALSE(registry.queueForOwner(ModelId{8}, &type, false));
    registry.delivered(ModelId{7});
    CHECK(registry.queueForOwner(ModelId{7}, &other, false));  // one is still queued
    registry.delivered(ModelId{7});
    registry.delivered(ModelId{7});
    CHECK_FALSE(registry.queueForOwner(ModelId{7}, &other, false));
    registry.delivered(ModelId{9});
    registry.delivered(ModelId{9});  // nothing queued: no effect
    registry.removeSubscription(binding, type);
    CHECK_FALSE(registry.queueForOwner(ModelId{9}, &type, false));
}

TEST_CASE("a result may be matched on a pool thread while the owner changes the subscriptions",
          "[bridge][subscription][subscription-registry]") {
    using morph::exec::detail::ModelId;
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const type = std::type_index{typeid(SubCounterState)};
    auto const staying = std::make_shared<morph::bridge::detail::HandlerBinding>();
    staying->currentId.store(1);
    registry.addSubscription(staying, type, [](const std::any&) {}, nullptr);
    std::atomic<bool> stop{false};
    std::atomic<int> missed{0};
    std::atomic<int> asked{0};
    std::thread worker{[&] {
        while (!stop.load()) {
            if (!registry.queueForOwner(ModelId{1}, &type, false)) {
                missed.fetch_add(1);
            }
            registry.delivered(ModelId{1});
            asked.fetch_add(1);
        }
    }};
    for (int round = 0; round < 500 || asked.load() < 100; ++round) {
        auto passing = std::make_shared<morph::bridge::detail::HandlerBinding>();
        passing->currentId.store(2);
        registry.addSubscription(passing, type, [](const std::any&) {}, nullptr);
        passing->currentId.store(3);
        registry.removeBinding(passing);
    }
    stop.store(true);
    worker.join();
    CHECK(missed.load() == 0);  // the subscription that stayed was seen every time
    CHECK(registry.size() == 1);
}

TEST_CASE("a subscription re-pointed while a result waits follows its binding",
          "[bridge][subscription][subscription-registry]") {
    using morph::exec::detail::ModelId;
    morph::bridge::detail::SubscriptionRegistry<morph::bridge::detail::HandlerBinding> registry;
    auto const type = std::type_index{typeid(SubCounterState)};
    auto const binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
    binding->currentId.store(7);
    int heard = 0;
    registry.addSubscription(binding, type, [&](const std::any&) { ++heard; }, nullptr);
    REQUIRE(registry.queueForOwner(ModelId{7}, &type, false));
    binding->currentId.store(8);
    CHECK_FALSE(registry.wants(ModelId{7}, type));
    registry.publishResult(ModelId{7}, type, std::any{SubCounterState{}});
    CHECK(heard == 0);
    CHECK(registry.wants(ModelId{8}, type));
    registry.publishResult(ModelId{8}, type, std::any{SubCounterState{}});
    CHECK(heard == 1);
}
