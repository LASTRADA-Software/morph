// SPDX-License-Identifier: Apache-2.0

// Direct tests for the callId-multiplexed execute-reply router extracted out of
// SocketBackend (include/morph/core/detail/reply_router.hpp).
//
// The point of the extraction, and of this file, is cost: every case here is a
// pure function of a wire::Envelope or of an in-memory map, so none of them
// needs a ThreadPoolExecutor, a RemoteServer, a SocketServer bound to a real
// ephemeral port, or a Bridge -- which is what tests/net/test_socket_backend.cpp
// has to stand up (~43 lines and, for the timeout case, ~350ms of wall clock)
// before it can assert anything. These run in microseconds and can therefore
// cover arms the transport-level tests never reach at all: an `ok` reply whose
// message field happens to read "timeout", or an err reply with an empty
// message.
//
// Deliberately in tests/ (the always-built core suite) rather than tests/net/,
// even though the extraction came out of SocketBackend: reply_router.hpp lives
// under include/morph/core/detail/ and one of its three consumers --
// SimulatedRemoteBackend in core/remote.hpp -- is compiled in every
// configuration. tests/net/ only builds when MORPH_BUILD_NET=ON (default OFF),
// so registering these there would leave the classifier's only direct tests
// unbuilt in a default checkout while the code under test still shipped.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <morph/core/detail/reply_router.hpp>
#include <morph/core/wire.hpp>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using ::morph::backend::detail::classifyExecuteReply;
using ::morph::backend::detail::ExecuteReplyKind;
using ::morph::backend::detail::PendingCallTable;

// A stand-in for SocketBackend::PendingExecute: move-only-ish payload carrying
// enough state to prove the table hands back exactly what was put in, and to
// prove it destroys nothing it should have handed over.
struct FakePending {
    int tag = 0;
    std::shared_ptr<int> shared;
};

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

// ── PendingCallTable ────────────────────────────────────────────────────────

TEST_CASE("PendingCallTable: call ids start at 1 and never repeat", "[backend][reply_router][pending_table]") {
    // A reply with callId 0 names no request, so no execute is ever issued
    // under it.
    PendingCallTable<FakePending> table;
    std::uint64_t const first = table.nextCallId();
    CHECK(first == 1U);
    CHECK(table.nextCallId() == 2U);
    CHECK(table.nextCallId() == 3U);
}

TEST_CASE("PendingCallTable: insert stores the entry", "[backend][reply_router][pending_table]") {
    PendingCallTable<FakePending> table;
    auto const callId = table.nextCallId();
    CHECK(table.size() == 0U);
    table.insert(callId, FakePending{.tag = 11, .shared = nullptr});
    CHECK(table.size() == 1U);
}

TEST_CASE("PendingCallTable: insert replaces the entry already filed under the same id",
          "[backend][reply_router][pending_table]") {
    PendingCallTable<FakePending> table;
    auto const callId = table.nextCallId();
    table.insert(callId, FakePending{.tag = 1, .shared = nullptr});
    table.insert(callId, FakePending{.tag = 2, .shared = nullptr});
    CHECK(table.size() == 1U);
    auto taken = table.take(callId);
    REQUIRE(taken.has_value());
    CHECK(taken->tag == 2);
}

TEST_CASE("PendingCallTable: take returns the stored entry and erases it", "[backend][reply_router][pending_table]") {
    PendingCallTable<FakePending> table;
    auto const callId = table.nextCallId();
    auto shared = std::make_shared<int>(99);
    table.insert(callId, FakePending{.tag = 42, .shared = shared});

    auto taken = table.take(callId);
    REQUIRE(taken.has_value());
    CHECK(taken->tag == 42);
    REQUIRE(taken->shared != nullptr);
    CHECK(*taken->shared == 99);
    CHECK(table.size() == 0U);
}

TEST_CASE("PendingCallTable: a second take of the same id yields nothing", "[backend][reply_router][pending_table]") {
    // The late/duplicate-reply path SocketBackend drops silently. It must not
    // resolve the same Completion twice.
    PendingCallTable<FakePending> table;
    auto const callId = table.nextCallId();
    table.insert(callId, FakePending{.tag = 42, .shared = nullptr});
    REQUIRE(table.take(callId).has_value());
    CHECK_FALSE(table.take(callId).has_value());
}

