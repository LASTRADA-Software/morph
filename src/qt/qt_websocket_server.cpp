// SPDX-License-Identifier: Apache-2.0

#include <QByteArray>
#include <QCoreApplication>
#include <QHostAddress>
#include <QMetaObject>
#include <QPointer>
#include <QString>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <memory>
#include <morph/core/connection_writer.hpp>
#include <morph/core/detail/saturating_deadline.hpp>
#include <morph/core/detail/utf8_validator.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/profiler.hpp>
#include <morph/qt/qt_executor.hpp>
#include <morph/qt/qt_websocket_server.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace morph::qt {

namespace {

/// How long the server waits after a failed accept before it accepts again.
constexpr std::chrono::milliseconds kAcceptRetry{50};

/// @p delay as the interval a `QTimer` takes: at most `INT_MAX` milliseconds, about 24 days, so a limit meant as
/// "practically never" is not cut to a short one.
std::chrono::milliseconds timerInterval(std::chrono::milliseconds delay) {
    return std::clamp(delay, std::chrono::milliseconds{0}, std::chrono::milliseconds{std::numeric_limits<int>::max()});
}

}  // namespace

QtWebSocketServer::QtWebSocketServer(::morph::backend::RemoteServer& server, quint16 port,
#ifndef QT_NO_SSL
                                     std::optional<QSslConfiguration> tls,
#endif
                                     QtWebSocketServerConfig cfg, QObject* parent)
    : QObject{parent},
      _server{server},
      _requestedPort{port},
      _cfg{std::move(cfg)},
#ifndef QT_NO_SSL
      _wsServer{QStringLiteral("morph"),
                tls.has_value() ? QWebSocketServer::SecureMode : QWebSocketServer::NonSecureMode, this},
#else
      _wsServer{QStringLiteral("morph"), QWebSocketServer::NonSecureMode, this},
#endif
      _housekeepingTimer{this} {
#ifndef QT_NO_SSL
    if (tls.has_value()) {
        _wsServer.setSslConfiguration(*tls);
    }
#endif
    connect(&_wsServer, &QWebSocketServer::newConnection, this, &QtWebSocketServer::onNewConnection);
    connect(&_wsServer, &QWebSocketServer::acceptError, this, &QtWebSocketServer::onAcceptError);
    if (sweeps()) {
        connect(&_housekeepingTimer, &QTimer::timeout, this, &QtWebSocketServer::onHousekeepingTick);
    }
}

bool QtWebSocketServer::sweeps() const { return _cfg.idleTimeout.count() > 0 || _cfg.sendTimeout.count() > 0; }

void QtWebSocketServer::onAcceptError(QAbstractSocket::SocketError error) {
    ::morph::log::logWarn("[QtWebSocketServer] a connection was not accepted (error {}): {}", static_cast<int>(error),
                          _wsServer.errorString().toStdString());
    // Qt has paused accepting by now and leaves resuming to the owner. Most causes pass: descriptors are freed, or the
    // peer that went away before it was accepted is gone from the queue.
    QTimer::singleShot(kAcceptRetry, this, [this] {
        if (_wsServer.isListening() && !_acceptingEnded) {
            _wsServer.resumeAccepting();
        }
    });
}

QtWebSocketServer::~QtWebSocketServer() { close(); }

bool QtWebSocketServer::listen() {
#ifndef QT_NO_SSL
    const bool hasTls = _wsServer.secureMode() == QWebSocketServer::SecureMode;
#else
    // QWebSocketServer::SecureMode doesn't exist on an SSL-less Qt build, and
    // the constructor above always constructs in NonSecureMode in that case.
    const bool hasTls = false;
#endif
    if (!_cfg.bindAddress.isLoopback() && !hasTls && !_cfg.allowPlaintextExposure) {
        ::morph::log::logError(
            "[qt_websocket_server] listen() refused: bindAddress=" + _cfg.bindAddress.toString().toStdString() +
            " is not loopback and no TLS configuration was supplied. Pass a QSslConfiguration, or set "
            "QtWebSocketServerConfig::allowPlaintextExposure = true to deliberately serve plaintext off-host.");
        return false;
    }
    if (!_wsServer.listen(_cfg.bindAddress, _requestedPort)) {
        return false;
    }
    _acceptingEnded = false;
    // A table's state is sent in parts of 1 MiB of text, which its JSON envelope can make up to twice as long.
    if (constexpr std::size_t kLargestRequest = std::size_t{2} << 20U; _cfg.maxMessageBytes < kLargestRequest) {
        ::morph::log::logWarn(
            "[qt_websocket_server] maxMessageBytes is {}: file uploads need about 345 KiB and saved table states up "
            "to "
            "{}, and a message of more than twice the cap closes its connection",
            _cfg.maxMessageBytes, kLargestRequest);
    }
    // Here, not in the constructor: close() stops the sweep, and a server that listens again needs it again.
    if (sweeps()) {
        _housekeepingTimer.start(1000);  // 1s sweep granularity — see ClientState::lastActivity doc comment
    }
    _server.wakeJobs();
    return true;
}

