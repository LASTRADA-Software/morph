// SPDX-License-Identifier: Apache-2.0

#pragma once

// One disconnect conformance case, instantiated by each remote backend's suite
// (`net`, Qt). It states the rule `docs/spec/core/backend.md` sets for every
// transport that can lose its connection: an `execute` already sent when the
// connection drops, or when the backend is destroyed, is rejected with
// `backend::DisconnectedAfterSendError`, because the server may have applied
// it; one filed while disconnected is rejected with plain `DisconnectedError`,
// because it was never sent. `ui::QueueingDispatcher` relies on that split to
// decide whether a call may be sent again.
//
// The simulated backend takes no part: it has no connection to lose.
//
// Include this from one translation unit per test executable: it registers the
// model its cases drive.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/queueing_dispatcher.hpp>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

// External linkage: glaze reflection and the BRIDGE_REGISTER_* macros need it.
// NOLINTBEGIN(misc-use-internal-linkage)
struct DcfApplyThenWait {
    int value = 0;
};

/// Applies its write at once, then holds its reply until the test opens the
/// gate, so the connection can end between the server applying a call and the
/// client receiving the reply.
struct DcfSlowReplyModel {
    static std::atomic<int>& applied() {
        static std::atomic<int> instance{0};
        return instance;
    }
    static std::atomic<bool>& gateOpen() {
        static std::atomic<bool> instance{true};
        return instance;
    }

