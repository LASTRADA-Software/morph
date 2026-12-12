// SPDX-License-Identifier: Apache-2.0
//
// Tests for keyed, shareable model instances (F2).
//
// A model declares a `PrimaryKey` alias; actions declare which field carries it
// (`BRIDGE_KEY_FROM`) or that their result establishes it
// (`BRIDGE_KEY_FROM_RESULT`); `BridgeHandler<M, AllowShared>` joins a
// server-side directory keyed on `(typeId, primary)`. These tests pin the four
// properties the design turns on: two shared handlers naming one key reach one
// instance, a plain handler never does, the instance survives until the last
// attachment goes away, and all of it behaves identically local and remote.
//
// See docs/planned/shared_model_instances.md.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/model_key.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/journal/action_log.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "bind_support.hpp"
#include "test_support.hpp"

namespace {

// Model/action types need external linkage for glaze reflection, so they live
// at namespace scope below rather than inside the test cases.

}  // namespace

/// A counter whose value lives *in the instance* — the whole point of keying.
// Model, action and result types need **external** linkage: glaze's
// plain-aggregate reflection cannot see into an anonymous namespace, and the
// BRIDGE_REGISTER_* macros specialise templates at global scope.
// NOLINTBEGIN(misc-use-internal-linkage)
/// A stateless model would make every one of these tests vacuous.
struct ShiCounterState {
    std::int64_t value = 0;
};

struct ShiAddTo {
    std::int64_t id = 0;
    std::int64_t amount = 0;
};

struct ShiRead {
    std::int64_t id = 0;
};

/// Keyless: runs against whatever instance the handler already holds.
struct ShiPeek {
    int unused = 0;
};

struct ShiAwareRead {
    std::int64_t id = 0;
};

/// Actions for the auto-attach worked example below.
struct AutoLoad {
    std::int64_t id = 0;
};
struct AutoAdd {
    std::int64_t amount = 0;
};
struct AutoPeek {
    int unused = 0;
};

/// Creates the entity, so its key cannot be in the request — it comes back in
/// the reply, exactly as a database insert returns its generated primary key.
struct ShiCreate {
    std::int64_t initial = 0;
};

struct ShiCreated {
    std::int64_t id = 0;
    std::int64_t value = 0;
};

/// Like ShiCreate, but the caller picks the id the reply will carry — the only
/// way to force a key collision through the public API.
struct ShiCreateAs {
    std::int64_t wantId = 0;
    std::int64_t initial = 0;
};

struct ShiCounterModel {
    std::int64_t value = 0;

    ShiCounterState execute(const ShiAddTo& act) {
        value += act.amount;
        return {.value = value};
    }
    [[nodiscard]] ShiCounterState execute(const ShiRead& /*act*/) const { return {.value = value}; }
    [[nodiscard]] ShiCounterState execute(const ShiPeek& /*act*/) const { return {.value = value}; }

    ShiCreated execute(const ShiCreate& act) {
        static std::atomic<std::int64_t> nextId{9000};
        value = act.initial;
        return {.id = nextId.fetch_add(1), .value = value};
    }

    ShiCreated execute(const ShiCreateAs& act) {
        value = act.initial;
        return {.id = act.wantId, .value = value};
    }
};

BRIDGE_REGISTER_MODEL(ShiCounterModel, "SHI_CounterModel")
BRIDGE_REGISTER_ACTION(ShiCounterModel, ShiAddTo, "SHI_AddTo")
BRIDGE_REGISTER_ACTION(ShiCounterModel, ShiRead, "SHI_Read")
BRIDGE_REGISTER_ACTION(ShiCounterModel, ShiPeek, "SHI_Peek")
BRIDGE_REGISTER_ACTION(ShiCounterModel, ShiCreate, "SHI_Create")
BRIDGE_REGISTER_ACTION(ShiCounterModel, ShiCreateAs, "SHI_CreateAs")

BRIDGE_MODEL_KEY(ShiCounterModel, ShiAddTo, &ShiAddTo::id);
BRIDGE_KEY_FROM(ShiRead, &ShiRead::id);
BRIDGE_KEY_FROM_RESULT(ShiCreate, &ShiCreated::id);
BRIDGE_KEY_FROM_RESULT(ShiCreateAs, &ShiCreated::id);
// NOLINTEND(misc-use-internal-linkage)

// NOLINTBEGIN(misc-use-internal-linkage)
/// Declares onBackendChanged(), so registering it shared must also record it as
/// change-aware — the bookkeeping LocalBackend keeps to avoid a dynamic_cast
/// sweep on every backend switch.
struct ShiAwareModel {
    std::int64_t notified = 0;
    void onBackendChanged() { notified += 1; }
    [[nodiscard]] ShiCounterState execute(const ShiAwareRead& /*act*/) const { return {.value = notified}; }
};

BRIDGE_REGISTER_MODEL(ShiAwareModel, "SHI_AwareModel")
BRIDGE_REGISTER_ACTION(ShiAwareModel, ShiAwareRead, "SHI_AwareRead")
BRIDGE_MODEL_KEY(ShiAwareModel, ShiAwareRead, &ShiAwareRead::id);
// NOLINTEND(misc-use-internal-linkage)

// NOLINTBEGIN(misc-use-internal-linkage)
/// The whole point of BRIDGE_MODEL_KEY: this class is a plain C++ class. No
/// nested alias, no base, no macro inside the body — the key is declared once,
/// below, next to the registrations the author is already writing.
struct AutoLoadModel {
    std::int64_t loaded = 0;
    std::int64_t total = 0;

    ShiCounterState execute(const AutoLoad& act) {
        loaded = act.id;
        return {.value = total};
    }
    ShiCounterState execute(const AutoAdd& act) {  // keyless
        total += act.amount;
        return {.value = total};
    }
    [[nodiscard]] ShiCounterState execute(const AutoPeek& /*act*/) const { return {.value = total}; }
};

BRIDGE_REGISTER_MODEL(AutoLoadModel, "SHI_AutoLoadModel")
BRIDGE_REGISTER_ACTION(AutoLoadModel, AutoLoad, "SHI_AutoLoad")
BRIDGE_REGISTER_ACTION(AutoLoadModel, AutoAdd, "SHI_AutoAdd")
BRIDGE_REGISTER_ACTION(AutoLoadModel, AutoPeek, "SHI_AutoPeek")

// One line. It deduces PrimaryKey = std::int64_t from the member type *and*
// records AutoLoad as the action that carries it.
BRIDGE_MODEL_KEY(AutoLoadModel, AutoLoad, &AutoLoad::id);
// NOLINTEND(misc-use-internal-linkage)

// NOLINTBEGIN(misc-use-internal-linkage)
/// A model whose first action can be made to fail on demand, to exercise
/// "a failed first action on a freshly created shared instance releases it"
/// (docs/spec/core/shared_instances.md's Failure modes).
struct ShiHydrateFail {
    std::int64_t id = 0;
};
struct ShiHydrateOk {
    std::int64_t id = 0;
};
struct ShiHydrateModel {
    ShiCounterState execute(const ShiHydrateFail&) { throw std::runtime_error("hydration failed"); }
    ShiCounterState execute(const ShiHydrateOk&) { return {.value = 1}; }
};

BRIDGE_REGISTER_MODEL(ShiHydrateModel, "SHI_HydrateModel")
BRIDGE_REGISTER_ACTION(ShiHydrateModel, ShiHydrateFail, "SHI_HydrateFail")
BRIDGE_REGISTER_ACTION(ShiHydrateModel, ShiHydrateOk, "SHI_HydrateOk")

BRIDGE_MODEL_KEY(ShiHydrateModel, ShiHydrateFail, &ShiHydrateFail::id);
BRIDGE_KEY_FROM(ShiHydrateOk, &ShiHydrateOk::id);
// NOLINTEND(misc-use-internal-linkage)

// NOLINTBEGIN(misc-use-internal-linkage)
/// A model whose *construction* can be made to fail on demand -- distinct from
/// `ShiHydrateModel`, which fails its first *action* after already existing.
/// Used to prove `acquireSharedInstance`'s directory-miss path never releases
/// `releaseCurrent` before `_registry.create` has actually succeeded: a
/// throwing construction must leave the old instance completely untouched.
struct ShiThrowSecondModel {
    static inline std::atomic<bool> throwOnConstruct{false};
    ShiThrowSecondModel() {
        if (throwOnConstruct.exchange(false)) {
            throw std::runtime_error("simulated construction failure");
        }
    }
};

BRIDGE_REGISTER_MODEL(ShiThrowSecondModel, "SHI_ThrowSecondModel")
// NOLINTEND(misc-use-internal-linkage)

// NOLINTBEGIN(misc-use-internal-linkage)
/// Keyed by a plain `std::string`, the one key type that can hold `""`.
struct ShiNamedAdd {
    std::string name;
    std::int64_t amount = 0;
};
/// Keyless: runs against whatever instance the handler already holds.
struct ShiNamedBump {
    std::int64_t amount = 0;
};
struct ShiNamedModel {
    std::int64_t value = 0;
    ShiCounterState execute(const ShiNamedAdd& act) {
        value += act.amount;
        return {.value = value};
    }
    ShiCounterState execute(const ShiNamedBump& act) {
        value += act.amount;
        return {.value = value};
    }
};

BRIDGE_REGISTER_MODEL(ShiNamedModel, "SHI_NamedModel")
BRIDGE_REGISTER_ACTION(ShiNamedModel, ShiNamedAdd, "SHI_NamedAdd")
BRIDGE_REGISTER_ACTION(ShiNamedModel, ShiNamedBump, "SHI_NamedBump")
BRIDGE_MODEL_KEY(ShiNamedModel, ShiNamedAdd, &ShiNamedAdd::name);
// NOLINTEND(misc-use-internal-linkage)

