// SPDX-License-Identifier: Apache-2.0
//
// IBackend's structural registration surface
// (`bindModel`/`promoteModel`, `BindRequest`/`PromoteRequest`) and
// `SynchronousBackendAdapter`.
//
// The claim under test is not "registration works" -- the legacy verbs already
// covered that. It is that the two things the four `*Async` twins could only
// state in prose are now properties of the signature:
//
//   1. The continuation is not optional, so no call site carries a fallback.
//   2. The continuation is delivered on the executor the *caller* named, never
//      on whichever thread the backend happened to settle on. That is the
//      threading contract `backend.hpp`'s `@note` block could only assert and
//      nothing could check.
//
// Every delivery assertion below is written so it would fail if delivery went
// inline on the settling thread: the caller's executor is a
// `MainThreadExecutor` that runs nothing until this thread drains it, and the
// backend settles from a different thread, asserted to be a different thread.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/model.hpp>
#include <morph/core/strand.hpp>
#include <morph/core/wire.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bind_support.hpp"
#include "test_support.hpp"

using morph::backend::SynchronousBackendAdapter;
using morph::backend::detail::BindRequest;
using morph::backend::detail::IBackend;
using morph::backend::detail::PromoteRequest;
using morph::exec::detail::ModelId;
using ModelCompletion = morph::async::Completion<ModelId>;

constexpr std::string_view kTypeId = "RS_Model";

struct RegistrationSurfaceModel {
    int value = 0;
};

template <>
struct morph::model::ModelTraits<RegistrationSurfaceModel> {
    static constexpr std::string_view typeId() { return kTypeId; }
};

namespace {

/// @brief Records which verb the default `bindModel` reached for.
///
/// Every verb returns a distinct `ModelId`, so the resolved value alone
/// identifies the branch taken even without reading `calls`.
struct RecordingBackend : IBackend {
    std::vector<std::string> calls;

    ModelId registerModel(const std::string& /*typeId*/,
                          std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> /*factory*/) override {
        calls.emplace_back("registerModel");
        return ModelId{1};
    }

    ModelId registerModelWithContext(const std::string& /*typeId*/,
                                     std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> /*factory*/,
                                     std::string_view contextKey) override {
        calls.emplace_back("registerModelWithContext:" + std::string{contextKey});
        return ModelId{2};
    }

    void assignPrimary(ModelId mid, const std::string& /*typeId*/, std::string_view primary) override {
        calls.emplace_back("assignPrimary:" + std::to_string(mid.v) + ":" + std::string{primary});
    }

    std::vector<std::string> listInstances(const std::string& /*typeId*/) override {
        calls.emplace_back("listInstances");
        return {"listed"};
    }

    void deregisterModel(ModelId mid) override { calls.emplace_back("deregisterModel:" + std::to_string(mid.v)); }

    morph::async::Completion<std::shared_ptr<void>> execute(ModelId mid, morph::backend::detail::ActionCall /*call*/,
                                                            morph::exec::IExecutor* /*cbExec*/) override {
        calls.emplace_back("execute:" + std::to_string(mid.v));
        return {};
    }

    void notifyBackendChanged() override { calls.emplace_back("notifyBackendChanged"); }

    void cancelPending(const std::exception_ptr& /*exc*/) override { calls.emplace_back("cancelPending"); }

    void setReconnectHandler(std::function<void()> /*handler*/, morph::exec::IExecutor* /*exec*/) override {
        calls.emplace_back("setReconnectHandler");
    }

    void setEventHandler(std::function<void(morph::wire::EventBody)> /*handler*/,
                         morph::exec::IExecutor* /*exec*/) override {
        calls.emplace_back("setEventHandler");
    }

    void setConnectHandler(const std::function<void()>& /*handler*/) override {
        calls.emplace_back("setConnectHandler");
    }

    void setDisconnectHandler(const std::function<void()>& /*handler*/) override {
        calls.emplace_back("setDisconnectHandler");
    }

    void setSession(morph::session::Context session) override {
        calls.emplace_back("setSession:" + session.principal);
    }
};

/// @brief A backend whose registration genuinely never blocks — the shape
///        `QtWebSocketBackend` implements natively.
///
/// `bindModel` stores the promise and returns; the reply is delivered later,
/// from whatever thread the transport happens to use.
struct DeferredBackend : RecordingBackend {
    std::shared_ptr<ModelCompletion::Promise> pending;

    ModelCompletion bindModel(BindRequest /*request*/, morph::exec::IExecutor& cbExec) override {
        auto [completion, promise] = ModelCompletion::makeSettleable(&cbExec);
        pending = std::make_shared<ModelCompletion::Promise>(std::move(promise));
        return std::move(completion);
    }
};

/// @brief A backend whose synchronous control calls fail.
struct ThrowingBackend : RecordingBackend {
    ModelId registerModelWithContext(const std::string& /*typeId*/,
                                     std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> /*factory*/,
                                     std::string_view /*contextKey*/) override {
        throw std::runtime_error{"register refused"};
    }

