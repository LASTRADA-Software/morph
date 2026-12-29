// SPDX-License-Identifier: Apache-2.0

// Which releases of an application may talk: how a policy judges a version, what a server does with a client it
// refuses, and what a client does with a server it refuses. Each case names the rule of docs/spec/core/release.md it
// holds.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <compare>
#include <cstddef>
#include <exception>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/detail/protocol_client.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/release.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/testing/release_pair.hpp>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace release = morph::release;
namespace wire = morph::wire;

using morph::model::ActionRefusal;
using morph::testing::connectReleases;
using release::Agreement;
using release::Policy;

namespace {

Agreement lims(std::string version, Policy accepts = {}) {
    return {.own = {.application = "lims", .version = std::move(version)}, .accepts = std::move(accepts)};
}

std::string argOf(ActionRefusal const& refusal, std::string_view name) {
    for (morph::model::RefusalArg const& arg : refusal.args()) {
        if (arg.name == name) {
            return arg.value;
        }
    }
    return "<none>";
}

std::string codeOf(std::optional<ActionRefusal> const& refusal) { return refusal ? refusal->code() : "accepted"; }

// A server's policy on a client of @p version.
std::string judged(Policy const& policy, std::string own, std::string version) {
    return codeOf(policy.check({.release = release::Release{.application = "lims", .version = std::move(version)}},
                               {.application = "lims", .version = std::move(own)}));
}

constexpr std::string_view kAccepted = "accepted";

}  // namespace

TEST_CASE("release: versions rank by number, and a pre-release before its release", "[release]") {
    constexpr std::array<std::string_view, 12> kInOrder{
        "0.9",           "1",          "1.0.1-7", "1.0.1-alpha", "1.0.1-alpha.1", "1.0.1-beta.2",
        "1.0.1-beta.11", "1.0.1-rc.1", "1.0.1",   "1.2",         "1.10.0",        "2.0.0+build"};
    for (std::size_t left = 0; left < kInOrder.size(); ++left) {
        for (std::size_t right = 0; right < kInOrder.size(); ++right) {
            INFO(kInOrder.at(left) << " and " << kInOrder.at(right));
            auto const one = release::parseVersion(kInOrder.at(left));
            auto const other = release::parseVersion(kInOrder.at(right));
            REQUIRE(one);
            REQUIRE(other);
            CHECK(release::compareVersions(*one, *other) == (left <=> right));
        }
    }
    CHECK(release::parseVersion("1.2") == release::parseVersion("1.2.0+a"));
    for (char const* const text :
         {"", ".", "1.", ".1", "1..2", "1.2.3.4", "v1", "1.x", "-1", "1-", "+1", "1 ", "99999999999999999999"}) {
        INFO(text);
        CHECK_FALSE(release::parseVersion(text));
    }
}

TEST_CASE("release: each rule accepts what it says and refuses the rest", "[release]") {
    CHECK(judged(Policy::any(), "2.0", "1.0") == kAccepted);
    CHECK(judged(Policy::exact(), "2.0", "2.0") == kAccepted);
    CHECK(judged(Policy::exact(), "2.0", "2.0.0") == release::kClientVersion);
    CHECK(judged(Policy::sameMinor(), "2.1.4", "2.1.9-rc.1") == kAccepted);
    CHECK(judged(Policy::sameMinor(), "2.1.4", "2.2.4") == release::kClientVersion);
    CHECK(judged(Policy::sameMinor(), "2.1.4", "3.1.4") == release::kClientVersion);
    CHECK(judged(Policy::sameMinor(), "2.1.4", "nightly") == release::kClientVersion);
    CHECK(judged(Policy::atLeast("1.4"), "2.0", "1.4.0") == kAccepted);
    CHECK(judged(Policy::atLeast("1.4"), "2.0", "9") == kAccepted);
    CHECK(judged(Policy::atLeast("1.4"), "2.0", "1.4-rc.1") == release::kClientVersion);
    CHECK(judged(Policy::atLeast("1.4"), "2.0", "nightly") == release::kClientVersion);
    CHECK_THROWS_AS(Policy::atLeast("soon"), std::invalid_argument);
    CHECK_THROWS_AS(Policy::custom(nullptr), std::invalid_argument);
}

