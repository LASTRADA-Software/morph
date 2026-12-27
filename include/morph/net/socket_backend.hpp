// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/ThreadedAddressResolver.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/detail/owner_probe.hpp>
#include <morph/core/detail/protocol_client.hpp>
#include <morph/core/envelope_transport.hpp>
#include <morph/core/io_loop.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/profiler.hpp>
#include <morph/core/wire.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../attributes.hpp"
#include "detail/ws_connection.hpp"
#include "detail/ws_frame.hpp"
#include "detail/ws_handshake.hpp"

namespace morph::net {

/// @brief Reconnect tuning for `SocketBackend`.
struct SocketBackendConfig {
    /// @brief Whether to attempt automatic reconnect after an unsolicited disconnect.
    bool reconnectEnabled = true;
    /// @brief Whether to keep retrying when the first connect never reaches the server, on the same backoff as a
    ///        reconnect. Off by default: a client that starts before its server is usually misconfigured, and
    ///        failing fast says so. A process that may start before its server, such as an agent's MCP server,
    ///        turns it on. While it retries, requests and private binds are held across every failed attempt and sent
    ///        once one succeeds (during a reconnect, by contrast, they are rejected at the next failed attempt). The
    ///        blocking structural verbs (`registerModel`, `registerModelWithContext`) wait for the connect rather than
    ///        throw, and wait indefinitely if the server never comes up. Needs `reconnectEnabled`: with that off, the
    ///        first failed connect is final either way.
    bool retryFirstConnect = false;
    /// @brief Delay before the first reconnect attempt after a disconnect.
    std::chrono::milliseconds initialReconnectDelay{500};
    /// @brief Upper bound on the exponential backoff between reconnect attempts.
    std::chrono::milliseconds maxReconnectDelay{30000};
    /// @brief Multiplier applied to the delay after each failed attempt.
    double backoffMultiplier = 2.0;
    /// @brief Maximum time for the whole connect: name resolution and every
    ///        resolved address.
    std::chrono::milliseconds connectTimeout{5000};
    /// @brief Bound on writing one chunk (up to 64 KiB) of an outgoing frame.
    ///
    /// A loop timer armed around each chunk's write closes the connection when
    /// it runs out, so a peer that stops reading ends in a disconnect (and the
    /// usual reconnect) rather than in a queue of unsent frames that grows
    /// forever. Generous on purpose: it bounds a write making no progress, not
    /// a slow one. Zero disables it.
    std::chrono::milliseconds sendTimeout{30000};
    /// @brief Bound on the whole handshake response read that follows a
    ///        successful TCP connect, from its first byte to the header's end.
    ///
    /// A peer that accepts the TCP connection and then never completes the
    /// WebSocket upgrade — a TCP load balancer connecting lazily to its
    /// backend would — is dropped after this long, and counts as a failed
    /// connect. Zero disables it.
    std::chrono::milliseconds handshakeTimeout{10000};
    /// @brief Whether to send `"hello"` on every connect, the first included.
    ///
    /// The reply says whether the server honours `"cancel"` and takes the raw
    /// body form. Calls made before it arrives go out as they would without it.
    /// A server that does not know `"hello"` answers with an error the
    /// backend reads as a legacy peer; a refusal of the release ends in every call
    /// (`release`), and any other is logged and the connection carries on. Off: no `"hello"` until
    /// `negotiateProtocolVersion`.
    bool helloOnConnect = true;
    /// @brief Whether the `"hello"` offers `wire::kCapabilityRawBody`, so that
    ///        this backend writes bodies raw once the server's reply names it.
    ///
    /// The backend reads both body forms whatever this says. See "Raw JSON
    /// bodies" in docs/spec/core/wire.md.
    bool rawBody = true;
    /// @brief Whether the `"hello"` offers `wire::kCapabilityBinaryFrames`,
    ///        telling the server this backend reads binary frames.
    ///
    /// Once the server's reply names it too, this backend writes binary frames.
    /// It reads both opcodes whatever this says, a binary message held to the
    /// UTF-8 check a text one gets.
    /// See "Binary frames" in docs/spec/core/wire.md.
    bool binaryFrames = true;