    void assignPrimary(ModelId /*mid*/, const std::string& /*typeId*/, std::string_view /*primary*/) override {
        throw std::runtime_error{"promote refused"};
    }
};

/// @brief Collects the message a rejected `Completion` carries.
/// @return A handler suitable for `onErrorDetached`.
auto captureError(std::string& message, std::atomic<bool>& done) {
    return [&message, &done](const std::exception_ptr& exc) {
        try {
            std::rethrow_exception(exc);
        } catch (const std::exception& err) {
            message = err.what();
        }
        done.store(true);
    };
}

std::unique_ptr<morph::model::detail::IModelHolder> makeHolder() {
    return morph::model::detail::ModelFactory::create<RegistrationSurfaceModel>();
}

/// @brief Drains @p exec on the calling thread until @p done, or gives up.
/// @return `true` if @p done became true within the polling budget.
bool drainUntil(morph::exec::MainThreadExecutor& exec, const std::atomic<bool>& done) {
    return morph::testing::waitUntil([&] {
        exec.runOnce();
        return done.load();
    });
}

}  // namespace

// ── The surface's shape: one verb where there were three ─────────────────────

TEST_CASE("morph::backend::IBackend: bindModel's default binds privately for every request shape",
          "[backend][registration-surface]") {
    RecordingBackend backend;
    morph::exec::MainThreadExecutor callerExec;

    ModelId bound{};
    std::atomic<bool> done{false};
    auto observe = [&](ModelId mid) {
        bound = mid;
        done.store(true);
    };

    SECTION("empty primary, no current instance -> registerModelWithContext") {
        auto completion = backend.bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "acct-7", .primary = {}},
            callerExec);
        completion.thenDetached(observe);
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(bound == ModelId{2});
        REQUIRE(backend.calls == std::vector<std::string>{"registerModelWithContext:acct-7"});
    }

    SECTION("non-empty primary, no current instance -> registerModelWithContext: no directory to share in") {
        auto completion = backend.bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "k-1", .primary = "k-1"},
            callerExec);
        completion.thenDetached(observe);
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(bound == ModelId{2});
        REQUIRE(backend.calls == std::vector<std::string>{"registerModelWithContext:k-1"});
    }

    SECTION("a current instance is released once the replacement is acquired") {
        auto completion = backend.bindModel(BindRequest{.typeId = std::string{kTypeId},
                                                        .factory = makeHolder,
                                                        .contextKey = "k-2",
                                                        .primary = "k-2",
                                                        .current = ModelId{9}},
                                            callerExec);
        completion.thenDetached(observe);
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(bound == ModelId{2});
        REQUIRE(backend.calls == std::vector<std::string>{"registerModelWithContext:k-2", "deregisterModel:9"});
    }

    SECTION("promoteModel reaches assignPrimary and echoes the id back") {
        auto completion = backend.promoteModel(
            PromoteRequest{.mid = ModelId{11}, .typeId = std::string{kTypeId}, .primary = "k-3"}, callerExec);
        completion.thenDetached(observe);
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(bound == ModelId{11});
        REQUIRE(backend.calls == std::vector<std::string>{"assignPrimary:11:k-3"});
    }
}

TEST_CASE(
    "morph::backend::IBackend: a failing control call rejects the completion instead of throwing at the call "
    "site",
    "[backend][registration-surface]") {
    ThrowingBackend backend;
    morph::exec::MainThreadExecutor callerExec;

    std::string message;
    std::atomic<bool> done{false};

    SECTION("bind") {
        auto completion = backend.bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = {}, .primary = {}},
            callerExec);
        completion.onErrorDetached(captureError(message, done));
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(message == "register refused");
    }

    SECTION("promote") {
        auto completion = backend.promoteModel(
            PromoteRequest{.mid = ModelId{3}, .typeId = std::string{kTypeId}, .primary = "k"}, callerExec);
        completion.onErrorDetached(captureError(message, done));
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(message == "promote refused");
    }
}

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: a failure inside the wrapped backend reaches the caller's "
    "executor as a rejection",
    "[backend][registration-surface]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto throwing = std::make_shared<ThrowingBackend>();
    SynchronousBackendAdapter adapter{throwing, pool};

    std::string message;
    std::atomic<bool> done{false};

    SECTION("bind") {
        auto completion = adapter.bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = {}, .primary = {}},
            callerExec);
        completion.onErrorDetached(captureError(message, done));
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(message == "register refused");
    }

    SECTION("promote") {
        auto completion = adapter.promoteModel(
            PromoteRequest{.mid = ModelId{3}, .typeId = std::string{kTypeId}, .primary = "k"}, callerExec);
        completion.onErrorDetached(captureError(message, done));
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(message == "promote refused");
    }
}