quint16 QtWebSocketServer::port() const { return _wsServer.serverPort(); }

void QtWebSocketServer::close() {
    _wsServer.close();
    _housekeepingTimer.stop();
    // Disconnect the onDisconnected slot first to prevent re-entrant modification of _clients
    // during the abort/deleteLater sequence below.
    for (auto& [socket, state] : _clients) {
        socket->disconnect(this);
        _server.closeConnection(state.cid);
        if (state.handshakeTimer != nullptr) {
            state.handshakeTimer->stop();
            state.handshakeTimer->deleteLater();
        }
        forgetConnection(state);
        socket->abort();
        socket->deleteLater();
    }
    _clients.clear();
}

bool QtWebSocketServer::closeGracefully(std::chrono::milliseconds deadline) {
    auto const absoluteDeadline =
        ::morph::async::detail::saturatingDeadline(std::chrono::steady_clock::now(), deadline);

    // Step 1: stop taking new connections. Only while listening: Qt has no socket to pause otherwise.
    _acceptingEnded = true;
    if (_wsServer.isListening()) {
        _wsServer.pauseAccepting();
    }
    // Step 2: new register/execute envelopes now fail fast on every existing
    // connection.
    _server.beginShutdown();

    // Step 3: wait for in-flight replies without blocking the event loop.
    // drainedWithin answers on the server's strand and delivers the answer on
    // the Qt thread, through `replyExec`; pumping processEvents until it
    // arrives also runs the reply callbacks RemoteServer already queued via
    // QMetaObject::invokeMethod (see onTextMessage), which is what actually
    // delivers those replies over the still-open sockets. `replyExec` posts to
    // the application object rather than to this server, and the handler
    // holds it, so an answer settled after this method stops waiting -- or
    // after this server is gone -- still posts to a live executor and target.
    struct DrainAnswer {
        std::atomic<bool> settled{false};
        std::atomic<bool> drained{false};
    };
    auto const answer = std::make_shared<DrainAnswer>();
    auto const budget = std::max(
        std::chrono::milliseconds{0},
        std::chrono::duration_cast<std::chrono::milliseconds>(absoluteDeadline - std::chrono::steady_clock::now()));
    auto const replyExec = std::make_shared<QtExecutor>(QCoreApplication::instance());
    _server.drainedWithin(budget, *replyExec).then([answer, replyExec](bool drainedNow) {
        answer->drained.store(drainedNow);
        answer->settled.store(true);
    });
    while (!answer->settled.load() && std::chrono::steady_clock::now() < absoluteDeadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    bool const drained = answer->drained.load();

    // The in-flight count reaches zero a hair before the model strand's reply
    // callback actually reaches the Qt event queue (the execute's `complete`
    // posts the decrement, then invokes `reply`), and actually
    // delivering that reply over the socket needs a couple more event-loop
    // round trips beyond that (this side's write, then the peer's read). Give
    // a reply that just landed a short, bounded window to flush before this
    // method starts sending close frames out from under it — bounded by
    // whatever is left of `deadline` so a caller's budget is never exceeded.
    auto const settleDeadline =
        std::min(absoluteDeadline, std::chrono::steady_clock::now() + std::chrono::milliseconds{50});
    while (std::chrono::steady_clock::now() < settleDeadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }

    // Step 4: whatever is still connected gets a proper close frame instead
    // of an abort, so the client can tell an orderly stop from a crash.
    // Snapshot the sockets first (same reason as onHousekeepingTick's toClose
    // vector below): closing an idle, already-primed loopback socket can
    // complete synchronously, reentrantly firing onDisconnected -- which
    // erases from _clients -- while this loop is still iterating it.
    std::vector<QWebSocket*> toClose;
    toClose.reserve(_clients.size());
    for (const auto& entry : _clients) {
        toClose.push_back(entry.first);
    }
    for (auto* socket : toClose) {
        socket->close(QWebSocketProtocol::CloseCodeGoingAway, QStringLiteral("server shutting down"));
    }

    // Let whatever remains of the deadline flush the close handshake over the
    // event loop before the hard stop below reclaims any stragglers. If the
    // drain step above already consumed the whole deadline, this loop body
    // never runs and close() below fires immediately.
    while (!_clients.empty() && std::chrono::steady_clock::now() < absoluteDeadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }

    // Step 5: hard stop for stragglers — identical to today's close() (also
    // reclaims each remaining client's connection scope).
    close();
    return drained;
}

void QtWebSocketServer::onNewConnection() {
    MORPH_ZONE("QtWebSocketServer::accept");
    QWebSocket* socket = _wsServer.nextPendingConnection();
    if (socket == nullptr) {
        return;
    }
    if (_cfg.maxConnections != 0 && _clients.size() >= _cfg.maxConnections) {
        // To the client this looks exactly like the server being down -- the
        // one piece of information that would actually explain the symptom
        // (the configured cap was hit) otherwise never reaches an operator.
        ::morph::log::logWarn("[QtWebSocketServer] connection refused: at maxConnections ({}/{})", _clients.size(),
                              _cfg.maxConnections);
        socket->close();
        socket->deleteLater();
        return;
    }
    // Qt reassembles a whole message before onTextMessage sees it, and its own limit is close to 2 GiB, so the check
    // there alone would let one message make this server hold far more than the cap. Twice the cap, and not the cap,
    // because the check counts UTF-8 bytes of the reassembled text: a message somewhat over the cap still reaches it
    // and gets an err reply its caller can match, while a larger one is closed (1009) as it arrives.
    {
        quint64 const qtMessageMax = QWebSocket::maxIncomingMessageSize();
        quint64 const messageLimit =
            _cfg.maxMessageBytes > qtMessageMax / 2 ? qtMessageMax : quint64{_cfg.maxMessageBytes} * 2;
        socket->setMaxAllowedIncomingMessageSize(messageLimit);
        socket->setMaxAllowedIncomingFrameSize(std::min(messageLimit, QWebSocket::maxIncomingFrameSize()));
    }
    connect(socket, &QWebSocket::textMessageReceived, this, &QtWebSocketServer::onTextMessage);
    connect(socket, &QWebSocket::binaryMessageReceived, this, &QtWebSocketServer::onBinaryMessage);
    // Every data frame is activity for `idleTimeout`, a binary one too, whatever is then done with it, and each
    // fragment of a message as it arrives. A ping from the peer is answered inside QWebSocket, which has no signal
    // for it, so it cannot count.
    auto const active = [this, socket] {
        if (auto const iter = _clients.find(socket); iter != _clients.end()) {
            iter->second.lastActivity = std::chrono::steady_clock::now();
        }
    };
    connect(socket, &QWebSocket::textFrameReceived, this, [active](QString const&, bool) { active(); });
    connect(socket, &QWebSocket::binaryFrameReceived, this, [active](QByteArray const&, bool) { active(); });
    connect(socket, &QWebSocket::disconnected, this, &QtWebSocketServer::onDisconnected);
    connect(socket, &QWebSocket::bytesWritten, this, &QtWebSocketServer::onBytesWritten);

    ClientState state;
    state.socket = socket;
    state.tokens = static_cast<double>(_cfg.messagesPerSecond);  // full bucket: an immediate burst is allowed
    state.lastRefill = std::chrono::steady_clock::now();
    state.lastActivity = state.lastRefill;
    state.cid = _server.openConnection();

    // +1: this connection is admitted but not yet in `_clients` at this point.
    ::morph::log::logInfo("[QtWebSocketServer] connection {} accepted ({} live)", state.cid, _clients.size() + 1);

    if (_cfg.handshakeTimeout.count() > 0) {
        // Qt parent-child ownership: `this` owns the timer and deletes it, and every path that
        // drops the reference calls deleteLater() first (see the handshakeTimer handling below).
        // cppcoreguidelines-owning-memory has no model of that convention -- it flags any raw
        // `new` bound to a non-gsl::owner pointer. Suppressed here rather than for the
        // whole directory: this is the only such site in src/, and a directory-wide disable would
        // turn the check off for a future `new` that really is unowned.
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory) — QObject parent owns this
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, socket] {
            if (_clients.contains(socket)) {
                socket->close();
            }
        });
        timer->start(timerInterval(_cfg.handshakeTimeout));
        state.handshakeTimer = timer;
    }