    /// @brief The application release this client is, and the server releases it accepts.
    ///
    /// Stated in the `"hello"`, and calls wait for its reply. When the server refuses this client, or `accepts`
    /// refuses the server, every call on the connection fails with the `model::ActionRefusal`, until a reconnect
    /// finds a server that is accepted. Absent: nothing is stated or checked. See docs/spec/core/release.md.
    std::optional<::morph::release::Agreement> release;
};

/// @brief `IBackend` implementation that communicates with a `RemoteServer`
///        over a raw-socket RFC 6455 WebSocket connection — no Qt, no GUI
///        event loop required.
///
/// Mirrors `morph::qt::QtWebSocketBackend`'s observable behavior
/// (`deregisterModel` fire-and-forget, `execute` and `bindModel` asynchronous
/// and callId-multiplexed, `DisconnectedError`/reconnect semantics). Its
/// socket, its pending calls, its session, its handlers and its reconnect
/// state machine live on an `exec::IoLoop`, which it shares with every other
/// socket, timer and probe the application builds on that loop.
///
/// Cross-thread surface: `execute`, `bindModel`, `promoteModel`, `request`,
/// `deregisterModel`, `cancelPending`, `setSession`, `setReconnectHandler` and
/// `setConnectHandler` post to the loop and return, so calls from one thread
/// take effect in the order they were made; `setEventHandler` installs the
/// handler before it returns;
/// `waitForConnected` posts a waiter and blocks the
/// caller, never the loop; the synchronous control verbs (`registerModel`,
/// `registerModelWithContext`, `assignPrimary`, `listInstances`) issue the same
/// posted request and wait for its reply, never on the loop's own thread.
/// Every field is touched only on the loop, except the `connected` flag and
/// the event handler, which is held under a mutex.
///
/// @par TLS
/// Not supported. `serverUrl` must be `ws://`; `wss://` throws from the
/// constructor. See `docs/spec/core/backend.md`'s `morph::net` section.
class SocketBackend : public ::morph::backend::detail::IBackend, public ::morph::backend::IEnvelopeTransport {
public:
    /// @brief Alias for the reconnect configuration struct.
    using Config = SocketBackendConfig;

    /// @brief Parses @p serverUrl and starts connecting on @p loop.
    /// @param loop      The application's I/O loop. Borrowed: it must outlive
    ///                  this backend.
    /// @param serverUrl `ws://host:port[/path]` URL of the remote `RemoteServer`.
    /// @param cfg       Reconnect tuning. Default: enabled, 500ms initial / 30s cap, 2x backoff.
    /// @throws std::runtime_error immediately if @p serverUrl is not a
    ///         well-formed `ws://` URL (see `parseWsUrl`).
    SocketBackend(::morph::exec::IoLoop& loop MORPH_LIFETIMEBOUND, std::string_view serverUrl, Config cfg = {})
        : _url{::morph::net::detail::parseWsUrl(serverUrl)},
          _loop{&loop},
          _core{std::make_shared<Core>(loop, _url, cfg)} {
        start();
    }

    /// @brief Parses @p serverUrl and starts connecting on a loop of its own,
    ///        for a caller with no `IoLoop` to share.
    /// @param serverUrl `ws://host:port[/path]` URL of the remote `RemoteServer`.
    /// @param cfg       Reconnect tuning. Default: enabled, 500ms initial / 30s cap, 2x backoff.
    /// @throws std::runtime_error immediately, before any loop is started, if
    ///         @p serverUrl is not a well-formed `ws://` URL (see `parseWsUrl`).
    explicit SocketBackend(std::string_view serverUrl, Config cfg = {})
        : _url{::morph::net::detail::parseWsUrl(serverUrl)},
          _ownedLoop{std::make_unique<::morph::exec::IoLoop>()},
          _loop{_ownedLoop.get()},
          _core{std::make_shared<Core>(*_ownedLoop, _url, cfg)} {
        start();
    }

    SocketBackend(const SocketBackend&) = delete;
    SocketBackend& operator=(const SocketBackend&) = delete;
    SocketBackend(SocketBackend&&) = delete;
    SocketBackend& operator=(SocketBackend&&) = delete;

    /// @brief Closes the connection and rejects every pending call: an
    ///        `execute` already sent with `DisconnectedAfterSendError`, every
    ///        other call with `DisconnectedError`.
    ///
    /// The close runs on the loop: inline when this runs on the loop's own
    /// thread (from a callback), posted and waited for otherwise. It never
    /// waits for a connect in progress: a dial that completes afterwards finds
    /// the backend closed and drops its socket.
    // NOLINTNEXTLINE(bugprone-exception-escape): teardown has no recovery if handing the close to the loop fails, so terminating is the outcome.
    ~SocketBackend() override {
        _loop->runAndWait([core = _core] { core->close(); });
    }

    /// @brief Blocks the calling thread until connected or @p timeout elapses.
    ///
    /// Posts a waiter to the loop, which releases it when a connection
    /// completes. On the loop's own thread it cannot wait for the loop, so it
    /// answers at once.
    ///
    /// @warning The backend must outlive this call. See
    /// `docs/spec/core/backend.md`'s "Lifetime & ownership" section.
    /// @param timeout Maximum time to wait.
    /// @return `true` if connected before the timeout, `false` otherwise.
    bool waitForConnected(std::chrono::milliseconds timeout = std::chrono::milliseconds{5000}) {
        if (_core->client->connectedAnyThread() || _loop->runningHere()) {
            return _core->client->connectedAnyThread();
        }
        auto waiter = std::make_shared<std::promise<void>>();
        std::future<void> const released = waiter->get_future();
        _loop->post([core = _core, waiter] { core->addConnectWaiter(waiter); });
        static_cast<void>(released.wait_for(timeout));
        return _core->client->connectedAnyThread();
    }