// ── The threading contract, as a property of the signature ───────────────────

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: the continuation is delivered on the caller's executor, never the "
    "thread the backend settled on",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto local = std::make_shared<morph::backend::LocalBackend>(pool);
    SynchronousBackendAdapter adapter{local, pool};

    std::atomic<bool> factoryRan{false};
    std::thread::id factoryThread{};
    std::atomic<bool> delivered{false};
    std::thread::id deliveryThread{};
    ModelId bound{};

    auto factory = [&]() -> std::unique_ptr<morph::model::detail::IModelHolder> {
        factoryThread = std::this_thread::get_id();
        factoryRan.store(true);
        return makeHolder();
    };

    auto completion = adapter.bindModel(
        BindRequest{.typeId = std::string{kTypeId}, .factory = factory, .contextKey = {}, .primary = {}}, callerExec);
    completion.thenDetached([&](ModelId mid) {
        deliveryThread = std::this_thread::get_id();
        bound = mid;
        delivered.store(true);
    });

    // The registration itself has completed, on the pool thread.
    REQUIRE(morph::testing::waitUntil([&] { return factoryRan.load(); }));
    REQUIRE(factoryThread != std::this_thread::get_id());

    // ...and yet nothing has been delivered, because the only thing that runs
    // this completion's handler is this thread draining `callerExec`. An
    // implementation that invoked the handler on the settling thread would have
    // set `delivered` by now.
    REQUIRE_FALSE(delivered.load());

    REQUIRE(drainUntil(callerExec, delivered));
    REQUIRE(deliveryThread == std::this_thread::get_id());
    REQUIRE(bound.v != 0U);
}

TEST_CASE(
    "morph::backend::IBackend: a natively non-blocking backend's reply is delivered on the caller's executor too",
    "[backend][registration-surface][threading]") {
    DeferredBackend backend;
    morph::exec::MainThreadExecutor callerExec;

    std::atomic<bool> delivered{false};
    std::thread::id deliveryThread{};
    ModelId bound{};

    auto completion = backend.bindModel(
        BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = {}, .primary = {}},
        callerExec);
    completion.thenDetached([&](ModelId mid) {
        deliveryThread = std::this_thread::get_id();
        bound = mid;
        delivered.store(true);
    });

    // No blocking call ever ran: the backend simply kept the promise.
    REQUIRE(backend.calls.empty());
    REQUIRE_FALSE(delivered.load());

    // The "reply" arrives on a transport thread that is not the caller's.
    std::thread replier{[&] { backend.pending->resolve(ModelId{77}); }};
    replier.join();
    REQUIRE_FALSE(delivered.load());

    REQUIRE(drainUntil(callerExec, delivered));
    REQUIRE(deliveryThread == std::this_thread::get_id());
    REQUIRE(bound == ModelId{77});
}

