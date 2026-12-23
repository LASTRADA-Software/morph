// SPDX-License-Identifier: Apache-2.0
//
// The model-free dispatch seams, driven by type id and action id only. This
// translation unit names no model or action type; the models live in
// raw_dispatch_models.cpp.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <core/async/Cancellation.hpp>
#include <core/async/StopToken.hpp>
#include <cstdint>
#include <exception>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/session/session.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "bind_support.hpp"
#include "raw_dispatch_probe.hpp"
#include "test_support.hpp"

using morph::bridge::BindSharing;
using morph::bridge::RawHandler;

namespace {

enum class Mode : std::uint8_t { Local, Remote };

/// A bridge over LocalBackend or over SimulatedRemoteBackend and its server.
struct RawRig {
    explicit RawRig(Mode mode) {
        if (mode == Mode::Local) {
            bridge =
                std::make_unique<morph::bridge::Bridge>(std::make_unique<morph::backend::LocalBackend>(pool), owner);
        } else {
            server = std::make_shared<morph::backend::RemoteServer>(serverPool);
            bridge = std::make_unique<morph::bridge::Bridge>(
                std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), owner);
        }
    }

    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::ThreadPoolExecutor serverPool{2};
    morph::exec::MainThreadExecutor owner;
    std::shared_ptr<morph::backend::RemoteServer> server;
    std::unique_ptr<morph::bridge::Bridge> bridge;
};

struct Reply {
    std::optional<std::string> value;
    std::exception_ptr error;
    [[nodiscard]] bool settled() const { return value.has_value() || error != nullptr; }
};

Reply await(morph::exec::MainThreadExecutor& owner, morph::async::Completion<std::string> completion) {
    Reply reply;
    completion.then([&](std::string json) { reply.value = std::move(json); })
        .onError([&](const std::exception_ptr& err) { reply.error = err; });
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return reply.settled(); }));
    return reply;
}

Reply await(RawRig& rig, morph::async::Completion<std::string> completion) {
    return await(rig.owner, std::move(completion));
}

std::string message(const std::exception_ptr& err) {
    try {
        std::rethrow_exception(err);
    } catch (const std::exception& exc) {
        return exc.what();
    }
}

// Whether @p err holds an @p E. A helper rather than CHECK_THROWS_AS over
// std::rethrow_exception: that call is [[noreturn]], so MSVC flags the
// macro's code after it as unreachable (C4702, an error here).
template <typename E>
bool holds(const std::exception_ptr& err) {
    if (!err) {
        return false;
    }
    try {
        std::rethrow_exception(err);
    } catch (const E&) {
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace

TEST_CASE("RawHandler: dispatches by id and keeps the instance's state", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};

    CHECK(await(rig, handler.execute("Raw_Add", R"({"by":5})")).value == "5");
    CHECK(await(rig, handler.execute("Raw_Add", R"({"by":2})")).value == "7");
    CHECK(await(rig, handler.execute("Raw_Rename", R"({"name":"lab"})")).value == R"("renamed to lab")");
}

TEST_CASE("RawHandler: typeId names the model the handler was made for", "[bridge][raw]") {
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    CHECK(handler.typeId() == "Raw_Counter");
}

TEST_CASE("RawHandler: a model's refusal, an unknown action and a malformed body reject the call", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};

    auto refused = await(rig, handler.execute("Raw_Fail", "{}"));
    REQUIRE(refused.error);
    // Over the wire the model's own text stays on the server; the client reads a reference to it.
    CHECK(message(refused.error).contains(mode == Mode::Local ? "counter refused" : "internal error (reference "));

    auto unknown = await(rig, handler.execute("Raw_Nope", "{}"));
    REQUIRE(unknown.error);
    CHECK(message(unknown.error).contains("Raw_Counter/Raw_Nope"));

    auto malformed = await(rig, handler.execute("Raw_Add", R"({"by":"x"})"));
    REQUIRE(malformed.error);
}

TEST_CASE("RawHandler: an unknown model type fails the bind and rejects the call", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Missing"};

    auto reply = await(rig, handler.execute("Raw_Add", R"({"by":1})"));
    REQUIRE(reply.error);
    CHECK(message(reply.error).contains("Raw_Missing"));
    CHECK_FALSE(handler.isBound());
}

