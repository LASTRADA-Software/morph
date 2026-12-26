// SPDX-License-Identifier: Apache-2.0

// What a server and an in-process backend make of a call that goes wrong at its edges: a request that is not one, a
// reply that cannot be written or is too large, a success the journal refuses, and an action refused before its model.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/connection_writer.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/model_key.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_support.hpp"

// Named, not anonymous: glaze's reflection cannot name a type with internal linkage under MSVC.
namespace outcome_test {

/// Keyed by a number, and refused by its validator below zero.
struct Load {
    std::int64_t id = 0;
    int amount = 0;
    [[nodiscard]] bool validate() const { return amount >= 0; }
};
/// Answers a text of so many bytes.
struct Long {
    std::int64_t bytes = 0;
};
/// Reads what the instance was told it is.
struct WhoAmI {
    int unused = 0;
};
/// Fails inside the model.
struct Break {
    int unused = 0;
};

struct Ledger {
    std::string key;
    int total = 0;
    void attachIdentity(std::string primary) { key = std::move(primary); }
    int execute(Load const& load) { return total += load.amount; }
    static std::string execute(Long const& action) {
        // NOLINTNEXTLINE(modernize-return-braced-init-list): braces would make it a list of characters
        return std::string(static_cast<std::size_t>(action.bytes), 'x');
    }
    [[nodiscard]] std::string execute(WhoAmI const& /*action*/) const { return key; }
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    int execute(Break const& /*action*/) { throw std::runtime_error{"broken"}; }
};

}  // namespace outcome_test

using outcome_test::Break;
using outcome_test::Ledger;
using outcome_test::Load;
using outcome_test::Long;
using outcome_test::WhoAmI;

BRIDGE_REGISTER_MODEL(Ledger, "OC_Ledger")
BRIDGE_REGISTER_ACTION(Ledger, Load, "OC_Load")
BRIDGE_REGISTER_ACTION(Ledger, Long, "OC_Long")
BRIDGE_REGISTER_ACTION(Ledger, WhoAmI, "OC_WhoAmI")
BRIDGE_REGISTER_ACTION(Ledger, Break, "OC_Break")
BRIDGE_MODEL_KEY(Ledger, Load, &Load::id);

namespace {

using morph::backend::ConnectionId;
using morph::backend::RemoteServer;
using morph::bridge::AllowShared;
using morph::bridge::Bridge;
using morph::bridge::BridgeHandler;
using morph::wire::decode;
using morph::wire::encode;
using morph::wire::Envelope;

using Quiet = morph::log::ScopedLoggerOverride;

Quiet quiet() {
    return Quiet{[](morph::log::LogLevel, std::string_view) {}};
}

struct Server {
    morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<RemoteServer> server;

    explicit Server(std::shared_ptr<morph::session::IAuthorizer> authorizer = nullptr,
                    morph::backend::ServerConfig config = {})
        : server{std::make_shared<RemoteServer>(pool, std::move(authorizer), std::move(config))} {}

    Envelope send(Envelope env, ConnectionId cid = 0) {
        env.callId = 5;
        return decode(server->handleInline(encode(env), cid));
    }

    static Envelope execute(std::uint64_t instance, std::string_view action, std::string body) {
        Envelope env;
        env.kind = "execute";
        env.callId = 9;
        env.modelId = instance;
        env.modelType = "OC_Ledger";
        env.actionType = std::string{action};
        env.body = std::move(body);
        return env;
    }

    Envelope run(std::uint64_t instance, std::string_view action, std::string body, ConnectionId cid = 0) {
        auto const waiter = std::make_shared<morph::testing::WaitReply>();
        server->handle(
            encode(execute(instance, action, std::move(body))), [waiter](std::string const& msg) { (*waiter)(msg); },
            cid);
        REQUIRE(waiter->await());
        return waiter->env;
    }
};

}  // namespace

// Mutation: attach without looking at the key (one instance is filed and shared under the key that means "none").
TEST_CASE("an attach without a primary key is refused", "[remote][shared]") {
    Server rig;
    auto const refused = rig.send(morph::wire::makeAttach("OC_Ledger", ""));
    CHECK(refused.kind == "err");
    CHECK(refused.callId == 5);
    CHECK(rig.send(morph::wire::makeInstances("OC_Ledger")).body == "[]");
}