#ifndef QT_NO_SSL
    if (_wsServer.secureMode() == QWebSocketServer::SecureMode) {
        state.tls = findTlsSocket(socket);
        if (state.tls.isNull()) {
            ::morph::log::logWarn(
                "[QtWebSocketServer] connection {}: TLS socket not found; its backlog counts "
                "only plaintext not yet encrypted, so a slow reader is not held back",
                state.cid);
        }
    }
#endif
    if (_cfg.sendTimeout.count() > 0) {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory) — QObject parent owns this
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, socket] { onSendTimer(socket); });
        state.sendTimer = timer;
    }

    auto const cid = state.cid;
    auto const backlog = state.backlog;
    _clients.emplace(socket, std::move(state));

    // QWebSocketServer hands over a socket whose upgrade is already complete,
    // so a frame written from here on cannot precede the handshake response.
    QPointer<QtWebSocketServer> const self{this};
    QPointer<QWebSocket> const weakSocket{socket};
    _server.setConnectionWriter(
        cid, ::morph::backend::ConnectionWriter{
                 .write =
                     [self, weakSocket, backlog](std::string envelope) {
                         // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks): Qt owns the queued callable.
                         if (!queueEnvelope(self, weakSocket, backlog, std::move(envelope))) {
                             throw std::runtime_error("no Qt application to write the connection from");
                         }
                     },
                 .backlog = [backlog] { return backlog->load(); },
                 .binaryFrames =
                     [self, weakSocket](bool binary) {
                         // Queued like a frame, so it lands after the frames
                         // already on their way, the hello reply among them.
                         auto* app = QCoreApplication::instance();
                         if (app == nullptr) {
                             return;
                         }
                         QMetaObject::invokeMethod(
                             app,
                             [self, weakSocket, binary] {
                                 if (self) {
                                     self->setBinaryFrames(weakSocket.data(), binary);
                                 }
                             },
                             Qt::QueuedConnection);
                     }});
    MORPH_PLOT("QtWebSocketServer::connections", _clients.size());
}

