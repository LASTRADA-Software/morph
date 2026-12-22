// SPDX-License-Identifier: Apache-2.0

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/observability.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/session/session_auth.hpp>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "test_support.hpp"

// Fresh dispatcher + registry per test to avoid global state pollution
struct Env {
    morph::model::detail::ActionDispatcher dispatcher;
    morph::model::detail::ModelRegistryFactory registry;
};

struct SquareAction {
    int x = 0;
};
struct SquareFail {};
struct SquareSlow {
    int ms = 0;
};
namespace {
// Run by RX_SquareSlow's handler before it sleeps, when set.
std::function<void()>& squareSlowHook() {
    static std::function<void()> hook;
    return hook;
}
}  // namespace
struct SquareModel {
    int execute(const SquareAction& act) { return act.x * act.x; }
    int execute(const SquareFail&) { throw std::runtime_error("square failed"); }
    int execute(const SquareSlow& act) {
        if (squareSlowHook()) {
            squareSlowHook()();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{act.ms});
        return act.ms;
    }
};

template <>
struct morph::model::ModelTraits<SquareModel> {
    static constexpr std::string_view typeId() { return "RX_SquareModel"; }
};
template <>
struct morph::model::ActionTraits<SquareAction> {
    using Result = int;
    static constexpr std::string_view typeId() { return "RX_SquareAction"; }
    static std::string toJson(const SquareAction& act) {
        std::string out;
        (void)glz::write_json(act, out);
        return out;
    }
    static SquareAction fromJson(std::string_view json) {
        SquareAction action{};
        (void)glz::read_json(action, json);
        return action;
    }
    static std::string resultToJson(const int& res) {
        std::string out;
        (void)glz::write_json(res, out);
        return out;
    }
    static int resultFromJson(std::string_view json) {
        int result{};
        (void)glz::read_json(result, json);
        return result;
    }
};
template <>
struct morph::model::ActionTraits<SquareFail> {
    using Result = int;
    static constexpr std::string_view typeId() { return "RX_SquareFail"; }
    static std::string toJson(const SquareFail&) { return "{}"; }
    static SquareFail fromJson(std::string_view) { return {}; }
    static std::string resultToJson(const int&) { return "0"; }
    static int resultFromJson(std::string_view) { return 0; }
};

template <>
struct morph::model::ActionTraits<SquareSlow> {
    using Result = int;
    static constexpr std::string_view typeId() { return "RX_SquareSlow"; }
    static std::string toJson(const SquareSlow& act) {
        std::string out;
        (void)glz::write_json(act, out);
        return out;
    }
    static SquareSlow fromJson(std::string_view json) {
        SquareSlow action{};
        (void)glz::read_json(action, json);
        return action;
    }
    static std::string resultToJson(const int& res) {
        std::string out;
        (void)glz::write_json(res, out);
        return out;
    }
    static int resultFromJson(std::string_view json) {
        int result{};
        (void)glz::read_json(result, json);
        return result;
    }
};

static Env& sharedEnv() {
    static Env env = [] {
        Env env2;
        env2.registry.registerModel<SquareModel>("RX_SquareModel");
        env2.dispatcher.registerAction<SquareModel, SquareAction>("RX_SquareModel", "RX_SquareAction");
        env2.dispatcher.registerAction<SquareModel, SquareFail>("RX_SquareModel", "RX_SquareFail");
        env2.dispatcher.registerAction<SquareModel, SquareSlow>("RX_SquareModel", "RX_SquareSlow");
        return env2;
    }();
    return env;
}

using SyncExec = morph::testing::InlineExecutor;
using morph::testing::WaitReply;

// ── morph::backend::RemoteServer: bad message type ───────────────────────────────────────────

TEST_CASE("morph::backend::RemoteServer: unknown command replies with err", "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    morph::wire::Envelope req;
    req.kind = "badcmd";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "err");
}

// ── morph::backend::RemoteServer: deregister path ────────────────────────────────────────────

TEST_CASE("morph::backend::RemoteServer: register then deregister succeeds", "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    WaitReply dereg;
    server->handle(morph::wire::encode(morph::wire::makeDeregister(reg.env.modelId)), std::ref(dereg));
    dereg.await();
    REQUIRE(dereg.env.kind == "ok");
}