// Mutation: let `bindByType` resolve in the process registry whatever the bridge was given (the model binds).
TEST_CASE("RawHandler: a bridge given its own registry resolves a model by id there and nowhere else",
          "[bridge][raw]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    // Raw_Counter is registered in the process registry, not in this one.
    morph::bridge::Bridge own{std::make_unique<morph::backend::LocalBackend>(pool), owner,
                              std::make_shared<morph::model::detail::ActionDispatcher>(),
                              std::make_shared<morph::model::detail::ModelRegistryFactory>()};
    RawHandler handler{own, &owner, "Raw_Counter"};
    auto reply = await(owner, handler.execute("Raw_Add", R"({"by":1})"));
    REQUIRE(reply.error);
    CHECK(message(reply.error).contains("Raw_Counter"));
    CHECK_FALSE(handler.isBound());

    RawRig process{Mode::Local};
    RawHandler counted{*process.bridge, &process.owner, "Raw_Counter"};
    CHECK(await(process, counted.execute("Raw_Add", R"({"by":1})")).value == "1");
}

// Typed counterpart: test_bridge_owner.cpp, "a handler constructed inside a
// running action posts its registration to the owner".
TEST_CASE("RawHandler: one constructed inside a running action posts its registration to the owner",
          "[bridge][raw][owner]") {
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    auto& slot = rawprobe::spawnSlot();
    slot.bridge = rig.bridge.get();
    slot.gui = &rig.owner;

    morph::testing::OwnerProbeRecorder const recorder{rig.owner.coreExecutor()};
    REQUIRE(await(rig, handler.execute("Raw_Spawn", R"({"key":""})")).value);
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&] { return slot.handler && slot.handler->isBound(); }));
    // Constructed on a pool thread; registered in an owner task.
    CHECK(recorder.allPosted("Bridge::registerHandler"));
    CHECK(recorder.allPosted("LocalBackend::bindModel"));

    CHECK(await(rig, slot.handler->execute("Raw_Add", R"({"by":4})")).value == "4");
    slot.handler.reset();
    slot.bridge = nullptr;
}

TEST_CASE("RawHandler: one constructed inside a running action refuses an instance key", "[bridge][raw][owner]") {
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    auto& slot = rawprobe::spawnSlot();
    slot.bridge = rig.bridge.get();
    slot.gui = &rig.owner;

    auto reply = await(rig, handler.execute("Raw_Spawn", R"({"key":"3"})"));
    REQUIRE(reply.error);
    CHECK(message(reply.error).contains("attach on the owner"));
    CHECK_FALSE(slot.handler);
    slot.bridge = nullptr;
}

// Typed counterpart: test_principal.cpp / test_bridge_local.cpp session cases.
TEST_CASE("RawHandler: the default session reaches the model", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    morph::session::Context session;
    session.requestId = "req-raw-1";
    rig.bridge->setDefaultSession(session);
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};

    CHECK(await(rig, handler.execute("Raw_RequestId", "{}")).value == R"("req-raw-1")");
}

// Typed counterpart: test_client_execute_deadline.cpp, "fires ClientTimeoutError when no reply arrives in time".
TEST_CASE("RawHandler: the execute deadline rejects a call with no reply", "[bridge][raw]") {
    rawprobe::SleeperScope const sleeping;
    RawRig rig{Mode::Local};
    rig.bridge->setExecuteDeadline(std::chrono::milliseconds{50});
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};

    auto reply = await(rig, handler.execute("Raw_Sleep", R"({"ms":60000})"));
    REQUIRE(reply.error);
    CHECK(holds<morph::backend::ClientTimeoutError>(reply.error));
    // The deadline asks the Task handler to stop, as for a typed call.
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [] { return rawprobe::sleeper().cancelled.load() == 1; }));
}

// Typed counterpart: test_bridge_pending_calls.cpp.
TEST_CASE("RawHandler: pendingCalls counts a raw call until it settles", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    REQUIRE(rig.bridge->pendingCalls() == 0);

    auto ok = await(rig, handler.execute("Raw_Add", R"({"by":1})"));
    CHECK(ok.value == "1");
    CHECK(rig.bridge->pendingCalls() == 0);

    auto failed = await(rig, handler.execute("Raw_Fail", "{}"));
    CHECK(failed.error);
    CHECK(rig.bridge->pendingCalls() == 0);
}

