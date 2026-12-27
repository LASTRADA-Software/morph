// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <core/async/StopToken.hpp>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/wire.hpp>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "reply_router.hpp"

/// @file
/// @brief The protocol a client backend speaks to a `RemoteServer`, over any
///        WebSocket transport. See docs/spec/core/protocol_client.md.

namespace morph::backend::detail {

/// @brief The WebSocket message kind an envelope is written as.
enum class FrameKind : std::uint8_t { Text, Binary };

/// @brief What `ProtocolClient` asks of the transport it runs over.
///
/// Every method runs on the transport's thread (the owner) except `wake`.
/// None calls the client inline. See "The transport interface" in
/// docs/spec/core/protocol_client.md.
class ITransport {
public:
    virtual ~ITransport() = default;
    ITransport() = default;
    ITransport(const ITransport&) = delete;
    ITransport& operator=(const ITransport&) = delete;
    ITransport(ITransport&&) = delete;
    ITransport& operator=(ITransport&&) = delete;

    /// @brief Starts one connection attempt, which ends in exactly one
    ///        `onClosed`, after an `onOpened` when it succeeded.
    virtual void open() = 0;
    /// @brief Writes one encoded envelope as one message of @p kind.
    /// @return `false` when it will not be written: no connection, or it is closing.
    virtual bool send(std::string frame, FrameKind kind) = 0;
    /// @brief Arms the one-shot timer that calls `onReconnectDue` on the owner.
    virtual void armReconnect(std::chrono::milliseconds delay) = 0;
    /// @brief From any thread: arranges for `drainStops` to run soon on the owner.
    virtual void wake() noexcept = 0;
    /// @brief The debug owner check for the entry point @p site.
    virtual void noteOwner(char const* site) const noexcept = 0;
};

/// @brief The tuning both client backends' `Config` structs carry.
struct ProtocolClientConfig {
    bool reconnectEnabled = true;
    bool retryFirstConnect = false;
    std::chrono::milliseconds initialReconnectDelay{500};
    std::chrono::milliseconds maxReconnectDelay{30000};
    double backoffMultiplier = 2.0;
    bool helloOnConnect = true;
    bool rawBody = true;
    bool binaryFrames = true;
    /// The application release the client is and the server releases it accepts; none states and checks nothing.
    std::optional<::morph::release::Agreement> release;
    /// Prefix of the client's log lines: the backend's name.
    std::string_view logName;

    /// @brief The fields of a backend's `Config` that the client reads.
    template <class Config>
    static ProtocolClientConfig from(Config const& cfg, std::string_view logName) {
        return {.reconnectEnabled = cfg.reconnectEnabled,
                .retryFirstConnect = cfg.retryFirstConnect,
                .initialReconnectDelay = cfg.initialReconnectDelay,
                .maxReconnectDelay = cfg.maxReconnectDelay,
                .backoffMultiplier = cfg.backoffMultiplier,
                .helloOnConnect = cfg.helloOnConnect,
                .rawBody = cfg.rawBody,
                .binaryFrames = cfg.binaryFrames,
                .release = cfg.release,
                .logName = logName};
    }
};

/// @brief One connection's protocol: call ids, pending and held calls, the
///        `"hello"` and what it teaches, cancels, reconnects and handlers.
///
/// A passive state machine with no thread and no timer of its own: its
/// transport calls the entry points, on the transport's thread, and it calls
/// back through `ITransport`. Every member is touched only on that thread
/// except the event handler (under its mutex), `connectedAnyThread` and a
/// pending execute's stop flag. Held by `shared_ptr`: an entry point that may
/// settle a call holds a strong reference for its duration, because a
/// continuation run inline may destroy the shell that owns the client.
class ProtocolClient : public std::enable_shared_from_this<ProtocolClient> {
public:
    /// @brief The id a bind or promote settles with.
    using ModelIdT = ::morph::exec::detail::ModelId;

