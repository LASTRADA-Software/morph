// SPDX-License-Identifier: Apache-2.0

#pragma once
#ifndef QT_NO_SSL
#include <QSslConfiguration>
#endif
#include <QTimer>
#include <QUrl>
#include <QWebSocket>
#include <chrono>
#include <functional>
#include <memory>
#include <morph/attributes.hpp>
#include <morph/core/backend.hpp>
#include <morph/core/detail/protocol_client.hpp>
#include <morph/core/envelope_transport.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/wire.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace morph::qt {

/// @brief Reconnect tuning for `QtWebSocketBackend`.
///
/// Declared outside `QtWebSocketBackend` so its default initialisers are fully
/// parsed before any constructor default argument that names `Config{}` is
/// evaluated (same rationale as `morph::offline::NetworkMonitorConfig`).
struct QtWebSocketBackendConfig {
    /// @brief Whether to attempt automatic reconnect after an unsolicited disconnect.
    bool reconnectEnabled = true;

    /// @brief Whether to keep retrying when the first connect never reaches the server, on the same backoff as a
    ///        reconnect. Off by default: a client that starts before its server is usually misconfigured, and
    ///        failing fast says so. A process that may start before its server, such as an agent's MCP server,
    ///        turns it on. While it retries, requests and private binds are held across every failed attempt and sent
    ///        once one succeeds (during a reconnect, by contrast, they are rejected at the next failed attempt). The
    ///        blocking structural verbs (`registerModel`, `registerModelWithContext`) are refused on this backend
    ///        whatever the setting, so they neither wait for the connect nor throw because of it. Needs
    ///        `reconnectEnabled`: with that off, the first failed connect is final either way.
    bool retryFirstConnect = false;

    /// @brief Delay before the first reconnect attempt after a disconnect.
    std::chrono::milliseconds initialReconnectDelay = std::chrono::milliseconds{500};

    /// @brief Upper bound on the exponential backoff between reconnect attempts.
    std::chrono::milliseconds maxReconnectDelay = std::chrono::seconds{30};

    /// @brief Multiplier applied to the delay after each failed attempt.
    double backoffMultiplier = 2.0;

    /// @brief Time an attempt may take, from the dial to the server's answer to the WebSocket upgrade, before it is
    ///        aborted and counts as a failed connect. `0` = disabled.
    ///
    /// Without it, a peer that accepts the TCP connection and never answers, such as a load balancer whose backend is
    /// down, would hold the attempt, and with it every reconnect, for ever.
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

    /// @brief Whether the `"hello"` offers `wire::kCapabilityBinaryFrames`, so
    ///        that this backend writes binary frames once the server's reply
    ///        names it.
    ///
    /// The backend reads both opcodes whatever this says, a binary message
    /// held to the UTF-8 check a text one gets. See "Binary frames" in
    /// docs/spec/core/wire.md.
    bool binaryFrames = true;

    /// @brief The application release this client is, and the server releases it accepts.
    ///
    /// Stated in the `"hello"`, and calls wait for its reply. When the server refuses this client, or `accepts`
    /// refuses the server, every call on the connection fails with the `model::ActionRefusal`, until a reconnect
    /// finds a server that is accepted. Absent: nothing is stated or checked. See docs/spec/core/release.md.
    std::optional<::morph::release::Agreement> release;
};

