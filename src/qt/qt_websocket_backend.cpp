// SPDX-License-Identifier: Apache-2.0

#include <QCoreApplication>
#include <QEventLoop>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <limits>
#include <memory>
#include <morph/core/detail/utf8_validator.hpp>
#include <morph/core/wire.hpp>
#include <morph/qt/qt_websocket_backend.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace morph::qt {

namespace {

template <class T>
using StateOf = std::shared_ptr<::morph::async::detail::CompletionState<T>>;

/// A completion and the state that settles it, delivered on @p exec.
template <class T>
std::pair<::morph::async::Completion<T>, StateOf<T>> completionOn(::morph::exec::IExecutor* exec) {
    auto state = std::make_shared<::morph::async::detail::CompletionState<T>>();
    return {::morph::async::Completion<T>{state, exec}, state};
}

/// @p delay as the interval a `QTimer` takes: at most `INT_MAX` milliseconds, about 24 days, so a delay meant as
/// "practically never" is not cut to a short one.
std::chrono::milliseconds timerInterval(std::chrono::milliseconds delay) {
    return std::clamp(delay, std::chrono::milliseconds{0}, std::chrono::milliseconds{std::numeric_limits<int>::max()});
}

}  // namespace

QtWebSocketBackend::QtWebSocketBackend(QUrl serverUrl, ::morph::model::detail::ActionDispatcher& /*dispatcher*/,
                                       ::morph::model::detail::ModelRegistryFactory& /*registry*/,
#ifndef QT_NO_SSL
                                       std::optional<QSslConfiguration> tls,
#endif
                                       Config cfg)
    : _serverUrl{std::move(serverUrl)},
      _handshakeTimeout{cfg.handshakeTimeout},
      _client{std::make_shared<::morph::backend::detail::ProtocolClient>(
          static_cast<::morph::backend::detail::ITransport&>(*this),
          ::morph::backend::detail::ProtocolClientConfig::from(cfg, "QtWebSocketBackend"))} {
#ifndef QT_NO_SSL
    if (tls.has_value()) {
        _socket.setSslConfiguration(*tls);
    }
#endif
    _reconnectTimer.setSingleShot(true);
    QObject::connect(&_reconnectTimer, &QTimer::timeout, [this] { _client->onReconnectDue(); });
    _handshakeTimer.setSingleShot(true);
    // The abort ends the attempt through `disconnected`, like a refused one.
    QObject::connect(&_handshakeTimer, &QTimer::timeout, [this] { _socket.abort(); });
    _cancelWake.setSingleShot(true);
    _cancelWake.setInterval(0);
    _refusedWake.setSingleShot(true);
    _refusedWake.setInterval(0);
    QObject::connect(&_refusedWake, &QTimer::timeout, [this] {
        if (_client->state() == ::morph::backend::detail::ProtocolClient::State::Connecting) {
            _client->onClosed();
        }
    });
    QObject::connect(&_cancelWake, &QTimer::timeout, [this] { _client->drainStops(); });
    QObject::connect(&_socket, &QWebSocket::connected, [this] {
        _handshakeTimer.stop();
        _client->onOpened();
    });
    // Every attempt ends here once, the failed ones included, except one `open` finds refused at once.
    QObject::connect(&_socket, &QWebSocket::disconnected, [this] {
        _handshakeTimer.stop();
        _client->onClosed();
    });
    QObject::connect(&_socket, &QWebSocket::textMessageReceived,
                     [this](const QString& msg) { _client->onMessage(msg.toStdString()); });
    // A binary message carries an envelope too, held to the UTF-8 check a text
    // message gets inside QWebSocket, which closes with 1007 when it fails.
    QObject::connect(&_socket, &QWebSocket::binaryMessageReceived, [this](const QByteArray& bytes) {
        std::string_view const message{bytes.constData(), static_cast<std::size_t>(bytes.size())};
        if (!::morph::wire::detail::isValidUtf8(message)) {
            _socket.close(QWebSocketProtocol::CloseCodeWrongDatatype, QStringLiteral("invalid UTF-8"));
            return;
        }
        _client->onMessage(message);
    });
    _client->start();
}