// Typed counterpart: test_bridge_pending_calls.cpp, which parks its action the same way: an action
// that finishes on the pool can settle before the count is read.
TEST_CASE("RawHandler: pendingCalls counts a raw call that is still running", "[bridge][raw]") {
    rawprobe::SleeperScope const sleeping;
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    core::async::StopSource stop;  // NOLINT(misc-const-correctness): request_stop() is non-const
    Reply reply;
    handler.execute("Raw_Sleep", R"({"ms":60000})", stop.get_token())
        .then([&](std::string json) { reply.value = std::move(json); })
        .onError([&](const std::exception_ptr& err) { reply.error = err; });
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [] { return rawprobe::sleeper().started.load() == 1; }));

    CHECK(rig.bridge->pendingCalls() == 1);
    static_cast<void>(stop.request_stop());
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&] { return rig.bridge->pendingCalls() == 0; }));
}

// Typed counterpart: test_cancellation_policy.cpp, "execute with a stop token is G2 when stopped...".
TEST_CASE("RawHandler: a stop token cancels the call and stops its Task handler", "[bridge][raw]") {
    rawprobe::SleeperScope const sleeping;
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};

    core::async::StopSource stop;  // NOLINT(misc-const-correctness): request_stop() is non-const
    Reply reply;
    handler.execute("Raw_Sleep", R"({"ms":60000})", stop.get_token())
        .then([&](std::string json) { reply.value = std::move(json); })
        .onError([&](const std::exception_ptr& err) { reply.error = err; });
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [] { return rawprobe::sleeper().started.load() == 1; }));

    static_cast<void>(stop.request_stop());
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&] { return reply.settled(); }));
    CHECK(holds<core::async::OperationCancelled>(reply.error));
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [] { return rawprobe::sleeper().cancelled.load() == 1; }));
    CHECK(rawprobe::sleeper().finished.load() == 0);
}

TEST_CASE("RawHandler: a token already stopped rejects without dispatching", "[bridge][raw]") {
    rawprobe::SleeperScope const sleeping;
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    core::async::StopSource stop;  // NOLINT(misc-const-correctness)
    static_cast<void>(stop.request_stop());

    auto reply = await(rig, handler.execute("Raw_Sleep", R"({"ms":10})", stop.get_token()));
    CHECK(holds<core::async::OperationCancelled>(reply.error));
    CHECK(rawprobe::sleeper().started.load() == 0);
    CHECK(rig.bridge->pendingCalls() == 0);
}

// Mutation: drop the error a Task handler's raw dispatch reports (the call resolves with an empty result).
TEST_CASE("RawHandler: a Task handler that throws rejects the raw call with its error", "[bridge][raw]") {
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    auto reply = await(rig, handler.execute("Raw_TaskFail", "{}"));
    REQUIRE(reply.error);
    CHECK(message(reply.error) == "task refused");
}

// Typed counterpart: test_cancellation_policy.cpp, "Bridge::switchBackend is G2 for the outgoing backend's calls".
TEST_CASE("RawHandler: cancelPending on a switch settles an in-flight raw call", "[bridge][raw]") {
    rawprobe::SleeperScope const sleeping;
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    Reply reply;
    handler.execute("Raw_Sleep", R"({"ms":60000})")
        .then([&](std::string json) { reply.value = std::move(json); })
        .onError([&](const std::exception_ptr& err) { reply.error = err; });
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [] { return rawprobe::sleeper().started.load() == 1; }));

    rig.bridge->switchBackend(std::make_unique<morph::backend::LocalBackend>(rig.pool));
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&] { return reply.settled(); }));
    // The switch's own error: a stopped Task settling the call would give
    // OperationCancelled instead.
    CHECK(holds<morph::backend::BackendChangedError>(reply.error));
}

