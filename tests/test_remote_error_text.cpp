// SPDX-License-Identifier: Apache-2.0

// What an `err` reply's text holds when a model, or host code the server calls, throws: the framework's own errors
// keep their text, and anything else is redacted to a generic text and a reference the server logs beside the full
// text. See docs/spec/security.md, "What an error reply reveals".

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <morph/core/action_refusal.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/wire.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/session/session.hpp>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_support.hpp"

// Glaze reflects member names through an external-linkage object, so these types cannot sit in an anonymous
// namespace.
namespace error_text_test {

/// Throws a `std::runtime_error` whose text must not reach the client.
struct Leak {};
/// Throws an `ActionRefusal`, whose text and code are the application's answer to the client.
struct Refuse {};
/// Answers; a body whose `value` is not a number does not decode.
struct Fine {
    int value{};
};
/// The action of a model whose constructor throws.
struct Poke {};

struct Leaky {
    int execute(Leak const& /*action*/) { throw std::runtime_error{"secret"}; }
    int execute(Refuse const& /*action*/) {
        throw morph::model::ActionRefusal{"leaky.refused", {{.name = "why", .value = "closed"}}, "refused: closed"};
    }
    int execute(Fine const& action) { return action.value; }
};

/// A model whose constructor throws, as one that opens a connection may.
struct Fragile {
    Fragile() { throw std::runtime_error{"secret-ctor"}; }
    int execute(Poke const& /*action*/) { return 0; }
};

}  // namespace error_text_test

BRIDGE_REGISTER_MODEL(error_text_test::Leaky, "T_ErrLeaky")
BRIDGE_REGISTER_ACTION(error_text_test::Leaky, error_text_test::Leak, "T_ErrLeak")
BRIDGE_REGISTER_ACTION(error_text_test::Leaky, error_text_test::Refuse, "T_ErrRefuse")
BRIDGE_REGISTER_ACTION(error_text_test::Leaky, error_text_test::Fine, "T_ErrFine")
BRIDGE_REGISTER_MODEL(error_text_test::Fragile, "T_ErrFragile")
BRIDGE_REGISTER_ACTION(error_text_test::Fragile, error_text_test::Poke, "T_ErrPoke")

namespace {

namespace et = error_text_test;

/// Every line the server logs while it is alive.
struct LogCapture {
    std::mutex mtx;
    std::vector<std::string> lines;
    morph::log::ScopedLoggerOverride guard{[this](morph::log::LogLevel /*level*/, std::string_view line) {
                                               std::scoped_lock const lock{mtx};
                                               lines.emplace_back(line);
                                           },
                                           morph::log::LogLevel::debug};

    /// The first logged line that holds @p text, or empty.
    std::string lineWith(std::string_view text) {
        std::scoped_lock const lock{mtx};
        for (auto const& line : lines) {
            if (line.contains(text)) {
                return line;
            }
        }
        return {};
    }
};

/// The text a client's completion fails with.
template <typename T>
std::string failureText(morph::exec::MainThreadExecutor& owner, morph::async::Completion<T> completion) {
    try {
        static_cast<void>(morph::testing::awaitValueOn(owner, std::move(completion)));
    } catch (std::exception const& error) {
        return error.what();
    }
    return {};
}

/// The reference an `err` text carries: the hex digits after "reference ", or empty.
std::string referenceIn(std::string_view text) {
    constexpr std::string_view kMarker = "reference ";
    auto const at = text.find(kMarker);
    if (at == std::string_view::npos) {
        return {};
    }
    auto const begin = at + kMarker.size();
    auto end = begin;
    while (end < text.size() && std::isxdigit(static_cast<unsigned char>(text[end])) != 0) {
        ++end;
    }
    return std::string{text.substr(begin, end - begin)};
}

/// An execute envelope of @p actionType with @p body on instance @p modelId of @p modelType.
morph::wire::Envelope executeEnvelope(std::uint64_t modelId, std::string const& modelType,
                                      std::string const& actionType, std::string const& body) {
    morph::wire::Envelope execute;
    execute.kind = "execute";
    execute.callId = 9;
    execute.modelId = modelId;
    execute.modelType = modelType;
    execute.actionType = actionType;
    execute.body = body;
    return execute;
}

/// The server's decoded reply to an execute of @p actionType with @p body on a fresh `T_ErrLeaky` instance.
morph::wire::Envelope serverReply(morph::backend::RemoteServer& server, std::string const& actionType,
                                  std::string const& body = "{}") {
    auto const registered =
        morph::wire::decode(server.handleInline(morph::wire::encode(morph::wire::makeRegister("T_ErrLeaky"))));
    REQUIRE(registered.kind == "ok");
    std::promise<std::string> replied;
    auto future = replied.get_future();
    server.handle(morph::wire::encode(executeEnvelope(registered.modelId, "T_ErrLeaky", actionType, body)),
                  [&replied](std::string reply) { replied.set_value(std::move(reply)); });
    REQUIRE(future.wait_for(morph::testing::scaledBudget(std::chrono::seconds{30})) == std::future_status::ready);
    return morph::wire::decode(future.get());
}

/// Admits every call until asked to throw from `authorize`, as an authoriser whose store is down does.
struct ThrowingAuthorizer final : morph::session::IAuthorizer {
    [[nodiscard]] bool authorize(morph::session::Context const& /*ctx*/, std::string_view /*modelType*/,
                                 std::string_view actionType) const override {
        if (actionType == "T_ErrFine") {
            throw std::runtime_error{"secret-auth"};
        }
        return true;
    }
};

/// A journal that refuses every successful entry, as a full disk does.
class SuccessRefusingLog final : public morph::journal::IActionLog {
public:
    void append(morph::journal::LogEntry entry) override {
        if (entry.outcome == morph::journal::Outcome::Succeeded) {
            throw std::runtime_error{"secret-journal"};
        }
        std::scoped_lock const lock{_mtx};
        _stored.push_back(std::move(entry));
    }