    /// @brief Registers a private instance and waits for the reply.
    ///
    /// The same request `bindModel` posts, waited for on the calling thread —
    /// which must not be the I/O loop's, whose reply this would wait on. The
    /// factory argument is ignored — model construction is delegated to the
    /// server.
    /// @param typeId  String type-id of the model to register.
    /// @param factory Ignored — the server constructs via its own registry.
    /// @return `ModelId` assigned by the server.
    /// @throws std::runtime_error if the server replies with an error, the
    ///         socket is not connected, or this is the loop's own thread.
    ::morph::exec::detail::ModelId registerModel(
        const std::string& typeId,
        std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()> factory) override {
        return registerModelWithContext(typeId, std::move(factory), {});
    }

    /// @brief Registers a private instance carrying @p contextKey and waits for the reply.
    ///
    /// The server constructs the holder itself, so `contextKey` is the only
    /// channel by which the instance's identity reaches it:
    /// `RemoteServer::attachLogIfConfigured` consults its `LogProvider` only
    /// for a non-empty one. Same waiting rule as `registerModel`.
    /// @param typeId     String type-id of the model to register.
    /// @param factory    Ignored — the server constructs via its own registry.
    /// @param contextKey Stable identity of the new instance; empty if none.
    /// @return `ModelId` assigned by the server.
    /// @throws std::runtime_error if the server replies with an error, the
    ///         socket is not connected, or this is the loop's own thread.
    ::morph::exec::detail::ModelId registerModelWithContext(
        const std::string& typeId, std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()> factory,
        std::string_view contextKey) override {
        return awaitReply<::morph::exec::detail::ModelId>("register", [&](::morph::exec::IExecutor& waiter) {
            return bindModel(::morph::backend::detail::BindRequest{.typeId = typeId,
                                                                   .factory = std::move(factory),
                                                                   .contextKey = std::string{contextKey},
                                                                   .primary = {},
                                                                   .current = {}},
                             waiter);
        });
    }

    /// @brief Files a live server-side instance under @p primary and waits for the reply.
    /// @param mid     Live instance to promote.
    /// @param typeId  Model type id.
    /// @param primary Canonical string encoding of the key to file it under.
    void assignPrimary(::morph::exec::detail::ModelId mid, const std::string& typeId,
                       std::string_view primary) override {
        if (primary.empty() || mid.v == 0U) {
            return;
        }
        static_cast<void>(awaitReply<::morph::exec::detail::ModelId>("assign", [&](::morph::exec::IExecutor& waiter) {
            return promoteModel(
                ::morph::backend::detail::PromoteRequest{
                    .mid = mid, .typeId = typeId, .primary = std::string{primary}},
                waiter);
        }));
    }

    // ── The structural registration surface ──────────────────────────────
    //
    // Overridden natively rather than reached through
    // `backend::SynchronousBackendAdapter`: this transport already
    // demultiplexes replies by `callId` on its I/O loop for `execute`, and a
    // control call is the same shape. See docs/spec/core/backend.md,
    // "The structural registration surface, natively".

    /// @brief Acquires a model instance without blocking the calling thread.
    ///
    /// Sends the control envelope @p request's shape names (see
    /// `backend::detail::BindRequest`'s table) carrying a non-zero `callId`
    /// drawn from the same counter `execute` uses, and settles the returned
    /// `Completion` on the I/O loop when the matching reply arrives. No thread
    /// is parked anywhere.
    ///
    /// An empty `primary` with a live `current` gives that instance up first,
    /// and an empty `primary` binds a private instance.
    ///
    /// A private bind made while the socket is not connected is queued, not
    /// failed, and sent in FIFO order the next time it connects, the first
    /// connect included: a single-threaded client binds before the socket is
    /// up and cannot block waiting for it. `cancelPending` and the backend's
    /// destruction reject what is still queued. A keyed bind is not queued: it
    /// may re-point a live instance, and replayed on a later connection it
    /// would attach from a `current` that connection never issued.
    ///
    /// @param request Owning bind request; moved from.
    /// @param cbExec  Executor the continuation is delivered on. Borrowed: it
    ///                must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the bound `ModelId`; rejected with
    ///         `backend::DisconnectedError` if a keyed bind finds the socket
    ///         down, if the socket drops before the reply, or if a queued bind
    ///         is cancelled; or with a `std::runtime_error` carrying the
    ///         server's own error message.
    ::morph::async::Completion<::morph::exec::detail::ModelId> bindModel(::morph::backend::detail::BindRequest request,
                                                                         ::morph::exec::IExecutor& cbExec) override {
        auto [comp, state] = completionOn<::morph::exec::detail::ModelId>(&cbExec);
        _loop->post([core = _core, request = std::move(request), state = std::move(state)]() mutable {
            core->client->bind(request, std::move(state));
        });
        return std::move(comp);
    }