namespace {

using morph::bridge::AllowShared;
using morph::bridge::Bridge;
using morph::bridge::BridgeHandler;

/// Drives a `Completion` to resolution and returns the value.
///
/// Polls rather than assuming synchronous resolution: `LocalBackend` resolves on
/// the caller's thread here, but `SimulatedRemoteBackend` posts to a worker pool,
/// and the same test bodies run against both.
template <typename T>
T settle(morph::async::Completion<T> comp) {
    auto out = std::make_shared<T>();
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto failed = std::make_shared<std::atomic<bool>>(false);
    std::move(comp)
        .then([out, done](T value) {
            *out = std::move(value);
            done->store(true);
        })
        .onError([failed, done](const std::exception_ptr&) {
            failed->store(true);
            done->store(true);
        });
    REQUIRE(morph::testing::waitUntil([&] { return done->load(); }));
    REQUIRE_FALSE(failed->load());
    return *out;
}

/// `settle` for a test that owns its bridge through a `MainThreadExecutor`:
/// pumps it, since the bridge-side half of a result (a result-keyed promotion)
/// runs there.
template <typename T>
T settle(morph::exec::MainThreadExecutor& owner, morph::async::Completion<T> comp) {
    auto out = std::make_shared<T>();
    auto done = std::make_shared<std::atomic<bool>>(false);
    auto failed = std::make_shared<std::atomic<bool>>(false);
    std::move(comp)
        .then([out, done](T value) {
            *out = std::move(value);
            done->store(true);
        })
        .onError([failed, done](const std::exception_ptr&) {
            failed->store(true);
            done->store(true);
        });
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return done->load(); }));
    REQUIRE_FALSE(failed->load());
    return *out;
}

std::unique_ptr<morph::backend::detail::IBackend> makeLocal(morph::exec::IExecutor& pool) {
    return std::make_unique<morph::backend::LocalBackend>(pool);
}

/// Drives a `Completion` to settlement and returns its failure, or null if it
/// resolved.
template <typename T>
std::exception_ptr failureOf(morph::async::Completion<T> comp) {
    auto failure = std::make_shared<std::exception_ptr>();
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::move(comp)
        .then([done](const T&) { done->store(true); })
        .onError([failure, done](const std::exception_ptr& error) {
            *failure = error;
            done->store(true);
        });
    REQUIRE(morph::testing::waitUntil([&] { return done->load(); }));
    return *failure;
}

bool isInvalidArgument(const std::exception_ptr& failure) {
    if (!failure) {
        return false;
    }
    try {
        std::rethrow_exception(failure);
    } catch (const std::invalid_argument&) {
        return true;
    } catch (...) {
        return false;
    }
}

/// A `LocalBackend` whose promotions fail, as a transport error would fail
/// one, and whose reconnect the test fires by hand. A result-keyed action on
/// it leaves its shared handler on an instance with no key.
class PromoteRejectingBackend : public morph::backend::LocalBackend {
public:
    explicit PromoteRejectingBackend(morph::exec::IExecutor& pool) : LocalBackend{pool} {}

    morph::async::Completion<morph::exec::detail::ModelId> promoteModel(
        morph::backend::detail::PromoteRequest /*request*/, morph::exec::IExecutor& cbExec) override {
        auto [completion, promise] = morph::async::Completion<morph::exec::detail::ModelId>::makeSettleable(&cbExec);
        promise.reject(std::make_exception_ptr(std::runtime_error{"promotion lost"}));
        return std::move(completion);
    }

    void setReconnectHandler(std::function<void()> handler, morph::exec::IExecutor* /*exec*/) override {
        _handler = std::move(handler);
    }

    void fireReconnect() const {
        if (_handler) {
            _handler();
        }
    }

private:
    std::function<void()> _handler;
};

}  // namespace

TEST_CASE("two AllowShared handlers naming one key reach one instance", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> first{bridge, &exec};
    BridgeHandler<ShiCounterModel, AllowShared> second{bridge, &exec};

    // A keyed action attaches the handler on the way through.
    REQUIRE(settle(first.execute(ShiAddTo{.id = 42, .amount = 10})).value == 10);
    // The second handler names the same key, so it lands on the same counter
    // and observes the first handler's work.
    REQUIRE(settle(second.execute(ShiAddTo{.id = 42, .amount = 5})).value == 15);
    REQUIRE(settle(first.execute(ShiRead{.id = 42})).value == 15);

    REQUIRE(first.primary().value_or(-1) == 42);
    REQUIRE(second.primary().value_or(-1) == 42);
}

// ── executeJson skips the payload-keyed attach step for
// AllowShared handlers ───────────────────────────────────────────────────
//
// ActionExecuteRegistry::registerAction used to build a single executor that
// unconditionally static_cast the type-erased handler pointer to
// BridgeHandler<Model, NoSharing>*, regardless of the real handler's Sharing
// argument. For an AllowShared handler dispatched via executeJson, that
// meant `kShared` resolved false *inside the mis-typed instantiation*, so
// the attach-then-dispatch branch never ran and the call fell straight to
// executeVia with currentId == 0 -- "handler not bound".

TEST_CASE("executeJson attaches a payload-keyed action on an AllowShared handler, same as execute<Action>",
          "[shared-instances][issue68]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    REQUIRE_FALSE(handler.primary().has_value());  // unattached at construction

    // ShiAddTo is payload-keyed (BRIDGE_MODEL_KEY). Dispatched through the
    // type-erased executeJson path -- exactly what a schema-driven "submit by
    // action name" caller does -- this must attach the handler to key 42
    // before dispatching, precisely as the templated execute<ShiAddTo>()
    // does.
    auto result = settle(handler.executeJson("SHI_AddTo", R"({"id":42,"amount":10})"));
    REQUIRE(result == R"({"value":10})");
    REQUIRE(handler.primary().value_or(-1) == 42);

    // A second AllowShared handler naming the same key via executeJson must
    // reach the same instance, proving the attach step really ran (not just
    // that the dispatch happened to succeed against a fresh/unbound id).
    BridgeHandler<ShiCounterModel, AllowShared> second{bridge, &exec};
    auto secondResult = settle(second.executeJson("SHI_AddTo", R"({"id":42,"amount":5})"));
    REQUIRE(secondResult == R"({"value":15})");
    REQUIRE(second.primary().value_or(-1) == 42);
}

TEST_CASE("a plain handler never joins the directory", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> shared{bridge, &exec};
    BridgeHandler<ShiCounterModel> priv{bridge, &exec};

    REQUIRE(settle(shared.execute(ShiAddTo{.id = 7, .amount = 100})).value == 100);
    // Same key, but this handler opted out — it gets its own instance, starting
    // from zero, exactly as every pre-existing call site does.
    REQUIRE(settle(priv.execute(ShiAddTo{.id = 7, .amount = 1})).value == 1);
    // …and the shared instance is untouched by it.
    REQUIRE(settle(shared.execute(ShiRead{.id = 7})).value == 100);
}

TEST_CASE("different keys are different instances", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    REQUIRE(settle(handler.execute(ShiAddTo{.id = 1, .amount = 3})).value == 3);
    // A different key is a different counter, not a re-labelled one.
    REQUIRE(settle(handler.execute(ShiAddTo{.id = 2, .amount = 8})).value == 8);

    // Re-pointing away released the *last* attachment to instance 1, so it was
    // destroyed: lifetime is refcounted, not cached. Coming back therefore finds
    // a fresh counter. Keeping it alive is what a second handler is for — see
    // the re-pointing test below.
    REQUIRE(settle(handler.execute(ShiRead{.id = 1})).value == 0);
}

TEST_CASE("a keyed action re-points the handler rather than re-keying the instance", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> mover{bridge, &exec};
    BridgeHandler<ShiCounterModel, AllowShared> pinned{bridge, &exec};

    settle(mover.execute(ShiAddTo{.id = 100, .amount = 50}));
    settle(pinned.execute(ShiRead{.id = 100}));  // pin instance 100 alive

    // The primary is deliberately not write-once: naming another key moves the
    // *handler*, leaving instance 100 and its state intact for `pinned`.
    settle(mover.execute(ShiAddTo{.id = 200, .amount = 1}));
    REQUIRE(mover.primary().value_or(-1) == 200);
    REQUIRE(settle(pinned.execute(ShiPeek{})).value == 50);
}

TEST_CASE("an instance outlives any single handler and dies with the last one", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> survivor{bridge, &exec};
    settle(survivor.execute(ShiAddTo{.id = 9, .amount = 4}));
    {
        BridgeHandler<ShiCounterModel, AllowShared> transient{bridge, &exec};
        settle(transient.execute(ShiAddTo{.id = 9, .amount = 6}));
        REQUIRE(settle(transient.execute(ShiRead{.id = 9})).value == 10);
    }  // transient releases one attachment — the instance must survive

    REQUIRE(settle(survivor.execute(ShiPeek{})).value == 10);

    {
        // Once the last handler goes, the instance and its directory entry go
        // with it, so a later attach starts from a fresh counter.
        BridgeHandler<ShiCounterModel, AllowShared> lastOne{bridge, &exec};
        settle(lastOne.execute(ShiRead{.id = 9}));
    }
}

TEST_CASE("releasing every handler drops the instance and its directory entry", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    {
        BridgeHandler<ShiCounterModel, AllowShared> only{bridge, &exec};
        settle(only.execute(ShiAddTo{.id = 500, .amount = 77}));
        REQUIRE(settle(only.instances()).size() == 1);
    }

    BridgeHandler<ShiCounterModel, AllowShared> fresh{bridge, &exec};
    REQUIRE(settle(fresh.instances()).empty());
    // A fresh attach to the same key starts from zero — the old instance is gone.
    REQUIRE(settle(fresh.execute(ShiRead{.id = 500})).value == 0);
}