    /// @brief A control call waiting for its reply. Exactly one of the two runs.
    struct PendingControl {
        std::function<void(const ::morph::wire::Envelope&)> reply;
        std::function<void(const std::exception_ptr&)> fail;
        /// Whether the envelope keeps its own session (`request`) instead of the client's.
        bool keepSession = false;
        /// Whether an `ok` reply hands this connection a reference to an instance (`register`, `attach`).
        bool binds = false;
        /// The instance an `ok` reply says was given up in exchange; 0 for none.
        std::uint64_t exchanged = 0;
    };

    /// @brief Where the client stands. See "States and their interleavings".
    enum class State : std::uint8_t { Idle, Connecting, Connected, Waiting, Over, Closed };

    /// @param transport Borrowed: valid for `wake` until `close()` returns, for the rest until the client is closed.
    /// @param cfg       The backend's tuning.
    ProtocolClient(ITransport& transport, ProtocolClientConfig cfg)
        : _transport{&transport}, _cfg{std::move(cfg)}, _delay{_cfg.initialReconnectDelay} {}

    // ── Driven by the transport ───────────────────────────────────────────

    /// @brief Starts the first attempt.
    void start() {
        _transport->noteOwner("ProtocolClient::start");
        if (_state == State::Idle) {
            _state = State::Connecting;
            open();
        }
    }

    /// @brief The handshake completed: hello, held calls, connect handler, reconnect handler.
    void onOpened() {
        _transport->noteOwner("ProtocolClient::onOpened");
        if (_state == State::Closed) {
            return;
        }
        auto const self = shared_from_this();
        bool const isReconnect = _everConnected;
        _state = State::Connected;
        _everConnected = true;
        if (isReconnect) {
            // Before `_connected`: a caller that sees the new connection sees that its ids are of the old one.
            _reconnects.fetch_add(1);
        }
        _connected.store(true);
        _delay = _cfg.initialReconnectDelay;
        if (_cfg.helloOnConnect || _negotiate) {
            // First, so the server reads the offer before any call it could answer raw or in binary.
            sendHello(nullptr);
        }
        // Set after the hello went out. What was held stays held until the reply says which release the server is.
        _judging = _cfg.release.has_value() && (_cfg.helloOnConnect || _negotiate) && _state == State::Connected;
        if (!_judging) {
            sendHeld();
        }
        runHandler(_connectHandler, "connect");
        if (isReconnect && _state == State::Connected && _reconnectHandler && _reconnectExec != nullptr) {
            // Posted, never run here: it re-binds through verbs whose replies this client delivers.
            _reconnectExec->post(_reconnectHandler);
        }
    }

    /// @brief An attempt ended: a failed connect, or an established connection that dropped.
    void onClosed() {
        _transport->noteOwner("ProtocolClient::onClosed");
        if (_state == State::Closed) {
            return;
        }
        auto const self = shared_from_this();
        bool const wasConnected = _state == State::Connected;
        _connected.store(false);
        if (wasConnected) {
            runHandler(_disconnectHandler, "disconnect");
            if (_state == State::Closed) {
                return;
            }
        }
        _sweptBinds.clear();
        _cancel = false;
        _rawBody = false;
        _binaryFrames = false;
        _judging = false;
        _refused = nullptr;
        bool const neverReached = !wasConnected && !_everConnected;
        bool const keepHeld = neverReached && _cfg.retryFirstConnect && _cfg.reconnectEnabled;
        bool const retry = keepHeld || (!neverReached && _cfg.reconnectEnabled);
        // Set before anything settles, so a call a continuation makes is held or refused by the state it will meet.
        _state = retry ? State::Waiting : State::Over;
        rejectAll(std::make_exception_ptr(DisconnectedAfterSendError{}), std::make_exception_ptr(DisconnectedError{}),
                  !keepHeld);
        if (_state == State::Waiting) {
            _transport->armReconnect(_delay);
            // Compared before the conversion back: the product of a long delay does not fit the count.
            double const next = static_cast<double>(_delay.count()) * _cfg.backoffMultiplier;
            _delay = next < static_cast<double>(_cfg.maxReconnectDelay.count())
                         ? std::chrono::milliseconds{static_cast<std::chrono::milliseconds::rep>(next)}
                         : _cfg.maxReconnectDelay;
        }
    }

