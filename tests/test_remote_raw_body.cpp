// SPDX-License-Identifier: Apache-2.0
//
// The server side of the raw body form: RemoteServer offers `rawBody` in its
// `hello` reply, keeps the form per connection, writes an execute's reply in
// the form its connection had when the call was admitted, and ends the form
// with the connection. See "Raw JSON bodies" in docs/spec/core/wire.md.
//
// And of binary frames: the server lists `binaryFrames` and tells a
// connection's writer, after each hello, whether its peer reads them. See
// "Binary frames" in the same file.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/core/executor.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_support.hpp"

using morph::testing::WaitReply;

// A named namespace, not an anonymous one: ActionDispatcher::registerAction
// files each action's schema, and glaze's reflection cannot name a type with
// internal linkage under MSVC (C7631).
namespace remote_raw_body_test {

/// Echoes its body back as its result, so a test chooses the reply's body.
struct Echo {
    std::string text;
};

/// Held by an execute whose body is `kHeld` until the test releases it.
inline std::binary_semaphore& gate() {
    static std::binary_semaphore instance{0};
    return instance;
}

inline constexpr std::string_view kHeld = R"({"held":true})";

struct EchoModel {
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    std::string execute(const Echo& action) {
        if (action.text == kHeld) {
            gate().acquire();
        }
        return action.text;
    }
};

}  // namespace remote_raw_body_test

using remote_raw_body_test::Echo;
using remote_raw_body_test::EchoModel;
using remote_raw_body_test::kHeld;

template <>
struct morph::model::ModelTraits<EchoModel> {
    static constexpr std::string_view typeId() { return "RB_Echo"; }
};
template <>
struct morph::model::ActionTraits<Echo> {
    using Result = std::string;
    static constexpr std::string_view typeId() { return "RB_EchoAction"; }
    static std::string toJson(const Echo& action) { return action.text; }
    static Echo fromJson(std::string_view json) { return Echo{.text = std::string{json}}; }
    static std::string resultToJson(const std::string& result) { return result; }
    static std::string resultFromJson(std::string_view json) { return std::string{json}; }
};

namespace {

using morph::backend::ConnectionId;

morph::wire::Envelope rawHello() {
    return morph::wire::makeHello(morph::wire::kProtocolVersion, {std::string{morph::wire::kCapabilityRawBody}});
}

struct Rig {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
    morph::exec::ThreadPoolExecutor pool{2};
    std::shared_ptr<morph::backend::RemoteServer> server;

    explicit Rig(bool rawBody = true, bool binaryFrames = true) {
        registry.registerModel<EchoModel>("RB_Echo");
        dispatcher.registerAction<EchoModel, Echo>("RB_Echo", "RB_EchoAction");
        morph::backend::ServerConfig config;
        config.rawBody = rawBody;
        config.binaryFrames = binaryFrames;
        server = std::make_shared<morph::backend::RemoteServer>(pool, std::move(config), dispatcher, registry);
    }

    /// Sends @p env on @p cid and returns the reply's text as it was written.
    [[nodiscard]] std::string ask(const morph::wire::Envelope& env, ConnectionId cid) const {
        auto reply = std::make_shared<WaitReply>();
        server->handle(morph::wire::encode(env), [reply](std::string const& msg) { (*reply)(msg); }, cid);
        REQUIRE(reply->await());
        return reply->raw;
    }

    [[nodiscard]] std::uint64_t registerOn(ConnectionId cid) const {
        auto const reply = morph::wire::decode(ask(morph::wire::makeRegister("RB_Echo"), cid));
        REQUIRE(reply.kind == "ok");
        return reply.modelId;
    }

    [[nodiscard]] static morph::wire::Envelope echo(std::uint64_t modelId, std::string body) {
        morph::wire::Envelope env;
        env.kind = "execute";
        env.callId = 5;
        env.modelId = modelId;
        env.modelType = "RB_Echo";
        env.actionType = "RB_EchoAction";
        env.body = std::move(body);
        return env;
    }
};

constexpr std::string_view kRows = R"({"rows":[1,2]})";
constexpr std::string_view kRawRows = R"("body":{"rows":[1,2]})";
constexpr std::string_view kEscapedRows = R"("body":"{\"rows\":[1,2]}")";

}  // namespace

TEST_CASE("RemoteServer raw body: the hello reply lists rawBody unless ServerConfig::rawBody is off",
          "[remote][protocol][raw-body]") {
    for (bool const offered : {true, false}) {
        INFO("ServerConfig::rawBody: " << offered);
        Rig const rig{offered};
        auto const cid = rig.server->openConnection();
        auto const reply = morph::wire::decode(rig.ask(rawHello(), cid));
        REQUIRE(reply.kind == "ok");
        CHECK(morph::wire::helloAdvertises(reply, morph::wire::kCapabilityRawBody) == offered);
        CHECK(morph::wire::helloAdvertises(reply, morph::wire::kCapabilityCancel));
    }
}