// Mutation: file whatever text a client sends (every client of the type then fails to read `instances()`).
TEST_CASE("a text that is no key of the model's type is refused, and lists nothing", "[remote][shared]") {
    Server rig;
    CHECK(rig.send(morph::wire::makeRegisterShared("OC_Ledger", "abc")).kind == "err");
    CHECK(rig.send(morph::wire::makeAttach("OC_Ledger", "7x")).kind == "err");
    auto const anonymous = rig.send(morph::wire::makeRegister("OC_Ledger"));
    REQUIRE(anonymous.kind == "ok");
    CHECK(rig.send(morph::wire::makeAssign("OC_Ledger", "abc", anonymous.modelId)).kind == "err");
    CHECK(rig.send(morph::wire::makeInstances("OC_Ledger")).body == "[]");
    CHECK(rig.send(morph::wire::makeRegisterShared("OC_Ledger", "7")).kind == "ok");
}

// Mutation: settle the instance's first action as failed for every error (the second register gets a second copy).
TEST_CASE("an action refused before its model leaves a new shared instance to the next caller", "[remote][shared]") {
    Server rig;
    auto const first = rig.send(morph::wire::makeRegisterShared("OC_Ledger", "41"));
    REQUIRE(first.kind == "ok");
    SECTION("by its validator") {
        CHECK(rig.run(first.modelId, "OC_Load", R"({"id":41,"amount":-1})").kind == "err");
        CHECK(rig.send(morph::wire::makeRegisterShared("OC_Ledger", "41")).modelId == first.modelId);
    }
    SECTION("by its body") {
        CHECK(rig.run(first.modelId, "OC_Load", R"({"id":"x"})").kind == "err");
        CHECK(rig.send(morph::wire::makeRegisterShared("OC_Ledger", "41")).modelId == first.modelId);
    }
    SECTION("while one the model fails still marks it") {
        CHECK(rig.run(first.modelId, "OC_Break", "{}").kind == "err");
        CHECK(rig.send(morph::wire::makeRegisterShared("OC_Ledger", "41")).modelId != first.modelId);
    }
}

// Mutation: as above, for the in-process backend.
TEST_CASE("in process, an action its validator refuses leaves the shared instance to the next caller",
          "[bridge][shared]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    Bridge bridge{std::make_unique<morph::backend::LocalBackend>(pool), owner};
    BridgeHandler<Ledger, AllowShared> first{bridge, &owner};
    CHECK_THROWS(morph::testing::awaitValueOn(owner, first.execute(Load{.id = 42, .amount = -1})));
    BridgeHandler<Ledger, AllowShared> second{bridge, &owner};
    CHECK(morph::testing::awaitValueOn(owner, second.execute(Load{.id = 42, .amount = 3})) == 3);
    CHECK(first.binding()->currentId.load() == second.binding()->currentId.load());
}

// Mutation: build the in-process instance without its key (`attachIdentity` runs on a server only).
TEST_CASE("an instance made for a key is told it on both backends", "[bridge][shared]") {
    morph::exec::ThreadPoolExecutor pool{2};
    morph::exec::MainThreadExecutor owner;
    std::shared_ptr<RemoteServer> const server = std::make_shared<RemoteServer>(pool);
    std::unique_ptr<morph::backend::detail::IBackend> backend;
    SECTION("in process") { backend = std::make_unique<morph::backend::LocalBackend>(pool); }
    SECTION("on a server") { backend = std::make_unique<morph::backend::SimulatedRemoteBackend>(*server); }
    Bridge bridge{std::move(backend), owner};
    BridgeHandler<Ledger, AllowShared> handler{bridge, &owner};
    handler.attach(43);
    CHECK(morph::testing::awaitValueOn(owner, handler.execute(WhoAmI{})) == "43");
}

// Mutation: let the callback's exception out before the gate is left (the second execute never starts).
TEST_CASE("a reply that cannot be written does not hold up the instance's next action", "[remote]") {
    auto const silent = quiet();
    Server rig;
    auto const made = rig.send(morph::wire::makeRegister("OC_Ledger"));
    REQUIRE(made.kind == "ok");
    std::atomic<int> tried{0};
    rig.server->handle(encode(Server::execute(made.modelId, "OC_Load", R"({"id":1,"amount":2})")),
                       [&tried](std::string const& /*msg*/) {
                           ++tried;
                           throw std::runtime_error{"the transport is gone"};
                       });
    auto const second = rig.run(made.modelId, "OC_Load", R"({"id":1,"amount":3})");
    CHECK(second.kind == "ok");
    CHECK(second.body == "5");
    CHECK(tried.load() == 1);
    CHECK(morph::testing::awaitAnswer(
        [&](morph::exec::IExecutor& reply) { return rig.server->drainedWithin(std::chrono::seconds{5}, reply); }));
}