    /// @brief The armed reconnect timer fired.
    void onReconnectDue() {
        _transport->noteOwner("ProtocolClient::onReconnectDue");
        if (_state == State::Waiting) {
            _state = State::Connecting;
            open();
        }
    }

    /// @brief One whole message: a text one, or a binary one that passed the UTF-8 check.
    /// @param payload The message's bytes.
    void onMessage(std::string_view payload) {
        _transport->noteOwner("ProtocolClient::onMessage");
        if (_state != State::Connected) {
            return;
        }
        auto const self = shared_from_this();
        ::morph::wire::Envelope env;
        try {
            env = ::morph::wire::decode(payload);
        } catch (const std::exception&) {
            // The callId is unreadable, so the reply cannot be matched: fail every call rather than leave one
            // waiting for a reply that may never come, and ask the server to stop the executes nobody will read.
            // The connection stays up.
            auto const error = std::make_exception_ptr(
                std::runtime_error("protocol error: server sent a message that is not a valid envelope"));
            cancelExecutesOnServer();
            rejectAll(error, error, true);
            return;
        }
        // By kind first: an event's callId names no request.
        if (routeEvent(env, [this](::morph::wire::EventBody event) { postEvent(std::move(event)); })) {
            return;
        }
        if (auto node = _executes.extract(env.callId)) {
            // Before the settle: a continuation may destroy the transport the stop callback's `wake` reaches.
            node.mapped().watch.reset();
            settleExecuteReply(*node.mapped().state, node.mapped().deserialize, env);
            return;
        }
        if (auto node = _controls.extract(env.callId)) {
            node.mapped().reply(env);
            return;
        }
        // A bind swept while the connection stayed up: nobody holds the instance its late reply names, or, refused,
        // the one it would have given up.
        if (auto const swept = _sweptBinds.extract(env.callId)) {
            if (auto const orphan = env.kind == "ok" ? env.modelId : swept.mapped(); orphan != 0) {
                deregister(ModelIdT{orphan});
            }
        }
        // Otherwise a late reply, a deregister's or a cancel's: dropped.
    }

    /// @brief Sends a `cancel` for each pending execute whose stop was requested, after a `wake`.
    void drainStops() {
        _transport->noteOwner("ProtocolClient::drainStops");
        if (_state != State::Connected || !_cancel) {
            return;
        }
        for (auto const& [callId, pending] : _executes) {
            if (pending.stopRequested && pending.stopRequested->exchange(false, std::memory_order_acquire)) {
                sendCancel(callId, pending.session);
            }
        }
    }

    /// @brief Settles everything and sends nothing. Idempotent; every entry point after it is a no-op.
    void close() {
        _transport->noteOwner("ProtocolClient::close");
        if (_state == State::Closed) {
            return;
        }
        auto const self = shared_from_this();
        _state = State::Closed;
        _connected.store(false);
        _connectHandler = nullptr;
        _disconnectHandler = nullptr;
        _reconnectHandler = nullptr;
        {
            std::scoped_lock const lock{_eventMutex};
            _eventHandler = nullptr;
        }
        rejectAll(std::make_exception_ptr(DisconnectedAfterSendError{}), std::make_exception_ptr(DisconnectedError{}),
                  true);
    }

    // ── Verbs, on the owner ───────────────────────────────────────────────