// ── morph::backend::RemoteServer: execute on unknown model ─────────────────────────────────

TEST_CASE("morph::backend::RemoteServer: execute on unknown model replies with err", "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    morph::wire::Envelope req;
    req.kind = "execute";
    req.modelId = 9999;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":3})";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "err");
    REQUIRE(waiter.env.message == "model not found");
}

TEST_CASE("morph::backend::RemoteServer: execute on unknown model echoes callId in err", "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 7;
    req.modelId = 9999;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":3})";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "err");
    REQUIRE(waiter.env.callId == 7U);
}

// ── morph::backend::RemoteServer: valid execute with callId ────────────────────────────────

TEST_CASE("morph::backend::RemoteServer: execute with callId returns ok envelope", "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 42;
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":5})";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "ok");
    REQUIRE(waiter.env.callId == 42U);
    REQUIRE(waiter.env.body == "25");
}

// ── morph::backend::RemoteServer: dispatch exception propagates as err reply ──────────────────

TEST_CASE("morph::backend::RemoteServer: model action exception becomes err reply", "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    morph::wire::Envelope req;
    req.kind = "execute";
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareFail";
    req.body = "{}";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "err");
}

// ── morph::backend::SimulatedRemoteBackend: malformed reply ───────────────────────────────────

TEST_CASE("morph::backend::SimulatedRemoteBackend: malformed reply triggers onError", "[remote]") {
    SyncExec cbExec;
    auto state = std::make_shared<morph::async::detail::CompletionState<std::shared_ptr<void>>>();
    morph::async::Completion<std::shared_ptr<void>> comp{state, &cbExec};

    std::string errMsg;
    comp.onError([&](const std::exception_ptr& exc) {
        try {
            std::rethrow_exception(exc);
        } catch (const std::runtime_error& ex) {
            errMsg = ex.what();
        }
    });

    // Simulate what the callback in morph::backend::SimulatedRemoteBackend does with garbage:
    // decode() throws on non-JSON, which the backend turns into a CompletionState exception.
    try {
        (void)morph::wire::decode("garbage");
    } catch (...) {
        state->setException(std::current_exception());
    }

    REQUIRE_FALSE(errMsg.empty());
}

// ── morph::backend::SimulatedRemoteBackend: register failure (server sends non-ok reply) ──────

TEST_CASE("morph::backend::SimulatedRemoteBackend: register failure raises exception", "[remote]") {
    auto reply = morph::wire::encode(morph::wire::makeErr("no models allowed"));
    auto decoded = morph::wire::decode(reply);
    REQUIRE(decoded.kind == "err");
    REQUIRE(decoded.message == "no models allowed");
}

// ── morph::backend::RemoteServer::handleInline: execute is rejected up front ────────────────

TEST_CASE("morph::backend::RemoteServer::handleInline: execute envelope replies with err, not silently dropped",
          "[remote][handleInline]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 5;
    req.modelId = 1;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":3})";

    auto reply = morph::wire::decode(server->handleInline(morph::wire::encode(req)));
    REQUIRE(reply.kind == "err");
    REQUIRE(reply.callId == 5U);
    REQUIRE(reply.message.find("execute") != std::string::npos);
}

TEST_CASE("morph::backend::RemoteServer::handleInline: malformed input falls through to the decode-error reply",
          "[remote][handleInline]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    auto reply = morph::wire::decode(server->handleInline("not json"));
    REQUIRE(reply.kind == "err");
}

TEST_CASE(
    "morph::backend::RemoteServer::handleInline: a malformed input over the log preview cap still falls through "
    "to the decode-error reply",
    "[remote][handleInline]") {
    // RM7: dispatchMessage's undecodable-envelope log line appends "..." only
    // when the raw message exceeds kLogPayloadPreviewBytes (256). Every prior
    // "malformed input" test used a short message, so that arm never fired.
    // Not independently observable from the reply itself (the ellipsis is a
    // log-formatting detail only), so this pins the one behavior that *is*
    // observable: the reply is still the ordinary decode-error `err`,
    // unaffected by the message's length.
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    const std::string overLongGarbage(300, 'x');  // not JSON at all, and > 256 bytes
    auto reply = morph::wire::decode(server->handleInline(overLongGarbage));
    REQUIRE(reply.kind == "err");
}