    /// @brief Files an already-live server-side instance under a key, without
    ///        blocking the calling thread.
    ///
    /// The promote counterpart of `bindModel`, on the same callId-multiplexed
    /// path. Resolves with `request.mid` echoed back exactly as
    /// `IBackend::promoteModel` documents — including for the two guards
    /// `assignPrimary` applies locally (empty `primary`, zero `mid`), which
    /// resolve without sending anything.
    ///
    /// @param request Owning promote request; moved from.
    /// @param cbExec  Executor the continuation is delivered on. Borrowed: it
    ///                must outlive the returned `Completion`.
    /// @return A `Completion` resolved with `request.mid`, or rejected as
    ///         `bindModel` documents.
    ::morph::async::Completion<::morph::exec::detail::ModelId> promoteModel(
        ::morph::backend::detail::PromoteRequest request, ::morph::exec::IExecutor& cbExec) override {
        auto [comp, state] = completionOn<::morph::exec::detail::ModelId>(&cbExec);
        _loop->post([core = _core, request = std::move(request), state = std::move(state)]() mutable {
            core->client->promote(std::move(request), std::move(state));
        });
        return std::move(comp);
    }

    /// @brief Asks the server for the live shared primary keys of @p typeId without blocking the calling thread.
    /// @param typeId String type-id to enumerate.
    /// @param cbExec Executor the answer is delivered on. Borrowed: it must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the keys, or rejected with the server's error, or with
    ///         `DisconnectedError` when the socket is down or drops before the reply.
    ::morph::async::Completion<std::vector<std::string>> instances(const std::string& typeId,
                                                                   ::morph::exec::IExecutor& cbExec) override {
        auto [comp, state] = completionOn<std::vector<std::string>>(&cbExec);
        _loop->post([core = _core, typeId, state = std::move(state)] { core->client->instances(typeId, state); });
        return std::move(comp);
    }

    /// @brief Asks the server for the live shared primary keys of @p typeId
    ///        and waits for the reply, never on the loop's own thread.
    /// @param typeId String type-id to enumerate.
    /// @return Canonical key strings of the live shared instances.
    /// @throws std::runtime_error if the server replies with an error, the
    ///         socket is down, or this is the loop's own thread.
    std::vector<std::string> listInstances(const std::string& typeId) override {
        return awaitReply<std::vector<std::string>>(
            "instances", [&](::morph::exec::IExecutor& waiter) { return instances(typeId, waiter); });
    }

    /// @brief Sends one request envelope of a kind the other verbs do not build (`IEnvelopeTransport::request`),
    ///        on the callId-multiplexed control path, and settles with its reply.
    ///
    /// Posted to the loop, which assigns the `callId` and sends the envelope with the session it carries. Made while
    /// the socket is not connected, it is held and sent at the next connect, the first included, as a private bind
    /// is, so a client can ask before the socket is up. `cancelPending`, a drop and the backend's destruction reject
    /// what is pending or held.
    /// @param envelope The request; its `callId` is replaced.
    /// @param cbExec   Executor the answer is delivered on. Borrowed: it must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the reply envelope, `ok` or `err`; rejected with
    ///         `backend::DisconnectedError` when the connection drops before the reply or the request is cancelled.
    ::morph::async::Completion<::morph::wire::Envelope> request(::morph::wire::Envelope envelope,
                                                                ::morph::exec::IExecutor& cbExec) override {
        auto [comp, state] = completionOn<::morph::wire::Envelope>(&cbExec);
        _loop->post([core = _core, env = std::move(envelope), state = std::move(state)]() mutable {
            core->client->request(std::move(env), std::move(state));
        });
        return std::move(comp);
    }

    /// @brief Sends a `"hello"` envelope and classifies the server's reply.
    ///
    /// `Config::helloOnConnect` already sends a `"hello"` on every connect;
    /// this one is for a caller that wants the answer. Its reply, like that
    /// one's, says whether the server honours `"cancel"`
    /// (`wire::kCapabilityCancel`), which is the only way this backend ever
    /// sends one, and whether it takes the raw body form. Once called,
    /// `"hello"` is re-sent on every reconnect even with `helloOnConnect` off,
    /// since a new connection may reach a different server.
    /// @param replyExec Executor the answer is delivered on. Borrowed: it must
    ///        outlive the returned `Completion`.
    /// @return A `Completion` resolved with `Negotiated` or `LegacyPeer`;
    ///         rejected with a `std::runtime_error` if the server refuses the
    ///         version, and with `backend::DisconnectedError` if the socket is
    ///         down or drops before the reply.
    [[nodiscard]] ::morph::async::Completion<::morph::wire::ProtocolNegotiationResult> negotiateProtocolVersion(
        ::morph::exec::IExecutor& replyExec MORPH_LIFETIMEBOUND) {
        auto [comp, state] = completionOn<::morph::wire::ProtocolNegotiationResult>(&replyExec);
        _loop->post([core = _core, state = std::move(state)]() mutable { core->client->negotiate(std::move(state)); });
        return std::move(comp);
    }