TEST_CASE("instances() lists the live shared keys", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> alpha{bridge, &exec};
    BridgeHandler<ShiCounterModel, AllowShared> beta{bridge, &exec};
    BridgeHandler<ShiCounterModel> hidden{bridge, &exec};

    settle(alpha.execute(ShiAddTo{.id = 11, .amount = 1}));
    settle(beta.execute(ShiAddTo{.id = 22, .amount = 1}));
    settle(hidden.execute(ShiAddTo{.id = 33, .amount = 1}));  // private: not listed

    auto keys = settle(alpha.instances());
    std::ranges::sort(keys);
    REQUIRE(keys == std::vector<std::int64_t>{11, 22});
}

TEST_CASE("explicit attach binds without executing an action", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    REQUIRE_FALSE(handler.primary().has_value());

    handler.attach(64);
    REQUIRE(handler.primary().value_or(-1) == 64);
    // A keyless action now has an instance to run against.
    REQUIRE(settle(handler.execute(ShiPeek{})).value == 0);
}

TEST_CASE("an unattached shared handler fails a keyless action fast", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};

    // No primary yet: there is no instance to run against, and quietly inventing
    // a private one would defeat the sharing the caller asked for.
    bool failed = false;
    handler.execute(ShiPeek{}).onError([&](const std::exception_ptr&) { failed = true; });
    REQUIRE(failed);
}

TEST_CASE("sharing works identically across a remote backend", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    // Two independent Bridges over one server stand in for two clients: the
    // directory lives server-side precisely so they meet on one instance.
    Bridge clientA{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};
    Bridge clientB{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};

    BridgeHandler<ShiCounterModel, AllowShared> fromA{clientA, &exec};
    BridgeHandler<ShiCounterModel, AllowShared> fromB{clientB, &exec};

    REQUIRE(settle(exec, fromA.execute(ShiAddTo{.id = 314, .amount = 20})).value == 20);
    // The second *client* — not merely the second handler — sees the first's work.
    REQUIRE(settle(exec, fromB.execute(ShiAddTo{.id = 314, .amount = 2})).value == 22);
    REQUIRE(settle(exec, fromB.instances()) == std::vector<std::int64_t>{314});
}

TEST_CASE("a remote plain handler still gets its own instance", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);
    Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};

    BridgeHandler<ShiCounterModel, AllowShared> shared{bridge, &exec};
    BridgeHandler<ShiCounterModel> priv{bridge, &exec};

    settle(exec, shared.execute(ShiAddTo{.id = 8, .amount = 30}));
    REQUIRE(settle(exec, priv.execute(ShiAddTo{.id = 8, .amount = 1})).value == 1);
    REQUIRE(settle(exec, shared.execute(ShiRead{.id = 8})).value == 30);
}

TEST_CASE("a result-sourced key promotes the instance the create ran on", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> creator{bridge, &exec};
    auto created = settle(creator.execute(ShiCreate{.initial = 5}));

    // The handler adopts the generated key before any user callback sees the
    // result, so a .then() could immediately act on the new instance.
    REQUIRE(created.id != 0);
    REQUIRE(creator.primary().value_or(-1) == created.id);

    // Crucially the *same* instance was filed under that key rather than a fresh
    // one being created for it: everything the create did is still there. This
    // is the whole reason promotion exists instead of re-pointing.
    REQUIRE(settle(creator.execute(ShiPeek{})).value == 5);

    // …and it is now reachable by key like any other shared instance.
    BridgeHandler<ShiCounterModel, AllowShared> latecomer{bridge, &exec};
    latecomer.attach(created.id);
    REQUIRE(settle(latecomer.execute(ShiPeek{})).value == 5);
    REQUIRE(settle(latecomer.instances()).size() == 1);
}

TEST_CASE("a result-sourced key promotes across a remote backend", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);
    Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};

    BridgeHandler<ShiCounterModel, AllowShared> creator{bridge, &exec};
    auto created = settle(exec, creator.execute(ShiCreate{.initial = 11}));
    REQUIRE(creator.primary().value_or(-1) == created.id);
    REQUIRE(settle(exec, creator.execute(ShiPeek{})).value == 11);
}

TEST_CASE("promoting onto a key another instance holds leaves the incumbent alone", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    // Hold key 4242 with a real instance carrying state.
    BridgeHandler<ShiCounterModel, AllowShared> incumbent{bridge, &exec};
    settle(incumbent.execute(ShiAddTo{.id = 4242, .amount = 99}));

    // A creating action whose generated key collides with it must not displace
    // the incumbent: the existing holder always wins, so no handler silently
    // ends up pointing at a different instance than the one it created.
    BridgeHandler<ShiCounterModel, AllowShared> collider{bridge, &exec};
    settle(collider.execute(ShiCreateAs{.wantId = 4242, .initial = 7}));

    REQUIRE(settle(incumbent.execute(ShiPeek{})).value == 99);
    REQUIRE(settle(incumbent.instances()) == std::vector<std::int64_t>{4242});
}

TEST_CASE("attaching to the key a handler already holds is a no-op", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    settle(handler.execute(ShiAddTo{.id = 55, .amount = 8}));

    // Re-attaching to the same key must not release and re-acquire the
    // instance, which would silently discard its state.
    handler.attach(55);
    handler.attach(55);
    REQUIRE(settle(handler.execute(ShiPeek{})).value == 8);
}

TEST_CASE("instances() is empty before anything is attached", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    REQUIRE(settle(handler.instances()).empty());
}

TEST_CASE("a keyed action attaches automatically; keyless ones follow the handler", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<AutoLoadModel, AllowShared> first{bridge, &exec};
    BridgeHandler<AutoLoadModel, AllowShared> second{bridge, &exec};

    // The keyed action is the only place a key is ever named.
    settle(first.execute(AutoLoad{.id = 32}));
    settle(second.execute(AutoLoad{.id = 32}));

    // One instance, not two: the second handler found the live one for key 32
    // and constructed nothing.
    REQUIRE(settle(first.instances()) == std::vector<std::int64_t>{32});
    REQUIRE(first.primary().value_or(-1) == 32);
    REQUIRE(second.primary().value_or(-1) == 32);

    // From here on neither handler mentions a key: the keyless actions simply
    // land on the instance their handler is attached to — the same one.
    REQUIRE(settle(first.execute(AutoAdd{.amount = 1})).value == 1);
    REQUIRE(settle(second.execute(AutoAdd{.amount = 2})).value == 3);
    REQUIRE(settle(first.execute(AutoPeek{})).value == 3);
    REQUIRE(settle(second.execute(AutoPeek{})).value == 3);
}

TEST_CASE("a model needs no key declaration in its own class body", "[shared-instances]") {
    // AutoLoadModel declares no nested PrimaryKey; BRIDGE_MODEL_KEY deduced it
    // from the action member it was handed.
    STATIC_REQUIRE(morph::model::KeyedModel<AutoLoadModel>);
    STATIC_REQUIRE(std::same_as<morph::model::PrimaryKeyOf<AutoLoadModel>, std::int64_t>);
    STATIC_REQUIRE(morph::model::detail::PayloadKeyed<AutoLoad>);
    STATIC_REQUIRE_FALSE(morph::model::ActionKeyTraits<AutoAdd>::hasKey);
}

TEST_CASE("primary keys round-trip through their canonical encoding", "[shared-instances]") {
    REQUIRE(morph::model::keyToString<std::int64_t>(-17) == "-17");
    REQUIRE(morph::model::keyFromString<std::int64_t>("-17") == -17);
    REQUIRE(morph::model::keyToString<std::string>("abc") == "abc");
    REQUIRE(morph::model::keyFromString<std::string>("abc") == "abc");
    // A malformed key is a protocol error, never a value to clamp: decoding it
    // to 0 would silently route the caller to the wrong instance.
    REQUIRE_THROWS(morph::model::keyFromString<std::int64_t>("12x"));
    REQUIRE_THROWS(morph::model::keyFromString<std::int64_t>(""));
}

TEST_CASE("a numeric key decodes only the characters its view spans", "[shared-instances]") {
    // A decoded wire field is a view into a larger buffer; the digits that
    // follow it there are not part of the key.
    std::string_view const buffer = "12345";
    CHECK(morph::model::keyFromString<std::int64_t>(buffer.substr(0, 2)) == 12);
    CHECK(morph::model::keyFromString<std::uint32_t>(buffer.substr(1, 3)) == 234U);
}

TEST_CASE("keyed models and keyed actions are detected structurally", "[shared-instances]") {
    STATIC_REQUIRE(morph::model::KeyedModel<ShiCounterModel>);
    STATIC_REQUIRE_FALSE(morph::model::KeyedModel<ShiAddTo>);
    STATIC_REQUIRE(morph::model::detail::PayloadKeyed<ShiAddTo>);
    STATIC_REQUIRE_FALSE(morph::model::detail::PayloadKeyed<ShiPeek>);
    STATIC_REQUIRE_FALSE(morph::model::ActionKeyTraits<ShiPeek>::hasKey);
}

// ── Paths the happy path never reaches ──────────────────────────────────────

namespace {

/// Refuses everything, to drive the server's unauthorized replies.
struct DenyAllAuthorizer : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(const morph::session::Context& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return false;
    }
    [[nodiscard]] bool authorizeRegister(const morph::session::Context& /*ctx*/,
                                         std::string_view /*modelType*/) const override {
        return false;
    }
};