    /// @brief Sends an `execute` whose id, form and frame kind the client chooses.
    /// @param env         The envelope, body and session filled in.
    /// @param state       Settled by the reply, a drop or a sweep.
    /// @param deserialize Reads an `ok` reply's body.
    /// @param stop        The call's stop source, or null.
    void execute(::morph::wire::Envelope env,
                 std::shared_ptr<::morph::async::detail::CompletionState<std::shared_ptr<void>>> state,
                 std::shared_ptr<void> (*deserialize)(std::string_view),
                 std::shared_ptr<::core::async::StopSource> const& stop) {
        _transport->noteOwner("ProtocolClient::execute");
        if (_state != State::Connected || _refused != nullptr) {
            state->setException(_refused != nullptr ? _refused : std::make_exception_ptr(DisconnectedError{}));
            return;
        }
        std::uint64_t const callId = ++_nextCallId;
        env.callId = callId;
        std::string encoded;
        try {
            encoded = encodeRequest(env);
        } catch (...) {
            state->setException(std::current_exception());
            return;
        }
        // Filed only once written: every filed execute counts as sent when the connection drops.
        if (!send(std::move(encoded))) {
            state->setException(std::make_exception_ptr(DisconnectedError{}));
            return;
        }
        auto& pending = _executes[callId];
        pending.state = std::move(state);
        pending.deserialize = deserialize;
        if (stop) {
            // After the message is written, so a cancel never precedes its execute. A stop already requested runs
            // the callback here; it only wakes the transport.
            pending.session = std::move(env.session);
            pending.stopRequested = std::make_shared<std::atomic<bool>>(false);
            pending.watch = std::make_shared<::core::async::StopCallback<CancelOnStop>>(
                stop->get_token(), CancelOnStop{.requested = pending.stopRequested, .transport = _transport});
        }
    }

    /// @brief `IBackend::bindModel`, settling @p state.
    void bind(BindRequest const& request, std::shared_ptr<::morph::async::detail::CompletionState<ModelIdT>> state) {
        _transport->noteOwner("ProtocolClient::bind");
        if (request.primary.empty()) {
            if (request.current.v != 0U) {
                deregister(request.current);
            }
            // Held while down: a single-threaded client binds before the socket is up.
            control(::morph::wire::makeRegister(request.typeId, request.contextKey),
                    modelIdReply("register", std::move(state), std::nullopt), true);
            return;
        }
        // A keyed bind is never held: replayed on a later connection it would attach from a `current` that
        // connection never issued.
        auto env =
            request.current.v == 0U
                ? ::morph::wire::makeRegisterShared(request.typeId, request.primary, request.contextKey)
                : ::morph::wire::makeAttach(request.typeId, request.primary, request.current.v, request.contextKey);
        char const* what = request.current.v == 0U ? "register" : "attach";
        auto pending = modelIdReply(what, std::move(state), std::nullopt);
        pending.exchanged = request.current.v;
        control(std::move(env), std::move(pending), false);
    }

    /// @brief `IBackend::promoteModel`, settling @p state.
    void promote(PromoteRequest request, std::shared_ptr<::morph::async::detail::CompletionState<ModelIdT>> state) {
        _transport->noteOwner("ProtocolClient::promote");
        if (request.primary.empty() || request.mid.v == 0U) {
            state->setValue(request.mid);
            return;
        }
        control(::morph::wire::makeAssign(request.typeId, request.primary, request.mid.v),
                modelIdReply("assign", std::move(state), request.mid), false);
    }

    /// @brief `IBackend::instances`, settling @p state.
    void instances(const std::string& typeId,
                   std::shared_ptr<::morph::async::detail::CompletionState<std::vector<std::string>>> state) {
        _transport->noteOwner("ProtocolClient::instances");
        control(::morph::wire::makeInstances(typeId),
                PendingControl{
                    .reply =
                        [state](const ::morph::wire::Envelope& env) {
                            if (env.kind != "ok") {
                                state->setException(::morph::wire::controlFailure("instances", env));
                                return;
                            }
                            std::vector<std::string> keys;
                            if (auto errCode = glz::read_json(keys, env.body)) {
                                state->setException(std::make_exception_ptr(std::runtime_error{
                                    "instances decode failed: " + glz::format_error(errCode, env.body)}));
                                return;
                            }
                            state->setValue(std::move(keys));
                        },
                    .fail = [state = std::move(state)](const std::exception_ptr& exc) { state->setException(exc); }},
                false);
    }