bool QtWebSocketServer::queueEnvelope(QPointer<QtWebSocketServer> const& server, QPointer<QWebSocket> const& socket,
                                      std::shared_ptr<std::atomic<std::size_t>> const& backlog, std::string envelope) {
    auto* app = QCoreApplication::instance();
    if (app == nullptr) {
        return false;
    }
    std::size_t const counted = envelope.size();
    // Before the queueing, so a backlog read on the server strand already
    // covers a frame still on its way to the Qt thread.
    backlog->fetch_add(counted);
    // Qt owns the queued callable and deletes it once it ran or was dropped.
    bool const queued = QMetaObject::invokeMethod(
        app,
        [server, socket, backlog, counted, envelope = std::move(envelope)]() {
            MORPH_ZONE("QtWebSocketServer::sendReply");
            if (server && socket) {
                auto iter = server->_clients.find(socket.data());
                if (iter != server->_clients.end()) {
                    server->writeCounted(socket.data(), iter->second, envelope);
                    return;
                }
            }
            backlog->fetch_sub(counted);
        },
        Qt::QueuedConnection);
    if (!queued) {
        backlog->fetch_sub(counted);
    }
    return queued;
}

void QtWebSocketServer::writeNow(QWebSocket* socket, ClientState& state, std::string const& envelope) {
    state.backlog->fetch_add(envelope.size());
    writeCounted(socket, state, envelope);
}