TEST_CASE("RemoteServer raw body: a connection whose hello offered rawBody gets its execute replies raw",
          "[remote][protocol][raw-body]") {
    Rig const rig;
    auto const cid = rig.server->openConnection();
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), cid)).kind == "ok");
    auto const mid = rig.registerOn(cid);

    std::string const text = rig.ask(Rig::echo(mid, std::string{kRows}), cid);
    CHECK(text.contains(kRawRows));
    CHECK(morph::wire::decode(text).body == kRows);
}

TEST_CASE("RemoteServer raw body: a connection that did not offer rawBody keeps the escaped form",
          "[remote][protocol][raw-body]") {
    Rig const rig;
    auto const cid = rig.server->openConnection();
    REQUIRE(morph::wire::decode(rig.ask(morph::wire::makeHello(), cid)).kind == "ok");
    auto const mid = rig.registerOn(cid);
    CHECK(rig.ask(Rig::echo(mid, std::string{kRows}), cid).contains(kEscapedRows));

    // Nor does a connection that never sent hello.
    auto const silent = rig.server->openConnection();
    auto const other = rig.registerOn(silent);
    CHECK(rig.ask(Rig::echo(other, std::string{kRows}), silent).contains(kEscapedRows));
}

TEST_CASE("RemoteServer raw body: with ServerConfig::rawBody off, an offering connection stays escaped",
          "[remote][protocol][raw-body]") {
    Rig const rig{false};
    auto const cid = rig.server->openConnection();
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), cid)).kind == "ok");
    auto const mid = rig.registerOn(cid);
    CHECK(rig.ask(Rig::echo(mid, std::string{kRows}), cid).contains(kEscapedRows));
}

TEST_CASE("RemoteServer raw body: an unscoped message keeps no form", "[remote][protocol][raw-body]") {
    Rig const rig;
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), 0)).kind == "ok");
    auto const mid = rig.registerOn(0);
    CHECK(rig.ask(Rig::echo(mid, std::string{kRows}), 0).contains(kEscapedRows));
}

TEST_CASE("RemoteServer raw body: a string body and a body that is not one value arrive escaped on a raw connection",
          "[remote][protocol][raw-body]") {
    Rig const rig;
    auto const cid = rig.server->openConnection();
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), cid)).kind == "ok");
    auto const mid = rig.registerOn(cid);

    std::string const stringReply = rig.ask(Rig::echo(mid, R"("abc")"), cid);
    CHECK(stringReply.contains(R"("body":"\"abc\"")"));
    CHECK(morph::wire::decode(stringReply).body == R"("abc")");

    std::string const injected = R"(1,"kind":"err","callId":9)";
    auto const reply = morph::wire::decode(rig.ask(Rig::echo(mid, injected), cid));
    CHECK(reply.kind == "ok");
    CHECK(reply.callId == 5);
    CHECK(reply.body == injected);
}

TEST_CASE("RemoteServer raw body: the form ends with the connection, and a new one starts escaped until its hello",
          "[remote][protocol][raw-body]") {
    Rig const rig;
    auto const first = rig.server->openConnection();
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), first)).kind == "ok");
    rig.server->closeConnection(first);

    auto const second = rig.server->openConnection();
    auto const mid = rig.registerOn(second);
    CHECK(rig.ask(Rig::echo(mid, std::string{kRows}), second).contains(kEscapedRows));
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), second)).kind == "ok");
    CHECK(rig.ask(Rig::echo(mid, std::string{kRows}), second).contains(kRawRows));

    // A later hello without the offer settles the escaped form again.
    REQUIRE(morph::wire::decode(rig.ask(morph::wire::makeHello(), second)).kind == "ok");
    CHECK(rig.ask(Rig::echo(mid, std::string{kRows}), second).contains(kEscapedRows));
}