// ── The adapter, against a real blocking backend ─────────────────────────────

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: bindModel returns before the wrapped backend's blocking call "
    "finishes",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto local = std::make_shared<morph::backend::LocalBackend>(pool);
    SynchronousBackendAdapter adapter{local, pool};

    std::mutex mtx;
    std::condition_variable gate;
    bool dispatchReturned = false;
    std::atomic<bool> callerWasFreeWhileBlocked{false};
    std::atomic<bool> delivered{false};

    auto factory = [&]() -> std::unique_ptr<morph::model::detail::IModelHolder> {
        std::unique_lock lock{mtx};
        // Hold the wrapped backend's registration open until the caller has
        // returned from `bindModel`. If the adapter ran the blocking call
        // inline, this wait can only time out -- nothing can set the flag.
        callerWasFreeWhileBlocked.store(
            gate.wait_for(lock, morph::testing::kDefaultWaitBudget, [&] { return dispatchReturned; }));
        return makeHolder();
    };

    auto completion = adapter.bindModel(
        BindRequest{.typeId = std::string{kTypeId}, .factory = factory, .contextKey = {}, .primary = {}}, callerExec);
    {
        std::scoped_lock const lock{mtx};
        dispatchReturned = true;
    }
    gate.notify_all();

    completion.thenDetached([&](ModelId /*mid*/) { delivered.store(true); });
    REQUIRE(drainUntil(callerExec, delivered));
    REQUIRE(callerWasFreeWhileBlocked.load());
}

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: wraps LocalBackend unmodified and carries shared, re-point and "
    "promote binds",
    "[backend][registration-surface]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor callerExec;
    auto local = std::make_shared<morph::backend::LocalBackend>(pool);
    SynchronousBackendAdapter adapter{local, pool};

    auto bind = [&](const std::string& primary, ModelId current) {
        ModelId out{};
        std::atomic<bool> done{false};
        auto completion = adapter.bindModel(BindRequest{.typeId = std::string{kTypeId},
                                                        .factory = makeHolder,
                                                        .contextKey = primary,
                                                        .primary = primary,
                                                        .current = current},
                                            callerExec);
        completion.thenDetached([&](ModelId mid) {
            out = mid;
            done.store(true);
        });
        REQUIRE(drainUntil(callerExec, done));
        return out;
    };

    SECTION("two binds on the same key share one instance") {
        auto const first = bind("alice", ModelId{});
        auto const second = bind("alice", ModelId{});
        REQUIRE(first.v != 0U);
        REQUIRE(first == second);
        REQUIRE(local->listInstances(std::string{kTypeId}) == std::vector<std::string>{"alice"});
    }

    SECTION("a re-point releases the key it came from") {
        auto const first = bind("alice", ModelId{});
        auto const second = bind("bob", first);
        REQUIRE(second.v != 0U);
        REQUIRE(second != first);
        REQUIRE(local->listInstances(std::string{kTypeId}) == std::vector<std::string>{"bob"});
    }

    SECTION("promoteModel files a private instance under a key") {
        auto const priv = bind("", ModelId{});
        REQUIRE(local->listInstances(std::string{kTypeId}).empty());

        ModelId echoed{};
        std::atomic<bool> done{false};
        auto completion = adapter.promoteModel(
            PromoteRequest{.mid = priv, .typeId = std::string{kTypeId}, .primary = "carol"}, callerExec);
        completion.thenDetached([&](ModelId mid) {
            echoed = mid;
            done.store(true);
        });
        REQUIRE(drainUntil(callerExec, done));
        REQUIRE(echoed == priv);
        REQUIRE(local->listInstances(std::string{kTypeId}) == std::vector<std::string>{"carol"});
    }
}

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: rejects a null backend and runs every verb on its strand, in "
    "order",
    "[backend][registration-surface]") {
    morph::exec::ThreadPoolExecutor pool{1};
    auto recording = std::make_shared<RecordingBackend>();
    SynchronousBackendAdapter adapter{recording, pool};

    REQUIRE_THROWS_AS((SynchronousBackendAdapter{nullptr, pool}), std::invalid_argument);

    REQUIRE(&adapter.wrapped() == recording.get());
    REQUIRE(adapter.registerModel(std::string{kTypeId}, makeHolder) == ModelId{1});
    REQUIRE(adapter.registerModelWithContext(std::string{kTypeId}, makeHolder, "ck") == ModelId{2});

    adapter.assignPrimary(ModelId{6}, std::string{kTypeId}, "pk");
    adapter.deregisterModel(ModelId{7});
    (void)adapter.execute(ModelId{8}, morph::backend::detail::ActionCall{}, nullptr);
    adapter.notifyBackendChanged();
    adapter.cancelPending(std::make_exception_ptr(std::runtime_error{"cancelled"}));
    adapter.setReconnectHandler(nullptr, nullptr);
    adapter.setEventHandler(nullptr, nullptr);
    adapter.setConnectHandler(nullptr);
    adapter.setDisconnectHandler(nullptr);
    adapter.setSession(morph::session::Context{.principal = "pal"});
    // A synchronous verb waits for the strand, so everything queued before it
    // has run by the time it returns.
    REQUIRE(adapter.listInstances(std::string{kTypeId}) == std::vector<std::string>{"listed"});

    REQUIRE(recording->calls == std::vector<std::string>{"registerModel", "registerModelWithContext:ck",
                                                         "assignPrimary:6:pk", "deregisterModel:7", "execute:8",
                                                         "notifyBackendChanged", "cancelPending",
                                                         "setReconnectHandler", "setEventHandler", "setConnectHandler",
                                                         "setDisconnectHandler", "setSession:pal", "listInstances"});
}

namespace {

/// @brief A recording backend whose `notifyBackendChanged` holds the strand until `gate` opens, or two seconds pass.
struct BusyStrandBackend : RecordingBackend {
    std::promise<void> gate;
    std::shared_future<void> opened = gate.get_future().share();

    void notifyBackendChanged() override { (void)opened.wait_for(std::chrono::seconds{2}); }
};

}  // namespace

// Mutation: drop the adapter's `instances` override -> the default asks the waiting `listInstances`, and the caller
// waits behind the busy strand.
TEST_CASE("SynchronousBackendAdapter::instances returns before the strand answers it",
          "[backend][registration-surface]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor owner;
    auto gated = std::make_shared<BusyStrandBackend>();
    SynchronousBackendAdapter adapter{gated, pool};
    adapter.notifyBackendChanged();

    auto const started = std::chrono::steady_clock::now();
    auto answer = adapter.instances(std::string{kTypeId}, owner);
    auto const waited = std::chrono::steady_clock::now() - started;
    gated->gate.set_value();
    CHECK(waited < std::chrono::seconds{1});

    std::optional<std::vector<std::string>> keys;
    answer.then([&keys](std::vector<std::string> listed) { keys = std::move(listed); });
    auto const giveUp = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (!keys && std::chrono::steady_clock::now() < giveUp) {
        owner.runFor(std::chrono::milliseconds{10});
    }
    CHECK(keys == std::optional<std::vector<std::string>>{std::vector<std::string>{"listed"}});
}

// ── A bind that settles on a transport thread ──────────────────────────────
//
// `Bridge::registerHandler` never waits: the bind is issued with the owner as
// its delivery executor, and a reply that arrives from a thread the caller
// does not own -- `morph::net::SocketBackend`'s shape -- is applied as a task
// on the owner.

namespace {

/// @brief A backend whose bind reply arrives from a thread the caller does not own.
struct TransportThreadBackend : RecordingBackend {
    /// @brief The "transport" that settles the bind; joined on destruction.
    std::thread transport;
    /// @brief Released by the test to let the transport reply.
    std::atomic<bool> reply{false};