void QtWebSocketServer::writeCounted(QWebSocket* socket, ClientState& state, std::string const& envelope) {
    qint64 const sent =
        state.binaryFrames
            // The UTF-8 bytes as they are: no conversion to UTF-16 and back.
            ? socket->sendBinaryMessage(QByteArray{envelope.data(), static_cast<qsizetype>(envelope.size())})
            : socket->sendTextMessage(QString::fromStdString(envelope));
    if (sent <= 0) {
        // Not connected any more: nothing reached the socket.
        releaseBacklog(state, envelope.size());
        return;
    }
    bool const wasIdle = !state.unwritten.oldest().has_value();
    state.unwritten.push(pendingBytes(state), envelope.size(), std::chrono::steady_clock::now());
    if (wasIdle) {
        armSendTimer(state);
    }
}

void QtWebSocketServer::releaseBacklog(ClientState const& state, std::size_t bytes) {
    if (bytes == 0) {
        return;
    }
    // Judged from the value this subtraction replaced, so of several releases
    // that pass the bound together exactly one reports it. A second report,
    // after other threads lift the count again, is harmless: the server sends
    // nothing when no resync is owed.
    std::size_t const before = state.backlog->fetch_sub(bytes);
    bool const crossed =
        before >= ::morph::backend::kEventBacklogLow && before - bytes < ::morph::backend::kEventBacklogLow;
    if (crossed && state.socket != nullptr && state.socket->state() == QAbstractSocket::ConnectedState) {
        _server.connectionDrained(state.cid);
    }
}

void QtWebSocketServer::onBytesWritten(qint64 bytes) {
    auto* socket = qobject_cast<QWebSocket*>(sender());
    if (socket == nullptr) {
        return;
    }
    auto iter = _clients.find(socket);
    if (iter == _clients.end()) {
        return;
    }
    ClientState& state = iter->second;
    if (bytes > 0) {
        state.lastProgress = std::chrono::steady_clock::now();
    }
    std::size_t const released = state.unwritten.written(bytes, pendingBytes(state));
    if (released != 0) {
        releaseBacklog(state, released);
        armSendTimer(state);
    }
}

void QtWebSocketServer::armSendTimer(ClientState& state) const {
    if (state.sendTimer == nullptr) {
        return;
    }
    auto const oldest = state.unwritten.oldest();
    if (!oldest) {
        state.sendTimer->stop();
        return;
    }
    auto const due = sendDue(state, *oldest);
    auto const remaining = std::chrono::ceil<std::chrono::milliseconds>(due - std::chrono::steady_clock::now());
    state.sendTimer->start(timerInterval(remaining));
}

std::chrono::steady_clock::time_point QtWebSocketServer::sendDue(
    ClientState const& state, std::chrono::steady_clock::time_point waitingSince) const {
    return ::morph::async::detail::saturatingDeadline(std::max(waitingSince, state.lastProgress), _cfg.sendTimeout);
}

void QtWebSocketServer::onSendTimer(QWebSocket* socket) {
    auto iter = _clients.find(socket);
    if (iter == _clients.end()) {
        return;
    }
    ClientState& state = iter->second;
    auto const oldest = state.unwritten.oldest();
    if (!oldest) {
        return;
    }
    if (std::chrono::steady_clock::now() < sendDue(state, *oldest)) {
        armSendTimer(state);
        return;
    }
    abortUnread(socket, state);
}

void QtWebSocketServer::abortUnread(QWebSocket* socket, ClientState const& state) const {
    ::morph::log::logWarn("[QtWebSocketServer] connection {} closed: send timeout, {} bytes unwritten after {} ms",
                          state.cid, pendingBytes(state), _cfg.sendTimeout.count());
    // An abort, not a close: a close frame would queue behind what the peer
    // is not reading. It may disconnect synchronously, erasing `state`.
    socket->abort();
}

void QtWebSocketServer::forgetConnection(ClientState& state) {
    if (state.sendTimer != nullptr) {
        state.sendTimer->stop();
        state.sendTimer->deleteLater();
        state.sendTimer = nullptr;
    }
    state.backlog->fetch_sub(state.unwritten.clear());
}