TEST_CASE("RemoteServer raw body: a call admitted before the hello replies in the form it was admitted under",
          "[remote][protocol][raw-body]") {
    Rig const rig;
    auto const cid = rig.server->openConnection();
    auto const mid = rig.registerOn(cid);

    // Admitted escaped, then held in its handler while the hello settles the
    // raw form on the same connection.
    auto held = std::make_shared<WaitReply>();
    rig.server->handle(
        morph::wire::encode(Rig::echo(mid, std::string{kHeld})), [held](std::string const& msg) { (*held)(msg); },
        cid);
    REQUIRE(morph::wire::decode(rig.ask(rawHello(), cid)).kind == "ok");
    remote_raw_body_test::gate().release();
    REQUIRE(held->await());
    CHECK(held->raw.contains(R"("body":"{\"held\":true}")"));
    CHECK(held->env.body == kHeld);
}

// ── Binary frames ────────────────────────────────────────────────────────────

namespace {

morph::wire::Envelope binaryHello() {
    return morph::wire::makeHello(morph::wire::kProtocolVersion, {std::string{morph::wire::kCapabilityBinaryFrames}});
}

/// What a connection's writer was told through `binaryFrames`, in order.
struct FramesTold {
    std::mutex mutex;
    std::vector<bool> told;

    [[nodiscard]] std::size_t count() {
        std::scoped_lock const lock{mutex};
        return told.size();
    }
    [[nodiscard]] bool at(std::size_t index) {
        std::scoped_lock const lock{mutex};
        return told.at(index);
    }
};

/// Gives @p cid a writer that records each `binaryFrames` call into @p frames,
/// and waits until the server has taken it.
void recordFrames(Rig const& rig, ConnectionId cid, std::shared_ptr<FramesTold> const& frames) {
    rig.server->setConnectionWriter(
        cid, morph::backend::ConnectionWriter{.write = [](const std::string&) {},
                                              .backlog = [] { return std::size_t{0}; },
                                              .binaryFrames =
                                                  [frames](bool binary) {
                                                      std::scoped_lock const lock{frames->mutex};
                                                      frames->told.push_back(binary);
                                                  }});
    // A message after the writer: the strand runs both in order, so once it is
    // answered the writer is in place.
    REQUIRE(morph::wire::decode(rig.ask(morph::wire::makeRegister("RB_Echo"), cid)).kind == "ok");
}

}  // namespace

TEST_CASE("RemoteServer binary frames: the hello reply lists binaryFrames unless ServerConfig::binaryFrames is off",
          "[remote][protocol][binary-frames]") {
    for (bool const offered : {true, false}) {
        INFO("ServerConfig::binaryFrames: " << offered);
        Rig const rig{true, offered};
        auto const cid = rig.server->openConnection();
        auto const reply = morph::wire::decode(rig.ask(binaryHello(), cid));
        REQUIRE(reply.kind == "ok");
        CHECK(morph::wire::helloAdvertises(reply, morph::wire::kCapabilityBinaryFrames) == offered);
    }
}

TEST_CASE("RemoteServer binary frames: the writer is told after each hello, binary only when both sides named it",
          "[remote][protocol][binary-frames]") {
    SECTION("the server lists it") {
        Rig const rig;
        auto const cid = rig.server->openConnection();
        auto const frames = std::make_shared<FramesTold>();
        recordFrames(rig, cid, frames);

        REQUIRE(morph::wire::decode(rig.ask(binaryHello(), cid)).kind == "ok");
        REQUIRE(morph::testing::waitUntil([&] { return frames->count() == 1U; }));
        CHECK(frames->at(0));

        // A later hello without the offer settles text frames again.
        REQUIRE(morph::wire::decode(rig.ask(morph::wire::makeHello(), cid)).kind == "ok");
        REQUIRE(morph::testing::waitUntil([&] { return frames->count() == 2U; }));
        CHECK_FALSE(frames->at(1));
    }
    SECTION("ServerConfig::binaryFrames is off, though the hello offers it") {
        Rig const rig{true, false};
        auto const cid = rig.server->openConnection();
        auto const frames = std::make_shared<FramesTold>();
        recordFrames(rig, cid, frames);
        REQUIRE(morph::wire::decode(rig.ask(binaryHello(), cid)).kind == "ok");
        REQUIRE(morph::testing::waitUntil([&] { return frames->count() == 1U; }));
        CHECK_FALSE(frames->at(0));
    }
}

TEST_CASE("RemoteServer binary frames: a writer whose binaryFrames throws leaves the connection answering",
          "[remote][protocol][binary-frames]") {
    Rig const rig;
    auto const cid = rig.server->openConnection();
    auto const calls = std::make_shared<std::atomic<int>>(0);
    rig.server->setConnectionWriter(
        cid, morph::backend::ConnectionWriter{.write = [](const std::string&) {},
                                              .backlog = [] { return std::size_t{0}; },
                                              .binaryFrames =
                                                  [calls](bool) {
                                                      calls->fetch_add(1);
                                                      throw std::runtime_error{"transport refused"};
                                                  }});
    auto const mid = rig.registerOn(cid);
    REQUIRE(morph::wire::decode(rig.ask(binaryHello(), cid)).kind == "ok");
    REQUIRE(morph::testing::waitUntil([&] { return calls->load() == 1; }));
    auto const reply = morph::wire::decode(rig.ask(Rig::echo(mid, std::string{kRows}), cid));
    CHECK(reply.kind == "ok");
    CHECK(reply.body == kRows);
}
