// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/completion.hpp>
#include <morph/core/wire.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

/// @file
/// @brief The callId-multiplexed `execute` reply router, shared by every
///        backend that talks to a `RemoteServer` over a real (or simulated)
///        connection.
///
/// The pieces are pure functions of a decoded `wire::Envelope` — no socket,
/// no thread, no server — so they are tested directly rather than through a
/// bound TCP port:
///
///   * `classifyExecuteReply` — the ok/timeout/err triage, matching the timeout
///     on `wire::kExecuteTimeoutMessage` rather than a literal of its own.
///   * `settleExecuteReply` — settles a matched execute reply from it.
///   * `routeEvent` — recognises a server-initiated event before any reply
///     matching.
///
/// @par Why `core/detail/` and not `net/detail/`
/// `core/remote.hpp` is one of the consumers and ships in the base `morph`
/// target's installed header set, whereas everything under `include/morph/
/// net/` belongs to the optional `morph_net` target (`MORPH_BUILD_NET`,
/// default `OFF`). A `core/` header including a `net/` one would therefore
/// install a `remote.hpp` that cannot find its own include whenever net is
/// off. Living under
/// `core/detail/` keeps the dependency pointing the one direction it
/// already points (`net` → `core`).

namespace morph::backend::detail {

/// @brief How a callId-matched `execute` reply should settle its `Completion`.
enum class ExecuteReplyKind : std::uint8_t {
    /// @brief An `ok` reply: deserialize `Envelope::body` and set the value.
    Value,
    /// @brief The server's own `LimitPolicy::executeTimeout` reply: fail with
    ///        `backend::TimeoutError` specifically.
    Timeout,
    /// @brief Any other reply: fail with a generic error carrying
    ///        `Envelope::message`.
    Error,
};

/// @brief Triages one decoded `execute` reply envelope into the three ways it
///        can settle a pending `Completion`.
///
/// Order matters and is part of the contract: `kind == "ok"` is decided
/// first, so an `ok` reply whose (unused) `message` field happens to read
/// `"timeout"` still settles as a value, not as a timeout.
///
/// The timeout arm matches `wire::kExecuteTimeoutMessage` rather than a
/// hand-typed literal. As that constant's own documentation is careful to
/// say, this does not make the classification airtight — `Envelope::message`
/// is a free-text field that can carry a caught exception's `what()`, so an
/// application exception whose text is exactly `"timeout"` is
/// indistinguishable from the server's timeout reply. That ambiguity is
/// inherent to the documented wire contract and is not something this
/// function can close; using the shared constant only keeps the one producer
/// and its consumers from drifting apart by typo.
///
/// @param env Decoded reply envelope, already matched to a pending call.
/// @return Which of the three arms the caller should take.
[[nodiscard]] inline ExecuteReplyKind classifyExecuteReply(const ::morph::wire::Envelope& env) {
    if (env.kind == "ok") {
        return ExecuteReplyKind::Value;
    }
    // A refusal is the model's own answer, whatever its message says: the server's timeout reply never carries one.
    if (!env.refusal && env.message == ::morph::wire::kExecuteTimeoutMessage) {
        return ExecuteReplyKind::Timeout;
    }
    return ExecuteReplyKind::Error;
}

/// @brief Settles one matched `execute` reply: the deserialised value, a
///        `TimeoutError`, or the reply's failure.
///
/// The one copy of this step for every client backend. A null @p deserialize
/// is a broken `ActionCall`, reported as a `std::runtime_error` naming it; a
/// deserialiser that throws settles with what it threw.
///
/// @param state        The call's completion state.
/// @param deserialize  Reads an `ok` reply's body; may be null.
/// @param reply        The decoded reply, already matched to the call.
/// @param emptyMessage The text of a plain failure whose message is empty.
inline void settleExecuteReply(::morph::async::detail::CompletionState<std::shared_ptr<void>>& state,
                               std::shared_ptr<void> (*deserialize)(std::string_view),
                               const ::morph::wire::Envelope& reply, std::string emptyMessage = {}) {
    switch (classifyExecuteReply(reply)) {
        case ExecuteReplyKind::Value:
            try {
                if (deserialize == nullptr) {
                    throw std::runtime_error{"ActionCall::deserializeResult is null"};
                }
                state.setValue(deserialize(reply.body));
            } catch (...) {
                state.setException(std::current_exception());
            }
            return;
        case ExecuteReplyKind::Timeout:
            state.setException(std::make_exception_ptr(TimeoutError{}));
            return;
        case ExecuteReplyKind::Error:
        default:  // only for -Wswitch-default: every enumerator is named
            break;
    }
    state.setException(::morph::wire::executeFailure(reply, std::move(emptyMessage)));
}

/// @brief Routes a decoded incoming envelope that is a server-initiated
///        event, before any reply matching.
///
/// A client backend calls this first on each envelope it decodes: an `event`
/// carries `callId` 0, which names no request, so letting it reach reply
/// matching would count it as an orphaned reply. An event whose body does not
/// decode is consumed and dropped, not handed on, for the same reason.
///
/// @param env     Decoded incoming envelope.
/// @param handler Receives the event; may be empty, in which case the event
///                is consumed and dropped.
/// @return `true` if @p env is an event (the caller must not match it to a
///         call), `false` for any other kind.
[[nodiscard]] inline bool routeEvent(const ::morph::wire::Envelope& env,
                                     const std::function<void(::morph::wire::EventBody)>& handler) {
    if (env.kind != ::morph::wire::kEventKind) {
        return false;
    }
    if (handler) {
        ::morph::wire::EventBody body;
        constexpr glz::opts lenient{.error_on_unknown_keys = false};
        if (!glz::read<lenient>(body, env.body)) {
            handler(std::move(body));
        }
    }
    return true;
}

}  // namespace morph::backend::detail