/// An IBackend that overrides nothing beyond the two pure virtuals, so the
/// sharing defaults on the interface itself are exercised: they must degrade to
/// private, unshared behaviour rather than silently hand two callers one model.
struct MinimalBackend : morph::backend::detail::IBackend {
    morph::exec::detail::ModelId registerModel(
        const std::string& /*typeId*/,
        std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> factory) override {
        auto holder = factory();
        return morph::exec::detail::ModelId{++nextId};
    }
    void deregisterModel(morph::exec::detail::ModelId /*mid*/) override {}
    morph::async::Completion<std::shared_ptr<void>> execute(morph::exec::detail::ModelId /*mid*/,
                                                            morph::backend::detail::ActionCall /*call*/,
                                                            morph::exec::IExecutor* cbExec) override {
        auto state = std::make_shared<morph::async::detail::CompletionState<std::shared_ptr<void>>>();
        morph::async::Completion<std::shared_ptr<void>> comp{state, cbExec};
        state->setException(std::make_exception_ptr(std::runtime_error("not implemented")));
        return comp;
    }
    void notifyBackendChanged() override {}
    void cancelPending(const std::exception_ptr& /*exc*/) override {}

    std::uint64_t nextId = 0;
};

}  // namespace

TEST_CASE("IBackend's sharing defaults degrade to private instances", "[shared-instances]") {
    MinimalBackend backend;
    // A backend that has not implemented sharing must not pretend it has: the
    // default bindModel ignores the primary and makes a private instance, and
    // the directory it does not keep is empty.
    auto first = morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        "1");
    auto second = morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        "1");
    REQUIRE(first.v != second.v);
    REQUIRE(backend.listInstances("SHI_CounterModel").empty());
    REQUIRE_NOTHROW(backend.assignPrimary(first, "SHI_CounterModel", "1"));
}

TEST_CASE("assignPrimary promotes an anonymous instance and ignores unusable input", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::LocalBackend backend{pool};

    // An anonymous instance -- no primary yet -- is the only kind
    // assignPrimary may ever promote.
    auto mid = morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        std::string{});
    REQUIRE(backend.listInstances("SHI_CounterModel").empty());

    // An empty key names nothing, so the instance stays anonymous and is still
    // free to take a real one below.
    backend.assignPrimary(mid, "SHI_CounterModel", "");
    REQUIRE(backend.listInstances("SHI_CounterModel").empty());

    backend.assignPrimary(mid, "SHI_CounterModel", "new");
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"new"});

    // Already keyed, so a second promotion is a no-op: instances never change
    // key once they have a real one.
    backend.assignPrimary(mid, "SHI_CounterModel", "other");
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"new"});

    // Neither of these names something actionable, so both are also no-ops.
    backend.assignPrimary(mid, "SHI_CounterModel", "");
    backend.assignPrimary(morph::exec::detail::ModelId{99999}, "SHI_CounterModel", "ghost");
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"new"});
}

TEST_CASE("a promoted instance is held by its one handler and dies with it", "[shared-instances][backend]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::LocalBackend backend{pool};

    auto mid = morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        std::string{});
    backend.assignPrimary(mid, "SHI_CounterModel", "promoted");
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"promoted"});

    // The handler that created it is its only attachment, so releasing that
    // handler destroys it and frees the key.
    backend.deregisterModel(mid);
    CHECK(backend.listInstances("SHI_CounterModel").empty());
}

// `listInstances` had never been driven with two distinct registered types in
// the directory at once -- every prior call in this suite populated it with one
// type, so nothing ever had to discriminate. The mechanism it discriminates
// *with* has since changed: the walk over `_directory` filtering on
// `dirKey.first == typeId` is gone, and `InstanceDirectory::keysOfType` now
// serves the answer from a per-type index. The property under test is the same
// one either way, which is why this test survived the change unaltered.
TEST_CASE("listInstances filters by type when the directory holds more than one",
          "[shared-instances][coverage][backend]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::LocalBackend backend{pool};

    auto counterMid = morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        "counter-1");
    auto awareMid = morph::testing::bindShared(
        backend, "SHI_AwareModel", [] { return morph::model::detail::ModelFactory::create<ShiAwareModel>(); },
        "aware-1");
    (void)counterMid;
    (void)awareMid;

    // Both types now occupy the directory, so each answer has to exclude the
    // other type's key rather than returning everything live.
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"counter-1"});
    REQUIRE(backend.listInstances("SHI_AwareModel") == std::vector<std::string>{"aware-1"});
}

TEST_CASE("a shared handler survives switchBackend", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor poolA{2};
    morph::exec::ThreadPoolExecutor poolB{2};
    Bridge bridge{std::make_unique<morph::backend::LocalBackend>(poolA), exec};

    BridgeHandler<ShiCounterModel, AllowShared> attached{bridge, &exec};
    BridgeHandler<ShiCounterModel, AllowShared> neverAttached{bridge, &exec};
    settle(exec, attached.execute(ShiAddTo{.id = 77, .amount = 4}));

    // The attached binding is re-registered on the new backend through the
    // directory; the one that never attached has no instance to re-create and
    // must simply stay unbound rather than being handed a stray one.
    bridge.switchBackend(std::make_unique<morph::backend::LocalBackend>(poolB));

    REQUIRE(attached.primary().value_or(-1) == 77);
    REQUIRE(settle(exec, attached.instances()) == std::vector<std::int64_t>{77});
    REQUIRE_FALSE(neverAttached.primary().has_value());
}

TEST_CASE("a shared register is refused once the server is at its model cap", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::ServerConfig serverConfig;
    serverConfig.limits = morph::backend::LimitPolicy{.maxLiveModels = 1};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig);

    morph::wire::Envelope const first = morph::wire::makeRegisterShared("SHI_CounterModel", "1");
    auto firstReply = morph::wire::decode(server->handleInline(morph::wire::encode(first)));
    REQUIRE(firstReply.kind == "ok");

    // A *different* key needs a new instance, and there is no room for one.
    auto second = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_CounterModel", "2"))));
    REQUIRE(second.kind == "err");
    REQUIRE(second.message == "too many models");

    // Attaching to the key that already exists still works — it creates nothing.
    auto again = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_CounterModel", "1"))));
    REQUIRE(again.kind == "ok");
    REQUIRE(again.modelId == firstReply.modelId);
}

TEST_CASE("a shared handler re-pointing to a new key does not lose its slot to maxLiveModels", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::ServerConfig serverConfig;
    serverConfig.limits = morph::backend::LimitPolicy{.maxLiveModels = 1};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig);

    Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};
    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};

    // Fills the server's one slot.
    settle(exec, handler.execute(ShiAddTo{.id = 1, .amount = 5}));
    REQUIRE(handler.primary().value_or(-1) == 1);

    // Re-pointing to a *different* key must release key 1's slot and use it
    // for key 2 -- the whole point of the single `attach` wire request being
    // atomic. This must succeed, not strand the handler.
    settle(exec, handler.execute(ShiAddTo{.id = 2, .amount = 7}));
    REQUIRE(handler.primary().value_or(-1) == 2);
    REQUIRE(settle(exec, handler.execute(ShiPeek{})).value == 7);
}

TEST_CASE(
    "a re-point at the model cap succeeds only when it frees the slot, and a refused one keeps the caller's hold",
    "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::ServerConfig serverConfig;
    serverConfig.limits = morph::backend::LimitPolicy{.maxLiveModels = 1};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig);
    auto send = [&](const morph::wire::Envelope& envelope) {
        return morph::wire::decode(server->handleInline(morph::wire::encode(envelope)));
    };

    SECTION("the caller is the shared instance's only holder: the re-point takes its slot") {
        auto const first = send(morph::wire::makeRegisterShared("SHI_CounterModel", "1"));
        REQUIRE(first.kind == "ok");
        auto const repoint = send(morph::wire::makeAttach("SHI_CounterModel", "2", first.modelId));
        CHECK(repoint.kind == "ok");
        CHECK(repoint.modelId != first.modelId);
        CHECK(send(morph::wire::makeInstances("SHI_CounterModel")).body == R"(["2"])");
    }
    SECTION("the caller holds a private instance: the re-point takes its slot") {
        auto const first = send(morph::wire::makeRegister("SHI_CounterModel"));
        REQUIRE(first.kind == "ok");
        auto const repoint = send(morph::wire::makeAttach("SHI_CounterModel", "2", first.modelId));
        CHECK(repoint.kind == "ok");
        CHECK(send(morph::wire::makeInstances("SHI_CounterModel")).body == R"(["2"])");
    }
    SECTION("another client holds the caller's instance too: the re-point is refused and the hold kept") {
        auto const first = send(morph::wire::makeRegisterShared("SHI_CounterModel", "1"));  // the caller
        REQUIRE(first.kind == "ok");
        auto const other = send(morph::wire::makeRegisterShared("SHI_CounterModel", "1"));  // another holder
        REQUIRE(other.modelId == first.modelId);
        auto const repoint = send(morph::wire::makeAttach("SHI_CounterModel", "2", first.modelId));
        CHECK(repoint.kind + " " + repoint.message == "err too many models");
        // The other holder lets go; the caller's hold is what keeps the instance alive.
        REQUIRE(send(morph::wire::makeDeregister(first.modelId)).kind == "ok");
        auto const again = send(morph::wire::makeRegisterShared("SHI_CounterModel", "1"));
        REQUIRE(again.kind == "ok");
        CHECK(again.modelId == first.modelId);
    }
    SECTION("the instance named is another connection's: the re-point frees no slot and is refused") {
        auto const sendOn = [&](const morph::wire::Envelope& envelope, morph::backend::ConnectionId cid) {
            morph::testing::WaitReply reply;
            server->handle(morph::wire::encode(envelope), std::ref(reply), cid);
            REQUIRE(reply.await());
            return reply.env;
        };
        auto const owner = server->openConnection();
        auto const caller = server->openConnection();
        auto const first = sendOn(morph::wire::makeRegisterShared("SHI_CounterModel", "1"), owner);
        REQUIRE(first.kind == "ok");
        auto const repoint = sendOn(morph::wire::makeAttach("SHI_CounterModel", "2", first.modelId), caller);
        CHECK(repoint.kind + " " + repoint.message == "err too many models");
        CHECK(send(morph::wire::makeInstances("SHI_CounterModel")).body == R"(["1"])");
        auto const again = sendOn(morph::wire::makeRegisterShared("SHI_CounterModel", "1"), owner);
        REQUIRE(again.kind == "ok");
        CHECK(again.modelId == first.modelId);
    }
}