    TransportThreadBackend() = default;
    TransportThreadBackend(const TransportThreadBackend&) = delete;
    TransportThreadBackend& operator=(const TransportThreadBackend&) = delete;
    TransportThreadBackend(TransportThreadBackend&&) = delete;
    TransportThreadBackend& operator=(TransportThreadBackend&&) = delete;

    ~TransportThreadBackend() override {
        reply.store(true);
        if (transport.joinable()) {
            transport.join();
        }
    }

    ModelCompletion bindModel(BindRequest /*request*/, morph::exec::IExecutor& cbExec) override {
        auto [completion, promise] = ModelCompletion::makeSettleable(&cbExec);
        transport = std::thread{[this, kept = std::make_shared<ModelCompletion::Promise>(std::move(promise))] {
            while (!reply.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            kept->resolve(ModelId{99});
        }};
        return std::move(completion);
    }
};

}  // namespace

TEST_CASE(
    "morph::bridge::Bridge: registerHandler returns at once, and a bind settled on a transport thread is "
    "applied on the owner",
    "[backend][registration-surface][bridge]") {
    auto owned = std::make_unique<TransportThreadBackend>();
    auto* backend = owned.get();
    morph::exec::MainThreadExecutor owner;
    morph::bridge::Bridge bridge{std::move(owned), owner};

    auto binding = bridge.registerHandler<RegistrationSurfaceModel>();
    REQUIRE_FALSE(morph::bridge::Bridge::isBound(binding));

    backend->reply.store(true);
    backend->transport.join();
    // Settled, but not applied: that is a task on the owner.
    REQUIRE_FALSE(morph::bridge::Bridge::isBound(binding));
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return morph::bridge::Bridge::isBound(binding); }));
    REQUIRE(binding->currentId.load() == 99U);
}

// ── cancelPending and the completions the adapter itself produced ──────────
//
// `SynchronousBackendAdapter::cancelPending` used to be a one-line forward to
// the wrapped backend. The two verbs the adapter *reshapes* settle from a task
// on its own private control strand, so the forward reached none of them: a
// bind cancelled mid-flight went on to resolve **successfully**, which is the
// opposite of `IBackend::cancelPending`'s contract. The case below holds the
// wrapped call open so the completion is provably still pending when
// `cancelPending` runs, and fails if the adapter goes back to forwarding only
// -- the success continuation runs instead of the error one.

namespace {

/// @brief A wrapped backend whose blocking control calls do not return until
///        the test lets them, so a cancellation can land while one is in
///        flight.
///
/// Every field the test thread reads is atomic: `RecordingBackend::calls` is a
/// plain vector appended from the strand thread, so this double counts through
/// atomics instead and leaves that vector to the strand alone.
struct GatedBackend : RecordingBackend {
    std::mutex mtx;
    std::condition_variable gate;
    bool released = false;
    /// @brief Control calls that have entered the blocking region.
    std::atomic<int> entered{0};
    /// @brief Control calls that have come back out of it.
    std::atomic<int> finished{0};
    /// @brief Times the adapter forwarded a cancellation here.
    std::atomic<int> cancels{0};

    /// @brief Blocks the calling (strand) thread until `letGo()`.
    void hold() {
        entered.fetch_add(1);
        std::unique_lock lock{mtx};
        (void)gate.wait_for(lock, morph::testing::kDefaultWaitBudget, [this] { return released; });
    }

    /// @brief Releases every held control call.
    void letGo() {
        {
            std::scoped_lock const lock{mtx};
            released = true;
        }
        gate.notify_all();
    }

    ModelId registerModelWithContext(const std::string& /*typeId*/,
                                     std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> /*factory*/,
                                     std::string_view /*contextKey*/) override {
        hold();
        finished.fetch_add(1);
        return ModelId{2};
    }

    void assignPrimary(ModelId /*mid*/, const std::string& /*typeId*/, std::string_view /*primary*/) override {
        hold();
        finished.fetch_add(1);
    }

    void cancelPending(const std::exception_ptr& /*exc*/) override { cancels.fetch_add(1); }
};

}  // namespace