    /// @brief `IEnvelopeTransport::request`, settling @p state with the reply, `ok` or `err`.
    void request(::morph::wire::Envelope env,
                 std::shared_ptr<::morph::async::detail::CompletionState<::morph::wire::Envelope>> state) {
        _transport->noteOwner("ProtocolClient::request");
        control(std::move(env),
                PendingControl{
                    .reply = [state](const ::morph::wire::Envelope& reply) { state->setValue(reply); },
                    .fail = [state = std::move(state)](const std::exception_ptr& exc) { state->setException(exc); },
                    .keepSession = true},
                true);
    }

    /// @brief `negotiateProtocolVersion`: a `"hello"` whose answer settles @p state; re-sent on every connect after.
    void negotiate(
        std::shared_ptr<::morph::async::detail::CompletionState<::morph::wire::ProtocolNegotiationResult>> state) {
        _transport->noteOwner("ProtocolClient::negotiate");
        // Only a negotiation that is sent asks for a hello on every later connect; one refused while down does not.
        if (_state == State::Connected) {
            _negotiate = true;
        }
        sendHello(std::move(state));
    }

    /// @brief Fire-and-forget `deregister`: sent while connected, dropped otherwise; its reply is filed nowhere.
    void deregister(ModelIdT mid) {
        _transport->noteOwner("ProtocolClient::deregister");
        if (_state != State::Connected) {
            return;
        }
        auto env = ::morph::wire::makeDeregister(mid.v);
        env.callId = ++_nextCallId;
        env.session = _session;
        sendBestEffort(env);
    }

    /// @brief Rejects every pending and held call with @p exc, cancelling each pending execute on the server first
    ///        when it advertised `"cancel"`.
    void cancelPending(const std::exception_ptr& exc) {
        _transport->noteOwner("ProtocolClient::cancelPending");
        if (_state == State::Closed) {
            return;
        }
        auto const self = shared_from_this();
        cancelExecutesOnServer();
        rejectAll(exc, exc, true);
    }

    /// @brief The session stamped on every control envelope from now on.
    void setSession(::morph::session::Context session) {
        _transport->noteOwner("ProtocolClient::setSession");
        _session = std::move(session);
    }
    /// @brief Run on the owner after every connect, the first included.
    void setConnectHandler(std::function<void()> handler) {
        _transport->noteOwner("ProtocolClient::setConnectHandler");
        _connectHandler = std::move(handler);
    }
    /// @brief Run on the owner once when an established connection drops.
    void setDisconnectHandler(std::function<void()> handler) {
        _transport->noteOwner("ProtocolClient::setDisconnectHandler");
        _disconnectHandler = std::move(handler);
    }
    /// @brief Posted to @p exec after every reconnect.
    void setReconnectHandler(std::function<void()> handler, ::morph::exec::IExecutor* exec) {
        _transport->noteOwner("ProtocolClient::setReconnectHandler");
        _reconnectHandler = std::move(handler);
        _reconnectExec = exec;
    }

    /// @brief From any thread: the handler each event is posted to, in arrival order.
    void setEventHandler(std::function<void(::morph::wire::EventBody)> handler, ::morph::exec::IExecutor* exec) {
        auto installed =
            handler ? std::make_shared<std::function<void(::morph::wire::EventBody)>>(std::move(handler)) : nullptr;
        std::scoped_lock const lock{_eventMutex};
        _eventHandler = std::move(installed);
        _eventExec = exec;
    }

    /// @brief From any thread: whether the client is connected.
    [[nodiscard]] bool connectedAnyThread() const noexcept { return _connected.load(); }

    /// @brief From any thread: how many connects after the first there have been. See `IBackend::reconnectCount`.
    [[nodiscard]] std::uint64_t reconnectsAnyThread() const noexcept { return _reconnects.load(); }

    /// @brief Where the client stands; on the owner.
    [[nodiscard]] State state() const noexcept { return _state; }

private:
    /// The stop callback: runs on whichever thread requested the stop, so it marks its call and wakes the owner.
    struct CancelOnStop {
        std::shared_ptr<std::atomic<bool>> requested;
        ITransport* transport{nullptr};
        void operator()() const noexcept {
            requested->store(true, std::memory_order_release);
            transport->wake();
        }
    };

