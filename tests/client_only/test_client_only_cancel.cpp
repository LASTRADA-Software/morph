// SPDX-License-Identifier: Apache-2.0
//
// A MORPH_CLIENT_ONLY client's stop reaches the server. The client cannot see
// whether the server's handler is a Task, so every typed call carries a stop
// source; SocketBackend and QtWebSocketBackend send `cancel` only through that
// source. The backend here stands in for either: it keeps the stop source each
// call arrives with, as theirs register their cancel callback on it, and
// replies when the test says so.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/async/Cancellation.hpp>
#include <core/async/StopToken.hpp>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <string>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <vector>

// Forward-declared only, as a client-only build sees a model whose definition,
// and whatever its handler returns, lives on the server.
struct ClientOnlyCancelModel;

// Reflected by glaze, so not in an anonymous namespace: MSVC rejects a
// reflected type with internal linkage.
// NOLINTBEGIN(misc-use-internal-linkage)
struct ClientOnlyCancelAction {
    int x = 0;
};

struct ClientOnlyCancelResult {
    int value = 0;
};
// NOLINTEND(misc-use-internal-linkage)

BRIDGE_REGISTER_MODEL(ClientOnlyCancelModel, "ClientOnlyCancelModel")
BRIDGE_REGISTER_ACTION_FOR_CLIENT_4(ClientOnlyCancelModel, ClientOnlyCancelAction, ClientOnlyCancelResult,
                                    "ClientOnlyCancelAction")

namespace {

using State = morph::async::detail::CompletionState<std::shared_ptr<void>>;

/// One call the backend holds: its reply slot, and the stop source it came with.
struct HeldCall {
    std::shared_ptr<State> state;
    std::shared_ptr<core::async::StopSource> stop;
};

/// A remote backend that holds every call until `reply`, keeping each call's
/// stop source as the wire backends do.
class HeldCallsBackend final : public morph::backend::detail::IBackend {
public:
    explicit HeldCallsBackend(std::vector<HeldCall>& held) : _held{&held} {}

    morph::exec::detail::ModelId registerModel(
        const std::string& /*typeId*/,
        std::function<std::unique_ptr<morph::model::detail::IModelHolder>()> /*factory*/) override {
        return morph::exec::detail::ModelId{1};
    }
    void deregisterModel(morph::exec::detail::ModelId /*mid*/) override {}
    morph::async::Completion<std::shared_ptr<void>> execute(morph::exec::detail::ModelId /*mid*/,
                                                            morph::backend::detail::ActionCall call,
                                                            morph::exec::IExecutor* cbExec) override {
        auto state = std::make_shared<State>();
        _held->push_back(HeldCall{.state = state, .stop = std::move(call.stopSource)});
        return morph::async::Completion<std::shared_ptr<void>>{state, cbExec};
    }
    void notifyBackendChanged() override {}
    void cancelPending(const std::exception_ptr& exc) override {
        for (auto& call : *_held) {
            call.state->setException(exc);
        }
    }

private:
    std::vector<HeldCall>* _held;
};

/// A holder with no model in it: the client never runs the handler.
struct NullModelHolder final : morph::model::detail::IModelHolder {
    [[nodiscard]] std::type_index type() const noexcept override { return std::type_index{typeid(void)}; }
    [[nodiscard]] bool isBackendChangeAware() const noexcept override { return false; }
};

/// How one call ended, as its continuations saw it.
struct Outcome {
    bool settled = false;
    int value = -1;
    bool timedOut = false;
    bool cancelled = false;
};

/// A bridge over a `HeldCallsBackend`, and a handler bound through it.
struct Rig {
    std::vector<HeldCall> held;
    morph::exec::MainThreadExecutor exec;
    morph::bridge::Bridge bridge{std::make_unique<HeldCallsBackend>(held), exec};
    morph::bridge::BridgeHandler<ClientOnlyCancelModel> handler{bridge, &exec, boundBinding()};

    static std::shared_ptr<morph::bridge::detail::HandlerBinding> boundBinding() {
        auto binding = std::make_shared<morph::bridge::detail::HandlerBinding>();
        binding->typeId = std::string{morph::model::ModelTraits<ClientOnlyCancelModel>::typeId()};
        binding->modelFactory = []() -> std::unique_ptr<morph::model::detail::IModelHolder> {
            return std::make_unique<NullModelHolder>();
        };
        return binding;
    }