TEST_CASE("PendingCallTable: take of an unknown id yields nothing and disturbs nothing",
          "[backend][reply_router][pending_table]") {
    PendingCallTable<FakePending> table;
    auto const callId = table.nextCallId();
    table.insert(callId, FakePending{.tag = 42, .shared = nullptr});
    CHECK_FALSE(table.take(callId + 1000U).has_value());
    CHECK(table.size() == 1U);
    CHECK(table.take(callId).has_value());
}

TEST_CASE("PendingCallTable: take matches by call id, not by insertion order",
          "[backend][reply_router][pending_table]") {
    // callId multiplexing: replies arrive out of order over a real socket, so
    // the table must key on the id rather than pop a queue.
    PendingCallTable<FakePending> table;
    std::array<std::uint64_t, 3> ids{};
    int tag = 100;
    for (auto& id : ids) {
        id = table.nextCallId();
        table.insert(id, FakePending{.tag = tag, .shared = nullptr});
        ++tag;
    }
    auto middle = table.take(ids[1]);
    REQUIRE(middle.has_value());
    CHECK(middle->tag == 101);
    auto last = table.take(ids[2]);
    REQUIRE(last.has_value());
    CHECK(last->tag == 102);
    auto first = table.take(ids[0]);
    REQUIRE(first.has_value());
    CHECK(first->tag == 100);
    CHECK(table.size() == 0U);
}

TEST_CASE("PendingCallTable: drain hands back every entry and empties the table",
          "[backend][reply_router][pending_table]") {
    // The disconnect sweep. Returning the entries rather than resolving them
    // in place is deliberate: the caller settles them with the table already
    // empty, because a completion callback may re-enter the backend.
    PendingCallTable<FakePending> table;
    for (int i = 0; i < 5; ++i) {
        auto const callId = table.nextCallId();
        table.insert(callId, FakePending{.tag = i, .shared = nullptr});
    }
    REQUIRE(table.size() == 5U);

    auto drained = table.drain();
    CHECK(drained.size() == 5U);
    CHECK(table.size() == 0U);

    int sum = 0;
    for (auto& [callId, pending] : drained) {
        (void)callId;
        sum += pending.tag;
    }
    CHECK(sum == 0 + 1 + 2 + 3 + 4);
}

TEST_CASE("PendingCallTable: draining an empty table is a no-op, not an error",
          "[backend][reply_router][pending_table]") {
    // cancelPending runs unconditionally from ~SocketBackend and from every
    // disconnect, so it is routinely called with nothing in flight.
    PendingCallTable<FakePending> table;
    auto drained = table.drain();
    CHECK(drained.empty());
    CHECK(table.size() == 0U);
}

TEST_CASE("PendingCallTable: an entry taken before a drain is not handed out twice",
          "[backend][reply_router][pending_table]") {
    // A reply that lands just before a disconnect must settle once, as a
    // value; the sweep that follows must not also resolve it with
    // DisconnectedError.
    PendingCallTable<FakePending> table;
    auto const settled = table.nextCallId();
    auto const stillPending = table.nextCallId();
    table.insert(settled, FakePending{.tag = 1, .shared = nullptr});
    table.insert(stillPending, FakePending{.tag = 2, .shared = nullptr});

    REQUIRE(table.take(settled).has_value());
    auto drained = table.drain();
    CHECK(drained.size() == 1U);
    CHECK(drained.begin()->first == stillPending);
    CHECK(drained.begin()->second.tag == 2);
}

TEST_CASE("PendingCallTable: ids allocated after a drain still do not collide with live entries",
          "[backend][reply_router][pending_table]") {
    // Reconnect: the sweep empties the map but must not reset the counter, or
    // a reply in flight for a pre-disconnect call could be matched to a
    // post-reconnect one.
    PendingCallTable<FakePending> table;
    auto const before = table.nextCallId();
    table.insert(before, FakePending{.tag = 1, .shared = nullptr});
    auto drained = table.drain();
    CHECK(drained.size() == 1U);

    auto const after = table.nextCallId();
    CHECK(after > before);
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