    void flush() override {}

    [[nodiscard]] std::vector<morph::journal::LogEntry> entries(std::string_view /*entityKey*/ = {}) const override {
        std::scoped_lock const lock{_mtx};
        return _stored;
    }

private:
    mutable std::mutex _mtx;
    std::vector<morph::journal::LogEntry> _stored;
};
}  // namespace

// Mutation: send `exc.what()` as the err text in finishRemote's failure branch.
TEST_CASE("a model's exception text does not reach a remote client; its reference does, and the server logs both",
          "[remote][error-text]") {
    LogCapture log;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool);
    morph::exec::MainThreadExecutor owner;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::SimulatedRemoteBackend>(*server), owner};
    morph::bridge::BridgeHandler<et::Leaky> handler{bridge, &owner};

    std::string const text = failureText(owner, handler.execute(et::Leak{}));

    CHECK_FALSE(text.empty());
    CHECK_FALSE(text.contains("secret"));
    std::string const reference = referenceIn(text);
    REQUIRE(reference.size() == 16U);
    std::string const logged = log.lineWith(reference);
    CHECK(logged.contains("secret"));
}

// Mutation: send `exc.what()` as the err text in dispatchEnvelope's catch.
TEST_CASE("an authoriser's and a model constructor's exception texts do not reach the client",
          "[remote][error-text]") {
    LogCapture log;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<ThrowingAuthorizer>());

    auto const authorised = serverReply(*server, "T_ErrFine", R"({"value":1})");
    REQUIRE(authorised.kind == "err");
    CHECK_FALSE(authorised.message.contains("secret"));
    CHECK(authorised.message.starts_with("internal error (reference "));
    CHECK(log.lineWith(referenceIn(authorised.message)).contains("secret-auth"));

    auto const constructed =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeRegister("T_ErrFragile"))));
    REQUIRE(constructed.kind == "err");
    CHECK_FALSE(constructed.message.contains("secret"));
    CHECK(log.lineWith(referenceIn(constructed.message)).contains("secret-ctor"));
}

// Mutation: send `exc.what()` as the err text in executeWithOrigin's catch.
TEST_CASE("an execute started with an origin answers a throw with the redacted text", "[remote][error-text]") {
    LogCapture log;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool, std::make_shared<ThrowingAuthorizer>());
    auto const registered =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeRegister("T_ErrLeaky"))));
    REQUIRE(registered.kind == "ok");

    std::promise<std::string> replied;
    auto future = replied.get_future();
    server->executeWithOrigin(executeEnvelope(registered.modelId, "T_ErrLeaky", "T_ErrFine", R"({"value":1})"),
                              morph::session::RunOrigin{.kind = "assistant", .text = "run it"},
                              [&replied](std::string const& reply) { replied.set_value(reply); });
    REQUIRE(future.wait_for(morph::testing::scaledBudget(std::chrono::seconds{30})) == std::future_status::ready);
    auto const reply = morph::wire::decode(future.get());

    REQUIRE(reply.kind == "err");
    CHECK_FALSE(reply.message.contains("secret"));
    CHECK(log.lineWith(referenceIn(reply.message)).contains("secret-auth"));
}