// NOLINTNEXTLINE(bugprone-exception-escape): settling a sent call's completion reaches a `bad_weak_ptr` throw in the analysis; a failure in teardown has no recovery, so terminating is the outcome.
QtWebSocketBackend::~QtWebSocketBackend() {
    _reconnectTimer.stop();
    _handshakeTimer.stop();
    _cancelWake.stop();
    _refusedWake.stop();
    // No slot may reach the client once its owner is going.
    _socket.disconnect();
    // Hands the frames already queued -- the cancels the owner's cancelPending
    // sent just before -- to the TCP socket before the abort discards them.
    // Never blocks: what the kernel will not take now is lost.
    _socket.flush();
    // Sends TCP RST without attempting the close handshake.
    _socket.abort();
    // Settles every call: an execute already sent with DisconnectedAfterSendError, the rest with DisconnectedError.
    _client->close();
    // Drain the event queue so Qt's internal WebSocket state machine fully settles
    // before _socket's QObject destructor runs its own cleanup.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents | QEventLoop::ExcludeSocketNotifiers);
}

void QtWebSocketBackend::open() {
    if (_handshakeTimeout.count() > 0) {
        // Qt bounds the TCP connect and nothing after it: a peer that accepts and never answers the upgrade would
        // hold the attempt for ever.
        _handshakeTimer.start(timerInterval(_handshakeTimeout));
    }
    _socket.open(_serverUrl);
    if (_socket.state() == QAbstractSocket::UnconnectedState) {
        // Refused before it began (a scheme that is not ws or wss, no TLS support): QWebSocket reports an error and
        // never `disconnected`. Queued, because the client is not called back from inside its own `open`.
        _handshakeTimer.stop();
        _refusedWake.start();
    }
}

bool QtWebSocketBackend::send(std::string frame, ::morph::backend::detail::FrameKind kind) {
    if (_socket.state() != QAbstractSocket::ConnectedState) {
        return false;
    }
    if (kind == ::morph::backend::detail::FrameKind::Binary) {
        // The UTF-8 bytes as they are: no conversion to UTF-16 and back.
        _socket.sendBinaryMessage(QByteArray{frame.data(), static_cast<qsizetype>(frame.size())});
    } else {
        _socket.sendTextMessage(QString::fromStdString(frame));
    }
    return true;
}

void QtWebSocketBackend::armReconnect(std::chrono::milliseconds delay) { _reconnectTimer.start(timerInterval(delay)); }

void QtWebSocketBackend::wake() noexcept {
    // The member-name overload, not a functor: it allocates nothing, and the
    // timer's `start` slot runs on the timer's own thread, the socket's.
    static_cast<void>(QMetaObject::invokeMethod(&_cancelWake, "start", Qt::QueuedConnection));
}

void QtWebSocketBackend::noteOwner(char const* site) const noexcept {
    // A QObject's state belongs to the thread it lives on.
    static_cast<void>(site);
    assert(QThread::currentThread() == _socket.thread() && "QtWebSocketBackend used off its socket's thread");
}