    /// @brief Sends a `deregister` message fire-and-forget (does not wait for a reply).
    ///
    /// Posted to the loop, which gives it a real, non-zero `callId` drawn from
    /// the same counter `execute()` uses and stamps the session.
    ///
    /// The reply router drops any `callId` that is not pending, and a
    /// `deregister` files none, so its reply is dropped.
    ///
    /// @param mid Id of the model to remove on the server.
    void deregisterModel(::morph::exec::detail::ModelId mid) override {
        _loop->post([core = _core, mid] { core->client->deregister(mid); });
    }

    /// @brief Sends an `execute` message and returns a `Completion` resolved on reply.
    ///
    /// The action is serialised here, on the calling thread; the loop then
    /// assigns the call id, files the pending record and writes the frame.
    /// @param mid    Target model id on the server.
    /// @param call   Bundled action; `serializeAction` and `deserializeResult` are used.
    /// @param cbExec Executor for delivering the completion callbacks.
    /// @return Completion resolved asynchronously when the server's reply arrives;
    ///         rejected with `DisconnectedError` if the backend is not connected
    ///         when the call is written, and with `DisconnectedAfterSendError`
    ///         if the connection drops, or the backend closes, after it was
    ///         written and before the reply.
    ::morph::async::Completion<std::shared_ptr<void>> execute(::morph::exec::detail::ModelId mid,
                                                              ::morph::backend::detail::ActionCall call,
                                                              ::morph::exec::IExecutor* cbExec) override {
        auto [comp, state] = completionOn<std::shared_ptr<void>>(cbExec);
        if (!_core->client->connectedAnyThread()) {
            // Answered here rather than on the loop, which would answer the
            // same: the loop re-checks, so a connection lost after this read
            // is caught there.
            state->setException(std::make_exception_ptr(::morph::backend::DisconnectedError{}));
            return std::move(comp);
        }
        ::morph::wire::Envelope env;
        env.kind = "execute";
        env.modelId = mid.v;
        env.modelType = call.modelTypeId;
        env.actionType = call.actionTypeId;
        env.body = call.serializeBody();
        env.session = ::morph::backend::detail::sessionOf(call.session);
        _loop->post([core = _core, env = std::move(env), state = std::move(state),
                     deserialize = call.deserializeResult, stop = std::move(call.stopSource)]() mutable {
            core->client->execute(std::move(env), std::move(state), deserialize, stop);
        });
        return std::move(comp);
    }

    /// @brief No-op — this backend holds no local model objects.
    void notifyBackendChanged() override {}

    /// @brief Resolves every pending call's `Completion` with @p exc.
    ///
    /// Posted to the loop, so it covers every call issued before it — the loop
    /// runs posts in order. Covers both in-flight tables: the `execute` calls
    /// and the `bindModel`/`promoteModel` control calls. A bind left out of
    /// this sweep would hang forever on a disconnect, since its reply can now
    /// only arrive on a connection that is gone. When the server advertised
    /// `"cancel"`, each abandoned `execute` is also cancelled on the server,
    /// from the loop, behind whatever the loop had queued before.
    /// @param exc Exception delivered to every pending completion's error sink.
    void cancelPending(const std::exception_ptr& exc) override {
        _loop->post([core = _core, exc] { core->client->cancelPending(exc); });
    }

    /// @brief Installs the handler posted to @p exec after each *subsequent*
    ///        successful (re)connect.
    ///
    /// Stored on the loop. After a reconnect the loop posts the handler to
    /// @p exec and goes on: whatever the handler does — a `Bridge`
    /// re-registering its bindings through `bindModel` — never runs on the loop
    /// whose replies it needs.
    /// @param handler Callable posted to @p exec. Pass `nullptr` to clear.
    /// @param exec    Executor the handler runs on. Borrowed: it must outlive
    ///                the installation.
    void setReconnectHandler(std::function<void()> handler, ::morph::exec::IExecutor* exec) override {
        _loop->post([core = _core, handler = std::move(handler), exec]() mutable {
            core->client->setReconnectHandler(std::move(handler), exec);
        });
    }

    /// @brief How many times the socket has been re-established. Safe from any thread.
    /// @return The count.
    [[nodiscard]] std::optional<std::uint64_t> reconnectCount() const noexcept override {
        return _core->client->reconnectsAnyThread();
    }