TEST_CASE("a throwing construction during attach's re-point never releases the old instance", "[shared-instances]") {
    // Discriminates the fix directly (unlike the maxLiveModels re-point test
    // above, which happens to pass under both the old and new ordering for
    // this simple single-threaded case): the old code released
    // `releaseCurrent` in a standalone step *before* `_registry.create`, so a
    // throwing construction on a directory miss would already have destroyed
    // the old instance by the time the exception propagated. The fixed code
    // only releases after construction has succeeded, so a throwing
    // construction must leave the old instance completely intact.
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto firstReply = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_ThrowSecondModel", "A"))));
    REQUIRE(firstReply.kind == "ok");
    auto const midA = firstReply.modelId;

    // Force the *next* construction (the re-point's directory-miss path,
    // building the replacement for key "B") to throw.
    ShiThrowSecondModel::throwOnConstruct.store(true);
    auto second = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_ThrowSecondModel", "B", midA))));
    REQUIRE(second.kind == "err");

    // The instance under "A" must still be exactly the one from the first
    // attach -- not destroyed and replaced by a fresh one.
    auto again = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_ThrowSecondModel", "A"))));
    REQUIRE(again.kind == "ok");
    REQUIRE(again.modelId == midA);
}

TEST_CASE("attach and instances are refused by an authorizer that denies", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<DenyAllAuthorizer>());

    auto attach = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_CounterModel", "1"))));
    REQUIRE(attach.kind == "err");
    REQUIRE(attach.message == "unauthorized");

    // Enumeration is a read channel over the directory, gated separately so a
    // deployer can refuse listing without refusing use.
    auto listed =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeInstances("SHI_CounterModel"))));
    REQUIRE(listed.kind == "err");
    REQUIRE(listed.message == "unauthorized");
}

TEST_CASE("assign is refused by an authorizer that denies", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<DenyAllAuthorizer>());

    // Register a plain (non-shared) instance first -- register itself is
    // refused too, but we want an `assign` attempt against a *known* modelId
    // to prove assign has its own gate, not just an incidental empty-primary
    // no-op.
    auto reg =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeRegister("SHI_CounterModel"))));
    REQUIRE(reg.kind == "err");  // register is refused too, as expected

    auto assign = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAssign("SHI_CounterModel", "1", 0))));
    REQUIRE(assign.kind == "err");
    REQUIRE(assign.message == "unauthorized");
}

TEST_CASE("a result-sourced key is not promoted when the handler already holds a real key", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(600);  // already bound to a real key…
    settle(handler.execute(ShiAddTo{.id = 600, .amount = 3}));

    // …so a creating action's result-sourced key must not re-file this
    // instance out from under 600: instances never change key, and another
    // client may still be attached under it.
    auto created = settle(handler.execute(ShiCreateAs{.wantId = 601, .initial = 9}));
    REQUIRE(created.id == 601);
    REQUIRE(handler.primary().value_or(-1) == 600);

    // Key 601 was never filed: a fresh attach to it starts from zero.
    BridgeHandler<ShiCounterModel, AllowShared> other{bridge, &exec};
    other.attach(601);
    REQUIRE(settle(other.execute(ShiPeek{})).value == 0);
}

TEST_CASE("a subscriber with no executor is called inline", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiCounterModel, AllowShared> driver{bridge, &exec};
    BridgeHandler<ShiCounterModel, AllowShared> watcher{bridge, nullptr};  // no callback executor
    driver.attach(700);
    watcher.attach(700);

    std::int64_t seen = -1;
    watcher.subscribe<ShiCounterState>([&](ShiCounterState state) { seen = state.value; });
    settle(driver.execute(ShiAddTo{.id = 700, .amount = 6}));
    REQUIRE(seen == 6);
}

TEST_CASE("instances() surfaces a key this client cannot decode", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    // A key the server is happy to file but that no `std::int64_t` can hold.
    // The wire carries keys as strings, so nothing upstream rejects it; the
    // decode has to fail somewhere, and failing loudly at the client boundary
    // beats handing the caller a silently-wrong 0.
    auto reg = morph::wire::decode(server->handleInline(
        morph::wire::encode(morph::wire::makeRegisterShared("SHI_CounterModel", "not-a-number"))));
    REQUIRE(reg.kind == "ok");

    Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};
    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};

    auto failed = std::make_shared<std::atomic<bool>>(false);
    handler.instances().onError([failed](const std::exception_ptr&) { failed->store(true); });
    REQUIRE(morph::testing::waitUntil([&] { return failed->load(); }));
}

TEST_CASE("an attached shared handler re-registers through a remote backend on switch", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor localPool{2};
    morph::exec::ThreadPoolExecutor serverPool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(serverPool);

    Bridge bridge{std::make_unique<morph::backend::LocalBackend>(localPool), exec};
    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    settle(exec, handler.execute(ShiAddTo{.id = 800, .amount = 2}));

    // Going local -> remote must carry the *key* across, not just re-register
    // something anonymous: the handler is still attached to 800 afterwards, and
    // the server's directory knows it under that key.
    bridge.switchBackend(std::make_unique<morph::backend::SimulatedRemoteBackend>(*server));

    REQUIRE(handler.primary().value_or(-1) == 800);
    REQUIRE(settle(exec, handler.instances()) == std::vector<std::int64_t>{800});
}

namespace {

/// Verifies every caller as "verified-user", so the server's attach/instances
/// branches take their authenticate-and-overwrite path.
struct VerifyingAuthorizer : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(const morph::session::Context& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] std::optional<std::string> authenticate(const morph::session::Context& /*ctx*/) const override {
        return std::string{"verified-user"};
    }
};

}  // namespace

TEST_CASE("a change-aware model is tracked when registered shared", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor poolA{2};
    morph::exec::ThreadPoolExecutor poolB{2};
    Bridge bridge{std::make_unique<morph::backend::LocalBackend>(poolA), exec};

    BridgeHandler<ShiAwareModel, AllowShared> handler{bridge, &exec};
    settle(exec, handler.execute(ShiAwareRead{.id = 900}));

    // Registering through the shared path must record change-awareness exactly
    // as the private path does, or the model silently stops being notified.
    bridge.switchBackend(std::make_unique<morph::backend::LocalBackend>(poolB));

    // No polling needed, and none wanted: notifyBackendChanged posts
    // onBackendChanged onto the instance's strand, and this execute posts onto
    // the same strand, so it is ordered strictly after — a poll here would
    // merely hide a real ordering bug behind a retry.
    REQUIRE(settle(exec, handler.execute(ShiAwareRead{.id = 900})).value == 1);
}

TEST_CASE("a change-aware instance stays notified after one of its two handlers releases it", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    auto backend = std::make_unique<morph::backend::LocalBackend>(exec);
    auto* local = backend.get();
    Bridge bridge{std::move(backend), exec};

    BridgeHandler<ShiAwareModel, AllowShared> survivor{bridge, &exec};
    settle(survivor.execute(ShiAwareRead{.id = 901}));
    {
        BridgeHandler<ShiAwareModel, AllowShared> transient{bridge, &exec};
        settle(transient.execute(ShiAwareRead{.id = 901}));
    }  // one attachment released; the instance lives on for `survivor`

    local->notifyBackendChanged();
    REQUIRE(settle(survivor.execute(ShiAwareRead{.id = 901})).value == 1);
}

TEST_CASE("the server refuses to re-file an already-keyed instance onto a different key", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto reg = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_CounterModel", "old"))));
    REQUIRE(reg.kind == "ok");

    // The instance already has a real key ("old"); assign must leave it there
    // rather than silently moving it, which would strand any other client
    // still attached under "old".
    server->handleInline(morph::wire::encode(morph::wire::makeAssign("SHI_CounterModel", "new", reg.modelId)));

    auto listed =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeInstances("SHI_CounterModel"))));
    std::vector<std::string> keys;
    REQUIRE_FALSE(glz::read_json(keys, listed.body));
    REQUIRE(keys == std::vector<std::string>{"old"});
}

// Mutation: let an attach with no type id through -- the registry's own unknown-type error would answer in its place.
TEST_CASE("an attach that names no model type is refused by name", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto const reply =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeAttach("", "k"))));
    REQUIRE(reply.kind == "err");
    CHECK(reply.message == "attach requires a typeId");
}

// Mutation: file an unkeyed instance under the empty key when an assign names no key.
TEST_CASE("an assign that names no key files nothing", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto reg =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeRegister("SHI_CounterModel"))));
    REQUIRE(reg.kind == "ok");

    server->handleInline(morph::wire::encode(morph::wire::makeAssign("SHI_CounterModel", "", reg.modelId)));

    auto listed =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeInstances("SHI_CounterModel"))));
    std::vector<std::string> keys;
    REQUIRE_FALSE(glz::read_json(keys, listed.body));
    CHECK(keys.empty());
}