    /// Records @p completion's outcome into @p out.
    static void observe(morph::async::Completion<ClientOnlyCancelResult> completion, Outcome& out) {
        std::move(completion)
            .then([&out](const ClientOnlyCancelResult& result) {
                out.value = result.value;
                out.settled = true;
            })
            .onError([&out](const std::exception_ptr& err) {
                try {
                    std::rethrow_exception(err);
                } catch (const morph::backend::ClientTimeoutError&) {
                    out.timedOut = true;
                } catch (const core::async::OperationCancelled&) {
                    out.cancelled = true;
                } catch (...) {  // NOLINT(bugprone-empty-catch): any other failure only settles the call
                }
                out.settled = true;
            });
    }

    /// Pumps the owner until @p pred holds or two seconds pass.
    [[nodiscard]] bool pumpUntil(const std::function<bool()>& pred) {
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (!pred()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            exec.runFor(std::chrono::milliseconds{10});
        }
        return true;
    }

    /// Settles the one held call with @p value, as the server's reply would.
    void reply(int value) {
        REQUIRE(held.size() == 1);
        held.front().state->setValue(std::static_pointer_cast<void>(
            std::make_shared<ClientOnlyCancelResult>(ClientOnlyCancelResult{.value = value})));
    }
};

}  // namespace

TEST_CASE("client-only Bridge: an execute deadline stops the call's stop source, which the backend relays as cancel",
          "[client-only][bridge][cancel]") {
    Rig rig;
    rig.bridge.setExecuteDeadline(std::chrono::milliseconds{50});
    Outcome outcome;
    Rig::observe(rig.handler.execute(ClientOnlyCancelAction{.x = 1}), outcome);

    REQUIRE(rig.held.size() == 1);
    REQUIRE(rig.held.front().stop != nullptr);
    REQUIRE(rig.pumpUntil([&] { return outcome.settled; }));
    CHECK(outcome.timedOut);
    // The timer's thread rejects the call first and requests the stop after that, so the stop may come a moment later.
    CHECK(rig.pumpUntil([&] { return rig.held.front().stop->stop_requested(); }));
}

TEST_CASE("client-only Bridge: a stop on execute(action, stop) stops the call's stop source",
          "[client-only][bridge][cancel]") {
    Rig rig;
    // NOLINTNEXTLINE(misc-const-correctness): request_stop is const only in libstdc++.
    core::async::StopSource caller;
    Outcome outcome;
    Rig::observe(rig.handler.execute(ClientOnlyCancelAction{.x = 1}, caller.get_token()), outcome);

    REQUIRE(rig.held.size() == 1);
    REQUIRE(rig.held.front().stop != nullptr);
    CHECK_FALSE(rig.held.front().stop->stop_requested());
    static_cast<void>(caller.request_stop());
    REQUIRE(rig.pumpUntil([&] { return outcome.settled; }));
    CHECK(outcome.cancelled);
    CHECK(rig.held.front().stop->stop_requested());
}

TEST_CASE("client-only Bridge: neither a deadline nor a stop reaches a call its reply already settled",
          "[client-only][bridge][cancel]") {
    Rig rig;
    rig.bridge.setExecuteDeadline(std::chrono::milliseconds{50});
    // NOLINTNEXTLINE(misc-const-correctness): request_stop is const only in libstdc++.
    core::async::StopSource caller;
    Outcome outcome;
    Rig::observe(rig.handler.execute(ClientOnlyCancelAction{.x = 1}, caller.get_token()), outcome);

    REQUIRE(rig.held.size() == 1);
    REQUIRE(rig.held.front().stop != nullptr);
    rig.reply(7);
    REQUIRE(rig.pumpUntil([&] { return outcome.settled; }));
    CHECK(outcome.value == 7);

    static_cast<void>(caller.request_stop());
    // Past the deadline: a timer left armed by the reply would fire in here.
    rig.exec.runFor(std::chrono::milliseconds{200});
    CHECK_FALSE(rig.held.front().stop->stop_requested());
    CHECK_FALSE(outcome.timedOut);
    CHECK_FALSE(outcome.cancelled);
}