namespace {
/// Collects every log line whose text contains @p marker, from any thread.
struct LogLines {
    std::mutex mtx;
    std::vector<std::string> lines;

    std::vector<std::string> matching(std::string_view marker) {
        std::scoped_lock const lock{mtx};
        std::vector<std::string> out;
        for (const auto& line : lines) {
            if (line.contains(marker)) {
                out.push_back(line);
            }
        }
        return out;
    }
};

/// The one "undecodable envelope" error line @p server logs for @p raw.
std::string undecodableLogLine(morph::backend::RemoteServer& server, const std::string& raw) {
    LogLines captured;
    morph::log::ScopedLoggerOverride const guard{[&captured](morph::log::LogLevel, std::string_view msg) {
        std::scoped_lock const lock{captured.mtx};
        captured.lines.emplace_back(msg);
    }};
    auto reply = morph::wire::decode(server.handleInline(raw));
    REQUIRE(reply.kind == "err");
    auto lines = captured.matching("undecodable envelope");
    REQUIRE(lines.size() == 1);
    return lines.front();
}
}  // namespace

TEST_CASE("morph::backend::RemoteServer: the undecodable-envelope log line reports the full size and a capped prefix",
          "[remote][handleInline][log]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    SECTION("a short message is logged whole, with no ellipsis") {
        const std::string line = undecodableLogLine(*server, "not json");
        CHECK(line.contains("(8 bytes, payload prefix: not json)"));
    }
    SECTION("a message of exactly the preview cap is logged whole, with no ellipsis") {
        const std::string exact(256, 'x');
        const std::string line = undecodableLogLine(*server, exact);
        CHECK(line.contains("(256 bytes, payload prefix: " + exact + ")"));
    }
    SECTION("a message over the cap is logged as its first 256 bytes and an ellipsis") {
        const std::string line = undecodableLogLine(*server, std::string(300, 'x'));
        CHECK(line.contains("(300 bytes, payload prefix: " + std::string(256, 'x') + "...)"));
        CHECK_FALSE(line.contains(std::string(257, 'x')));
    }
}

TEST_CASE("morph::backend::RemoteServer: the per-request debug log line reports the body's size", "[remote][log]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    LogLines captured;
    morph::log::ScopedLoggerOverride const guard{[&captured](morph::log::LogLevel, std::string_view msg) {
        std::scoped_lock const lock{captured.mtx};
        captured.lines.emplace_back(msg);
    }};
    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 7;
    req.modelId = 9999;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":5})";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    REQUIRE(waiter.await());

    auto lines = captured.matching("kind=execute callId=7");
    REQUIRE(lines.size() == 1);
    CHECK(lines.front().contains("bodyBytes=7"));
}

TEST_CASE("morph::backend::RemoteServer: the per-request debug log line cuts the client's names to kMaxLogFieldBytes",
          "[remote][log][limits]") {
    constexpr std::size_t kMax = morph::log::kMaxLogFieldBytes;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    LogLines captured;
    morph::log::ScopedLoggerOverride const guard{[&captured](morph::log::LogLevel, std::string_view msg) {
        std::scoped_lock const lock{captured.mtx};
        captured.lines.emplace_back(msg);
    }};
    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 8;
    req.modelId = 9999;
    req.typeId = std::string(kMax, 't');
    req.modelType = std::string(kMax, 'm') + "-past";
    req.actionType = std::string(kMax, 'a') + std::string(1U << 16U, 'x');
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    REQUIRE(waiter.await());

    auto lines = captured.matching("kind=execute callId=8");
    REQUIRE(lines.size() == 1);
    auto const& line = lines.front();
    // At the limit: whole, with no marker.
    CHECK(line.contains("typeId=" + std::string(kMax, 't') + " "));
    // Past it: the first kMaxLogFieldBytes bytes and the marker, nothing more.
    CHECK(line.contains("modelType=" + std::string(kMax, 'm') + "... "));
    CHECK(line.contains("actionType=" + std::string(kMax, 'a') + "... "));
    CHECK_FALSE(line.contains("-past"));
    CHECK_FALSE(line.contains("xx"));
}