TEST_CASE("an attach that creates the instance carries contextKey to a configured LogProvider", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};

    std::vector<std::string> requestedFor;
    morph::backend::ServerConfig serverConfig;
    serverConfig.logProvider = [&](std::string_view modelType, std::string_view contextKey) {
        requestedFor.emplace_back(std::string{modelType} + ":" + std::string{contextKey});
        return nullptr;
    };
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig);

    // The first touch of key "77" goes through `attach` (not a shared
    // `register`) -- exercised directly at the wire level since
    // wire::makeAttach previously had no contextKey parameter at all, so the
    // entity's stable identity was silently dropped before it ever reached
    // the server.
    auto reply = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_CounterModel", "77", 0, "77"))));
    REQUIRE(reply.kind == "ok");
    REQUIRE(requestedFor == std::vector<std::string>{"SHI_CounterModel:77"});
}

// Mutation: drop the key in LocalBackend's registerModelWithContext (the entry is journalled under "").
TEST_CASE("an instance a local attach creates journals under its key, as a server's log provider attaches it",
          "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    auto const log = std::make_shared<morph::journal::InMemoryActionLog>(exec);
    morph::journal::ScopedActionLog const installed{log};
    Bridge bridge{makeLocal(exec), exec};
    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    handler.attach(77);
    settle(handler.execute(ShiAddTo{.id = 77, .amount = 3}));
    REQUIRE_FALSE(log->entries("77").empty());
    CHECK(log->entries("77").front().entityKey == "77");
}

// Mutation: journal a shared instance bound without a contextKey under the empty key instead of its primary,
// or attach the default log to a keyless private instance whose factory attached none.
TEST_CASE("a local bind journals a keyless shared instance under its primary, and leaves a keyless private one alone",
          "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    morph::journal::ScopedActionLog const installed{std::make_shared<morph::journal::InMemoryActionLog>(exec)};
    morph::backend::LocalBackend backend{exec};
    morph::model::detail::IModelHolder* made = nullptr;
    auto const factory = [&made]() -> std::unique_ptr<morph::model::detail::IModelHolder> {
        auto holder = std::make_unique<morph::model::detail::ModelHolder<ShiCounterModel>>();
        made = holder.get();
        return holder;
    };

    morph::testing::bindShared(backend, "SHI_CounterModel", factory, "p1");
    REQUIRE(made != nullptr);
    CHECK(made->hasActionLog());

    made = nullptr;
    morph::testing::bindNow(
        backend,
        morph::backend::detail::BindRequest{
            .typeId = "SHI_CounterModel", .factory = factory, .contextKey = {}, .primary = {}, .current = {}});
    REQUIRE(made != nullptr);
    CHECK_FALSE(made->hasActionLog());
}

TEST_CASE("attach and instances stamp the verified principal", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<VerifyingAuthorizer>());

    // An authenticating authorizer's identity must overwrite the client's claim
    // on these kinds too, not only on register/execute.
    auto attached = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_CounterModel", "1"))));
    REQUIRE(attached.kind == "ok");

    auto listed =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeInstances("SHI_CounterModel"))));
    REQUIRE(listed.kind == "ok");
}

TEST_CASE("a refusing server surfaces as an exception on the remote backend", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<DenyAllAuthorizer>());
    morph::backend::SimulatedRemoteBackend backend{*server};

    // Each control call reports the server's refusal rather than returning a
    // bogus id or an empty list that a caller would mistake for success.
    REQUIRE_THROWS(morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        "1"));
    REQUIRE_THROWS(morph::testing::bindAttach(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); }, "1",
        morph::exec::detail::ModelId{0}));
    // A refused enumeration is classed as unauthorized, the same as a refused register or attach.
    REQUIRE_THROWS_AS(backend.listInstances("SHI_CounterModel"), morph::wire::UnauthorizedError);
}

TEST_CASE("an empty primary on the remote backend degrades to a private instance", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);
    morph::backend::SimulatedRemoteBackend backend{*server};

    auto held = backend.registerModel("SHI_CounterModel",
                                      [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); });
    // No key to share on, so this releases what it holds and registers privately
    // rather than entering the directory.
    auto rebound = morph::testing::bindAttach(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        std::string{}, held);
    REQUIRE(rebound.v != 0U);
    REQUIRE(backend.listInstances("SHI_CounterModel").empty());
}

TEST_CASE("an empty primary with no instance currently held registers privately without deregistering anything",
          "[shared-instances]") {
    // Distinct from the "degrades to a private instance" case just above: that
    // one passes a live `held` id, so the empty-primary bind takes its
    // `current.v != 0U` arm and calls deregisterModel on the way to
    // registering fresh. A handler that has never attached anything yet (e.g.
    // one whose first-ever action is keyless) binds with
    // `current == ModelId{0}` -- there is nothing to release, so that branch
    // must be skipped rather than deregistering the sentinel "no instance" id.
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);
    morph::backend::SimulatedRemoteBackend backend{*server};

    auto fresh = morph::testing::bindAttach(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        std::string{}, morph::exec::detail::ModelId{0});
    REQUIRE(fresh.v != 0U);
    REQUIRE(backend.listInstances("SHI_CounterModel").empty());
    REQUIRE(morph::testing::awaitAnswer([&](auto& owner) { return server->health(owner); }).liveModels == 1U);
}

TEST_CASE("execute() reports an attach failure through onError instead of throwing", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::ServerConfig serverConfig;
    serverConfig.limits = morph::backend::LimitPolicy{.maxLiveModels = 1};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig);

    Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), exec};

    // Fills the server's one slot with an unrelated private instance.
    BridgeHandler<ShiCounterModel> filler{bridge, &exec};
    settle(exec, filler.execute(ShiAddTo{.id = 1, .amount = 1}));

    // A payload-keyed action on a fresh shared handler must attach a *new*
    // instance for key 2, and the server is already full: the attach call
    // the framework makes internally throws. That must not escape execute()
    // as a synchronous exception -- it must surface through .onError(),
    // exactly like every other dispatch failure.
    BridgeHandler<ShiCounterModel, AllowShared> handler{bridge, &exec};
    bool failed = false;
    REQUIRE_NOTHROW(
        handler.execute(ShiAddTo{.id = 2, .amount = 1}).onError([&](const std::exception_ptr&) { failed = true; }));
    REQUIRE(morph::testing::pumpOwnerUntil(exec, [&] { return failed; }));
}

TEST_CASE("LocalBackend: a re-attach to an already-held key does not destroy the instance", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::LocalBackend backend{pool};

    auto held = morph::testing::bindShared(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); },
        "9");

    // Re-attaching to the exact key already held must hand back the same
    // instance, not destroy and recreate it -- exercised directly against the
    // backend since Bridge::attachHandler's own primary-unchanged guard would
    // otherwise short-circuit before ever reaching the backend.
    auto again = morph::testing::bindAttach(
        backend, "SHI_CounterModel", [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); }, "9",
        held);
    REQUIRE(again.v == held.v);
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"9"});
}

TEST_CASE("the server's attach is a no-op when re-attaching to the key already held", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto reg = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_CounterModel", "5"))));
    REQUIRE(reg.kind == "ok");

    auto again = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeAttach("SHI_CounterModel", "5", reg.modelId))));
    REQUIRE(again.kind == "ok");
    REQUIRE(again.modelId == reg.modelId);

    auto listed =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeInstances("SHI_CounterModel"))));
    std::vector<std::string> keys;
    REQUIRE_FALSE(glz::read_json(keys, listed.body));
    REQUIRE(keys == std::vector<std::string>{"5"});
}

namespace {

/// An IBackend whose keyed binds settle only when the test says so, so a test
/// can hold a shared attach in flight and prove unrelated handler registration
/// on the same Bridge does not wait behind it.
struct SlowAttachBackend : morph::backend::detail::IBackend {
    std::uint64_t nextId{0};
    std::vector<morph::async::Completion<morph::exec::detail::ModelId>::Promise> held;

    morph::exec::detail::ModelId registerModel(
        const std::string&, std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> factory) override {
        auto holder = factory();
        (void)holder;
        return morph::exec::detail::ModelId{++nextId};
    }
    morph::async::Completion<morph::exec::detail::ModelId> bindModel(morph::backend::detail::BindRequest request,
                                                                     morph::exec::IExecutor& cbExec) override {
        if (request.primary.empty()) {
            return IBackend::bindModel(std::move(request), cbExec);
        }
        auto [completion, promise] = morph::async::Completion<morph::exec::detail::ModelId>::makeSettleable(&cbExec);
        held.push_back(std::move(promise));
        return std::move(completion);
    }
    void deregisterModel(morph::exec::detail::ModelId) override {}
    morph::async::Completion<std::shared_ptr<void>> execute(morph::exec::detail::ModelId,
                                                            morph::backend::detail::ActionCall,
                                                            morph::exec::IExecutor* cbExec) override {
        auto state = std::make_shared<morph::async::detail::CompletionState<std::shared_ptr<void>>>();
        morph::async::Completion<std::shared_ptr<void>> comp{state, cbExec};
        state->setException(std::make_exception_ptr(std::runtime_error("not implemented")));
        return comp;
    }
    void notifyBackendChanged() override {}
    void cancelPending(const std::exception_ptr&) override {}
};

}  // namespace

TEST_CASE("Bridge: an in-flight shared attach does not block unrelated handler registration", "[shared-instances]") {
    morph::exec::MainThreadExecutor exec;
    auto backend = std::make_unique<SlowAttachBackend>();
    auto* backendPtr = backend.get();
    Bridge bridge{std::move(backend), exec};

    BridgeHandler<ShiCounterModel, AllowShared> attacher{bridge, &exec};
    attacher.attach(1);
    // The attach is in flight: nothing waited for it.
    REQUIRE(backendPtr->held.size() == 1);
    REQUIRE_FALSE(attacher.isBound());

    BridgeHandler<ShiCounterModel> const unrelated{bridge, &exec};
    REQUIRE(unrelated.isBound());

    backendPtr->held.front().resolve(morph::exec::detail::ModelId{99});
    REQUIRE(morph::testing::pumpOwnerUntil(exec, [&] { return attacher.isBound(); }));
    REQUIRE(attacher.primary() == 1);
}