bool QtWebSocketBackend::waitForConnected(int timeoutMs) {
    if (_client->connectedAnyThread()) {
        return true;
    }
    QEventLoop loop;
    // Connected after the constructor's own `connected` slot, so the client
    // already counts as connected when this one quits the loop.
    QObject::connect(&_socket, &QWebSocket::connected, &loop, &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    loop.exec();
    return _client->connectedAnyThread();
}

::morph::exec::detail::ModelId QtWebSocketBackend::registerModel(
    const std::string& /*typeId*/,
    std::function<std::unique_ptr<::morph::model::detail::IModelHolder>()> /*factory*/) {
    throw std::logic_error("QtWebSocketBackend::registerModel: registration is a round trip; use bindModel");
}

::morph::async::Completion<::morph::exec::detail::ModelId> QtWebSocketBackend::bindModel(
    ::morph::backend::detail::BindRequest request, ::morph::exec::IExecutor& cbExec) {
    auto [completion, state] = completionOn<::morph::exec::detail::ModelId>(&cbExec);
    _client->bind(request, std::move(state));
    return std::move(completion);
}

void QtWebSocketBackend::assignPrimary(::morph::exec::detail::ModelId /*mid*/, const std::string& /*typeId*/,
                                       std::string_view /*primary*/) {
    throw std::logic_error("QtWebSocketBackend::assignPrimary: an assign is a round trip; use promoteModel");
}

::morph::async::Completion<::morph::exec::detail::ModelId> QtWebSocketBackend::promoteModel(
    ::morph::backend::detail::PromoteRequest request, ::morph::exec::IExecutor& cbExec) {
    auto [completion, state] = completionOn<::morph::exec::detail::ModelId>(&cbExec);
    _client->promote(std::move(request), std::move(state));
    return std::move(completion);
}

std::vector<std::string> QtWebSocketBackend::listInstances(const std::string& /*typeId*/) {
    throw std::logic_error("QtWebSocketBackend::listInstances: a listing is a round trip; use instances");
}

::morph::async::Completion<std::vector<std::string>> QtWebSocketBackend::instances(const std::string& typeId,
                                                                                   ::morph::exec::IExecutor& cbExec) {
    auto [completion, state] = completionOn<std::vector<std::string>>(&cbExec);
    _client->instances(typeId, std::move(state));
    return std::move(completion);
}

::morph::async::Completion<::morph::wire::Envelope> QtWebSocketBackend::request(::morph::wire::Envelope envelope,
                                                                                ::morph::exec::IExecutor& cbExec) {
    auto [completion, state] = completionOn<::morph::wire::Envelope>(&cbExec);
    _client->request(std::move(envelope), std::move(state));
    return std::move(completion);
}

::morph::async::Completion<::morph::wire::ProtocolNegotiationResult> QtWebSocketBackend::negotiateProtocolVersion(
    ::morph::exec::IExecutor& replyExec) {
    auto [completion, state] = completionOn<::morph::wire::ProtocolNegotiationResult>(&replyExec);
    _client->negotiate(std::move(state));
    return std::move(completion);
}

void QtWebSocketBackend::deregisterModel(::morph::exec::detail::ModelId mid) { _client->deregister(mid); }

::morph::async::Completion<std::shared_ptr<void>> QtWebSocketBackend::execute(
    ::morph::exec::detail::ModelId mid, ::morph::backend::detail::ActionCall call, ::morph::exec::IExecutor* cbExec) {
    auto [completion, state] = completionOn<std::shared_ptr<void>>(cbExec);
    ::morph::wire::Envelope env;
    env.kind = "execute";
    env.modelId = mid.v;
    env.modelType = call.modelTypeId;
    env.actionType = call.actionTypeId;
    env.body = call.serializeBody();
    env.session = ::morph::backend::detail::sessionOf(call.session);
    _client->execute(std::move(env), std::move(state), call.deserializeResult, call.stopSource);
    return std::move(completion);
}

void QtWebSocketBackend::cancelPending(const std::exception_ptr& exc) { _client->cancelPending(exc); }

void QtWebSocketBackend::setReconnectHandler(std::function<void()> handler, ::morph::exec::IExecutor* exec) {
    _client->setReconnectHandler(std::move(handler), exec);
}

std::optional<std::uint64_t> QtWebSocketBackend::reconnectCount() const noexcept {
    return _client->reconnectsAnyThread();
}

void QtWebSocketBackend::setConnectHandler(const std::function<void()>& handler) {
    _client->setConnectHandler(handler);
}

void QtWebSocketBackend::setDisconnectHandler(const std::function<void()>& handler) {
    _client->setDisconnectHandler(handler);
}

void QtWebSocketBackend::setEventHandler(std::function<void(::morph::wire::EventBody)> handler,
                                         ::morph::exec::IExecutor* exec) {
    _client->setEventHandler(std::move(handler), exec);
}

void QtWebSocketBackend::setSession(::morph::session::Context session) { _client->setSession(std::move(session)); }

}  // namespace morph::qt