    /// @brief Installs the handler run after every successful connect, the
    ///        first included.
    ///
    /// Stored on the loop, and run there: after the requests held while the
    /// socket was down have been sent, and before the reconnect handler is
    /// posted. A handler that throws is logged; the connection carries on.
    /// @param handler Callable run on the backend's I/O loop. Pass `nullptr`
    ///                to clear.
    void setConnectHandler(const std::function<void()>& handler) override {
        _loop->post([core = _core, handler] { core->client->setConnectHandler(handler); });
    }

    /// @brief Installs the handler run when an established connection drops.
    ///
    /// Stored on the loop, and run there: once per drop, before the pending
    /// calls are failed and before any reconnect is scheduled, so an observer
    /// sees the outage even when the retry that follows connects at once. It
    /// does not run for a connect attempt that fails, nor for the backend's
    /// own close. A handler that throws is logged; the backend carries on.
    /// @param handler Callable run on the backend's I/O loop. Pass `nullptr`
    ///                to clear.
    void setDisconnectHandler(const std::function<void()>& handler) override {
        _loop->post([core = _core, handler] { core->client->setDisconnectHandler(handler); });
    }

    /// @brief Installs the handler each server-initiated event is posted to.
    ///        See `IBackend::setEventHandler`.
    ///
    /// Installed before this returns, so every event read after it reaches
    /// @p handler: a caller may install it and at once ask the server for
    /// events. Callable from any thread: the handler is held under a mutex,
    /// and an event already being delivered keeps the handler it was read
    /// with. An `event` envelope is recognised by its kind before any reply
    /// matching, so whatever its `callId`, it never settles a call. Events are
    /// posted to @p exec in the order they arrived.
    /// @param handler Callable posted to @p exec once per event. Pass
    ///                `nullptr` to clear.
    /// @param exec    Executor the handler is posted to. Borrowed: it must
    ///                outlive the installation. May be null only when
    ///                @p handler is.
    void setEventHandler(std::function<void(::morph::wire::EventBody)> handler,
                         ::morph::exec::IExecutor* exec) override {
        _core->client->setEventHandler(std::move(handler), exec);
    }

    /// @brief Installs the session stamped onto every control envelope this
    ///        backend subsequently builds (`register`, `registerShared`,
    ///        `attach`, `assign`, `deregister`, `instances`). See
    ///        `IBackend::setSession`.
    ///
    /// Stored on the loop, which stamps every control envelope as it files
    /// it: a verb called after this, from the same thread, carries it.
    /// @param session Session to stamp; typically pushed by `Bridge::setDefaultSession()`.
    void setSession(::morph::session::Context session) override {
        _loop->post(
            [core = _core, session = std::move(session)]() mutable { core->client->setSession(std::move(session)); });
    }

private:
    /// @brief Waits on the calling thread for the reply to the request @p ask
    ///        sends, settled on the loop.
    ///
    /// The answer's owner is an executor local to this call, which the
    /// calling thread pumps while it waits: the attach and the delivery are
    /// both tasks of it, so the waiting thread is the one place they run.
    /// @tparam T   The answer's type.
    /// @tparam Ask Callable taking the waiter (`morph::exec::IExecutor&`) and
    ///         returning a `Completion<T>` delivered on it.
    /// @param what Verb name for the error message.
    /// @param ask  Sends the request, naming the waiter as the answer's owner.
    /// @return The settled value.
    /// @throws std::runtime_error on the loop's own thread, when the loop has
    ///         stopped, on a disconnect, or with the server's refusal.
    template <typename T, typename Ask>
    T awaitReply(std::string_view what, Ask ask) {
        if (_loop->runningHere()) {
            throw std::runtime_error(std::string{what} +
                                     " failed: a synchronous call cannot wait on the I/O loop's own thread");
        }
        ::morph::exec::MainThreadExecutor waiter;
        auto completion = ask(static_cast<::morph::exec::IExecutor&>(waiter));
        std::optional<T> value;
        std::exception_ptr error;
        bool done = false;
        waiter.post([&completion, &value, &error, &done] {
            completion
                .then([&value, &done](const T& settled) {
                    value.emplace(settled);
                    done = true;
                })
                .onError([&error, &done](const std::exception_ptr& failure) {
                    error = failure;
                    done = true;
                });
        });
        // The request was posted to the loop before this round trip, so a
        // loop that runs it has filed the request too, and will answer it or
        // reject it when it closes. A stopped loop drops both unrun.
        bool alive = false;
        _loop->runAndWait([&alive] { alive = true; });
        if (!alive) {
            throw std::runtime_error(std::string{what} + " failed: the I/O loop has stopped");
        }
        // runFor pumps until its deadline even once `done` is set, so it is
        // only the wait between replies, kept short.
        while (!done) {
            if (!waiter.runOnce()) {
                waiter.runFor(std::chrono::milliseconds{1});
            }
        }
        if (error) {
            try {
                std::rethrow_exception(error);
            } catch (const ::morph::backend::DisconnectedError&) {
                throw std::runtime_error(std::string{what} + " failed: disconnected");
            }
        }
        return std::move(*value);
    }