// Mutation: send the reply whatever its size (a client drops its connection, and every other call on it, over it).
TEST_CASE("a result past the envelope's limit is answered with an error that names the call", "[remote]") {
    auto const silent = quiet();
    Server rig;
    auto const made = rig.send(morph::wire::makeRegister("OC_Ledger"));
    auto const waiter = std::make_shared<morph::testing::WaitReply>();
    std::size_t size = 0;
    rig.server->handle(encode(Server::execute(made.modelId, "OC_Long",
                                              "{\"bytes\":" + std::to_string(morph::wire::kMaxEnvelopeBytes) + "}")),
                       [&size, waiter](std::string const& msg) {
                           size = msg.size();
                           (*waiter)(msg);
                       });
    // The result is as long as an envelope may be, which a build under a sanitizer writes slowly.
    REQUIRE(waiter->await(std::chrono::minutes{2}));
    CHECK(size < 1024);
    CHECK(waiter->env.kind == "err");
    CHECK(waiter->env.callId == 9);
    CHECK(rig.run(made.modelId, "OC_Long", R"({"bytes":3})").body == R"("xxx")");
}

// Mutation: answer with call id 0 (no call has it: the client drops the reply, and its call waits for ever).
TEST_CASE("a request that does not decode is answered under the id it shows", "[remote]") {
    Server const rig;
    auto const waiter = std::make_shared<morph::testing::WaitReply>();
    rig.server->handle(R"({"kind":"execute","callId":31,"modelId":"no number"})",
                       [waiter](std::string const& msg) { (*waiter)(msg); });
    REQUIRE(waiter->await());
    CHECK(waiter->env.kind == "err");
    CHECK(waiter->env.callId == 31);
}

// Mutation: catch only `std::exception` around `binaryFrames` (the outer handler answers the hello a second time).
TEST_CASE("a writer whose binaryFrames throws no exception type gets one reply to its hello", "[remote]") {
    auto const silent = quiet();
    Server rig;
    auto const cid = rig.server->openConnection();
    rig.server->setConnectionWriter(cid, morph::backend::ConnectionWriter{
                                             .write = [](std::string const& /*frame*/) {},
                                             .backlog = [] { return std::size_t{0}; },
                                             .binaryFrames = [](bool /*on*/) { throw 1; },
                                         });
    auto hello = morph::wire::makeHello();
    hello.callId = 3;
    std::vector<std::string> kinds;
    std::atomic<int> replies{0};
    rig.server->handle(
        encode(hello),
        [&](std::string const& msg) {
            kinds.push_back(decode(msg).kind);
            ++replies;
        },
        cid);
    REQUIRE(morph::testing::waitUntil([&] { return replies.load() >= 1; }));
    static_cast<void>(rig.send(morph::wire::makeInstances("OC_Ledger"), cid));
    CHECK(replies.load() == 1);
    CHECK(kinds.front() == "ok");
}

namespace {

/// Vouches for a token as its own principal, and lets only the owner touch an owned instance.
struct OwnersOnly final : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        return true;
    }
    [[nodiscard]] std::optional<std::string> authenticate(morph::session::Context const& ctx) const override {
        return ctx.token.empty() ? std::nullopt : std::optional{ctx.token};
    }
    [[nodiscard]] bool authorizeInstance(morph::session::Context const& ctx, std::string_view /*modelType*/,
                                         std::string_view /*actionType*/, std::uint64_t /*modelId*/,
                                         std::string_view ownerPrincipal) const override {
        return ownerPrincipal.empty() || ownerPrincipal == ctx.principal;
    }
};

}  // namespace

// Mutation: check the owner on every deregister (each sign-in on one connection leaves the last person's instances).
TEST_CASE("a connection gives up what it holds whoever is signed in on it now", "[remote][connection-scope]") {
    Server rig{std::make_shared<OwnersOnly>()};
    auto const mine = rig.server->openConnection();
    auto const other = rig.server->openConnection();
    auto make = morph::wire::makeRegister("OC_Ledger");
    make.session.token = "alice";
    auto const made = rig.send(make, mine);
    REQUIRE(made.kind == "ok");

    auto drop = morph::wire::makeDeregister(made.modelId);
    drop.session.token = "bob";
    CHECK(rig.send(drop, other).kind == "err");
    CHECK(rig.send(drop, mine).kind == "ok");
    CHECK(rig.run(made.modelId, "OC_Load", R"({"id":1,"amount":1})", mine).kind == "err");
}