/// @brief `IBackend` implementation that communicates with a `RemoteServer` over WebSocket.
///
/// Every request is asynchronous and nothing blocks the Qt thread: a request
/// carries a fresh non-zero `callId`, its pending entry is filed under it, and
/// the matching reply settles that entry from the `textMessageReceived` slot.
/// The caller's `Completion` is delivered on the executor the caller names.
/// The request verbs are `execute()`, `bindModel()`/`promoteModel()` (the
/// structural registration surface, `docs/spec/core/backend.md`),
/// `instances()` and `negotiateProtocolVersion()`. A bind issued before the
/// socket is up leaves its handler unbound; a call made through it is held by
/// the `Bridge` and dispatched when the bind settles.
///
/// The synchronous `IBackend` verbs that would have to wait for a reply —
/// `registerModel()`, `assignPrimary()`, `listInstances()` — throw
/// `std::logic_error` naming their completion form: waiting would mean
/// spinning a nested event loop on the Qt thread, which a WASM main thread
/// cannot do at all.
///
/// Everything this backend keeps — the socket, the pending tables — belongs to
/// the thread the socket lives on, as Qt's own objects do: every verb is called
/// there (the `Bridge`'s owner is that thread) and every reply slot runs there,
/// so none of it takes a lock. A debug build asserts it at each site.
/// `deregisterModel()` is fire-and-forget: it sends the message and files
/// nothing, so its reply is dropped as one no call waits for.
///
/// @par TLS
/// Pass a `QSslConfiguration` to enable `wss://`. Build it with `tlsVerifyingConfig()`
/// (CA-verified — the recommended production default) or `tlsPinnedConfig()`
/// (pinned-certificate — the correct choice for a self-signed deployment), both in
/// `qt_tls.hpp`. `tlsInsecureNoVerify()` disables peer verification entirely and is
/// for local development and tests only — see security.md's "Transport security" section.
///
/// @par SSL-less Qt builds (`QT_NO_SSL`, including the standard Qt-for-WebAssembly build)
/// The constructor's `tls` parameter does not exist at all
/// when Qt itself was configured without SSL — `QSslConfiguration` isn't a type
/// Qt provides in that configuration, so there is no value to accept or ignore.
/// `wss://` still works on such a build regardless: in a WASM/browser
/// deployment the browser terminates TLS before Qt's `QWebSocket` ever sees
/// the connection, so the only thing genuinely unavailable is the ability to
/// *configure* TLS from C++ (client certificates, pinning, etc.) — plain
/// `wss://` and `ws://` both still connect normally.
///
/// @par Threading
/// Must be used from the Qt event loop thread. Every verb and the internal
/// message handler are called on that thread.
class QtWebSocketBackend : public ::morph::backend::detail::IBackend,
                           public ::morph::backend::IEnvelopeTransport,
                           private ::morph::backend::detail::ITransport {
public:
    /// @brief Alias for the reconnect configuration struct.
    using Config = QtWebSocketBackendConfig;

    /// @brief Constructs the backend and opens a WebSocket connection to @p serverUrl.
    ///
    /// @param serverUrl   `ws://` or `wss://` URL of the remote `RemoteServer`.
    /// @param dispatcher  Action dispatcher (defaults to the process-level singleton).
    /// @param registry    Model registry (defaults to the process-level singleton).
#ifndef QT_NO_SSL
    /// @param tls         If non-null, enables TLS and applies this configuration. Not
    ///                    declared at all on an SSL-less Qt build (`QT_NO_SSL`) — see
    ///                    the class doc comment's "SSL-less Qt builds" section.
#endif
    /// @param cfg         Reconnect tuning. Default: enabled, 500ms initial / 30s cap, 2x backoff.
    explicit QtWebSocketBackend(
        QUrl serverUrl,
        ::morph::model::detail::ActionDispatcher& dispatcher = ::morph::model::detail::defaultDispatcher(),
        ::morph::model::detail::ModelRegistryFactory& registry = ::morph::model::detail::defaultRegistry(),
#ifndef QT_NO_SSL
        std::optional<QSslConfiguration> tls = std::nullopt,
#endif
        Config cfg = Config{});

    /// @brief Constructs the backend without naming the dispatcher/registry pair.
    ///
    /// `QtWebSocketBackend` never actually uses its `dispatcher`/`registry`
    /// constructor parameters (model construction is delegated to the server —
    /// see `registerModel()`'s doc comment); the main constructor still accepts
    /// them, positioned before `tls`/`cfg`, purely for API-shape parity with
    /// other backends. That forces a caller who only wants to set `cfg` (e.g.
    /// `Config::reconnectEnabled`) to spell out
    /// `morph::model::detail::defaultDispatcher()`/`defaultRegistry()` explicitly
    /// to reach the parameters after them — reaching into a `detail::` namespace
    /// for no functional reason. This overload skips straight to `tls`/`cfg`.
    /// @param serverUrl `ws://` or `wss://` URL of the remote `RemoteServer`.
    /// @param tls       If non-null, enables TLS and applies this configuration. Not
    ///                  declared at all on an SSL-less Qt build (`QT_NO_SSL`) — see
    ///                  the class doc comment's "SSL-less Qt builds" section.
    /// @param cfg       Reconnect tuning. Default: enabled, 500ms initial / 30s cap, 2x backoff.
#ifndef QT_NO_SSL
    explicit QtWebSocketBackend(QUrl serverUrl, std::optional<QSslConfiguration> tls, Config cfg = Config{})
        : QtWebSocketBackend(std::move(serverUrl), ::morph::model::detail::defaultDispatcher(),
                             ::morph::model::detail::defaultRegistry(), std::move(tls), cfg) {}
#endif

    /// @brief Constructs the backend without naming the dispatcher/registry pair or TLS.
    ///
    /// See the `(serverUrl, tls, cfg)` overload's doc comment for why this
    /// exists. Equivalent to that overload with `tls = std::nullopt` on an
    /// SSL-enabled Qt build, or to the main constructor's defaults on an
    /// SSL-less (`QT_NO_SSL`) build, where there is no `tls` parameter to skip.
    /// @param serverUrl `ws://` or `wss://` URL of the remote `RemoteServer`.
    /// @param cfg       Reconnect tuning. Default: enabled, 500ms initial / 30s cap, 2x backoff.
    explicit QtWebSocketBackend(QUrl serverUrl, Config cfg)
        : QtWebSocketBackend(std::move(serverUrl), ::morph::model::detail::defaultDispatcher(),
                             ::morph::model::detail::defaultRegistry(),
#ifndef QT_NO_SSL
                             std::nullopt,
#endif
                             cfg) {
    }

    /// @brief Closes the socket and cleans up pending operations.
    ~QtWebSocketBackend() override;

    // Neither copyable nor movable: the backend owns a QWebSocket bound to this
    // object's address through Qt's signal/slot connections, and its pending-call
    // maps are keyed to callbacks that capture `this`.
    QtWebSocketBackend(const QtWebSocketBackend&) = delete;
    QtWebSocketBackend& operator=(const QtWebSocketBackend&) = delete;
    QtWebSocketBackend(QtWebSocketBackend&&) = delete;
    QtWebSocketBackend& operator=(QtWebSocketBackend&&) = delete;

    /// @brief Pumps the Qt event loop until the socket is connected or @p timeoutMs elapses.
    ///
    /// Must be called on the Qt event loop thread after construction. It spins
    /// a local `QEventLoop`, which a WASM main thread cannot do: a WASM client
    /// binds without waiting (a bind issued before the socket is up is queued)
    /// or reacts to `setConnectHandler`.
    ///
    /// @param timeoutMs Maximum time to wait in milliseconds.
    /// @return `true` if connected before the timeout, `false` otherwise.
    bool waitForConnected(int timeoutMs = 5000);

    /// @brief Sends a `"hello"` envelope to the server and classifies its reply.
    ///
    /// Intended to be sent once, after the socket connects and before any
    /// `bindModel`/`execute`; nothing enforces that ordering. The reply also
    /// says whether the server honours `"cancel"` and takes the raw body form;
    /// `Config::helloOnConnect` already sends a `"hello"` on every connect,
    /// so this one is for a caller that wants the answer. Once called,
    /// `"hello"` is re-sent on every reconnect even with `helloOnConnect` off,
    /// since a new connection may reach a different server.
    ///
    /// @param replyExec Executor the answer is delivered on. Borrowed: it must
    ///        outlive the returned `Completion`.
    /// @return A `Completion` resolved with `Negotiated` if the server accepted
    ///         `kProtocolVersion`, or `LegacyPeer` if it does not understand
    ///         `"hello"`; rejected with a `std::runtime_error` if the server
    ///         rejects the version, and with `backend::DisconnectedError` if the
    ///         socket is not connected or drops before the reply.
    [[nodiscard]] ::morph::async::Completion<::morph::wire::ProtocolNegotiationResult> negotiateProtocolVersion(
        ::morph::exec::IExecutor& replyExec MORPH_LIFETIMEBOUND);

    /// @brief Refuses: this backend registers only through `bindModel`.
    ///
    /// A registration is a round trip, and answering it synchronously would
    /// mean blocking the Qt thread until the reply. `bindModel` with an empty
    /// `primary` sends the same `register` envelope and settles a `Completion`.
    /// The model is constructed by the server from its own registry, so this
    /// backend never uses a factory.
    /// @param typeId  Unused.
    /// @param factory Unused.
    /// @return Never returns.
    /// @throws std::logic_error always.
    ::morph::exec::detail::ModelId registerModel(
        const std::string& typeId,
        std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()> factory) override;

    /// @brief Acquires a model instance over the wire, settled by the server's reply.
    ///
    /// The structural registration surface (`IBackend::bindModel`). The
    /// request's shape selects the envelope:
    ///
    /// | `primary` | `current` | Envelope sent |
    /// |---|---|---|
    /// | empty | `0` | `register` (private) |
    /// | empty | non-zero | `deregister` of `current`, then `register` |
    /// | non-empty | `0` | `register` with `shared` (register-or-attach) |
    /// | non-empty | non-zero | `attach`, naming `current` |
    ///
    /// Each carries a fresh `callId` from the counter `execute()` uses and the
    /// installed session; `request.contextKey` rides on every shape, since the
    /// server constructs the holder itself and the key is the only channel by
    /// which the instance's identity (and so its action log) reaches it.
    ///
    /// A **private** registration issued before the socket has finished
    /// connecting is queued rather than failed: exactly the ordering a
    /// single-threaded WASM client must use, since it can never wait for the
    /// connection to settle. The queued request is sent — with a call-id
    /// assigned at that point — the moment `connected` fires next, first
    /// connect included, in FIFO order. If the backend is torn down first,
    /// `cancelPending` rejects each queued entry exactly once. Once no further
    /// connect will be attempted — a first open refused with
    /// `retryFirstConnect` off, or a drop with `reconnectEnabled` off — a
    /// private bind rejects at once with `backend::DisconnectedError`. A keyed
    /// bind on a disconnected socket rejects at once with
    /// `backend::DisconnectedError` too: it may re-point a live instance, and
    /// replaying that against a later connection would attach from a
    /// `current` that connection never issued. A server's `err` reply rejects
    /// with `"register failed: <message>"` (`"attach failed: ..."` for an
    /// attach).
    ///
    /// @param request Owning bind request; moved from. `request.factory` is
    ///                unused — the server instantiates the model from
    ///                `request.typeId`.
    /// @param cbExec  Executor the continuation is delivered on. Borrowed: it
    ///                must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the bound `ModelId`, or rejected
    ///         with the failure.
    ::morph::async::Completion<::morph::exec::detail::ModelId> bindModel(::morph::backend::detail::BindRequest request,
                                                                         ::morph::exec::IExecutor& cbExec) override;

    /// @brief Refuses: this backend promotes only through `promoteModel`.
    ///
    /// Same reason as `registerModel`: an `assign` is a round trip.
    /// @param mid     Unused.
    /// @param typeId  Unused.
    /// @param primary Unused.
    /// @throws std::logic_error always.
    void assignPrimary(::morph::exec::detail::ModelId mid, const std::string& typeId,
                       std::string_view primary) override;

    /// @brief Files a live server-side instance under a key, settled by the server's reply.
    ///
    /// The structural counterpart of `assignPrimary` (`IBackend::promoteModel`):
    /// sends the `assign` envelope with a fresh `callId` and returns an
    /// unsettled `Completion`. The documented no-op cases (empty `primary`,
    /// zero `mid`) resolve with @p request's `mid` without sending anything,
    /// matching `IBackend::promoteModel`. A disconnected socket rejects with
    /// `backend::DisconnectedError`, and an `err` reply with
    /// `"assign failed: <message>"`.
    ///
    /// @param request Owning promote request; moved from.
    /// @param cbExec  Executor the continuation is delivered on. Borrowed: it
    ///                must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the promoted `ModelId`, or rejected
    ///         with the failure.
    ::morph::async::Completion<::morph::exec::detail::ModelId> promoteModel(
        ::morph::backend::detail::PromoteRequest request, ::morph::exec::IExecutor& cbExec) override;

    /// @brief Refuses: this backend lists instances only through `instances`.
    ///
    /// Same reason as `registerModel`: an `instances` request is a round trip.
    /// @param typeId Unused.
    /// @return Never returns.
    /// @throws std::logic_error always.
    std::vector<std::string> listInstances(const std::string& typeId) override;

    /// @brief Asks the server for the live shared primary keys of @p typeId.
    ///
    /// Sends an `instances` envelope with a fresh `callId`; the reply settles
    /// the returned `Completion`. A disconnected socket rejects with
    /// `backend::DisconnectedError`.
    /// @param typeId String type-id to enumerate.
    /// @param cbExec Executor the answer is delivered on. Borrowed: it must
    ///        outlive the returned `Completion`.
    /// @return A `Completion` resolved with the canonical key strings of the
    ///         live shared instances, or rejected with the server's error, a
    ///         decode failure, or `backend::DisconnectedError`.
    ::morph::async::Completion<std::vector<std::string>> instances(const std::string& typeId,
                                                                   ::morph::exec::IExecutor& cbExec) override;

    /// @brief Sends one request envelope of a kind the other verbs do not build (`IEnvelopeTransport::request`)
    ///        and settles with its reply.
    ///
    /// The envelope gets a fresh `callId` and keeps the session it carries. Made while the socket is not connected,
    /// it is held and sent at the next connect, the first included, as a private bind is; `cancelPending`, a drop
    /// and the destructor reject what is pending or held. Once no further connect will be attempted (a first open
    /// refused with `retryFirstConnect` off, or a drop with `reconnectEnabled` off), it rejects at once instead. On
    /// the socket's thread.
    /// @param envelope The request; its `callId` is replaced.
    /// @param cbExec   Executor the answer is delivered on. Borrowed: it must outlive the returned `Completion`.
    /// @return A `Completion` resolved with the reply envelope, `ok` or `err`; rejected with
    ///         `backend::DisconnectedError` when the connection drops before the reply or the request is cancelled.
    ::morph::async::Completion<::morph::wire::Envelope> request(::morph::wire::Envelope envelope,
                                                                ::morph::exec::IExecutor& cbExec) override;

    /// @brief Sends a `deregister` message fire-and-forget (does not wait for a reply).
    ///
    /// Nothing waits for the acknowledgement, so it is safe from a destructor.
    /// The server performs no connection-scoped cleanup: an undelivered or lost
    /// `deregister` leaves the model registered on the server indefinitely.
    ///
    /// The request carries a real, non-zero `callId` from the counter every
    /// other request uses; it is filed nowhere, so its reply is dropped. While
    /// the socket is down, nothing is sent.
    ///
    /// @param mid Id of the model to remove on the server.
    void deregisterModel(::morph::exec::detail::ModelId mid) override;

    /// @brief Sends an `execute` message and returns a `Completion` that resolves on reply.
    ///
    /// Assigns a monotonically increasing call-id so that concurrent calls can be
    /// matched to their replies. The `Completion` callbacks are posted via @p cbExec.
    ///
    /// @param mid    Target model id on the server.
    /// @param call   Bundled action; `serializeAction` and `deserializeResult` are used.
    /// @param cbExec Executor for delivering the completion callbacks.
    /// @return Completion resolved asynchronously when the server reply arrives;
    ///         rejected with `backend::DisconnectedError` when the socket is not
    ///         connected, so nothing was sent, and with
    ///         `backend::DisconnectedAfterSendError` when it drops, or the backend
    ///         is destroyed, after the call was sent and before its reply.
    ::morph::async::Completion<std::shared_ptr<void>> execute(::morph::exec::detail::ModelId mid,
                                                              ::morph::backend::detail::ActionCall call,
                                                              ::morph::exec::IExecutor* cbExec) override;

    /// @brief No-op — this backend holds no local model objects.
    void notifyBackendChanged() override {}

    /// @brief Rejects every in-flight request's `Completion` with @p exc —
    ///        executes, binds (queued ones included), promotes, instance
    ///        listings and the `hello` alike.
    ///
    /// Called by `Bridge::switchBackend()` on the outgoing backend, by `~Bridge`,
    /// and internally when the socket disconnects. Late replies arriving for
    /// already-cancelled call ids are dropped silently.
    ///
    /// @param exc Exception delivered to every pending completion's error sink.
    void cancelPending(const std::exception_ptr& exc) override;

    /// @brief Installs the handler `Bridge` uses to re-register handlers after a reconnect.
    /// @param handler Callable posted to @p exec after every successful
    ///                reconnect. Pass `nullptr` to clear.
    /// @param exec    Executor the handler runs on. Borrowed: it must outlive
    ///                the installation.
    void setReconnectHandler(std::function<void()> handler, ::morph::exec::IExecutor* exec) override;

    /// @brief How many times the socket has been re-established. Safe from any thread.
    /// @return The count.
    [[nodiscard]] std::optional<std::uint64_t> reconnectCount() const noexcept override;

    /// @brief Installs a handler invoked on every successful connect, including the first.
    ///
    /// Runs after the `"hello"` and the calls held for the connect have been
    /// sent, and before the reconnect handler is posted. A handler that throws
    /// is logged; the connection carries on.
    /// @param handler Callable invoked on the Qt thread after every successful connect
    ///                (first and subsequent). Pass `nullptr` to clear.
    void setConnectHandler(const std::function<void()>& handler) override;

    /// @brief Installs a handler invoked when an established connection drops.
    ///
    /// Runs once per drop, before the pending calls are failed and before any
    /// reconnect is scheduled, so an observer sees the outage even when a
    /// retry follows immediately. It does not run for a connect attempt that
    /// fails, nor for the backend's own teardown. A handler that throws is
    /// logged; the backend carries on.
    /// @param handler Callable invoked on the Qt thread when an established
    ///                connection drops. Pass `nullptr` to clear.
    void setDisconnectHandler(const std::function<void()>& handler) override;

    /// @brief Installs the handler each server-initiated event is posted to.
    ///        See `IBackend::setEventHandler`.
    ///
    /// An `event` envelope is recognised by its kind before any reply
    /// matching, so whatever its `callId`, it never settles a call. Events are
    /// posted to @p exec in the order they arrived. Callable from any thread:
    /// the handler is held under a mutex, and an event already being delivered
    /// keeps the handler it was read with.
    /// @param handler Callable posted to @p exec once per event. Pass
    ///                `nullptr` to clear.
    /// @param exec    Executor the handler is posted to. Borrowed: it must
    ///                outlive the installation. May be null only when
    ///                @p handler is.
    void setEventHandler(std::function<void(::morph::wire::EventBody)> handler,
                         ::morph::exec::IExecutor* exec) override;

    /// @brief Installs the session stamped onto every control envelope this
    ///        backend subsequently builds (`register`, `registerShared`,
    ///        `attach`, `assign`, `deregister`). See `IBackend::setSession`.
    /// @param session Session to stamp; typically pushed by `Bridge::setDefaultSession()`.
    void setSession(::morph::session::Context session) override;

private:
    void open() override;
    bool send(std::string frame, ::morph::backend::detail::FrameKind kind) override;
    void armReconnect(std::chrono::milliseconds delay) override;
    void wake() noexcept override;
    void noteOwner(char const* site) const noexcept override;

    QUrl _serverUrl;
    std::chrono::milliseconds _handshakeTimeout;
    QWebSocket _socket;
    QTimer _reconnectTimer;
    /// Aborts an attempt the server does not answer in `QtWebSocketBackendConfig::handshakeTimeout`.
    QTimer _handshakeTimer;
    /// Zero-interval single shot whose `timeout` runs the client's stop drain
    /// on the socket's thread; `wake` starts it from any thread.
    QTimer _cancelWake;
    /// Zero-interval single shot that reports an attempt refused before it
    /// began as closed, outside the client's own `open`.
    QTimer _refusedWake;
    /// The protocol: every table, state and handler. Touched on the socket's
    /// thread, except its event handler and connected flag.
    std::shared_ptr<::morph::backend::detail::ProtocolClient> _client;
};

}  // namespace morph::qt