    struct PendingExecute {
        std::shared_ptr<::morph::async::detail::CompletionState<std::shared_ptr<void>>> state;
        std::shared_ptr<void> (*deserialize)(std::string_view){nullptr};
        /// The execute's session, for its cancel; empty for a call nothing can stop.
        ::morph::session::Context session;
        /// Set by the stop callback, cleared by the drain; null for a call nothing can stop.
        std::shared_ptr<std::atomic<bool>> stopRequested;
        /// Deregistered with the entry, so a stop after the reply sends nothing.
        std::shared_ptr<::core::async::StopCallback<CancelOnStop>> watch;
    };

    /// @p echo is the id a promote settles with; without one the reply is a bind's and names the instance bound.
    static PendingControl modelIdReply(char const* what,
                                       std::shared_ptr<::morph::async::detail::CompletionState<ModelIdT>> state,
                                       std::optional<ModelIdT> echo) {
        return PendingControl{
            .reply =
                [what, state, echo](const ::morph::wire::Envelope& env) {
                    if (env.kind == "ok") {
                        state->setValue(echo.value_or(ModelIdT{env.modelId}));
                    } else {
                        state->setException(::morph::wire::controlFailure(what, env));
                    }
                },
            .fail = [state = std::move(state)](const std::exception_ptr& exc) { state->setException(exc); },
            .binds = !echo.has_value()};
    }

    void open() {
        try {
            _transport->open();
        } catch (...) {
            // An attempt that failed at once.
            onClosed();
        }
    }

    [[nodiscard]] ::morph::wire::BodyForm bodyForm() const noexcept {
        return _rawBody ? ::morph::wire::BodyForm::Raw : ::morph::wire::BodyForm::Escaped;
    }

    /// Encodes @p env, refusing one a server would drop the connection for, and with it every other call in flight.
    [[nodiscard]] std::string encodeRequest(const ::morph::wire::Envelope& env) const {
        std::string encoded = ::morph::wire::encode(env, bodyForm());
        if (encoded.size() > ::morph::wire::kMaxEnvelopeBytes) {
            throw std::length_error{"the request is " + std::to_string(encoded.size()) +
                                    " bytes, more than the protocol's limit of " +
                                    std::to_string(::morph::wire::kMaxEnvelopeBytes)};
        }
        return encoded;
    }

    bool send(std::string encoded) {
        try {
            return _transport->send(std::move(encoded), _binaryFrames ? FrameKind::Binary : FrameKind::Text);
        } catch (...) {
            return false;
        }
    }

    /// A cancel or deregister: its reply is filed nowhere, and a failure to encode or write it is dropped.
    void sendBestEffort(const ::morph::wire::Envelope& env) {
        try {
            static_cast<void>(send(::morph::wire::encode(env)));
        } catch (const std::exception&) {  // NOLINT(bugprone-empty-catch): best effort, as documented
        }
    }

    void sendCancel(std::uint64_t target, const ::morph::session::Context& session) {
        auto env = ::morph::wire::makeCancel(target);
        env.callId = ++_nextCallId;
        env.session = session;
        sendBestEffort(env);
    }

    /// Sends @p env now, holds it for the next connect, or refuses it, by the state.
    void control(::morph::wire::Envelope env, PendingControl pending, bool holdable) {
        bool const waiting = _state == State::Idle || _state == State::Connecting || _state == State::Waiting;
        if (_state != State::Connected) {
            if (holdable && waiting) {
                _held.emplace_back(std::move(env), std::move(pending));
            } else {
                pending.fail(std::make_exception_ptr(DisconnectedError{}));
            }
            return;
        }
        if (env.kind != "hello") {
            if (_refused != nullptr) {
                pending.fail(_refused);
                return;
            }
            if (_judging) {
                // This connection's own, so one that is not held for the next connect waits here too.
                _held.emplace_back(std::move(env), std::move(pending));
                return;
            }
        }
        std::uint64_t const callId = ++_nextCallId;
        env.callId = callId;
        if (!pending.keepSession) {
            env.session = _session;
        }
        std::string encoded;
        try {
            // Before filing: a throw after it would leave an entry waiting for a reply to a message never sent.
            encoded = encodeRequest(env);
        } catch (...) {
            pending.fail(std::current_exception());
            return;
        }
        if (!send(std::move(encoded))) {
            pending.fail(std::make_exception_ptr(DisconnectedError{}));
            return;
        }
        _controls.insert_or_assign(callId, std::move(pending));
    }