TEST_CASE("release: a client the server refuses is told at connect, with the versions as arguments", "[release]") {
    auto const refused = connectReleases(lims("4.1.0"), lims("5.0.0", Policy::atLeast("4.2")));
    REQUIRE(refused);
    CHECK(refused->code() == release::kClientVersion);
    CHECK(argOf(*refused, "client") == "4.1.0");
    CHECK(argOf(*refused, "server") == "5.0.0");
    CHECK(argOf(*refused, "required") == "4.2");
    CHECK(argOf(*refused, "rule") == "minimum");
    CHECK(std::string_view{refused->what()} == "this client is release 4.1.0, and the oldest supported is 4.2");
    CHECK_FALSE(connectReleases(lims("4.2.0"), lims("5.0.0", Policy::atLeast("4.2"))));
}

TEST_CASE("release: a client judges its server by the mirror rule", "[release]") {
    auto const refused = connectReleases(lims("5.0.0", Policy::atLeast("5.0")), lims("4.9.0"));
    REQUIRE(refused);
    CHECK(refused->code() == release::kServerVersion);
    CHECK(argOf(*refused, "client") == "5.0.0");
    CHECK(argOf(*refused, "server") == "4.9.0");
    CHECK_FALSE(connectReleases(lims("5.0.0", Policy::atLeast("5.0")), lims("5.0.1")));
    // The server that states nothing, one built before the statement was, is refused too.
    CHECK(codeOf(connectReleases(lims("5.0.0", Policy::exact()), std::nullopt)) == release::kUnstated);
}

TEST_CASE("release: another application is refused under every rule but `any`", "[release]") {
    Agreement billing = lims("5.0.0");
    billing.own.application = "billing";
    auto const refused = connectReleases(billing, lims("5.0.0", Policy::exact()));
    REQUIRE(refused);
    CHECK(refused->code() == release::kApplication);
    CHECK(argOf(*refused, "client") == "billing");
    CHECK(argOf(*refused, "server") == "lims");
    CHECK_FALSE(connectReleases(billing, lims("5.0.0")));
}

TEST_CASE("release: a client that states nothing is refused unless the policy accepts it", "[release]") {
    CHECK(codeOf(connectReleases(std::nullopt, lims("5.0.0", Policy::exact()))) == release::kUnstated);
    CHECK_FALSE(connectReleases(std::nullopt, lims("5.0.0", Policy::exact().acceptUnstated())));
    // Accepting an unstated release accepts no wrong one.
    CHECK(codeOf(connectReleases(lims("4"), lims("5.0.0", Policy::exact().acceptUnstated()))) ==
          release::kClientVersion);
    CHECK_FALSE(connectReleases(std::nullopt, std::nullopt));
}

TEST_CASE("release: the application's own rule sees what the client states and whose screens it shows", "[release]") {
    std::vector<release::Peer> asked;
    Policy const looser = Policy::custom([&](release::Peer const& peer, release::Release const& own) {
        asked.push_back(peer);
        CHECK(own.version == "5.0.0");
        return peer.serverScreens ? std::nullopt : std::optional{ActionRefusal{"lims.update", {}, "update"}};
    });
    Agreement client = lims("4.0.0");
    CHECK(codeOf(connectReleases(client, lims("5.0.0", looser))) == "lims.update");
    client.serverScreens = true;
    CHECK_FALSE(connectReleases(client, lims("5.0.0", looser)));
    REQUIRE(asked.size() == 2);
    CHECK(asked.at(0).side == release::Side::Client);
    CHECK(asked.at(0).release == client.own);
    SECTION("one that throws refuses") {
        Policy const broken = Policy::custom(
            [](release::Peer const&, release::Release const&) -> std::optional<ActionRefusal> { throw 1; });
        CHECK(codeOf(connectReleases(client, lims("5.0.0", broken))) == release::kUnchecked);
        Agreement judging = client;
        judging.accepts = broken;
        CHECK(codeOf(connectReleases(judging, lims("5.0.0"))) == release::kUnchecked);
    }
}

