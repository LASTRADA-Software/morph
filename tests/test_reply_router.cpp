// SPDX-License-Identifier: Apache-2.0

// Direct tests for include/morph/core/detail/reply_router.hpp. Every case is a pure function of a
// wire::Envelope, so none needs a server, a socket or a Bridge, and each can vary the envelope the transport
// tests cannot cheaply vary: an `ok` reply whose message reads "timeout", an err reply with an empty message.
//
// In tests/ rather than tests/net/: SimulatedRemoteBackend uses the router in every configuration, while
// tests/net/ builds only with MORPH_BUILD_NET=ON.

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <morph/core/detail/reply_router.hpp>
#include <morph/core/wire.hpp>
#include <stdexcept>
#include <string>

namespace {

using ::morph::backend::detail::classifyExecuteReply;
using ::morph::backend::detail::ExecuteReplyKind;

}  // namespace

// ── classifyExecuteReply ────────────────────────────────────────────────────

TEST_CASE("classifyExecuteReply: an ok reply classifies as Value", "[backend][reply_router]") {
    ::morph::wire::Envelope env;
    env.kind = "ok";
    env.callId = 7;
    env.body = R"({"value":42})";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Value);
}

TEST_CASE("classifyExecuteReply: an err reply carrying the timeout message classifies as Timeout",
          "[backend][reply_router][timeout]") {
    // The unit-level half of test_socket_backend.cpp's "executeTimeout surfaces
    // as backend::TimeoutError" regression case: the server's own
    // LimitPolicy::executeTimeout reply must be distinguishable from an
    // arbitrary `err`, so callers can tell "the server gave up on this specific
    // call" from an application error. That case still exists over the real
    // transport to prove SocketBackend wires this arm to backend::TimeoutError;
    // what it could not cheaply do is vary the envelope, which is all this file
    // does below.
    ::morph::wire::Envelope env;
    env.kind = "err";
    env.callId = 7;
    env.message = std::string{::morph::wire::kExecuteTimeoutMessage};
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Timeout);
}

TEST_CASE("classifyExecuteReply: the timeout arm matches the shared wire constant, not a local literal",
          "[backend][reply_router][timeout]") {
    // Guards the drift src/qt/qt_websocket_backend.cpp had actually developed
    // (a hand-typed `env.message == "timeout"`) before this router was
    // extracted. If kExecuteTimeoutMessage's value ever changed, a hand-typed
    // copy would silently stop classifying as Timeout; this asserts the router
    // follows the constant.
    ::morph::wire::Envelope env;
    env.kind = "err";
    env.message = std::string{::morph::wire::kExecuteTimeoutMessage};
    REQUIRE(classifyExecuteReply(env) == ExecuteReplyKind::Timeout);
    CHECK(::morph::wire::kExecuteTimeoutMessage == "timeout");
}

TEST_CASE("classifyExecuteReply: an arbitrary err message classifies as Error", "[backend][reply_router]") {
    ::morph::wire::Envelope env;
    env.kind = "err";
    env.message = "echo failed";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Error);
}

TEST_CASE("classifyExecuteReply: an err reply with an empty message still classifies as Error",
          "[backend][reply_router]") {
    // Not Timeout, and not some fourth state: an empty message is just an
    // Error whose text the caller decides how to render (SocketBackend passes
    // it through verbatim; SimulatedRemoteBackend substitutes "malformed
    // reply"). The router deliberately does not make that choice.
    ::morph::wire::Envelope env;
    env.kind = "err";
    env.message = "";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Error);
}

TEST_CASE("classifyExecuteReply: kind is decided before message, so an ok reply reading 'timeout' is a Value",
          "[backend][reply_router][timeout]") {
    // Order-of-checks contract. `message` is unused on an `ok` reply, but
    // nothing on the wire forbids it being set; classifying such a reply as a
    // Timeout would discard a perfectly good result. Reversing the two checks
    // in the router is exactly the mutation this case kills.
    ::morph::wire::Envelope env;
    env.kind = "ok";
    env.body = R"({"value":1})";
    env.message = std::string{::morph::wire::kExecuteTimeoutMessage};
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Value);
}

TEST_CASE("classifyExecuteReply: an unrecognised kind with no message is an Error, not a Value",
          "[backend][reply_router]") {
    // Only the exact string "ok" means success -- a near-miss kind must fail
    // the call rather than be deserialized as a result.
    ::morph::wire::Envelope env;
    env.kind = "OK";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Error);
    env.kind = "okay";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Error);
    env.kind = "";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Error);
}

TEST_CASE("settleExecuteReply: an ok reply with a null deserializer settles with an error naming it",
          "[reply_router][settle]") {
    auto state = std::make_shared<::morph::async::detail::CompletionState<std::shared_ptr<void>>>();
    ::morph::backend::detail::settleExecuteReply(*state, nullptr, ::morph::wire::makeOk(1, "{}"));
    REQUIRE(state->error);
    REQUIRE_FALSE(state->value.has_value());
    try {
        std::rethrow_exception(state->error);
    } catch (const std::runtime_error& exc) {
        CHECK(std::string{exc.what()} == "ActionCall::deserializeResult is null");
    }
}

TEST_CASE("settleExecuteReply: a timeout reply is a TimeoutError, and an empty failure takes the backend's text",
          "[reply_router][settle]") {
    auto timedOut = std::make_shared<::morph::async::detail::CompletionState<std::shared_ptr<void>>>();
    ::morph::backend::detail::settleExecuteReply(
        *timedOut, nullptr, ::morph::wire::makeErr(std::string{::morph::wire::kExecuteTimeoutMessage}));
    CHECK_THROWS_AS(std::rethrow_exception(timedOut->error), ::morph::backend::TimeoutError);

    auto empty = std::make_shared<::morph::async::detail::CompletionState<std::shared_ptr<void>>>();
    ::morph::backend::detail::settleExecuteReply(*empty, nullptr, ::morph::wire::makeErr(""), "malformed reply");
    try {
        std::rethrow_exception(empty->error);
    } catch (const std::runtime_error& exc) {
        CHECK(std::string{exc.what()} == "malformed reply");
    }
}

// Mutation: compare the message alone (the model's refusal is taken for the server's timeout, and its code is lost).
TEST_CASE("classifyExecuteReply: a refusal whose message is the timeout's is a refusal", "[backend][reply_router]") {
    morph::wire::Envelope env;
    env.kind = "err";
    env.message = std::string{morph::wire::kExecuteTimeoutMessage};
    env.refusal.emplace();
    env.refusal->code = "app.pump.timeout";
    CHECK(classifyExecuteReply(env) == ExecuteReplyKind::Error);
}