qint64 QtWebSocketServer::pendingBytes(ClientState const& state) {
    qint64 pending = state.socket->bytesToWrite();
#ifndef QT_NO_SSL
    if (!state.tls.isNull()) {
        pending += state.tls->encryptedBytesToWrite();
    }
#endif
    return pending;
}

#ifndef QT_NO_SSL
QSslSocket* QtWebSocketServer::findTlsSocket(QWebSocket const* socket) const {
    // `QWebSocket` does not expose the socket it wraps. A `SecureMode`
    // `QWebSocketServer` accepts through a `QSslServer` it owns, which parents
    // each socket it accepts, so the socket is among the server's
    // descendants; the connection's two endpoints pick it out.
    for (auto* candidate : _wsServer.findChildren<QSslSocket*>()) {
        if (candidate->peerPort() == socket->peerPort() && candidate->peerAddress() == socket->peerAddress() &&
            candidate->localPort() == socket->localPort() && candidate->localAddress() == socket->localAddress()) {
            return candidate;
        }
    }
    return nullptr;
}
#endif

bool QtWebSocketServer::consumeToken(ClientState& state) const {
    if (_cfg.messagesPerSecond == 0) {
        return true;  // unbounded (today's behavior)
    }
    auto const now = std::chrono::steady_clock::now();
    double const elapsedSeconds = std::chrono::duration<double>(now - state.lastRefill).count();
    state.lastRefill = now;
    auto const capacity = static_cast<double>(_cfg.messagesPerSecond);
    state.tokens = std::min(capacity, state.tokens + (elapsedSeconds * capacity));
    if (state.tokens < 1.0) {
        return false;
    }
    state.tokens -= 1.0;
    return true;
}

void QtWebSocketServer::onTextMessage(const QString& message) {
    MORPH_ZONE("QtWebSocketServer::onTextMessage");
    auto* socket = qobject_cast<QWebSocket*>(sender());
    if (socket == nullptr) {
        return;
    }
    // The one UTF-16 -> UTF-8 conversion of this frame: the size cap, the
    // call-id peek and the dispatched string all read these bytes, because on
    // a busy server the conversions run on the thread that owns every socket.
    handleMessage(socket, message.toUtf8());
}

void QtWebSocketServer::onBinaryMessage(const QByteArray& message) {
    MORPH_ZONE("QtWebSocketServer::onBinaryMessage");
    auto* socket = qobject_cast<QWebSocket*>(sender());
    if (socket == nullptr) {
        return;
    }
    if (!::morph::wire::detail::isValidUtf8(
            std::string_view{message.constData(), static_cast<std::size_t>(message.size())})) {
        socket->close(QWebSocketProtocol::CloseCodeWrongDatatype, QStringLiteral("invalid UTF-8"));
        return;
    }
    handleMessage(socket, message);
}

void QtWebSocketServer::setBinaryFrames(QWebSocket* socket, bool binary) {
    auto iter = _clients.find(socket);
    if (socket != nullptr && iter != _clients.end()) {
        iter->second.binaryFrames = binary;
    }
}