TEST_CASE("release: a refused client gets the refusal for everything it sends, and for nothing once accepted",
          "[release][remote]") {
    morph::exec::ThreadPoolExecutor worker{1};
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::backend::ServerConfig config;
    config.release = lims("5.0.0", Policy::sameMinor());
    auto const server =
        std::make_shared<morph::backend::RemoteServer>(worker, std::move(config), dispatcher, registry);
    auto const cid = server->openConnection();
    auto const other = server->openConnection();
    auto const send = [&](wire::Envelope env, morph::backend::ConnectionId on) {
        env.callId = 7;
        return wire::decode(server->handleInline(wire::encode(env), on));
    };
    Agreement const old = lims("4.0.0");
    Agreement const current = lims("5.0.3");
    wire::Envelope const refused = send(wire::makeHello(wire::kProtocolVersion, {}, &old), cid);
    REQUIRE(refused.refusal);
    CHECK(refused.refusal->code == release::kClientVersion);
    for (wire::Envelope const& request : {wire::makeRegister("M", ""), wire::makeInstances("M"), wire::makeCancel(1),
                                          wire::makeDeregister(1), wire::makeSchemas("M")}) {
        INFO(request.kind);
        wire::Envelope const reply = send(request, cid);
        CHECK(reply.kind == "err");
        CHECK(reply.callId == 7);
        REQUIRE(reply.refusal);
        CHECK(reply.refusal->code == release::kClientVersion);
        // Another connection is not touched by it.
        CHECK_FALSE(send(request, other).refusal);
    }
    wire::Envelope const accepted = send(wire::makeHello(wire::kProtocolVersion, {}, &current), cid);
    CHECK(accepted.kind == "ok");
    CHECK(wire::helloRelease(accepted) == release::Release{.application = "lims", .version = "5.0.0"});
    CHECK_FALSE(send(wire::makeCancel(1), cid).refusal);
    CHECK(send(wire::makeCancel(1), cid).kind == "ok");
}

// ── The client's side of a connection ─────────────────────────────────────────

namespace {

using morph::backend::detail::ProtocolClient;
using ModelId = morph::exec::detail::ModelId;

template <class T>
using StateOf = std::shared_ptr<morph::async::detail::CompletionState<T>>;

struct Wire final : morph::backend::detail::ITransport {
    void open() override {}
    bool send(std::string frame, morph::backend::detail::FrameKind /*kind*/) override {
        sent.push_back(wire::decode(frame));
        return true;
    }
    void armReconnect(std::chrono::milliseconds /*delay*/) override {}
    void wake() noexcept override {}
    void noteOwner(char const* /*site*/) const noexcept override {}
    std::vector<wire::Envelope> sent;
};

struct Client {
    explicit Client(std::optional<Agreement> release) {
        morph::backend::detail::ProtocolClientConfig config;
        config.logName = "test";
        config.release = std::move(release);
        client = std::make_shared<ProtocolClient>(transport, config);
        client->start();
    }

    [[nodiscard]] StateOf<ModelId> bind(std::string primary = {}) const {
        auto state = std::make_shared<morph::async::detail::CompletionState<ModelId>>();
        client->bind(
            {.typeId = "M", .factory = nullptr, .contextKey = {}, .primary = std::move(primary), .current = {}},
            state);
        return state;
    }