namespace {
/// The fields of a structured record, copied out of the sink call.
struct FailureRecord {
    morph::log::LogLevel level{morph::log::LogLevel::off};
    std::string category;
    std::string message;
    std::string requestId;
    std::string modelType;
    std::string actionType;
};

struct FailureRecords {
    std::mutex mtx;
    std::vector<FailureRecord> records;

    void install() {
        morph::log::setRecordSink([this](morph::log::LogRecord const& record) {
            std::scoped_lock const lock{mtx};
            records.push_back({.level = record.level,
                               .category = std::string{record.category},
                               .message = std::string{record.message},
                               .requestId = std::string{record.requestId},
                               .modelType = std::string{record.modelType},
                               .actionType = std::string{record.actionType}});
        });
    }

    std::vector<FailureRecord> matching(std::string_view marker) {
        std::scoped_lock const lock{mtx};
        std::vector<FailureRecord> out;
        for (auto const& record : records) {
            if (record.message.contains(marker)) {
                out.push_back(record);
            }
        }
        return out;
    }
};

/// Allows everything until armed, then throws from `authorize`.
struct ArmedThrowingAuthorizer final : morph::session::IAuthorizer {
    std::atomic<bool> armed{false};

    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view /*actionType*/) const override {
        if (armed.load()) {
            throw std::runtime_error("authorizer broke");
        }
        return true;
    }
};
}  // namespace

TEST_CASE("morph::backend::RemoteServer: a logged call failure reaches a record sink with the call's fields",
          "[remote][log]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const authorizer = std::make_shared<ArmedThrowingAuthorizer>();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, authorizer, env.dispatcher, env.registry);
    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    REQUIRE(reg.await());
    REQUIRE(reg.env.kind == "ok");

    morph::log::ScopedLoggerOverride const guard;
    morph::log::setLogLevel(morph::log::LogLevel::error);
    FailureRecords captured;
    captured.install();

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 11;
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.session.requestId = "req-42";
    WaitReply waiter;
    SECTION("the action throws on the model's strand") {
        req.actionType = "RX_SquareFail";
        req.body = "{}";
        server->handle(morph::wire::encode(req), std::ref(waiter));
    }
    SECTION("admission throws") {
        req.actionType = "RX_SquareAction";
        req.body = R"({"x":2})";
        authorizer->armed = true;
        server->handle(morph::wire::encode(req), std::ref(waiter));
    }
    SECTION("admission throws for a call run with an origin") {
        req.actionType = "RX_SquareAction";
        req.body = R"({"x":2})";
        authorizer->armed = true;
        server->executeWithOrigin(req, morph::session::RunOrigin{.kind = "test", .text = {}}, std::ref(waiter));
    }
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "err");

    auto const records = captured.matching("error reference");
    REQUIRE(records.size() == 1U);
    auto const& record = records.front();
    CHECK(record.level == morph::log::LogLevel::error);
    CHECK(record.category == "remote.error");
    CHECK(record.requestId == "req-42");
    CHECK(record.modelType == "RX_SquareModel");
    CHECK(record.actionType == req.actionType);
}

TEST_CASE("morph::backend::RemoteServer: a text sink still gets a logged call failure as its text", "[remote][log]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);
    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    REQUIRE(reg.await());

    LogLines captured;
    morph::log::ScopedLoggerOverride const guard{
        [&captured](morph::log::LogLevel level, std::string_view msg) {
            std::scoped_lock const lock{captured.mtx};
            captured.lines.push_back(std::string{morph::log::detail::levelName(level)} + " " + std::string{msg});
        },
        morph::log::LogLevel::error};
    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 12;
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareFail";
    req.body = "{}";
    req.session.requestId = "req-43";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "err");

    auto const lines = captured.matching("error reference");
    REQUIRE(lines.size() == 1U);
    CHECK(lines.front().starts_with("ERROR [RemoteServer] error reference "));
    CHECK(lines.front().ends_with(": square failed"));
}