    int execute(DcfApplyThenWait action) {
        int const now = applied().fetch_add(1) + 1;
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{20};
        while (!gateOpen().load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return action.value + now;
    }
};
// NOLINTEND(misc-use-internal-linkage)

BRIDGE_REGISTER_MODEL(DcfSlowReplyModel, "DcfSlowReplyModel")
BRIDGE_REGISTER_ACTION(DcfSlowReplyModel, DcfApplyThenWait, "DcfApplyThenWait")

namespace morph::testing::disconnect {

/// What a suite hands the conformance case: a server it can take away and
/// bring back, and a way to connect a backend to it.
struct Fixture {
    /// Builds a backend connected to the server, which reconnects within a
    /// fraction of a second once the server listens again. The server serves
    /// `DcfSlowReplyModel` from the global registry.
    std::function<std::unique_ptr<::morph::backend::detail::IBackend>()> connect;
    /// Ends every connection from the server side and stops listening, so a
    /// connected backend sees a drop and cannot reconnect until `restore`.
    std::function<void()> drop;
    /// Listens again on the port `drop` gave up, with the same `RemoteServer`.
    std::function<void()> restore;
    /// The executor completions and a bridge's work are delivered on.
    ::morph::exec::IExecutor* owner = nullptr;
    /// Runs the transport and @p owner until @p done holds or the suite's
    /// deadline passes.
    /// @return Whether @p done held.
    std::function<bool(const std::function<bool()>& done)> waitFor;
};

/// Builds a fixture, runs the body it is given, then tears the fixture down.
using FixtureFactory = std::function<void(const std::function<void(Fixture&)>& body)>;

namespace detail {

/// How a call ended, as the disconnect rule tells the outcomes apart.
enum class Ending : std::uint8_t { Pending, Replied, DisconnectedAfterSend, Disconnected, Other };

/// The most derived of the disconnect types @p exc holds.
inline Ending classify(const std::exception_ptr& exc) {
    try {
        std::rethrow_exception(exc);
    } catch (const ::morph::backend::DisconnectedAfterSendError&) {
        return Ending::DisconnectedAfterSend;
    } catch (const ::morph::backend::DisconnectedError&) {
        return Ending::Disconnected;
    } catch (...) {
        return Ending::Other;
    }
}

/// Closes the model's gate and counts from zero; opens the gate again on
/// destruction, so a failing check cannot leave a server action holding.
struct GateClosed {
    GateClosed() {
        DcfSlowReplyModel::applied().store(0);
        DcfSlowReplyModel::gateOpen().store(false);
    }
    ~GateClosed() { DcfSlowReplyModel::gateOpen().store(true); }
    GateClosed(const GateClosed&) = delete;
    GateClosed& operator=(const GateClosed&) = delete;
    GateClosed(GateClosed&&) = delete;
    GateClosed& operator=(GateClosed&&) = delete;
};

/// An `execute` of `DcfApplyThenWait`, as a handler would build it.
inline ::morph::backend::detail::ActionCall applyThenWait() {
    ::morph::backend::detail::ActionCall call;
    call.modelTypeId = "DcfSlowReplyModel";
    call.actionTypeId = "DcfApplyThenWait";
    call.serializeAction = [](const void*) { return std::string{R"({"value":10})"}; };
    call.deserializeResult = [](std::string_view body) -> std::shared_ptr<void> {
        return std::make_shared<int>(std::stoi(std::string{body}));
    };
    return call;
}

/// Binds a private `DcfSlowReplyModel` through the asynchronous surface every
/// remote backend serves.
/// @return The bound id, or 0 when the bind did not settle.
inline std::uint64_t bind(Fixture& fx, ::morph::backend::detail::IBackend& backend) {
    auto modelId = std::make_shared<std::atomic<std::uint64_t>>(0);
    backend.bindModel({.typeId = "DcfSlowReplyModel"}, *fx.owner).then([modelId](::morph::exec::detail::ModelId mid) {
        modelId->store(mid.v);
    });
    static_cast<void>(fx.waitFor([&] { return modelId->load() != 0; }));
    return modelId->load();
}

/// Sends `DcfApplyThenWait` and records how it ends in @p ending, which the
/// completion keeps alive for as long as it may still settle.
inline void send(Fixture& fx, ::morph::backend::detail::IBackend& backend, std::uint64_t modelId,
                 const std::shared_ptr<std::atomic<Ending>>& ending) {
    backend.execute(::morph::exec::detail::ModelId{modelId}, applyThenWait(), fx.owner)
        .then([ending](const std::shared_ptr<void>&) { ending->store(Ending::Replied); })
        .onError([ending](const std::exception_ptr& exc) { ending->store(classify(exc)); });
}

/// Runs the fixture for @p span, whatever happens meanwhile.
inline void settle(Fixture& fx, std::chrono::milliseconds span) {
    auto const until = std::chrono::steady_clock::now() + span;
    static_cast<void>(fx.waitFor([until] { return std::chrono::steady_clock::now() >= until; }));
}

}  // namespace detail

/// @brief The disconnect rule every remote backend keeps, checked through the
///        transport @p make builds.
///
/// Four checks, each on a fresh fixture: an execute the server applied before
/// the connection dropped is rejected with `DisconnectedAfterSendError`; so is
/// one the server applied before the backend was destroyed, with no owner's
/// `cancelPending` first; an execute filed after the backend saw the drop is
/// rejected with exactly `DisconnectedError`; and `ui::QueueingDispatcher` over
/// the transport fails a queued call the server applied before the drop, holds
/// nothing, and after the server returns has applied it once.
/// @param make Builds the transport and runs the body it is handed.
inline void disconnectConformance(const FixtureFactory& make) {
    using detail::Ending;

    SECTION("an execute sent before the connection drops is rejected with DisconnectedAfterSendError") {
        make([](Fixture& fx) {
            auto backend = fx.connect();
            auto const modelId = detail::bind(fx, *backend);
            REQUIRE(modelId != 0);

            auto const ending = std::make_shared<std::atomic<Ending>>(Ending::Pending);
            detail::GateClosed const gate;
            detail::send(fx, *backend, modelId, ending);
            // The server has applied the write and holds its reply.
            REQUIRE(fx.waitFor([] { return DcfSlowReplyModel::applied().load() == 1; }));

            fx.drop();
            REQUIRE(fx.waitFor([&] { return ending->load() != Ending::Pending; }));
            CHECK(ending->load() == Ending::DisconnectedAfterSend);
        });
    }

    SECTION("an execute sent before the backend is destroyed is rejected with DisconnectedAfterSendError") {
        make([](Fixture& fx) {
            auto backend = fx.connect();
            auto const modelId = detail::bind(fx, *backend);
            REQUIRE(modelId != 0);

            auto const ending = std::make_shared<std::atomic<Ending>>(Ending::Pending);
            detail::GateClosed const gate;
            detail::send(fx, *backend, modelId, ending);
            REQUIRE(fx.waitFor([] { return DcfSlowReplyModel::applied().load() == 1; }));

            // No owner's cancelPending first: the destruction itself settles the call.
            backend.reset();
            REQUIRE(fx.waitFor([&] { return ending->load() != Ending::Pending; }));
            CHECK(ending->load() == Ending::DisconnectedAfterSend);
        });
    }

    SECTION("an execute filed after the connection dropped is rejected with plain DisconnectedError") {
        make([](Fixture& fx) {
            DcfSlowReplyModel::applied().store(0);
            auto backend = fx.connect();
            auto const modelId = detail::bind(fx, *backend);
            REQUIRE(modelId != 0);
            auto dropped = std::make_shared<std::atomic<bool>>(false);
            backend->setDisconnectHandler([dropped] { dropped->store(true); });

            fx.drop();
            REQUIRE(fx.waitFor([&] { return dropped->load(); }));

            // Never sent, so plain DisconnectedError: the subtype would tell a
            // caller the server may have applied it.
            auto const ending = std::make_shared<std::atomic<Ending>>(Ending::Pending);
            detail::send(fx, *backend, modelId, ending);
            REQUIRE(fx.waitFor([&] { return ending->load() != Ending::Pending; }));
            CHECK(ending->load() == Ending::Disconnected);
            CHECK(DcfSlowReplyModel::applied().load() == 0);
            backend->setDisconnectHandler(nullptr);
        });
    }

    SECTION("a queued call the server applied before the connection dropped fails and is never replayed") {
        make([](Fixture& fx) {
            ::morph::bridge::Bridge bridge{fx.connect(), *fx.owner};
            ::morph::ui::BridgeDispatcher inner{bridge, fx.owner};
            ::morph::ui::QueueingDispatcher queue{inner, fx.owner};
            auto const channel = queue.bind("DcfSlowReplyModel", ::morph::bridge::BindSharing::Private, "");
            ::morph::ui::CallOptions const queued{.queueOffline = true};

            auto const sent = std::make_shared<std::atomic<Ending>>(Ending::Pending);
            {
                detail::GateClosed const gate;
                channel->execute("DcfApplyThenWait", R"({"value":10})", queued)
                    .then([sent](const std::string&) { sent->store(Ending::Replied); })
                    .onError([sent](const std::exception_ptr& exc) { sent->store(detail::classify(exc)); });
                REQUIRE(fx.waitFor([] { return DcfSlowReplyModel::applied().load() == 1; }));

                // The connection drops before the reply is sent.
                fx.drop();
                REQUIRE(fx.waitFor([&] { return sent->load() != Ending::Pending || queue.held() != 0U; }));
            }
            // The action finishes; its reply has nowhere to go.
            detail::settle(fx, std::chrono::milliseconds{200});

            CHECK(sent->load() == Ending::DisconnectedAfterSend);
            CHECK(queue.held() == 0U);

            // The server comes back: once a plain call gets through, the client
            // is connected and re-bound. A probe is sent again only once the
            // previous one has failed, so the probe that gets through is the
            // only one the server applies.
            fx.restore();
            struct Probe {
                std::atomic<Ending> ending{Ending::Pending};
                std::string reply;
            };
            std::shared_ptr<Probe> probe;
            REQUIRE(fx.waitFor([&] {
                queue.replay();
                if (!probe || (probe->ending.load() != Ending::Pending && probe->ending.load() != Ending::Replied)) {
                    probe = std::make_shared<Probe>();
                    channel->execute("DcfApplyThenWait", R"({"value":100})", {})
                        .then([probe](const std::string& reply) {
                            probe->reply = reply;
                            probe->ending.store(Ending::Replied);
                        })
                        .onError(
                            [probe](const std::exception_ptr& exc) { probe->ending.store(detail::classify(exc)); });
                }
                return probe->ending.load() == Ending::Replied;
            }));
            queue.replay();
            detail::settle(fx, std::chrono::milliseconds{200});

            // The write was applied once, and the probe once: nothing replayed the first.
            CHECK(DcfSlowReplyModel::applied().load() == 2);
            CHECK(probe->reply == "102");
            CHECK(queue.held() == 0U);
        });
    }
}

}  // namespace morph::testing::disconnect