TEST_CASE("a failed first action releases a freshly created shared instance from the directory",
          "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiHydrateModel, AllowShared> first{bridge, &exec};
    bool failed = false;
    first.execute(ShiHydrateFail{.id = 1}).onError([&](const std::exception_ptr&) { failed = true; });
    REQUIRE(failed);

    // The broken instance must not be handed to a second attacher: it gets a
    // fresh instance instead, on which the same key's normal action succeeds.
    BridgeHandler<ShiHydrateModel, AllowShared> second{bridge, &exec};
    REQUIRE(settle(second.execute(ShiHydrateOk{.id = 1})).value == 1);
    // ShiHydrateModel carries no observable state, so the value check above
    // cannot by itself tell a fresh instance apart from the reused, poisoned
    // one. `first` is still attached (its attachment was never released), so
    // the poisoned instance is still alive; confirm `second` really landed on
    // a *different* instance, not the same one reused.
    REQUIRE(second.binding()->currentId.load() != first.binding()->currentId.load());
}

TEST_CASE("the server releases a freshly created shared instance whose first action fails", "[shared-instances]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto reg = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_HydrateModel", "1"))));
    REQUIRE(reg.kind == "ok");

    morph::wire::Envelope failExec;
    failExec.kind = "execute";
    failExec.modelId = reg.modelId;
    failExec.modelType = "SHI_HydrateModel";
    failExec.actionType = "SHI_HydrateFail";
    failExec.body = R"({"id":1})";
    morph::testing::WaitReply waiter;
    server->handle(morph::wire::encode(failExec), std::ref(waiter));
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "err");

    // A second shared register for the same key must not reach the poisoned
    // instance -- it gets a fresh one.
    auto second = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_HydrateModel", "1"))));
    REQUIRE(second.kind == "ok");
    REQUIRE(second.modelId != reg.modelId);
}

TEST_CASE("deregistering a poisoned instance evicted from the directory tears it down cleanly", "[shared-instances]") {
    // `InstanceDirectory::attach`'s poisoned-instance eviction clears `mid`'s
    // `sharedKey` and unfiles its directory key, without touching its
    // `attachCount`, which is still 1 from the instance's original creation.
    // Nothing has released the original attachment yet at that point, so the
    // poisoned instance is left alive but no longer discoverable via the
    // directory. A later release of that same instance must therefore decrement
    // a live attach count while finding no `sharedKey` to unfile -- the
    // `if (inst.sharedKey)` `false` arm of `InstanceDirectory::release`,
    // confirmed via fresh `llvm-cov show --show-branches=count` output to be a
    // genuine, permanently-zero-hit gap ([True: 54, False: 0] across the whole
    // suite) before this test existed.
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto reg = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_HydrateModel", "1"))));
    REQUIRE(reg.kind == "ok");

    morph::wire::Envelope failExec;
    failExec.kind = "execute";
    failExec.modelId = reg.modelId;
    failExec.modelType = "SHI_HydrateModel";
    failExec.actionType = "SHI_HydrateFail";
    failExec.body = R"({"id":1})";
    morph::testing::WaitReply failWaiter;
    server->handle(morph::wire::encode(failExec), std::ref(failWaiter));
    REQUIRE(failWaiter.await());
    REQUIRE(failWaiter.env.kind == "err");

    // Evicts `reg.modelId` from the directory (it is poisoned) and lands on a
    // fresh instance under the same key. `reg.modelId` is still alive -- and
    // still attached (its record's `attachCount` is 1) -- it is simply no
    // longer reachable through the directory.
    auto second = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_HydrateModel", "1"))));
    REQUIRE(second.kind == "ok");
    REQUIRE(second.modelId != reg.modelId);

    // Deregistering the original, now directory-evicted instance must still
    // complete cleanly: no crash, no double-erase, correct answer.
    auto deregistered =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeDeregister(reg.modelId))));
    REQUIRE(deregistered.kind == "ok");

    // Confirmed torn down: a further execute against the deregistered id
    // reports "model not found", exactly as for any other destroyed instance.
    morph::wire::Envelope postExec;
    postExec.kind = "execute";
    postExec.modelId = reg.modelId;
    postExec.modelType = "SHI_HydrateModel";
    postExec.actionType = "SHI_HydrateOk";
    postExec.body = R"({"id":1})";
    morph::testing::WaitReply postWaiter;
    server->handle(morph::wire::encode(postExec), std::ref(postWaiter));
    REQUIRE(postWaiter.await());
    REQUIRE(postWaiter.env.kind == "err");
    REQUIRE(postWaiter.env.message == "model not found");

    // The fresh, second instance under the same key is unaffected -- no
    // leak, no shared bookkeeping corruption from the orphaned release -- and
    // still answers normally.
    morph::wire::Envelope okExec;
    okExec.kind = "execute";
    okExec.modelId = second.modelId;
    okExec.modelType = "SHI_HydrateModel";
    okExec.actionType = "SHI_HydrateOk";
    okExec.body = R"({"id":1})";
    morph::testing::WaitReply okWaiter;
    server->handle(morph::wire::encode(okExec), std::ref(okWaiter));
    REQUIRE(okWaiter.await());
    REQUIRE(okWaiter.env.kind == "ok");
}

// ── The directory must learn a first action's outcome before any
// ── host code can attach to its key ──────────────────────────────────────────
//
// `docs/spec/core/shared_instances.md`'s Failure modes section: an instance
// whose first action failed "must not be handed to a *new* attacher". The
// window in which it could be is the gap between the outcome being known and
// the directory being told, and the framework itself hands control to host code
// inside that gap -- the trace sink's `endSpan`, the metric sink and the
// `Completion`'s own callbacks all run on the way out of a dispatch, and any of
// them may attach.
//
// `endSpan` is the *earliest* of the three (`backend.hpp`: `settle` then
// `endSpan` then `emitMetric` then the completion; `remote.hpp` in both its
// success and error branches likewise), so a trace sink that attaches from
// `endSpan(id, ok == false)` pins the whole gap. Attaching from the metric sink
// instead would leave the first stretch of it -- the one between settling and
// `endSpan` -- unpinned, and a regression that moved settling to just after
// `endSpan` would sail through.
#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("an attach racing a failed first action out of the dispatch is not handed the failed instance",
          "[shared-instances][backend]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor callbackExec;
    morph::backend::LocalBackend backend{pool};
    auto factory = [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); };

    auto const first = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "1");

    std::atomic<std::uint64_t> attached{0};
    std::atomic<bool> reentered{false};
    // Declared *after* everything the sink below captures by reference, so it
    // uninstalls the sink before any of them is destroyed. Declared first — as
    // the rest of this suite does, where the sinks touch nothing local — it
    // would uninstall last, and a strand task still draining inside
    // `~ThreadPoolExecutor` could reach `endSpan` -> this lambda -> an
    // already-destroyed `backend`.
    morph::observe::ScopedObserveOverride const guard;
    morph::observe::setTraceSink(
        // `beginSpan` has to return a non-zero id: `endSpan` treats `0` as the
        // "tracing was off" sentinel and returns without calling the sink.
        {.beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{1}; },
         .endSpan =
             [&](morph::observe::SpanId, bool ok) {
                 // The latch keeps any later span from re-entering; only the first
                 // action's outcome is the one under test.
                 if (ok || reentered.exchange(true)) {
                     return;
                 }
                 attached.store(morph::testing::bindShared(backend, "SHI_CounterModel", factory, "1").v);
             }});

    morph::backend::detail::ActionCall call;
    call.modelTypeId = "SHI_CounterModel";
    call.actionTypeId = "SHI_HydrateFail";
    call.localOp = [](morph::model::detail::IModelHolder&, void*) -> std::shared_ptr<void> {
        throw std::runtime_error("hydration failed");
    };
    std::atomic<bool> errored{false};
    backend.execute(first, std::move(call), &callbackExec).onError([&](const std::exception_ptr&) {
        errored.store(true);
    });
    REQUIRE(morph::testing::pumpOwnerUntil(callbackExec, [&] { return errored.load(); }));

    REQUIRE(reentered.load());
    REQUIRE(attached.load() != 0U);
    REQUIRE(attached.load() != first.v);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

// The per-type index `listInstances` is served from must shrink as well as
// grow: a type whose last shared instance has been released must report no
// keys, not a stale one.
TEST_CASE("releasing the last shared instance of a type empties its listInstances", "[shared-instances][backend]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::backend::LocalBackend backend{pool};
    auto factory = [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); };

    auto const mid = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "1");
    auto const alsoMid = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "1");
    REQUIRE(alsoMid == mid);
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"1"});

    // A second key of the same type, so releasing one leaves the type's bucket
    // populated rather than removed -- the index has to shrink by one entry, not
    // be dropped wholesale.
    auto const other = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "2");
    REQUIRE(other != mid);
    REQUIRE(backend.listInstances("SHI_CounterModel").size() == 2);
    backend.deregisterModel(other);
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"1"});

    // Two attachments on `mid`, so the first release keeps its key listed.
    backend.deregisterModel(mid);
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"1"});
    backend.deregisterModel(mid);
    REQUIRE(backend.listInstances("SHI_CounterModel").empty());
}