TEST_CASE("morph::backend::SynchronousBackendAdapter: cancelPending rejects the completions it produced itself",
          "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto inner = std::make_shared<GatedBackend>();
    SynchronousBackendAdapter adapter{inner, pool};

    std::atomic<int> okRan{0};
    std::atomic<int> errRan{0};
    std::string message;

    auto attach = [&](ModelCompletion completion) {
        completion.then([&](ModelId /*mid*/) { okRan.fetch_add(1); }).onError([&](const std::exception_ptr& exc) {
            try {
                std::rethrow_exception(exc);
            } catch (const std::exception& err) {
                message = err.what();
            }
            errRan.fetch_add(1);
        });
    };

    SECTION("bind") {
        attach(adapter.bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "ctx", .primary = {}},
            callerExec));
    }
    SECTION("promote") {
        attach(adapter.promoteModel(
            PromoteRequest{.mid = ModelId{7}, .typeId = std::string{kTypeId}, .primary = "key"}, callerExec));
    }

    // The wrapped control call is provably inside its blocking region, so the
    // completion is genuinely still pending -- not merely unobserved.
    REQUIRE(morph::testing::waitUntil([&] { return inner->entered.load() == 1; }));
    REQUIRE(inner->finished.load() == 0);
    REQUIRE(okRan.load() == 0);
    REQUIRE(errRan.load() == 0);

    adapter.cancelPending(std::make_exception_ptr(morph::backend::BridgeDestroyedError{}));

    // Delivered on the caller's executor, like every other continuation from
    // this adapter, and delivered *before* the wrapped call has returned.
    REQUIRE(morph::testing::waitUntil([&] {
        callerExec.runOnce();
        return errRan.load() == 1;
    }));
    REQUIRE(inner->finished.load() == 0);
    REQUIRE(okRan.load() == 0);
    REQUIRE(message == std::string{morph::backend::BridgeDestroyedError{}.what()});

    // Letting the wrapped call finish must not resurrect the cancelled
    // completion: its `resolve` finds the state already ready.
    inner->letGo();
    REQUIRE(morph::testing::waitUntil([&] {
        callerExec.runOnce();
        return inner->finished.load() == 1;
    }));
    callerExec.runOnce();
    REQUIRE(okRan.load() == 0);
    REQUIRE(errRan.load() == 1);
    // ...and the wrapped backend saw the cancellation too, on the strand, after
    // the call that was running there.
    REQUIRE(morph::testing::waitUntil([&] { return inner->cancels.load() == 1; }));
}

// ── cancelPending and the control call the strand has not started yet ──────
//
// The case above is about the *completion*: it must be rejected. This one is
// about the *work behind it*: a task still queued on `_control` when
// `cancelPending` runs must never make its blocking control call at all.
// Settling the promise cannot achieve that -- the task's own `resolve` being a
// no-op afterwards says nothing about the `registerModelWithContext` it made on
// the way there -- so the check has to be inside the task, before `op()`.
//
// The observation this case rests on is `GatedBackend::entered`, which the
// wrapped backend increments on *entry* to a control call. Asserting only that
// the completion was rejected would pass on the pre-#636 code and prove
// nothing; asserting that the wrapped backend was never entered is what the
// fix changes. Verified by mutation: with the `cancelled` check removed from
// `SynchronousBackendAdapter::dispatch`'s task, this case fails on
// `entered == 2` (it sees 3).

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: cancelPending stops a queued control call from ever reaching "
    "the wrapped backend",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto inner = std::make_shared<GatedBackend>();
    SynchronousBackendAdapter adapter{inner, pool};

    std::atomic<int> okRan{0};
    std::atomic<int> errRan{0};

    auto attach = [&](ModelCompletion completion) {
        completion.then([&](ModelId /*mid*/) { okRan.fetch_add(1); }).onError([&](const std::exception_ptr& /*exc*/) {
            errRan.fetch_add(1);
        });
    };

    std::function<ModelCompletion()> dispatchOne;
    SECTION("bind") {
        dispatchOne = [&] {
            return adapter.bindModel(
                BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "ctx", .primary = {}},
                callerExec);
        };
    }
    SECTION("promote") {
        dispatchOne = [&] {
            return adapter.promoteModel(
                PromoteRequest{.mid = ModelId{7}, .typeId = std::string{kTypeId}, .primary = "key"}, callerExec);
        };
    }

    // Call 1 occupies the strand and blocks inside the wrapped backend, so
    // call 2 is provably *queued and not started* -- the window this fix
    // closes, rather than one the scheduler happened to give us.
    attach(dispatchOne());
    REQUIRE(morph::testing::waitUntil([&] { return inner->entered.load() == 1; }));
    attach(dispatchOne());
    REQUIRE(inner->entered.load() == 1);

    adapter.cancelPending(std::make_exception_ptr(morph::backend::BridgeDestroyedError{}));
    REQUIRE(morph::testing::waitUntil([&] {
        callerExec.runOnce();
        return errRan.load() == 2;
    }));

    // A third call, dispatched *after* the cancellation, is not one of the
    // promises `cancelPending` snapshotted, so it runs. It is the probe: the
    // strand is FIFO, so its arrival at the wrapped backend proves call 2's
    // task has already run to completion and can no longer call anything.
    std::atomic<int> probeOk{0};
    dispatchOne().then([&](ModelId /*mid*/) { probeOk.fetch_add(1); });
    inner->letGo();
    REQUIRE(morph::testing::waitUntil([&] {
        callerExec.runOnce();
        return probeOk.load() == 1;
    }));

    // Two entries, not three: call 1 (already inside `op()` when the
    // cancellation landed) and the probe. Call 2 never reached the wrapped
    // backend, so nothing registered behind the caller's back.
    CHECK(inner->entered.load() == 2);
    CHECK(inner->finished.load() == 2);
    CHECK(okRan.load() == 0);
    CHECK(errRan.load() == 2);
    CHECK(inner->cancels.load() == 1);
}

namespace {

/// @brief A `GatedBackend` that counts the instances released through it.
struct ReleaseCountingGatedBackend : GatedBackend {
    std::atomic<int> deregistered{0};
    std::atomic<std::uint64_t> lastDeregistered{0};