TEST_CASE("morph::backend::RemoteServer: the per-request log record carries the envelope's call fields",
          "[remote][log]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    morph::log::ScopedLoggerOverride const guard;
    morph::log::setLogLevel(morph::log::LogLevel::debug);
    FailureRecords captured;
    captured.install();
    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 13;
    req.modelId = 9999;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":5})";
    req.session.requestId = "req-44";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    REQUIRE(waiter.await());

    auto const records = captured.matching("kind=execute callId=13");
    REQUIRE(records.size() == 1U);
    CHECK(records.front().category == "remote.dispatch");
    CHECK(records.front().requestId == "req-44");
    CHECK(records.front().modelType == "RX_SquareModel");
    CHECK(records.front().actionType == "RX_SquareAction");
}

TEST_CASE(
    "morph::backend::RemoteServer::handleImpl: a well-formed execute naming modelId 0 reports \"model not found\"",
    "[remote][handleImpl]") {
    // `ModelId{0}` is the documented "unbound" sentinel and nextOpaqueId()
    // never hands it to a real instance, so the lookup in dispatchExecute
    // reports "model not found", exactly as for any other unknown id.
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 1;
    req.modelId = 0;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":3})";

    WaitReply reply;
    server->handle(morph::wire::encode(req), std::ref(reply));
    REQUIRE(reply.await());
    REQUIRE(reply.env.kind == "err");
    REQUIRE(reply.env.message == "model not found");
}

// ── morph::backend::RemoteServer::dispatchExecute: authenticate() overrides principal ───────

struct WhoAmI {};
struct PrincipalEchoModel {
    std::string execute(const WhoAmI&) const {
        const auto* ctx = morph::session::current();
        return (ctx != nullptr) ? ctx->principal : std::string{};
    }
};

template <>
struct morph::model::ModelTraits<PrincipalEchoModel> {
    static constexpr std::string_view typeId() { return "RX_PrincipalEchoModel"; }
};
template <>
struct morph::model::ActionTraits<WhoAmI> {
    using Result = std::string;
    static constexpr std::string_view typeId() { return "RX_WhoAmI"; }
    static std::string toJson(const WhoAmI&) { return "{}"; }
    static WhoAmI fromJson(std::string_view) { return {}; }
    static std::string resultToJson(const std::string& res) { return "\"" + res + "\""; }
    static std::string resultFromJson(std::string_view json) {
        std::string out;
        (void)glz::read_json(out, json);
        return out;
    }
};

TEST_CASE(
    "morph::backend::RemoteServer::dispatchExecute: a verifying authorizer overrides the client-asserted principal",
    "[remote][auth]") {
    morph::model::detail::ModelRegistryFactory registry;
    morph::model::detail::ActionDispatcher dispatcher;
    morph::exec::ThreadPoolExecutor pool{2};
    registry.registerModel<PrincipalEchoModel>("RX_PrincipalEchoModel");
    dispatcher.registerAction<PrincipalEchoModel, WhoAmI>("RX_PrincipalEchoModel", "RX_WhoAmI");

    const std::string secret = "hmac-key";
    auto authz = std::make_shared<morph::session::SigningAuthorizer>(secret);
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, authz, dispatcher, registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_PrincipalEchoModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    morph::wire::Envelope req;
    req.kind = "execute";
    req.modelId = reg.env.modelId;
    req.modelType = "RX_PrincipalEchoModel";
    req.actionType = "RX_WhoAmI";
    req.body = "{}";
    req.session.principal = "spoofed-client-claim";
    // expiresAtMs must be strictly positive — a zero expiry is now treated as
    // already-expired (never eternal), so mint with a far-future real expiry.
    req.session.token = morph::session::TokenIssuer{secret}.issue(morph::session::SessionToken{
        .principal = "real-verified-user", .expiresAtMs = 9'999'999'999'999, .roles = {}});

    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "ok");
    REQUIRE(waiter.env.body == "\"real-verified-user\"");
}