    // Answers the last hello as a server of @p version, or as one that states none.
    void answer(std::optional<std::string> const& version) {
        for (wire::Envelope const& env : transport.sent | std::views::reverse) {
            if (env.kind == "hello") {
                client->onMessage(wire::encode(wire::makeOk(
                    env.callId,
                    version ? R"({"min":1,"max":1,"release":{"application":"lims","version":")" + *version + R"("}})"
                            : R"({"min":1,"max":1})")));
                return;
            }
        }
        FAIL("no hello was sent");
    }

    [[nodiscard]] std::size_t count(std::string_view kind) const {
        std::size_t found = 0;
        for (wire::Envelope const& env : transport.sent) {
            found += env.kind == kind ? 1U : 0U;
        }
        return found;
    }

    Wire transport;
    std::shared_ptr<ProtocolClient> client;
};

std::string failureCode(std::exception_ptr const& error) {
    if (!error) {
        return "none";
    }
    try {
        std::rethrow_exception(error);
    } catch (ActionRefusal const& refusal) {
        return refusal.code();
    } catch (std::exception const& other) {
        return other.what();
    }
}

}  // namespace

TEST_CASE("release: a client sends no call before it knows the server is one it accepts",
          "[release][protocol_client]") {
    Client rig{lims("5.0", Policy::sameMinor())};
    auto const early = rig.bind();
    rig.client->onOpened();
    auto const shared = rig.bind("key");
    REQUIRE(rig.transport.sent.size() == 1);
    CHECK(wire::helloClient(rig.transport.sent.front()).release == release::Release{"lims", "5.0"});
    SECTION("accepted: what waited goes out, in order") {
        rig.answer("5.0.9");
        REQUIRE(rig.count("register") == 2);
        CHECK(rig.transport.sent.at(1).primary.empty());
        CHECK(rig.transport.sent.at(2).primary == "key");
        static_cast<void>(rig.bind());
        CHECK(rig.count("register") == 3);
    }
    SECTION("refused: every call fails with the refusal, and the next connection is judged anew") {
        rig.answer("4.9");
        CHECK(rig.count("register") == 0);
        CHECK(failureCode(early->error) == release::kServerVersion);
        CHECK(failureCode(shared->error) == release::kServerVersion);
        CHECK(failureCode(rig.bind()->error) == release::kServerVersion);
        auto const execute = std::make_shared<morph::async::detail::CompletionState<std::shared_ptr<void>>>();
        rig.client->execute({}, execute, nullptr, nullptr);
        CHECK(failureCode(execute->error) == release::kServerVersion);
        CHECK(rig.transport.sent.size() == 1);
        rig.client->onClosed();
        rig.client->onReconnectDue();
        auto const again = rig.bind();
        rig.client->onOpened();
        CHECK(rig.count("register") == 0);
        rig.answer("5.0.1");
        CHECK(rig.count("register") == 1);
        CHECK(again->error == nullptr);
    }
    SECTION("a connection that drops before the answer settles what waited, unsent") {
        rig.client->onClosed();
        CHECK(failureCode(early->error) == morph::backend::DisconnectedError{}.what());
        CHECK(failureCode(shared->error) == morph::backend::DisconnectedError{}.what());
    }
    SECTION("a server that does not know hello states nothing") {
        rig.client->onMessage(
            wire::encode(wire::makeErr("unknown envelope kind: hello", rig.transport.sent.front().callId)));
        CHECK(failureCode(early->error) == release::kUnstated);
    }
}

TEST_CASE("release: a server's refusal reaches every call of the client's connection", "[release][protocol_client]") {
    // A client that states nothing: it holds nothing back, and hears the refusal all the same.
    Client rig{std::nullopt};
    rig.client->onOpened();
    auto const sent = rig.bind();
    REQUIRE(rig.count("register") == 1);
    ActionRefusal const refusal{std::string{release::kUnstated}, {}, "old"};
    rig.client->onMessage(wire::encode(wire::makeRefusalErr(refusal, rig.transport.sent.front().callId)));
    CHECK(failureCode(sent->error) == release::kUnstated);
    CHECK(failureCode(rig.bind()->error) == release::kUnstated);
}