TEST_CASE("RawHandler: a raw result is not published to typed subscribers", "[bridge][raw]") {
    RawRig rig{Mode::Local};
    auto watch = rawprobe::watchRenames(*rig.bridge, rig.owner, "41");
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared, "41"};

    CHECK(await(rig, handler.execute("Raw_Rename", R"({"name":"x"})")).value == R"("renamed to x")");
    rig.owner.runFor(std::chrono::milliseconds{20});
    CHECK(rawprobe::renamesSeen(*watch) == 0);

    // Control: a typed result on the same instance does reach the subscriber.
    rawprobe::renameTyped(*watch);
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&] { return rawprobe::renamesSeen(*watch) == 1; }));
}

TEST_CASE("RawHandler: two shared handlers on one key share one instance", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler first{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared, "7"};
    RawHandler second{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared};
    second.attach("7");

    CHECK(await(rig, first.execute("Raw_Add", R"({"by":2})")).value == "2");
    CHECK(await(rig, second.execute("Raw_Add", R"({"by":3})")).value == "5");
    CHECK(second.primary() == "7");
}

// Mutation: let LocalBackend hand an unknown action to the instance -> it counts as the instance's failed first
// action, and the next attacher of the key is given a second, empty instance.
TEST_CASE("RawHandler: an unknown action refused first does not cost the key its instance", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler first{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared};

    auto const unknown = await(rig, first.executeOn("7", "Raw_Nope", "{}"));
    REQUIRE(unknown.error);
    CHECK(message(unknown.error).contains("Raw_Counter/Raw_Nope"));
    REQUIRE(await(rig, first.executeOn("7", "Raw_Add", R"({"by":5})")).value == "5");

    RawHandler second{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared};
    CHECK(await(rig, second.executeOn("7", "Raw_Add", R"({"by":1})")).value == "6");
}

TEST_CASE("RawHandler: a shared handler that was never attached rejects its calls", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared};

    auto reply = await(rig, handler.execute("Raw_Add", R"({"by":1})"));
    CHECK(reply.error);
    CHECK(handler.primary().empty());
}

TEST_CASE("RawHandler: re-attaching moves the handler to the other instance", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared, "1"};
    CHECK(await(rig, handler.execute("Raw_Add", R"({"by":10})")).value == "10");

    handler.attach("2");
    CHECK(await(rig, handler.execute("Raw_Add", R"({"by":1})")).value == "1");
    CHECK(handler.primary() == "2");
}

TEST_CASE("RawHandler: a private handler refuses attach, and bindByType refuses a private key", "[bridge][raw]") {
    RawRig rig{Mode::Local};
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter"};
    CHECK_THROWS_AS(handler.attach("1"), std::logic_error);
    CHECK_THROWS_AS(rig.bridge->bindByType("Raw_Counter", BindSharing::Private, "1"), std::invalid_argument);
}

// Typed counterpart: test_bridge_bind_paths.cpp, switchBackend re-binding.
TEST_CASE("RawHandler: switchBackend re-binds private and shared raw handlers", "[bridge][raw]") {
    RawRig rig{Mode::Local};
    RawHandler priv{*rig.bridge, &rig.owner, "Raw_Counter"};
    RawHandler shared{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared, "9"};
    REQUIRE(await(rig, priv.execute("Raw_Add", R"({"by":1})")).value == "1");
    REQUIRE(await(rig, shared.execute("Raw_Add", R"({"by":1})")).value == "1");

    rig.bridge->switchBackend(std::make_unique<morph::backend::LocalBackend>(rig.pool));
    REQUIRE(morph::testing::pumpOwnerUntil(rig.owner, [&] { return priv.isBound() && shared.isBound(); }));
    // A fresh backend holds fresh instances, still reachable by the same handlers.
    CHECK(await(rig, priv.execute("Raw_Add", R"({"by":4})")).value == "4");
    CHECK(await(rig, shared.execute("Raw_Add", R"({"by":6})")).value == "6");
    CHECK(shared.primary() == "9");
}