    /// @brief A completion and the state that settles it, delivered on @p exec.
    /// @tparam T   The settled value's type.
    /// @param exec Executor the continuation is delivered on.
    /// @return The completion, and its state.
    template <class T>
    static std::pair<::morph::async::Completion<T>, std::shared_ptr<::morph::async::detail::CompletionState<T>>>
    completionOn(::morph::exec::IExecutor* exec) {
        auto state = std::make_shared<::morph::async::detail::CompletionState<T>>();
        return {::morph::async::Completion<T>{state, exec}, state};
    }

    void start() {
        _loop->post([core = _core] { core->client->start(); });
    }

    /// @brief The transport the protocol client runs over: the connection, the
    ///        backoff timer and the connect waiters, touched only on the loop.
    ///
    /// Held by `shared_ptr` from the backend and from every flow and task on
    /// the loop, so a flow that resumes after the backend is gone finds it
    /// closed and ends. It never reaches the backend object itself.
    struct Core final : ::morph::backend::detail::ITransport, std::enable_shared_from_this<Core> {
        Core(::morph::exec::IoLoop& ioLoop, ::morph::net::detail::ParsedWsUrl target, Config config)
            : loop{ioLoop},
              url{std::move(target)},
              cfg{config},
              client{std::make_shared<::morph::backend::detail::ProtocolClient>(
                  *this, ::morph::backend::detail::ProtocolClientConfig::from(config, "SocketBackend"))} {}

        void open() override {
            if (!closed) {
                loop.loop().spawn(attemptFlow(shared_from_this()));
            }
        }

        bool send(std::string frame, ::morph::backend::detail::FrameKind kind) override {
            noteOwner("SocketBackend::send");
            if (!conn) {
                return false;
            }
            auto const opcode = kind == ::morph::backend::detail::FrameKind::Binary
                                    ? ::morph::net::detail::WsOpcode::kBinary
                                    : ::morph::net::detail::WsOpcode::kText;
            return ::morph::net::detail::enqueueFrame(
                conn, ::morph::net::detail::encodeWsFrame(opcode, frame, /*mask=*/true));
        }

        void armReconnect(std::chrono::milliseconds delay) override {
            noteOwner("SocketBackend::reconnect");
            backoffTimer = loop.loop().addTimer(
                ::morph::async::detail::saturatingDeadline(loop.loop().clock().now(), delay), &Core::onBackoff, this);
        }

        void wake() noexcept override {
            try {
                loop.post([weak = weak_from_this()] {
                    if (auto const live = weak.lock()) {
                        live->client->drainStops();
                    }
                });
            } catch (...) {  // NOLINT(bugprone-empty-catch): a stop callback must not throw
                // The loop could not take the task: the server is not told,
                // and the call runs to its end there, as without a cancel.
            }
        }

        void noteOwner(char const* site) const noexcept override {
            ::morph::exec::detail::noteOwner(site, loop.loop(), loop.runningHere());
        }

        /// The backoff timer's callback. `close()` retires the timer, so the
        /// core it points at is alive whenever it runs.
        static void onBackoff(void* corePtr) {
            auto& self = *static_cast<Core*>(corePtr);
            self.backoffTimer = {};
            self.client->onReconnectDue();
        }

        void addConnectWaiter(const std::shared_ptr<std::promise<void>>& waiter) {
            noteOwner("SocketBackend::waitForConnected");
            if (client->connectedAnyThread()) {
                waiter->set_value();
                return;
            }
            if (!closed) {
                connectWaiters.push_back(waiter);
            }
        }

        /// The handshake completed: the client runs its connect, then the waiters are released.
        void onConnected() {
            client->onOpened();
            for (auto const& waiter : std::exchange(connectWaiters, {})) {
                waiter->set_value();
            }
        }

        /// An attempt ended, connected or not: the connection goes, and the client decides what follows.
        void onAttemptEnded() {
            if (conn) {
                ::morph::net::detail::closeAfterFlush(conn);
                conn.reset();
            }
            client->onClosed();
        }

        /// Ends everything: the connection, the backoff, the waiters, every
        /// pending call. Idempotent. After it, no flow touches the backend.
        void close() {
            noteOwner("SocketBackend::close");
            if (closed) {
                return;
            }
            closed = true;
            static_cast<void>(loop.loop().cancelTimer(backoffTimer));
            if (conn) {
                // After the frames already queued are written, not instead of
                // them: the owner's `cancelPending` runs just before this
                // close, and the cancels and deregisters it queued are what
                // tell the server to stop work nobody will read. The read flow
                // sees `closed` and stops dispatching meanwhile; the write is
                // still bounded by `sendTimeout`.
                ::morph::net::detail::closeAfterFlush(conn);
                conn.reset();
            }
            connectWaiters.clear();
            client->close();
        }