    void sendHello(
        std::shared_ptr<::morph::async::detail::CompletionState<::morph::wire::ProtocolNegotiationResult>> answer) {
        std::vector<std::string> offer;
        if (_cfg.rawBody) {
            offer.emplace_back(::morph::wire::kCapabilityRawBody);
        }
        if (_cfg.binaryFrames) {
            offer.emplace_back(::morph::wire::kCapabilityBinaryFrames);
        }
        control(
            ::morph::wire::makeHello(::morph::wire::kProtocolVersion, std::move(offer),
                                     _cfg.release ? &*_cfg.release : nullptr),
            PendingControl{.reply =
                               [this, answer](const ::morph::wire::Envelope& reply) {
                                   learnCapabilities(reply);
                                   // A stop requested before the server said it honours "cancel" is sent now.
                                   drainStops();
                                   try {
                                       auto const result = ::morph::wire::interpretHelloReply(reply);
                                       if (_cfg.release) {
                                           if (auto const refused = ::morph::wire::judgeServer(*_cfg.release, reply)) {
                                               throw ::morph::model::ActionRefusal{*refused};
                                           }
                                       }
                                       acceptPeer();
                                       if (answer) {
                                           answer->setValue(result);
                                       }
                                   } catch (const ::morph::model::ActionRefusal& refusal) {
                                       auto const error = std::current_exception();
                                       ::morph::log::logWarn("[{}] {}", _cfg.logName, refusal.what());
                                       refusePeer(error);
                                       if (answer) {
                                           answer->setException(error);
                                       }
                                   } catch (const std::exception& exc) {
                                       acceptPeer();
                                       if (answer) {
                                           answer->setException(std::current_exception());
                                       } else {
                                           // The hello a connect sends: the connection carries on without it.
                                           ::morph::log::logWarn("[{}] {}", _cfg.logName, exc.what());
                                       }
                                   }
                               },
                           .fail =
                               [answer = std::move(answer)](const std::exception_ptr& exc) {
                                   if (answer) {
                                       answer->setException(exc);
                                   }
                               }},
            false);
    }

    /// The two releases may talk, or nothing was checked: what waited for the answer goes out.
    void acceptPeer() {
        _refused = nullptr;
        if (std::exchange(_judging, false)) {
            sendHeld();
        }
    }

    /// The two releases may not talk: every call made, waiting or still to come on this connection fails with
    /// @p error. The connection stays up, and its end lets the next one, perhaps to an updated server, be judged anew.
    void refusePeer(const std::exception_ptr& error) {
        auto const self = shared_from_this();
        _judging = false;
        _refused = error;
        cancelExecutesOnServer();
        rejectAll(error, error, true);
    }

    void sendHeld() {
        for (auto& [env, pending] : std::exchange(_held, {})) {
            control(std::move(env), std::move(pending), true);
        }
    }

    /// Asks the server to stop every pending execute, when it advertised `"cancel"`.
    void cancelExecutesOnServer() {
        if (_state != State::Connected || !_cancel) {
            return;
        }
        for (auto const& [callId, pending] : _executes) {
            sendCancel(callId, pending.stopRequested ? pending.session : _session);
        }
    }

    void learnCapabilities(const ::morph::wire::Envelope& reply) {
        _cancel = ::morph::wire::helloAdvertises(reply, ::morph::wire::kCapabilityCancel);
        _rawBody = _cfg.rawBody && ::morph::wire::helloAdvertises(reply, ::morph::wire::kCapabilityRawBody);
        _binaryFrames =
            _cfg.binaryFrames && ::morph::wire::helloAdvertises(reply, ::morph::wire::kCapabilityBinaryFrames);
    }