// Typed counterpart: test_async_registration.cpp, a handler destroyed with a call held for its bind.
TEST_CASE("RawHandler: destroying the handler rejects calls held for its bind", "[bridge][raw]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    auto backend = std::make_unique<morph::testing::GateBackend>(pool);
    auto* gate = backend.get();
    morph::bridge::Bridge bridge{std::move(backend), owner};

    Reply reply;
    {
        RawHandler handler{bridge, &owner, "Raw_Counter"};
        REQUIRE(gate->heldBinds() == 1);
        handler.execute("Raw_Add", R"({"by":1})")
            .then([&](std::string json) { reply.value = std::move(json); })
            .onError([&](const std::exception_ptr& err) { reply.error = err; });
        CHECK(bridge.pendingCalls() == 1);
    }
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return reply.settled(); }));
    CHECK(holds<morph::backend::HandlerDestroyedError>(reply.error));

    auto const released = gate->releasedCounter();
    gate->resolveBind();  // the late reply finds no binding: its instance is released
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return *released == 1; }));
    CHECK(bridge.pendingCalls() == 0);
}

// Typed counterpart: test_bridge_bind_paths.cpp, "Bridge destruction rejects a call still waiting for its bind".
TEST_CASE("RawHandler: a handler that outlives its bridge does nothing on destruction", "[bridge][raw]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    auto backend = std::make_unique<morph::testing::GateBackend>(pool);
    auto bridge = std::make_unique<morph::bridge::Bridge>(std::move(backend), owner);
    auto handler = std::make_unique<RawHandler>(*bridge, &owner, "Raw_Counter");

    Reply reply;
    handler->execute("Raw_Add", R"({"by":1})")
        .then([&](std::string json) { reply.value = std::move(json); })
        .onError([&](const std::exception_ptr& err) { reply.error = err; });

    bridge.reset();
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return reply.settled(); }));
    CHECK(holds<morph::backend::BridgeDestroyedError>(reply.error));

    morph::testing::OwnerProbeRecorder const recorder{owner.coreExecutor()};
    handler.reset();  // the bridge's token has expired: deregisters nothing
    CHECK(recorder.count("Bridge::deregisterHandler") == 0);
}

TEST_CASE("RawHandler: an empty key and a private binding are refused by attach", "[bridge][raw]") {
    RawRig rig{Mode::Local};
    RawHandler shared{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared};
    CHECK_THROWS_AS(shared.attach(""), std::invalid_argument);
    CHECK_THROWS_AS(shared.executeOn("", "Raw_Add", R"({"by":1})"), std::invalid_argument);

    // The bridge's own seam refuses a private binding, not only the wrapper.
    auto const priv = rig.bridge->bindByType("Raw_Counter", BindSharing::Private);
    CHECK_THROWS_AS(rig.bridge->attach(priv, "5"), std::logic_error);
    CHECK_THROWS_AS(rig.bridge->executeRawOn(priv, "5", "Raw_Add", "{}", &rig.owner), std::logic_error);
    CHECK(rig.bridge->bindingPrimary(priv).empty());
    rig.bridge->deregisterHandler(priv);
}

TEST_CASE("RawHandler: executeOn attaches to the key and runs there", "[bridge][raw]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler other{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared, "8"};
    REQUIRE(await(rig, other.execute("Raw_Add", R"({"by":40})")).value == "40");
    RawHandler handler{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Shared, "3"};

    CHECK(await(rig, handler.executeOn("8", "Raw_Add", R"({"by":2})")).value == "42");
    CHECK(handler.primary() == "8");
}

TEST_CASE("RawHandler: executeOn rejects the call when its attach is refused", "[bridge][raw]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    auto backend = std::make_unique<morph::testing::GateBackend>(pool);
    auto* gate = backend.get();
    morph::bridge::Bridge bridge{std::move(backend), owner};
    RawHandler handler{bridge, &owner, "Raw_Counter", BindSharing::Shared, "3"};
    REQUIRE(morph::testing::pumpOwnerUntil(owner, [&] { return gate->heldBinds() == 1; }));
    gate->resolveBind();
    REQUIRE(await(owner, handler.execute("Raw_Add", R"({"by":30})")).value == "30");

    // The backend refuses the attach outright, leaving the binding on 3.
    gate->bindMode = morph::testing::GateReply::Throw;
    auto reply = await(owner, handler.executeOn("5", "Raw_Load", R"({"id":5})"));
    gate->bindMode = morph::testing::GateReply::Hold;
    REQUIRE(reply.error);
    CHECK(message(reply.error).contains("bind threw"));

    // The instance the handler fell back to was not touched.
    CHECK(handler.primary() == "3");
    CHECK(await(owner, handler.execute("Raw_Add", R"({"by":0})")).value == "30");
}