// Mutation: answer an ActionRecordingError with "internal error" in redactedText.
TEST_CASE("an action that ran but was not recorded says so, without the journal's text", "[remote][error-text]") {
    LogCapture log;
    morph::journal::ScopedActionLog const installed{std::make_shared<SuccessRefusingLog>()};
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto const reply = serverReply(*server, "T_ErrFine", R"({"value":1})");

    REQUIRE(reply.kind == "err");
    CHECK(reply.message.starts_with("action executed but was not recorded (reference "));
    CHECK_FALSE(reply.message.contains("secret"));
    CHECK(log.lineWith(referenceIn(reply.message)).contains("secret-journal"));
}

// Mutation: draw every reference from the same counter value.
TEST_CASE("two failures carry two references", "[remote][error-text]") {
    LogCapture const log;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool);
    auto const first = referenceIn(serverReply(*server, "T_ErrLeak").message);
    auto const second = referenceIn(serverReply(*server, "T_ErrLeak").message);
    REQUIRE(first.size() == 16U);
    REQUIRE(second.size() == 16U);
    CHECK(first != second);
}

// Mutation: redact every exception in failureReply, the framework's own included.
TEST_CASE("a refusal and the framework's own errors about the request keep their text", "[remote][error-text]") {
    LogCapture const log;
    morph::exec::ThreadPoolExecutor pool{2};
    auto const server = std::make_shared<morph::backend::RemoteServer>(pool);

    auto const refused = serverReply(*server, "T_ErrRefuse");
    CHECK(refused.kind == "err");
    CHECK(refused.message == "refused: closed");
    REQUIRE(refused.refusal.has_value());
    CHECK(refused.refusal->code == "leaky.refused");

    auto const unknown = serverReply(*server, "T_ErrNoSuchAction");
    CHECK(unknown.kind == "err");
    CHECK(unknown.message == "unknown action: T_ErrLeaky/T_ErrNoSuchAction");

    auto const undecodable = serverReply(*server, "T_ErrFine", R"({"value":"one"})");
    CHECK(undecodable.kind == "err");
    CHECK_FALSE(undecodable.message.empty());
    CHECK_FALSE(undecodable.message.contains("reference"));

    auto const unregistered =
        morph::wire::decode(server->handleInline(morph::wire::encode(morph::wire::makeRegister("T_ErrNoSuchModel"))));
    CHECK(unregistered.kind == "err");
    CHECK(unregistered.message == "unknown model type: T_ErrNoSuchModel");
}

// Mutation: ignore ServerConfig::errorText in redactedText.
TEST_CASE("a host's errorText words the redacted text, and one that throws falls back to the default",
          "[remote][error-text]") {
    LogCapture log;
    morph::exec::ThreadPoolExecutor pool{2};
    std::string seenWhat;
    morph::backend::ServerConfig worded;
    worded.errorText = [&seenWhat](std::exception const& error, std::string_view reference) {
        seenWhat = error.what();
        return "please try again (" + std::string{reference} + ")";
    };
    auto const wordedServer = std::make_shared<morph::backend::RemoteServer>(pool, std::move(worded));
    auto const reply = serverReply(*wordedServer, "T_ErrLeak");
    CHECK(reply.message.starts_with("please try again ("));
    CHECK(seenWhat == "secret");
    CHECK(log.lineWith(reply.message.substr(18, 16)).contains("secret"));

    morph::backend::ServerConfig throwing;
    throwing.errorText = [](std::exception const& /*error*/, std::string_view /*reference*/) -> std::string {
        throw std::runtime_error{"wording failed"};
    };
    auto const throwingServer = std::make_shared<morph::backend::RemoteServer>(pool, std::move(throwing));
    auto const fallback = serverReply(*throwingServer, "T_ErrLeak");
    CHECK(fallback.message.starts_with("internal error (reference "));
    CHECK_FALSE(fallback.message.contains("secret"));
    CHECK_FALSE(log.lineWith("wording failed").empty());
}