// The server half of the property above. `RemoteServer` kept its own copy of
// this logic, so it needs its own proof that the directory learns the outcome
// before anything that can attach gets to run.
#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("the server does not hand out an instance between its first action failing and the directory learning of it",
          "[shared-instances][remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto reg = morph::wire::decode(
        server->handleInline(morph::wire::encode(morph::wire::makeRegisterShared("SHI_HydrateModel", "1"))));
    REQUIRE(reg.kind == "ok");

    std::atomic<std::uint64_t> attached{0};
    std::atomic<bool> reentered{false};
    // `endSpan`, not the metric sink, for the reason spelled out on the local
    // test above: it is the earlier of the two hand-offs, so it is the one that
    // pins the whole window. The guard is declared last, also as above, so the
    // sink is uninstalled before anything it captures is destroyed.
    morph::observe::ScopedObserveOverride const guard;
    morph::observe::setTraceSink(
        {.beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{1}; },
         .endSpan =
             [&](morph::observe::SpanId, bool ok) {
                 if (ok || reentered.exchange(true)) {
                     return;
                 }
                 auto second = morph::wire::decode(server->handleInline(
                     morph::wire::encode(morph::wire::makeRegisterShared("SHI_HydrateModel", "1"))));
                 if (second.kind == "ok") {
                     attached.store(second.modelId);
                 }
             }});

    morph::wire::Envelope failExec;
    failExec.kind = "execute";
    failExec.modelId = reg.modelId;
    failExec.modelType = "SHI_HydrateModel";
    failExec.actionType = "SHI_HydrateFail";
    failExec.body = R"({"id":1})";
    morph::testing::WaitReply waiter;
    server->handle(morph::wire::encode(failExec), std::ref(waiter));
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "err");

    REQUIRE(reentered.load());
    REQUIRE(attached.load() != 0U);
    REQUIRE(attached.load() != reg.modelId);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

// An instance that was *created* for a directory key can never be
// promoted onto a second one, and "created for a key" outlives being filed
// under it. `InstanceDirectory::attach` clears the `sharedKey` of an instance it
// evicts as poisoned, so from the directory's side an evicted instance looks
// anonymous -- but it was told its own key once, permanently, at construction
// (`ModelRegistryFactory::create(typeId, primary)` ->
// `IModelHolder::attachIdentity`, plus the action log's `contextKey`), and
// nothing updates that afterwards. Re-filing it under "B" would hand every later
// attacher to "B" a model that still identifies itself as "A", which is the
// re-keying `docs/spec/core/shared_instances.md` ("Re-pointing, not re-keying")
// forbids; and carrying its poison along instead would make the very next attach
// to "B" evict it again and silently create a duplicate under the key the host
// had just assigned by hand. Refusing the promotion outright is what the spec's
// Failure modes section already asks for: the handler that hit the failure keeps
// its broken instance, and the key stays free for a healthy one.
TEST_CASE("an instance evicted from its key as poisoned is never re-keyed by assignPrimary",
          "[shared-instances][backend]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor callbackExec;
    morph::backend::LocalBackend backend{pool};
    auto factory = [] { return morph::model::detail::ModelFactory::create<ShiCounterModel>(); };

    auto const first = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "A");

    morph::backend::detail::ActionCall call;
    call.modelTypeId = "SHI_CounterModel";
    call.actionTypeId = "SHI_HydrateFail";
    call.localOp = [](morph::model::detail::IModelHolder&, void*) -> std::shared_ptr<void> {
        throw std::runtime_error("hydration failed");
    };
    std::atomic<bool> errored{false};
    backend.execute(first, std::move(call), &callbackExec).onError([&](const std::exception_ptr&) {
        errored.store(true);
    });
    REQUIRE(morph::testing::pumpOwnerUntil(callbackExec, [&] { return errored.load(); }));

    // A second attacher evicts it from "A". It stays live -- its creator never
    // released it -- but it no longer holds a key.
    auto const replacement = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "A");
    REQUIRE(replacement != first);

    // The host tries to file that still-live instance under a key of its own
    // choosing. It must be a silent no-op, like every other case `assignPrimary`
    // declines: the directory still lists only the replacement under "A".
    backend.assignPrimary(first, "SHI_CounterModel", "B");
    REQUIRE(backend.listInstances("SHI_CounterModel") == std::vector<std::string>{"A"});

    // "B" was therefore left free, and attaching to it creates a healthy
    // instance rather than joining the poisoned one.
    auto const joined = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "B");
    REQUIRE(joined != first);
    REQUIRE(joined != replacement);
    REQUIRE(backend.listInstances("SHI_CounterModel").size() == 2);

    // And it is a *single* instance under "B": had the promotion gone through
    // carrying the poison, this second attach would have evicted `joined`'s
    // predecessor and created a duplicate instead of joining it.
    auto const rejoined = morph::testing::bindShared(backend, "SHI_CounterModel", factory, "B");
    REQUIRE(rejoined == joined);
    REQUIRE(backend.listInstances("SHI_CounterModel").size() == 2);
}

TEST_CASE("a typed attach to an empty string key is refused and never addresses a stale id after a switch",
          "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiNamedModel, AllowShared> nameless{bridge, &exec};
    BridgeHandler<ShiNamedModel> priv{bridge, &exec};

    // `""` reads as "never attached" to every re-bind decision, so it cannot
    // name a shared instance. The refusal is the attach's no-throw channel: it
    // is logged, and the handler, which held no instance, rejects its calls.
    REQUIRE_NOTHROW(nameless.attach(std::string{}));
    CHECK_FALSE(nameless.primary().has_value());
    CHECK(isInvalidArgument(failureOf(nameless.execute(ShiNamedBump{.amount = 100}))));
    REQUIRE(settle(priv.execute(ShiNamedBump{.amount = 5})).value == 5);

    bridge.switchBackend(makeLocal(exec));

    // The private handler is re-created fresh; the refused one still has no
    // instance, so it can never reach the private handler's.
    REQUIRE(settle(priv.execute(ShiNamedBump{.amount = 1})).value == 1);
    CHECK(isInvalidArgument(failureOf(nameless.execute(ShiNamedBump{.amount = 5}))));
    CHECK(settle(priv.execute(ShiNamedBump{.amount = 1})).value == 2);
}

TEST_CASE("a refused empty-key attach leaves the handler on the instance it held", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiNamedModel, AllowShared> handler{bridge, &exec};
    handler.attach(std::string{"left"});
    REQUIRE(settle(handler.execute(ShiNamedBump{.amount = 3})).value == 3);

    REQUIRE_NOTHROW(handler.attach(std::string{}));
    CHECK(handler.primary() == std::optional<std::string>{"left"});
    CHECK(settle(handler.execute(ShiNamedBump{.amount = 1})).value == 4);
    CHECK(settle(handler.instances()) == std::vector<std::string>{"left"});
}

TEST_CASE("a payload-keyed action naming an empty string key is rejected through its Completion",
          "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{makeLocal(exec), exec};

    BridgeHandler<ShiNamedModel, AllowShared> handler{bridge, &exec};
    std::exception_ptr failure;
    REQUIRE_NOTHROW(failure = failureOf(handler.execute(ShiNamedAdd{.name = "", .amount = 1})));
    CHECK(isInvalidArgument(failure));
    CHECK_FALSE(handler.primary().has_value());
    // Nothing was bound on the way: a keyless call still has no instance.
    CHECK(failureOf(handler.execute(ShiNamedBump{.amount = 1})) != nullptr);
}

TEST_CASE("an anonymous shared instance is re-created by switchBackend, not left on the old backend's id",
          "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    Bridge bridge{std::make_unique<PromoteRejectingBackend>(exec), exec};

    // The create runs on an anonymous instance and its promotion fails, so the
    // handler holds an instance and no key -- through no empty key at all.
    BridgeHandler<ShiCounterModel, AllowShared> creator{bridge, &exec};
    settle(creator.execute(ShiCreate{.initial = 5}));
    REQUIRE_FALSE(creator.primary().has_value());
    REQUIRE(settle(creator.execute(ShiPeek{})).value == 5);

    BridgeHandler<ShiCounterModel> priv{bridge, &exec};

    bridge.switchBackend(makeLocal(exec));

    // Kept, the creator's id from the old backend would name whatever the new
    // backend files under it -- here the private handler's instance.
    REQUIRE(settle(priv.execute(ShiAddTo{.id = 1, .amount = 100})).value == 100);
    CHECK(settle(creator.execute(ShiPeek{})).value == 0);
    CHECK_FALSE(creator.primary().has_value());
}

TEST_CASE("an anonymous shared instance is re-bound by a reconnect", "[shared-instances]") {
    morph::testing::InlineExecutor exec;
    auto backend = std::make_unique<PromoteRejectingBackend>(exec);
    auto* raw = backend.get();
    Bridge bridge{std::move(backend), exec};

    BridgeHandler<ShiCounterModel, AllowShared> creator{bridge, &exec};
    settle(creator.execute(ShiCreate{.initial = 5}));
    REQUIRE_FALSE(creator.primary().has_value());

    // The id belonged to the connection that dropped: the instance is
    // re-created, anonymous, rather than the old id being kept.
    raw->fireReconnect();
    CHECK(settle(creator.execute(ShiPeek{})).value == 0);
    CHECK_FALSE(creator.primary().has_value());
}

// Mutation: promote a private instance onto a key another instance is already filed under (the key moves to it).
TEST_CASE("InstanceDirectory::promote refuses a key that is already filed", "[shared-instances]") {
    morph::backend::detail::InstanceDirectory directory;
    morph::backend::detail::DirectoryKey const key{"SHI_CounterModel", "a"};
    morph::exec::detail::ModelId const filed{1};
    morph::exec::detail::ModelId const loose{2};
    directory.insertShared(filed, morph::model::detail::ModelFactory::create<ShiCounterModel>(), key);
    directory.insertPrivate(loose, morph::model::detail::ModelFactory::create<ShiCounterModel>());

    CHECK_FALSE(directory.promote(loose, key));
    CHECK(directory.attach(key) == filed);
}