namespace {

/// The bridge's error lines about a failed bind, while it lives.
class BindErrors {
public:
    [[nodiscard]] std::vector<std::string> const& lines() const { return *_lines; }

private:
    std::shared_ptr<std::vector<std::string>> _lines = std::make_shared<std::vector<std::string>>();
    morph::log::ScopedLoggerOverride _guard{[lines = _lines](morph::log::LogLevel level, std::string_view line) {
        if (level == morph::log::LogLevel::error && line.starts_with("[bridge] bind of")) {
            lines->emplace_back(line);
        }
    }};
};

/// A handler on a backend whose binds the test refuses, one by one.
struct RefusedRig {
    explicit RefusedRig(BindSharing sharing) {
        auto made = std::make_unique<morph::testing::GateBackend>(pool);
        backend = made.get();
        bridge = std::make_unique<morph::bridge::Bridge>(std::move(made), owner);
        handler = std::make_unique<RawHandler>(*bridge, &owner, "Raw_Counter", sharing);
    }
    void settle() { owner.runFor(std::chrono::milliseconds{20}); }
    /// Refuses the bind in flight.
    void refuse(std::string const& reason) {
        REQUIRE(backend->heldBinds() == 1);
        backend->rejectBind(reason);
        settle();
    }
    /// Has the backend reconnect, which binds again.
    void reconnect() {
        backend->fireReconnect();
        settle();
    }

    morph::exec::ThreadPoolExecutor pool{1};
    morph::exec::MainThreadExecutor owner;
    morph::testing::GateBackend* backend = nullptr;
    std::unique_ptr<morph::bridge::Bridge> bridge;
    std::unique_ptr<RawHandler> handler;
};

}  // namespace

// Mutation: log every failed bind (two lines).
TEST_CASE("BindSharing::Probe: the refusal of an absent model is not logged, and the caller reads it",
          "[bridge][raw][probe]") {
    auto const reason = GENERATE(std::string{"unknown model type: Raw_Counter"},
                                 std::string{"register refused: unknown model type: Raw_Counter"});
    BindErrors const errors;
    RefusedRig rig{BindSharing::Probe};
    std::string told;
    rig.handler->execute("Raw_Add", R"({"by":1})").onError([&](const std::exception_ptr& err) {
        told = message(err);
    });
    rig.refuse(reason);
    CHECK(told == reason);
    rig.reconnect();
    rig.refuse(reason);
    CHECK(errors.lines().empty());
}

// Mutation: silence every failure of a probe (no line).
TEST_CASE("BindSharing::Probe: any other failure is logged at error, on the first bind and on a reconnect",
          "[bridge][raw][probe]") {
    auto const reason = GENERATE(std::string{"unauthorized"}, std::string{"connection lost"},
                                 std::string{"the factory threw"}, std::string{"unknown model type: Raw_CounterTwo"},
                                 std::string{"unknown model type: Other_Raw_Counter"},
                                 std::string{"unknown model type: Raw_Counter (closed for maintenance)"});
    INFO(reason);
    BindErrors const errors;
    RefusedRig rig{BindSharing::Probe};
    rig.refuse(reason);
    CHECK(errors.lines().size() == 1);
    rig.reconnect();
    rig.refuse(reason);
    CHECK(errors.lines() == std::vector<std::string>(2, "[bridge] bind of 'Raw_Counter' failed: " + reason));
}

TEST_CASE("BindSharing::Probe: each bind is judged by its own failure", "[bridge][raw][probe]") {
    BindErrors const errors;
    RefusedRig rig{BindSharing::Probe};
    rig.refuse("unknown model type: Raw_Counter");
    rig.reconnect();
    rig.refuse("unauthorized");
    CHECK(errors.lines().size() == 1);
    rig.reconnect();
    rig.refuse("unknown model type: Raw_Counter");
    CHECK(errors.lines().size() == 1);
}