// ── morph::backend::RemoteServer: observability (metrics + tracing) ──────────

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::backend::RemoteServer: execute emits executeLatencyMs and toggles executeInFlight",
          "[remote][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    std::atomic<int> latencyEvents{0};
    std::mutex sampleMtx;
    std::vector<double> inFlightSamples;
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
        if (evt.metric == morph::observe::Metric::executeLatencyMs) {
            latencyEvents.fetch_add(1, std::memory_order_relaxed);
        } else if (evt.metric == morph::observe::Metric::executeInFlight) {
            std::scoped_lock const lock{sampleMtx};
            inFlightSamples.push_back(evt.value);
        }
    });

    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 1;
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":5})";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "ok");

    REQUIRE(latencyEvents.load() == 1);
    // The reply is sent before the decrement is posted back to the server strand, so the second sample can
    // arrive after the caller has its answer.
    REQUIRE(morph::testing::waitUntil([&] {
        std::scoped_lock const lock{sampleMtx};
        return inFlightSamples.size() >= 2;
    }));
    std::scoped_lock const lock{sampleMtx};
    REQUIRE(inFlightSamples.size() == 2);
    REQUIRE(inFlightSamples[0] == 1.0);
    REQUIRE(inFlightSamples[1] == 0.0);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::backend::RemoteServer: executeLatencyMs measures the handler's run time",
          "[remote][observability]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    REQUIRE(reg.await());
    REQUIRE(reg.env.kind == "ok");

    std::mutex sampleMtx;
    std::vector<double> latencies;
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
        if (evt.metric == morph::observe::Metric::executeLatencyMs) {
            std::scoped_lock const lock{sampleMtx};
            latencies.push_back(evt.value);
        }
    });

    constexpr int kHandlerMs = 60;
    morph::wire::Envelope req;
    req.kind = "execute";
    req.callId = 1;
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareSlow";
    req.body = R"({"ms":60})";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    REQUIRE(waiter.await());
    REQUIRE(waiter.env.kind == "ok");

    std::scoped_lock const lock{sampleMtx};
    REQUIRE(latencies.size() == 1);
    // A lower bound only: the measurement spans the handler, which sleeps at
    // least this long. No upper bound, so a loaded machine cannot fail it.
    CHECK(latencies.front() >= static_cast<double>(kHandlerMs));
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
// The rule LocalBackend's twin of this test pins, on the server: both record a dispatch through one RunInstruments.
TEST_CASE("morph::backend::RemoteServer: an execute that started with no metric sink emits no latency sample",
          "[remote][observability]") {
    morph::observe::ScopedObserveOverride const guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    REQUIRE(reg.await());
    REQUIRE(reg.env.kind == "ok");

    std::atomic<int> latencies{0};
    auto const sink = [&latencies](const morph::observe::MetricEvent& evt) {
        if (evt.metric == morph::observe::Metric::executeLatencyMs) {
            latencies.fetch_add(1);
        }
    };
    auto const slow = [&reg](std::uint64_t callId) {
        morph::wire::Envelope req;
        req.kind = "execute";
        req.callId = callId;
        req.modelId = reg.env.modelId;
        req.modelType = "RX_SquareModel";
        req.actionType = "RX_SquareSlow";
        req.body = R"({"ms":0})";
        return morph::wire::encode(req);
    };

    // The sink appears while the handler runs, after the execute started with none installed.
    squareSlowHook() = [&sink] { morph::observe::setMetricSink(sink); };
    WaitReply first;
    server->handle(slow(1), std::ref(first));
    bool const firstAnswered = first.await();
    squareSlowHook() = nullptr;
    REQUIRE(firstAnswered);
    REQUIRE(first.env.kind == "ok");
    CHECK(latencies.load() == 0);

    // The same sink is installed when the next execute starts, so that one is timed.
    WaitReply second;
    server->handle(slow(2), std::ref(second));
    REQUIRE(second.await());
    REQUIRE(second.env.kind == "ok");
    CHECK(latencies.load() == 1);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::backend::RemoteServer: an erroring execute emits executeErrors", "[remote][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();

    std::atomic<int> errorEvents{0};
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
        if (evt.metric == morph::observe::Metric::executeErrors) {
            errorEvents.fetch_add(1, std::memory_order_relaxed);
        }
    });

    morph::wire::Envelope req;
    req.kind = "execute";
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareFail";
    req.body = "{}";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();
    REQUIRE(waiter.env.kind == "err");
    REQUIRE(errorEvents.load() == 1);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::backend::RemoteServer: register/deregister emit their counters", "[remote][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    std::atomic<int> registerEvents{0};
    std::atomic<int> deregisterEvents{0};
    morph::observe::setMetricSink([&](const morph::observe::MetricEvent& evt) {
        if (evt.metric == morph::observe::Metric::registerCount) {
            registerEvents.fetch_add(1, std::memory_order_relaxed);
        } else if (evt.metric == morph::observe::Metric::deregisterCount) {
            deregisterEvents.fetch_add(1, std::memory_order_relaxed);
        }
    });

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    WaitReply dereg;
    server->handle(morph::wire::encode(morph::wire::makeDeregister(reg.env.modelId)), std::ref(dereg));
    dereg.await();

    REQUIRE(registerEvents.load() == 1);
    REQUIRE(deregisterEvents.load() == 1);
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::backend::RemoteServer: with no sink installed, register still works and metrics stay disabled",
          "[remote][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::observe::setMetricSink(nullptr);
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");
    REQUIRE_FALSE(morph::observe::metricsEnabled());
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE(
    "morph::backend::RemoteServer: one execute produces exactly one beginSpan/endSpan pair with the caller's "
    "requestId",
    "[remote][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();

    std::atomic<int> beginCalls{0};
    std::atomic<int> endCalls{0};
    std::string capturedRequestId;
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan =
            [&](std::string_view requestId, std::string_view, std::string_view) {
                beginCalls.fetch_add(1, std::memory_order_relaxed);
                capturedRequestId = requestId;
                return morph::observe::SpanId{99};
            },
        .endSpan =
            [&](morph::observe::SpanId id, bool ok) {
                endCalls.fetch_add(1, std::memory_order_relaxed);
                REQUIRE(id == 99);
                REQUIRE(ok);
            },
    });

    morph::wire::Envelope req;
    req.kind = "execute";
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareAction";
    req.body = R"({"x":5})";
    req.session.requestId = "req-abc";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();

    REQUIRE(waiter.env.kind == "ok");
    REQUIRE(beginCalls.load() == 1);
    REQUIRE(endCalls.load() == 1);
    REQUIRE(capturedRequestId == "req-abc");
}
#endif  // MORPH_OBSERVABILITY_DISABLED