    void deregisterModel(ModelId mid) override {
        lastDeregistered.store(mid.v);
        deregistered.fetch_add(1);
    }
};

}  // namespace

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: a control call cancelled while running releases only an instance it "
    "created",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto inner = std::make_shared<ReleaseCountingGatedBackend>();
    SynchronousBackendAdapter adapter{inner, pool};

    std::function<ModelCompletion()> dispatchOne;
    int expectReleased = 0;
    SECTION("bind: the instance it created is released") {
        dispatchOne = [&] {
            return adapter.bindModel(
                BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "ctx", .primary = {}},
                callerExec);
        };
        expectReleased = 1;
    }
    SECTION("promote: the instance it names belongs to the caller and is kept") {
        dispatchOne = [&] {
            return adapter.promoteModel(
                PromoteRequest{.mid = ModelId{7}, .typeId = std::string{kTypeId}, .primary = "key"}, callerExec);
        };
        expectReleased = 0;
    }

    std::atomic<int> okRan{0};
    std::atomic<int> errRan{0};
    dispatchOne().then([&](ModelId /*mid*/) { okRan.fetch_add(1); }).onError([&](const std::exception_ptr& /*exc*/) {
        errRan.fetch_add(1);
    });
    REQUIRE(morph::testing::waitUntil([&] { return inner->entered.load() == 1; }));
    adapter.cancelPending(std::make_exception_ptr(morph::backend::BridgeDestroyedError{}));
    inner->letGo();

    // Two probes queued behind the cancelled call. The strand and the caller's executor are both FIFO: the
    // cancelled call's answer is delivered before the first probe's, so a release it queues on the strand is
    // queued before the second probe is dispatched, and has run once that probe settles.
    auto const probe = [&](std::string const& key) {
        std::atomic<int> probeOk{0};
        adapter
            .promoteModel(PromoteRequest{.mid = ModelId{9}, .typeId = std::string{kTypeId}, .primary = key},
                          callerExec)
            .then([&](ModelId /*mid*/) { probeOk.fetch_add(1); });
        REQUIRE(morph::testing::waitUntil([&] {
            callerExec.runOnce();
            return probeOk.load() == 1;
        }));
    };
    probe("first");
    probe("second");

    CHECK(okRan.load() == 0);
    CHECK(errRan.load() == 1);
    CHECK(inner->deregistered.load() == expectReleased);
    if (expectReleased == 1) {
        CHECK(inner->lastDeregistered.load() == 2U);  // the id GatedBackend's bind returns
    }
}

namespace {

/// @brief A `ReleaseCountingGatedBackend` whose bind answers with no instance.
struct NoInstanceGatedBackend : ReleaseCountingGatedBackend {
    ModelId registerModelWithContext(const std::string& /*typeId*/,
                                     std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> /*factory*/,
                                     std::string_view /*contextKey*/) override {
        hold();
        finished.fetch_add(1);
        return ModelId{0};
    }
};

}  // namespace

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: a bind cancelled while running whose answer names no instance "
    "releases nothing",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto inner = std::make_shared<NoInstanceGatedBackend>();
    SynchronousBackendAdapter adapter{inner, pool};

    std::atomic<int> errRan{0};
    adapter
        .bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "ctx", .primary = {}},
            callerExec)
        .onError([&](const std::exception_ptr& /*exc*/) { errRan.fetch_add(1); });
    REQUIRE(morph::testing::waitUntil([&] { return inner->entered.load() == 1; }));
    adapter.cancelPending(std::make_exception_ptr(morph::backend::BridgeDestroyedError{}));
    inner->letGo();

    // As above: the cancelled answer is delivered before the probe's, and a release it queued would run on the strand
    // before the one after the probe settles.
    for (char const* const key : {"first", "second"}) {
        std::atomic<int> probeOk{0};
        adapter
            .promoteModel(PromoteRequest{.mid = ModelId{9}, .typeId = std::string{kTypeId}, .primary = key},
                          callerExec)
            .then([&](ModelId /*mid*/) { probeOk.fetch_add(1); });
        REQUIRE(morph::testing::waitUntil([&] {
            callerExec.runOnce();
            return probeOk.load() == 1;
        }));
    }

    CHECK(errRan.load() == 1);
    CHECK(inner->deregistered.load() == 0);
}

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: a cancelled bind answered after the adapter is destroyed "
    "releases nothing through it",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto inner = std::make_shared<ReleaseCountingGatedBackend>();
    auto adapter = std::make_unique<SynchronousBackendAdapter>(inner, pool);

    std::atomic<int> okRan{0};
    std::atomic<int> errRan{0};
    adapter
        ->bindModel(
            BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "ctx", .primary = {}},
            callerExec)
        .then([&](ModelId /*mid*/) { okRan.fetch_add(1); })
        .onError([&](const std::exception_ptr& /*exc*/) { errRan.fetch_add(1); });
    REQUIRE(morph::testing::waitUntil([&] { return inner->entered.load() == 1; }));
    adapter->cancelPending(std::make_exception_ptr(morph::backend::BridgeDestroyedError{}));
    inner->letGo();

    // The destructor waits for the strand, so the bind has finished and its answer is queued on the caller's
    // executor; delivering it now finds no adapter to release the instance through.
    adapter.reset();
    while (callerExec.runOnce()) {
    }

    CHECK(inner->finished.load() == 1);
    CHECK(okRan.load() == 0);
    CHECK(errRan.load() == 1);
    CHECK(inner->deregistered.load() == 0);
}