void QtWebSocketServer::handleMessage(QWebSocket* socket, const QByteArray& utf8) {
    auto iter = _clients.find(socket);
    if (iter == _clients.end()) {
        return;  // disconnected/untracked socket; drop
    }
    ClientState& state = iter->second;
    state.lastActivity = std::chrono::steady_clock::now();
    if (state.handshakeTimer != nullptr) {
        state.handshakeTimer->stop();
        state.handshakeTimer->deleteLater();
        state.handshakeTimer = nullptr;
    }

    const auto peekedCallId = [&utf8] {
        // Address the rejection to the call it answers. The frame is never
        // decoded (that is the point of the cap), so the id is recovered by a
        // bounded prefix scan. Replying with a zeroed callId would be worse
        // than useless: `callId == 0` is the client's synchronous-reply
        // discriminator, so the error would resume some unrelated parked
        // register/deregister with a reply meant for an execute, while the
        // execute that triggered it still never resolves.
        return ::morph::wire::detail::peekCallId(
            std::string_view{utf8.constData(), static_cast<std::size_t>(utf8.size())});
    };

    if (std::cmp_greater(utf8.size(), _cfg.maxMessageBytes)) {
        writeNow(socket, state,
                 ::morph::wire::encode(::morph::wire::makeErr("message exceeds maxMessageBytes", peekedCallId())));
        return;
    }

    if (!consumeToken(state)) {
        // Over the per-connection rate limit. The frame is not executed, but it
        // *is* answered: dropping it silently left a pending client Completion
        // for an `execute` with nothing to resolve it, so the caller hung
        // unless it had armed `LimitPolicy::executeTimeout` (off by default).
        // A reply costs nothing at the protocol level and turns that hang into
        // an ordinary error the caller's `.onError(...)` already handles --
        // the same reply-without-full-decode pattern the maxMessageBytes
        // branch above uses. The connection stays open: rate limiting throttles
        // a client, it does not evict one.
        writeNow(socket, state, ::morph::wire::encode(::morph::wire::makeErr("rate limited", peekedCallId())));
        return;
    }

    // A reply counts toward the connection's backlog like an event, and is
    // never held back.
    QPointer<QtWebSocketServer> const self{this};
    QPointer<QWebSocket> const weakSocket{socket};
    _server.handle(
        std::string{utf8.constData(), static_cast<std::size_t>(utf8.size())},
        [self, weakSocket, backlog = state.backlog](const std::string& reply) {
            // queueEnvelope's queued callable is owned by Qt, which the analyzer cannot see; it reports the leak here.
            // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
            static_cast<void>(queueEnvelope(self, weakSocket, backlog, reply));
        },
        state.cid);
}

void QtWebSocketServer::onDisconnected() {
    MORPH_ZONE("QtWebSocketServer::disconnect");
    auto* socket = qobject_cast<QWebSocket*>(sender());
    if (socket == nullptr) {
        return;
    }
    auto iter = _clients.find(socket);
    if (iter != _clients.end()) {
        // Close code and reason are only available on the socket while it is
        // still around; capture them before erase()/deleteLater() below --
        // they are the useful part of "why did that one drop?", the question
        // an operator otherwise has no way to answer from the server side.
        ::morph::log::logInfo("[QtWebSocketServer] connection {} disconnected ({} live), closeCode={} reason={}",
                              iter->second.cid, _clients.size() - 1, static_cast<int>(socket->closeCode()),
                              socket->closeReason().toStdString());
        _server.closeConnection(iter->second.cid);
        if (iter->second.handshakeTimer != nullptr) {
            iter->second.handshakeTimer->stop();
            iter->second.handshakeTimer->deleteLater();
        }
        forgetConnection(iter->second);
        _clients.erase(iter);
        MORPH_PLOT("QtWebSocketServer::connections", _clients.size());
        socket->deleteLater();
    }
}

void QtWebSocketServer::onHousekeepingTick() {
    auto const now = std::chrono::steady_clock::now();
    // Collected first: ending a connection may erase it from `_clients` before the call returns.
    std::vector<QWebSocket*> unread;
    std::vector<QWebSocket*> idle;
    for (auto& [socket, state] : _clients) {
        bool const pending = pendingBytes(state) > 0;
        if (!pending) {
            state.pendingSince.reset();
        } else if (!state.pendingSince) {
            state.pendingSince = now;
        }
        // What QWebSocket writes on its own, the pong to each ping, is no frame of this server's, so no send timer
        // runs for it; a peer that pings and never reads would otherwise grow the socket's buffer without a bound.
        if (pending && _cfg.sendTimeout.count() > 0 && now >= sendDue(state, *state.pendingSince)) {
            unread.push_back(socket);
        } else if (_cfg.idleTimeout.count() > 0 &&
                   now > ::morph::async::detail::saturatingDeadline(state.lastActivity, _cfg.idleTimeout)) {
            idle.push_back(socket);
        }
    }
    for (auto* socket : unread) {
        if (auto const iter = _clients.find(socket); iter != _clients.end()) {
            abortUnread(socket, iter->second);
        }
    }
    for (auto* socket : idle) {
        if (auto const iter = _clients.find(socket); iter != _clients.end()) {
            if (pendingBytes(iter->second) > 0) {
                // A close frame would queue behind what the peer is not reading.
                socket->abort();
            } else {
                socket->close();
            }
        }
    }
}

}  // namespace morph::qt