TEST_CASE("BindSharing::Probe: a backend that throws from the bind is logged", "[bridge][raw][probe]") {
    BindErrors const errors;
    RefusedRig rig{BindSharing::Probe};
    rig.backend->bindMode = morph::testing::GateReply::Throw;
    rig.reconnect();
    CHECK(errors.lines() == std::vector<std::string>{"[bridge] bind of 'Raw_Counter' failed: bind threw"});
}

TEST_CASE("BindSharing::Private: the refusal of an unknown model is logged", "[bridge][raw][probe]") {
    BindErrors const errors;
    RefusedRig rig{BindSharing::Private};
    rig.refuse("unknown model type: Raw_Counter");
    rig.reconnect();
    rig.refuse("unknown model type: Raw_Counter");
    CHECK(errors.lines().size() == 2);
}

TEST_CASE("BindSharing::Probe: a present model is bound as a private one is, and a key is refused",
          "[bridge][raw][probe]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    RawRig rig{mode};
    RawHandler probe{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Probe};
    RawHandler other{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Probe};
    CHECK(await(rig, probe.execute("Raw_Add", R"({"by":5})")).value == "5");
    CHECK(await(rig, other.execute("Raw_Add", R"({"by":2})")).value == "2");  // an instance of its own
    CHECK_THROWS_AS((RawHandler{*rig.bridge, &rig.owner, "Raw_Counter", BindSharing::Probe, "7"}),
                    std::invalid_argument);
}

TEST_CASE("BindSharing::Probe: a model no registry has is silent over every backend", "[bridge][raw][probe]") {
    auto const mode = GENERATE(Mode::Local, Mode::Remote);
    BindErrors const errors;
    RawRig rig{mode};
    RawHandler probe{*rig.bridge, &rig.owner, "Raw_Absent", BindSharing::Probe};
    auto const refused = await(rig, probe.execute("Raw_Add", "{}"));
    REQUIRE(refused.error);
    CHECK(message(refused.error).ends_with("unknown model type: Raw_Absent"));
    CHECK(errors.lines().empty());
}

// ── A switch rolls back only for what it would take away ────────────────────

namespace {

/// A `LocalBackend` without the model @p refused (every model, for `*`): its bind of one fails before it returns,
/// settled or thrown, as the bind of a model its server does not have.
class RefusingBackend : public morph::backend::LocalBackend {
public:
    RefusingBackend(morph::exec::IExecutor& pool, std::string refused, std::string reason, bool throws = false)
        : LocalBackend{pool}, _refused{std::move(refused)}, _reason{std::move(reason)}, _throws{throws} {}

    morph::async::Completion<morph::exec::detail::ModelId> bindModel(morph::backend::detail::BindRequest request,
                                                                     morph::exec::IExecutor& cbExec) override {
        if (_refused != "*" && request.typeId != _refused) {
            return LocalBackend::bindModel(std::move(request), cbExec);
        }
        if (_throws) {
            throw std::runtime_error{_reason};
        }
        auto [completion, promise] = morph::async::Completion<morph::exec::detail::ModelId>::makeSettleable(&cbExec);
        promise.reject(std::make_exception_ptr(std::runtime_error{_reason}));
        return std::move(completion);
    }

private:
    std::string _refused;
    std::string _reason;
    bool _throws;
};

/// What @p call throws, or empty when it returns.
template <typename Call>
std::string thrownBy(Call call) {
    try {
        call();
    } catch (const std::exception& exc) {
        return exc.what();
    }
    return {};
}

}  // namespace

// Mutation: roll the switch back for every failed bind, as before (the switch throws "not offered here").
TEST_CASE("switchBackend: a binding whose last bind failed and fails again lets the switch commit",
          "[bridge][raw][switch]") {
    auto const sharing = GENERATE(BindSharing::Private, BindSharing::Probe);
    auto const throws = GENERATE(false, true);
    RawRig rig{Mode::Local};
    RawHandler good{*rig.bridge, &rig.owner, "Raw_Counter"};
    RawHandler absent{*rig.bridge, &rig.owner, "Raw_Absent", sharing};
    REQUIRE(await(rig, good.execute("Raw_Add", R"({"by":3})")).value == "3");
    auto const before = await(rig, absent.execute("Raw_Add", "{}"));
    REQUIRE(message(before.error).ends_with("unknown model type: Raw_Absent"));

    REQUIRE(thrownBy([&] {
                rig.bridge->switchBackend(
                    std::make_unique<RefusingBackend>(rig.pool, "Raw_Absent", "not offered here", throws));
            }).empty());

    // Committed: the working binding holds a fresh instance on the new backend...
    CHECK(await(rig, good.execute("Raw_Add", R"({"by":1})")).value == "1");
    // ...and the failed one carries the new backend's failure.
    auto const after = await(rig, absent.execute("Raw_Add", "{}"));
    REQUIRE(after.error);
    CHECK(message(after.error) == "not offered here");
}