// ── A synchronous verb re-entered from the control strand ───────────────────

namespace {

/// @brief A wrapped backend whose `listInstances("outer")` calls back into the
///        adapter's own synchronous `listInstances` — from inside the strand
///        task the adapter is running it in.
struct ReentrantBackend : RecordingBackend {
    SynchronousBackendAdapter* adapter = nullptr;
    std::vector<std::string> nested;

    std::vector<std::string> listInstances(const std::string& typeId) override {
        if (typeId == "outer" && adapter != nullptr) {
            nested = adapter->listInstances("inner");
        }
        return {typeId};
    }
};

}  // namespace

TEST_CASE("morph::backend::SynchronousBackendAdapter: a synchronous verb called on its own strand runs inline",
          "[backend][registration-surface][threading]") {
    // Waiting for the strand from inside the strand would never return, so the
    // outer call is made from a detached thread and waited for with a budget:
    // a deadlock fails the case instead of hanging the suite. The adapter and
    // its executor are leaked on that path, since both have a thread stuck in
    // them that teardown would wait for.
    auto pool = std::make_unique<morph::exec::ThreadPoolExecutor>(1);
    auto inner = std::make_shared<ReentrantBackend>();
    auto adapter = std::make_unique<SynchronousBackendAdapter>(inner, *pool);
    inner->adapter = adapter.get();

    auto outcome = std::make_shared<std::promise<std::vector<std::string>>>();
    auto answer = outcome->get_future();
    std::thread{[outer = adapter.get(), outcome] { outcome->set_value(outer->listInstances("outer")); }}.detach();
    if (answer.wait_for(morph::testing::kDefaultWaitBudget) != std::future_status::ready) {
        [[maybe_unused]] auto const* const leakedAdapter = adapter.release();
        [[maybe_unused]] auto const* const leakedPool = pool.release();
        FAIL("listInstances re-entered from the control strand never returned");
    }
    REQUIRE(answer.get() == std::vector<std::string>{"outer"});
    REQUIRE(inner->nested == std::vector<std::string>{"inner"});
}

// ── The adapter's list of cancellable calls ─────────────────────────────────

namespace {

/// @brief A backend that keeps every bind's promise until the test settles it.
struct StashingBackend : RecordingBackend {
    ModelCompletion bindModel(BindRequest /*request*/, morph::exec::IExecutor& cbExec) override {
        auto [completion, promise] = ModelCompletion::makeSettleable(&cbExec);
        std::scoped_lock const lock{mutex};
        promises.push_back(std::make_shared<ModelCompletion::Promise>(std::move(promise)));
        return std::move(completion);
    }

    [[nodiscard]] std::size_t stashed() {
        std::scoped_lock const lock{mutex};
        return promises.size();
    }

    void resolve(std::size_t index) {
        std::shared_ptr<ModelCompletion::Promise> promise;
        {
            std::scoped_lock const lock{mutex};
            promise = promises.at(index);
        }
        promise->resolve(ModelId{static_cast<std::uint64_t>(index) + 1});
    }

    std::mutex mutex;
    std::vector<std::shared_ptr<ModelCompletion::Promise>> promises;
};

}  // namespace

TEST_CASE(
    "morph::backend::SynchronousBackendAdapter: calls settled long ago do not hide a pending one from "
    "cancelPending",
    "[backend][registration-surface][threading]") {
    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor callerExec;
    auto inner = std::make_shared<StashingBackend>();
    SynchronousBackendAdapter adapter{inner, pool};
    auto const request = [] {
        return BindRequest{.typeId = std::string{kTypeId}, .factory = makeHolder, .contextKey = "ctx", .primary = {}};
    };

    // One call stays pending throughout.
    std::atomic<bool> rejected{false};
    std::string message;
    adapter.bindModel(request(), callerExec).then([](ModelId /*mid*/) {}).onError(captureError(message, rejected));
    REQUIRE(morph::testing::waitUntil([&] { return inner->stashed() == 1; }));

    // Past the list's sweep threshold, so that a later call sweeps the settled entries out of it.
    constexpr std::size_t kSettled = 40;
    std::atomic<std::size_t> okRan{0};
    for (std::size_t index = 1; index <= kSettled; ++index) {
        adapter.bindModel(request(), callerExec).then([&](ModelId /*mid*/) { okRan.fetch_add(1); });
        REQUIRE(morph::testing::waitUntil([&] { return inner->stashed() == index + 1; }));
        inner->resolve(index);
        REQUIRE(morph::testing::waitUntil([&] {
            callerExec.runOnce();
            return okRan.load() == index;
        }));
    }

    adapter.cancelPending(std::make_exception_ptr(morph::backend::BridgeDestroyedError{}));
    REQUIRE(drainUntil(callerExec, rejected));
    CHECK(message == std::string{morph::backend::BridgeDestroyedError{}.what()});
}