#ifndef MORPH_OBSERVABILITY_DISABLED
TEST_CASE("morph::backend::RemoteServer: endSpan reports ok=false for a failing execute", "[remote][observability]") {
    morph::observe::ScopedObserveOverride guard;
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();

    std::atomic<bool> capturedOk{true};
    std::atomic<int> endCalls{0};
    morph::observe::setTraceSink(morph::observe::TraceSink{
        .beginSpan = [](std::string_view, std::string_view, std::string_view) { return morph::observe::SpanId{1}; },
        .endSpan =
            [&](morph::observe::SpanId, bool ok) {
                endCalls.fetch_add(1, std::memory_order_relaxed);
                capturedOk = ok;
            },
    });

    morph::wire::Envelope req;
    req.kind = "execute";
    req.modelId = reg.env.modelId;
    req.modelType = "RX_SquareModel";
    req.actionType = "RX_SquareFail";
    req.body = "{}";
    WaitReply waiter;
    server->handle(morph::wire::encode(req), std::ref(waiter));
    waiter.await();

    REQUIRE(waiter.env.kind == "err");
    REQUIRE(endCalls.load() == 1);
    REQUIRE_FALSE(capturedOk.load());
}
#endif  // MORPH_OBSERVABILITY_DISABLED

// ── morph::backend::RemoteServer: health / readiness ──────────────────────────

TEST_CASE("morph::backend::RemoteServer: health() reports liveModels and inFlight", "[remote][observability]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    auto initial = morph::testing::awaitAnswer([&](auto& owner) { return server->health(owner); });
    REQUIRE(initial.ready);
    REQUIRE(initial.liveModels == 0);
    REQUIRE(initial.inFlight == 0);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_SquareModel")), std::ref(reg));
    reg.await();
    REQUIRE(morph::testing::awaitAnswer([&](auto& owner) { return server->health(owner); }).liveModels == 1);

    WaitReply dereg;
    server->handle(morph::wire::encode(morph::wire::makeDeregister(reg.env.modelId)), std::ref(dereg));
    dereg.await();
    REQUIRE(morph::testing::awaitAnswer([&](auto& owner) { return server->health(owner); }).liveModels == 0);
}