TEST_CASE("switchBackend: a binding whose last bind failed and succeeds now works after the switch",
          "[bridge][raw][switch]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    morph::bridge::Bridge bridge{std::make_unique<RefusingBackend>(pool, "Raw_Counter", "absent here"), owner};
    RawHandler handler{bridge, &owner, "Raw_Counter"};
    auto const before = await(owner, handler.execute("Raw_Add", R"({"by":1})"));
    REQUIRE(message(before.error) == "absent here");

    REQUIRE_NOTHROW(bridge.switchBackend(std::make_unique<morph::backend::LocalBackend>(pool)));
    CHECK(handler.isBound());
    CHECK(await(owner, handler.execute("Raw_Add", R"({"by":2})")).value == "2");
}

// Mutation: commit whatever fails (the switch does not throw, and the counter starts again).
TEST_CASE("switchBackend: a binding that works and cannot be made on the new backend rolls the switch back",
          "[bridge][raw][switch]") {
    auto const throws = GENERATE(false, true);
    RawRig rig{Mode::Local};
    RawHandler good{*rig.bridge, &rig.owner, "Raw_Counter"};
    REQUIRE(await(rig, good.execute("Raw_Add", R"({"by":3})")).value == "3");

    CHECK(thrownBy([&] {
              rig.bridge->switchBackend(
                  std::make_unique<RefusingBackend>(rig.pool, "Raw_Counter", "not offered here", throws));
          }) == "not offered here");
    CHECK(await(rig, good.execute("Raw_Add", R"({"by":1})")).value == "4");
}

// Mutation: let a failed binding's tolerance cover the whole switch (it commits, and the counter starts again).
TEST_CASE("switchBackend: a failed binding beside a working one that the new backend refuses rolls back",
          "[bridge][raw][switch]") {
    RawRig rig{Mode::Local};
    RawHandler absent{*rig.bridge, &rig.owner, "Raw_Absent"};
    RawHandler good{*rig.bridge, &rig.owner, "Raw_Counter"};
    REQUIRE(await(rig, good.execute("Raw_Add", R"({"by":3})")).value == "3");
    REQUIRE(await(rig, absent.execute("Raw_Add", "{}")).error);

    CHECK(thrownBy([&] {
              rig.bridge->switchBackend(std::make_unique<RefusingBackend>(rig.pool, "*", "not offered here"));
          }) == "not offered here");
    // Rolled back: both bindings are as they were on the old backend.
    CHECK(await(rig, good.execute("Raw_Add", R"({"by":1})")).value == "4");
    auto const after = await(rig, absent.execute("Raw_Add", "{}"));
    REQUIRE(after.error);
    CHECK(message(after.error).ends_with("unknown model type: Raw_Absent"));
}

// Mutation: count a binding with no instance as a failed one, in flight or not (the switch commits).
TEST_CASE("switchBackend: a bind still in flight on the old backend counts as one that works",
          "[bridge][raw][switch]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    auto backend = std::make_unique<morph::testing::GateBackend>(pool);
    auto* gate = backend.get();
    morph::bridge::Bridge bridge{std::move(backend), owner};
    RawHandler handler{bridge, &owner, "Raw_Counter"};
    REQUIRE(gate->heldBinds() == 1);

    CHECK(thrownBy([&] {
              bridge.switchBackend(std::make_unique<RefusingBackend>(pool, "Raw_Counter", "not offered here"));
          }) == "not offered here");
    gate->resolveBind();
    CHECK(await(owner, handler.execute("Raw_Add", R"({"by":5})")).value == "5");
}