    /// Settles every pending execute with @p executes, every control call with @p others, and the held calls too
    /// unless @p held is false. Each table is emptied before anything settles, so a call a continuation files is
    /// not swept by this sweep.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): what ends the executes, then what ends the rest.
    void rejectAll(const std::exception_ptr& executes, const std::exception_ptr& others, bool held) {
        auto drainedExecutes = std::exchange(_executes, {});
        auto drainedControls = std::exchange(_controls, {});
        auto drainedHeld = held ? std::exchange(_held, {}) : decltype(_held){};
        // Every stop callback goes before the first settle: a continuation may destroy the transport its `wake`
        // reaches, and `close()` no longer sees these entries.
        for (auto& [callId, pending] : drainedExecutes) {
            pending.watch.reset();
        }
        if (_state == State::Connected) {
            for (auto const& [callId, pending] : drainedControls) {
                if (pending.binds) {
                    _sweptBinds.emplace(callId, pending.exchanged);
                }
            }
        }
        for (auto& [callId, pending] : drainedExecutes) {
            pending.state->setException(executes);
        }
        for (auto& [callId, pending] : drainedControls) {
            pending.fail(others);
        }
        for (auto& [env, pending] : drainedHeld) {
            pending.fail(others);
        }
    }

    /// By value: a handler may replace itself, or close the client, which clears its slot while it runs.
    // NOLINTNEXTLINE(performance-unnecessary-value-param): see above
    void runHandler(std::function<void()> const handler, char const* which) {
        if (!handler) {
            return;
        }
        try {
            handler();
        } catch (const std::exception& exc) {
            ::morph::log::logWarn("[{}] {} handler threw: {}", _cfg.logName, which, exc.what());
        } catch (...) {
            ::morph::log::logWarn("[{}] {} handler threw a non-standard exception", _cfg.logName, which);
        }
    }

    /// Posts under the lock: once `setEventHandler` returns, the executor it replaced is not touched again.
    void postEvent(::morph::wire::EventBody event) {
        std::scoped_lock const lock{_eventMutex};
        if (_eventHandler && _eventExec != nullptr) {
            _eventExec->post(
                [handler = _eventHandler, event = std::move(event)]() mutable { (*handler)(std::move(event)); });
        }
    }

    ITransport* _transport;
    ProtocolClientConfig _cfg;
    State _state{State::Idle};
    std::atomic<bool> _connected{false};
    std::atomic<std::uint64_t> _reconnects{0};
    bool _everConnected{false};
    bool _negotiate{false};
    // Per connection: cleared on every drop, learned from each "hello" reply.
    bool _cancel{false};
    bool _rawBody{false};
    bool _binaryFrames{false};
    // Whether calls wait for the reply that says which release the server is, and why its release, or this client's,
    // was refused.
    bool _judging{false};
    std::exception_ptr _refused;
    std::chrono::milliseconds _delay;
    // One counter for every request, so an id names one call across both tables; 0 is never issued.
    std::uint64_t _nextCallId{0};
    std::unordered_map<std::uint64_t, PendingExecute> _executes;
    std::unordered_map<std::uint64_t, PendingControl> _controls;
    // Binds swept while connected, whose replies may still come, with the id each was to give up; emptied by a drop.
    std::unordered_map<std::uint64_t, std::uint64_t> _sweptBinds;
    // Private binds and requests made while down, in the order made.
    std::vector<std::pair<::morph::wire::Envelope, PendingControl>> _held;
    ::morph::session::Context _session;
    std::function<void()> _connectHandler;
    std::function<void()> _disconnectHandler;
    std::function<void()> _reconnectHandler;
    ::morph::exec::IExecutor* _reconnectExec{nullptr};
    // Recursive: an inline executor runs the handler in the post, and a handler may replace itself.
    std::recursive_mutex _eventMutex;
    std::shared_ptr<std::function<void(::morph::wire::EventBody)>> _eventHandler;
    ::morph::exec::IExecutor* _eventExec{nullptr};
};

}  // namespace morph::backend::detail