        /// Handles every complete frame @p reader holds.
        /// @return `false` when the connection should stop reading (peer sent
        ///         Close, a protocol error, or this backend closed meanwhile).
        bool drainFrames(const std::shared_ptr<::morph::net::detail::LoopConnection>& connection,
                         ::morph::net::detail::WsFrameReader& reader) {
            MORPH_ZONE("SocketBackend::drainFrames");
            using ::morph::net::detail::WsOpcode;
            for (;;) {
                std::optional<::morph::net::detail::WsFrame> frame;
                try {
                    frame = reader.tryExtractFrame();
                } catch (const std::exception&) {
                    return false;
                }
                if (!frame) {
                    return true;
                }
                if (frame->opcode == WsOpcode::kClose) {
                    static_cast<void>(::morph::net::detail::enqueueFrame(
                        connection, ::morph::net::detail::encodeWsFrame(WsOpcode::kClose, frame->payload, true)));
                    return false;
                }
                if (frame->opcode == WsOpcode::kPing) {
                    static_cast<void>(::morph::net::detail::enqueueFrame(
                        connection, ::morph::net::detail::encodeWsFrame(WsOpcode::kPong, frame->payload, true)));
                    continue;
                }
                if (frame->opcode == WsOpcode::kBinary && !::morph::wire::detail::isValidUtf8(frame->payload)) {
                    // The check the reader gives a text message: failing it
                    // ends the connection as an invalid text message does.
                    return false;
                }
                if (frame->opcode == WsOpcode::kText || frame->opcode == WsOpcode::kBinary) {
                    client->onMessage(frame->payload);
                    // A settle may have run user code that destroyed the
                    // backend, closing this core.
                    if (closed) {
                        return false;
                    }
                }
            }
        }

        /// One connection attempt, start to end: dial, handshake, read until
        /// the connection ends, then decide whether to try again.
        static ::core::async::Task<void> attemptFlow(std::shared_ptr<Core> self) {
            {
                ::core::net::DialOptions options;
                options.connectTimeout = self->cfg.connectTimeout;
                auto dialed = co_await ::core::net::connect(&self->loop.loop(), self->url.dialHost(), self->url.port,
                                                            &::core::net::defaultAsyncResolver(), options);
                if (self->closed) {
                    co_return;
                }
                if (dialed) {
                    auto connection = std::make_shared<::morph::net::detail::LoopConnection>(
                        self->loop.loop(), std::move(*dialed), self->cfg.sendTimeout);
                    self->conn = connection;
                    std::string const key = ::morph::net::detail::generateClientKey();
                    static_cast<void>(::morph::net::detail::enqueueFrame(
                        connection, ::morph::net::detail::buildClientHandshakeRequest(self->url, key)));
                    auto header =
                        co_await ::morph::net::detail::readHeaderBlockAsync(connection, self->cfg.handshakeTimeout);
                    if (self->closed) {
                        co_return;
                    }
                    bool verified = false;
                    if (header) {
                        try {
                            ::morph::net::detail::verifyServerHandshakeResponse(header->header, key);
                            verified = true;
                        } catch (const std::exception&) {  // NOLINT(bugprone-empty-catch)
                            // A failed connect, like any other: see below.
                        }
                    }
                    if (verified) {
                        self->onConnected();
                        // Client role: RFC 6455 §5.1 forbids a server from
                        // masking the frames it sends, so this reader must
                        // reject a masked one.
                        ::morph::net::detail::WsFrameReader reader{/*expectMasked=*/false};
                        reader.feed(header->leftover);
                        ::morph::net::detail::ReadBuffer buf;
                        while (self->drainFrames(connection, reader) && !connection->closed) {
                            auto const got = co_await connection->socket->read(buf.space());
                            if (self->closed || !got || *got == 0) {
                                break;
                            }
                            reader.feed(buf.received(*got));
                        }
                    }
                    if (self->closed) {
                        co_return;
                    }
                }
            }
            self->onAttemptEnded();
        }

        ::morph::exec::IoLoop& loop;
        ::morph::net::detail::ParsedWsUrl url;
        Config cfg;
        bool closed{false};
        ::core::net::TimerId backoffTimer{};
        std::shared_ptr<::morph::net::detail::LoopConnection> conn;
        std::vector<std::shared_ptr<std::promise<void>>> connectWaiters;
        /// The protocol: every table, state and handler.
        std::shared_ptr<::morph::backend::detail::ProtocolClient> client;
    };

    /// Parsed before anything else is built, so a bad URL throws before a
    /// loop of the backend's own is started.
    ::morph::net::detail::ParsedWsUrl _url;
    /// Present only for the owning constructor; destroyed after everything
    /// below, once the destructor has closed the core on it.
    std::unique_ptr<::morph::exec::IoLoop> _ownedLoop;
    ::morph::exec::IoLoop* _loop;
    std::shared_ptr<Core> _core;
};

}  // namespace morph::net