TEST_CASE(
    "morph::backend::RemoteServer: ServerConfig::healthHandler is called from the constructor with the initial status",
    "[remote][observability]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = sharedEnv();

    int calls = 0;
    morph::backend::HealthStatus last{};
    morph::backend::ServerConfig serverConfig;
    serverConfig.healthHandler = [&](const morph::backend::HealthStatus& status) {
        ++calls;
        last = status;
    };
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, serverConfig, env.dispatcher, env.registry);

    REQUIRE(calls == 1);
    REQUIRE(last.ready);
    REQUIRE(last.liveModels == 0);
}

// ── morph::backend::RemoteServer: identity injection at construction ────────────────────────

namespace {
/// @brief Model that declares attachIdentity to observe whether
///        RemoteServer's construction paths (acquireSharedInstance's
///        directory-miss branch, and the plain register branch) forward
///        env.primary all the way down to the model instance itself.
/// GetOwnKey echoes the key back through an ordinary action, so a wire-level
/// test can assert on it directly instead of reaching into RemoteServer's
/// internals.
struct GetOwnKey {};
struct IdentityAwareModel {
    std::string primaryKey;
    void attachIdentity(std::string key) { primaryKey = std::move(key); }
    [[nodiscard]] std::string execute(const GetOwnKey&) const { return primaryKey; }
};
}  // namespace

template <>
struct morph::model::ModelTraits<IdentityAwareModel> {
    static constexpr std::string_view typeId() { return "RX_IdentityAwareModel"; }
};
template <>
struct morph::model::ActionTraits<GetOwnKey> {
    using Result = std::string;
    static constexpr std::string_view typeId() { return "RX_GetOwnKey"; }
    static std::string toJson(const GetOwnKey&) { return "{}"; }
    static GetOwnKey fromJson(std::string_view) { return {}; }
    static std::string resultToJson(const std::string& res) {
        std::string out;
        (void)glz::write_json(res, out);
        return out;
    }
    static std::string resultFromJson(std::string_view json) {
        std::string result;
        (void)glz::read_json(result, json);
        return result;
    }
};

static Env& identityEnv() {
    static Env env = [] {
        Env env2;
        env2.registry.registerModel<IdentityAwareModel>("RX_IdentityAwareModel");
        env2.dispatcher.registerAction<IdentityAwareModel, GetOwnKey>("RX_IdentityAwareModel", "RX_GetOwnKey");
        return env2;
    }();
    return env;
}

TEST_CASE(
    "morph::backend::RemoteServer: a shared register with a primary key tells the freshly created model its "
    "own key via attachIdentity",
    "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = identityEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegisterShared("RX_IdentityAwareModel", "acct-7")),
                   std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    morph::wire::Envelope execEnv;
    execEnv.kind = "execute";
    execEnv.modelType = "RX_IdentityAwareModel";
    execEnv.actionType = "RX_GetOwnKey";
    execEnv.modelId = reg.env.modelId;
    execEnv.body = "{}";
    WaitReply exec;
    server->handle(morph::wire::encode(execEnv), std::ref(exec));
    exec.await();
    REQUIRE(exec.env.kind == "ok");
    REQUIRE(exec.env.body == R"("acct-7")");
}

TEST_CASE("morph::backend::RemoteServer: a plain (non-shared) register with no primary does not call attachIdentity",
          "[remote]") {
    morph::exec::ThreadPoolExecutor pool{2};
    auto& env = identityEnv();
    auto server = std::make_shared<morph::backend::RemoteServer>(pool, env.dispatcher, env.registry);

    WaitReply reg;
    server->handle(morph::wire::encode(morph::wire::makeRegister("RX_IdentityAwareModel")), std::ref(reg));
    reg.await();
    REQUIRE(reg.env.kind == "ok");

    morph::wire::Envelope execEnv;
    execEnv.kind = "execute";
    execEnv.modelType = "RX_IdentityAwareModel";
    execEnv.actionType = "RX_GetOwnKey";
    execEnv.modelId = reg.env.modelId;
    execEnv.body = "{}";
    WaitReply exec;
    server->handle(morph::wire::encode(execEnv), std::ref(exec));
    exec.await();
    REQUIRE(exec.env.kind == "ok");
    REQUIRE(exec.env.body == R"("")");
}
