// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../core/logger.hpp"
#include "../../core/wire.hpp"
#include "../../session/session.hpp"
#include "../base64.hpp"
#include "../service_client.hpp"
#include "conversations.hpp"
#include "dictation.hpp"
#include "protocol.hpp"

/// @file
/// @brief The client's side of a chat. Specified in `docs/spec/ui/chat.md`.

namespace morph::ui::chat {

/// @brief Sends what a person says, and keeps what to show for each conversation.
///
/// Events are hints and the server's `TurnState` is the record: the client reads it when a turn starts, when an event
/// says one ended, and on `resync`, and what it reads replaces what events built. What it shows lasts the session, and
/// only for display. The server keeps the conversation itself.
///
/// Everything runs on the owner: every call, and the exchange's replies. A turn belongs to the conversation it started
/// in, so switching conversations does not move it. Neither copyable nor movable.
class ChatClient {
public:
    /// @brief One line to show.
    struct Entry {
        /// @brief `user`, `assistant`, `tool`, `error`, or `note`: a line the client adds itself, such as why a
        ///        dictation failed, which the server never sees.
        std::string kind;
        /// @brief Its text; a `tool` entry's is the tool's name.
        std::string text;
        /// @brief A `tool` entry's arguments as JSON text; empty otherwise.
        std::string arguments;
        /// @brief Whether a `tool` entry's action ran.
        bool ok = false;
    };

    /// @brief A draft the server accepted, and where the turn that proposed it was started.
    struct DraftProposal {
        /// @brief The screen the turn was started on.
        std::string screenId;
        /// @brief That screen's identity, canonically encoded, as the turn's request carried it.
        std::string identity;
        /// @brief The `origin` the turn was started with, which a shell uses to name the tab.
        std::uint64_t origin = 0;
        /// @brief The accepted document as JSON text.
        std::string document;
    };

    /// @brief A client over @p exchange.
    /// @param exchange What envelopes go through; it answers on the owner.
    /// @param session  What each envelope carries, read at each send so a sign-in takes effect.
    /// @param changed  Called after anything shown has changed.
    ChatClient(Exchange exchange, std::function<session::Context()> session, std::function<void()> changed)
        : _exchange{std::move(exchange)}, _session{std::move(session)}, _changed{std::move(changed)} {}

    /// @brief Sets the sentence shown for a request that never got an answer, in the application's language; without
    ///        it the exchange's own is shown.
    /// @param worded Makes the sentence; read at each failure.
    void onUndelivered(std::function<std::string()> worded) { _undelivered = std::move(worded); }

    ChatClient(ChatClient const&) = delete;
    ChatClient& operator=(ChatClient const&) = delete;
    ChatClient(ChatClient&&) = delete;
    ChatClient& operator=(ChatClient&&) = delete;
    ~ChatClient() = default;

    /// @brief Asks whether this server offers this principal a chat, and dictation, which `available` and `dictation`
    ///        then answer.
    void probe() {
        send(std::string{kStateKind}, "{}", [this](ExchangeReply const& reply) {
            _available = reply.has_value() && reply->kind == "ok";
            _dictation.reset();
            _maxDraftBytes = ChatLimits{}.maxDraftBytes;
            if (_available) {
                auto const state = readTurnState(reply->body);
                if (state && state->maxDraftBytes) {
                    _maxDraftBytes = static_cast<std::size_t>(*state->maxDraftBytes);
                }
                if (state && state->dictation && state->dictation->maxSeconds > 0 && state->dictation->maxBytes > 0) {
                    _dictation = DictationLimits{
                        .maxSeconds = std::chrono::seconds{static_cast<std::int64_t>(state->dictation->maxSeconds)},
                        .maxBytes = static_cast<std::size_t>(state->dictation->maxBytes)};
                }
            }
            notify();
        });
    }

    /// @brief Whether the last probe found a chat.
    /// @return Whether it did.
    [[nodiscard]] bool available() const noexcept { return _available; }

    /// @brief The longest draft the server takes with a message, from the last probe's answer.
    /// @return The bytes; the default limit until a probe answered.
    [[nodiscard]] std::size_t maxDraftBytes() const noexcept { return _maxDraftBytes; }

    /// @brief A message the server refused, so whoever took it from the person can give it back.
    struct Refused {
        /// @brief Counts the refusals, so the same text refused twice is two.
        std::uint64_t seq = 0;
        /// @brief The message as it was sent.
        std::string text;
    };

    /// @brief The last message no turn was started for.
    /// @return It; `seq` 0 while there is none.
    [[nodiscard]] Refused const& lastRefused() const noexcept { return _refused; }

    /// @brief Tells the client which connection it is on, so a reconnect ends only what ran on an earlier one: a
    ///        message sent while there was no connection is sent, and may be answered, before the reconnect is heard.
    /// @param connection Counts the connections; empty for a client that hears of every reconnect at once.
    void onConnection(std::function<std::uint64_t()> connection) { _connection = std::move(connection); }

    /// @brief The dictation the last probe found offered.
    /// @return Its bounds, or nothing when the server offers none.
    [[nodiscard]] std::optional<DictationLimits> dictation() const noexcept { return _dictation; }

    /// @brief Hands a dictated clip to the server, and answers with its text once the server's state says it is done.
    ///
    /// @p done runs exactly once: with the text when the state reads `done`; with the reason when it reads `failed`,
    /// when the server refuses the clip, when the exchange fails, on a reconnect (the old connection's close dropped
    /// the transcription), when `end` runs, and at once when another transcription is still waiting.
    /// @param wav      The clip, WAV bytes.
    /// @param language The language spoken; nothing leaves it to the server's default.
    /// @param done     What gets the text or the reason.
    void transcribe(std::string wav, std::optional<std::string> language,
                    std::function<void(std::expected<std::string, std::string>)> done) {
        if (_transcribing) {
            if (done) {
                done(std::unexpected(std::string{"a dictation is already being transcribed"}));
            }
            return;
        }
        std::uint64_t const seq = ++_transcribeSeq;
        _transcribing = Transcribing{.seq = seq, .id = 0, .connection = 0, .done = std::move(done)};
        TranscribeRequest const request{.audio = ui::detail::base64Encode(wav),
                                        .mediaType = std::string{kDictationMediaType},
                                        .language = std::move(language)};
        wav = std::string{};
        send(std::string{kTranscribeKind}, writeMessage(request),
             [this, seq](ExchangeReply const& reply) { transcribeAccepted(seq, reply); });
    }

    /// @brief Adds a line of the client's own to the selected conversation, such as why a dictation failed. It stays
    ///        when a running turn is redrawn, after the turn's lines, and is never sent.
    /// @param text The line.
    void note(std::string text) {
        _conversations[_selected].push_back(
            Entry{.kind = "note", .text = std::move(text), .arguments = {}, .ok = false});
        notify();
    }

    /// @brief Sets what receives a draft the server accepted. Called on the owner, once per distinct document of a
    ///        turn, from an event or from the state read; whichever carries it first.
    /// @param handler The receiver; empty drops drafts.
    void onDraft(std::function<void(DraftProposal const&)> handler) { _onDraft = std::move(handler); }

    /// @brief Sets what tells the client where the tab a turn was started in is now. The person can change that tab's
    ///        screen while the turn runs, such as by a preview, and a screen mounted again holds other model
    ///        instances; the server asks for them when a call finds its instance gone. Set it before the first `send`.
    /// @param handler Given a turn's `origin`, answers that tab's context, or nothing for a closed one. Empty: calls
    /// on
    ///                an instance that is gone fail.
    void onModels(std::function<std::optional<TurnRequest>(std::uint64_t)> handler) { _onModels = std::move(handler); }

    /// @brief Starts a turn, and selects its conversation. Refused locally while a turn runs, as the server would.
    /// @param request What the person said, and where they are.
    /// @param origin  An opaque number given back with each draft the turn proposes, so a shell can tell which tab
    ///                the turn belongs to. The client never reads it.
    void send(TurnRequest request, std::uint64_t origin = 0) {
        if (_active) {
            return;
        }
        _selected = Key{request.screenId, request.identity};
        Conversation& conversation = _conversations[_selected];
        conversation.push_back(Entry{.kind = "user", .text = request.text, .arguments = {}, .ok = false});
        std::uint64_t const start = ++_startSeq;
        _active = Active{
            .key = _selected, .base = conversation.size(), .origin = origin, .start = start, .said = request.text};
        notify();
        if (_onModels) {
            request.answersModels = true;
        }
        send(std::string{kTurnKind}, writeMessage(request),
             [this, start](ExchangeReply const& reply) { accepted(start, reply); });
    }

    /// @brief Asks the server to stop the running turn.
    void cancel() {
        if (!_active) {
            return;
        }
        send(std::string{kCancelKind}, "{}", [this](ExchangeReply const& /*reply*/) { readState(); });
    }

    /// @brief Forgets what this client was showing, without asking the server: its conversations, its running turn
    ///        and its dictation. Its conversations are filed by screen and record, not by person, so a change of
    ///        session forgets them whatever the server offers.
    void forget() {
        _active.reset();
        // Answered before the conversations are cleared: what answers it may add a note, which must not outlive the
        // session.
        if (_transcribing) {
            transcribed(std::unexpected(std::string{"the chat ended, so the dictation stopped"}));
        }
        _conversations.clear();
        _dictation.reset();
        _refused = Refused{.seq = _refused.seq, .text = {}};
        notify();
    }

    /// @brief Ends the chat: the server stops this connection's turn and drops the principal's conversations, and this
    ///        client forgets what it was showing. Sent ahead of a sign-out, while the session still proves who is
    ///        asking.
    /// @param done Called once the server answered or the exchange failed, so a sign-out never waits on a dead
    ///             connection.
    void end(std::function<void()> done) {
        forget();
        send(std::string{kEndKind}, "{}", [done = std::move(done)](ExchangeReply const& /*reply*/) {
            if (done) {
                done();
            }
        });
        // The analyzer loses track of the temporary std::function here; `send` moves it into a callback that owns it.
        // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
    }

    /// @brief Hands the chat to another session on the same connection: ends what runs on the server under the session
    ///        before, whose turn and dictation the next one could neither see nor stop, and forgets the conversations.
    void handOver() {
        if (_active || _transcribing) {
            end({});
        } else {
            forget();
        }
    }

    /// @brief Selects which conversation `entries` shows.
    /// @param screenId The screen.
    /// @param identity The screen's identity's canonical text; empty for none.
    void selectConversation(std::string screenId, std::string identity) {
        Key key{std::move(screenId), std::move(identity)};
        if (key != _selected) {
            _selected = std::move(key);
            notify();
        }
    }

    /// @brief Takes an event the server sent. A topic other than the chat's and `resync` is ignored.
    /// @param event The event.
    void deliverEvent(wire::EventBody const& event) {
        if (event.topic == wire::kResyncTopic) {
            readState();
            readTranscription();
            return;
        }
        if (event.topic != kChatTopic) {
            return;
        }
        if (auto const hint = readTranscriptionEvent(event.payload.str);
            hint && hint->kind == kTranscriptionEventKind) {
            if (_transcribing && _transcribing->id != 0 && hint->state.id == _transcribing->id) {
                readTranscription();
            }
            return;
        }
        if (!_active) {
            return;
        }
        auto const read = readTurnEvent(event.payload.str);
        if (!read || read->turnId != _active->turnId || read->seq <= _active->seq) {
            return;
        }
        _active->seq = read->seq;
        if (read->kind == kModelsEventKind) {
            tellModels(*_active);
            return;
        }
        if (_active->reads > 0) {
            _active->during.push_back(*read);
        }
        if (read->kind == "draft") {
            _active->draft = read->text;
            return;
        }
        if (read->kind != "text" && read->kind != "tool") {
            _active->ended = true;
            readState();
            return;
        }
        apply(*_active, *read);
        show(*_active);
    }

    /// @brief Tells the client its connection was replaced. A running turn ended with the old connection, since a new
    ///        one has new instance ids; what was shown stays, and the conversation goes on from the next turn.
    void reconnected() {
        std::optional<std::uint64_t> const now = _connection ? std::optional{_connection()} : std::nullopt;
        // What the server has not accepted yet is not on any connection: a request that went with the old one is
        // answered with a failure, and one held for the next is sent on it.
        if (_active && _active->turnId != 0 && (!now || _active->connection != *now)) {
            _active->error = "the connection was lost, so this turn stopped";
            show(*_active);
            settle();
        }
        if (_transcribing && _transcribing->id != 0 && (!now || _transcribing->connection != *now)) {
            transcribed(std::unexpected(std::string{"the connection was lost, so the dictation stopped"}));
        }
        probe();
    }

    /// @brief What the selected conversation shows.
    /// @return Its entries, oldest first.
    [[nodiscard]] std::vector<Entry> const& entries() const {
        static std::vector<Entry> const kNone;
        auto const found = _conversations.find(_selected);
        return found == _conversations.end() ? kNone : found->second;
    }

    /// @brief Whether a turn is running, in any conversation.
    /// @return Whether one is.
    [[nodiscard]] bool running() const noexcept { return _active.has_value(); }

private:
    using Key = std::pair<std::string, std::string>;
    using Conversation = std::vector<Entry>;

    // The running turn. `base` is where its entries start in its conversation, so what it shows can be redrawn.
    struct Active {
        Key key;
        std::size_t base = 0;
        std::uint64_t turnId = 0;
        std::uint64_t seq = 0;
        // What the turn made, in order: one part per round's text and per tool call.
        std::vector<TurnPart> parts;
        std::string error;
        // What `send` was given; handed back with each draft.
        std::uint64_t origin = 0;
        // The last draft the server accepted, handed on when the turn ends: mounting it replaces the screen, whose
        // model instances the turn's tools still call.
        std::optional<std::string> draft;
        // The `seq` of the last state read.
        std::uint64_t read = 0;
        // How many reads of the state are out, and the events that came meanwhile: a read answers with the turn as
        // it was, and the events after that are applied to it again.
        std::size_t reads = 0;
        std::vector<TurnEvent> during;
        // The connection it was accepted on, by `onConnection`.
        std::uint64_t connection = 0;
        // Which `send` started it. A start still unanswered when its turn was let go - on a reconnect or on `end` -
        // can be answered after the next turn started, and that answer is not this turn's.
        std::uint64_t start = 0;
        // What the person said.
        std::string said;
        // Whether the server announced the turn's end, which it does once: the read that follows is then the only
        // way the turn ends, and failed reads of it are counted.
        bool ended = false;
        // Failed reads of its state in a row.
        int failedReads = 0;
    };

    // How many reads of a turn's state in a row may fail before no more are made.
    static constexpr int kEndReads = 3;

    // The transcription waiting for its text. `seq` tells this one's accept from an earlier one's; `id` is 0 until
    // the server accepted it.
    struct Transcribing {
        std::uint64_t seq = 0;
        std::uint64_t id = 0;
        // The connection it was accepted on, by `onConnection`.
        std::uint64_t connection = 0;
        std::function<void(std::expected<std::string, std::string>)> done;
    };

    void transcribeAccepted(std::uint64_t seq, ExchangeReply const& reply) {
        if (!_transcribing || _transcribing->seq != seq) {
            return;
        }
        if (!reply || reply->kind != "ok") {
            transcribed(std::unexpected(reply ? reply->message : reply.error()));
            return;
        }
        auto const read = readTranscribeAccepted(reply->body);
        if (!read || read->id == 0) {
            transcribed(
                std::unexpected(read ? std::string{"the dictation's reply names no transcription"} : read.error()));
            return;
        }
        _transcribing->id = read->id;
        _transcribing->connection = _connection ? _connection() : 0;
        readTranscription();
    }

    void readTranscription() {
        if (!_transcribing || _transcribing->id == 0) {
            return;
        }
        std::uint64_t const wanted = _transcribing->id;
        send(std::string{kTranscriptionKind}, writeMessage(TranscriptionQuery{.id = wanted}),
             [this, wanted](ExchangeReply const& reply) { transcriptionRead(wanted, reply); });
    }

    // A read that fails, or that answers nonsense, ends the dictation with its reason: nothing fails silently.
    void transcriptionRead(std::uint64_t wanted, ExchangeReply const& reply) {
        if (!_transcribing || _transcribing->id != wanted) {
            return;
        }
        if (!reply) {
            transcribed(std::unexpected(reply.error()));
            return;
        }
        if (reply->kind != "ok") {
            transcribed(std::unexpected(reply->message));
            return;
        }
        auto const state = readTranscriptionState(reply->body);
        if (!state) {
            transcribed(std::unexpected(state.error()));
            return;
        }
        if (state->status == TranscriptionStatus::Running) {
            return;
        }
        if (state->status == TranscriptionStatus::Done) {
            transcribed(state->text.value_or(std::string{}));
        } else {
            transcribed(std::unexpected(state->error.value_or(std::string{"the transcription failed"})));
        }
    }

    // Clears the waiting transcription before answering, so `done` may start the next one.
    void transcribed(std::expected<std::string, std::string> outcome) {
        if (!_transcribing) {
            return;
        }
        auto const done = std::move(_transcribing->done);
        _transcribing.reset();
        if (done) {
            done(std::move(outcome));
        }
    }

    // Answers the server with the instances the turn's screen holds now. A tab that is closed, or that shows another
    // screen or record, holds none for this turn; the server hears that too, since a call waits for the answer.
    void tellModels(Active const& active) {
        TurnModels now{.turnId = active.turnId, .models = {}};
        if (auto shown = _onModels ? _onModels(active.origin) : std::nullopt;
            shown && Key{shown->screenId, shown->identity} == active.key) {
            now.models = std::move(shown->models);
        }
        send(std::string{kModelsKind}, writeMessage(now), [](ExchangeReply const& /*reply*/) {});
    }

    // Hands a turn's draft on.
    void hand(Active const& active, std::string const& document) {
        if (!_onDraft) {
            return;
        }
        _onDraft(DraftProposal{.screenId = active.key.first,
                               .identity = active.key.second,
                               .origin = active.origin,
                               .document = document});
    }

    void notify() const {
        if (_changed) {
            _changed();
        }
    }

    // The callback holds a weak token, so a reply after this client is gone reaches nothing.
    void send(std::string kind, std::string body, std::function<void(ExchangeReply const&)> then) {
        wire::Envelope request;
        request.kind = std::move(kind);
        request.body = std::move(body);
        request.session = _session ? _session() : session::Context{};
        auto answer = [this, alive = std::weak_ptr<bool>{_alive}, then = std::move(then)](ExchangeReply const& reply) {
            if (alive.expired()) {
                return;
            }
            if (!reply && _undelivered) {
                then(std::unexpected(_undelivered()));
                return;
            }
            then(reply);
        };
        // A transport that throws rather than answers is one more failed exchange: a sign-out waits on this answer.
        try {
            _exchange(std::move(request), answer);
        } catch (std::exception const& error) {
            log::logWarn("[chat] a request was not sent: {}", error.what());
            answer(std::unexpected(std::string{"the request was not delivered"}));
        }
    }

    void accepted(std::uint64_t start, ExchangeReply const& reply) {
        if (!_active || _active->start != start) {
            return;
        }
        if (!reply || reply->kind != "ok") {
            refused(*_active, reply ? reply->message : reply.error());
            return;
        }
        auto const read = readTurnAccepted(reply->body);
        if (!read) {
            refused(*_active, read.error());
            return;
        }
        if (read->turnId == 0) {
            refused(*_active, "the chat turn's reply names no turn");
            return;
        }
        _active->turnId = read->turnId;
        _active->connection = _connection ? _connection() : 0;
        readState();
    }

    // Adds what a `text` or `tool` event tells to the turn's parts.
    static void apply(Active& active, TurnEvent const& event) {
        if (event.kind == "tool") {
            active.parts.push_back(TurnPart{
                .kind = "tool",
                .text = {},
                .step = ToolStep{.name = event.text, .ok = event.ok, .message = {}, .arguments = event.arguments}});
        } else if (event.kind == "text") {
            // A piece joins the text before it unless a tool call came between, or the server said a round began.
            if (event.newRound || active.parts.empty() || active.parts.back().kind != "text") {
                active.parts.push_back(TurnPart{.kind = "text", .text = event.text, .step = {}});
            } else {
                active.parts.back().text += event.text;
            }
        }
    }

    // Ends the running turn here: it is let go before its draft is handed on, which may start another.
    void settle() {
        if (!_active) {
            return;
        }
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): every caller runs in an active turn
        Active const ended = *std::exchange(_active, std::nullopt);
        if (ended.draft) {
            hand(ended, *ended.draft);
        }
        notify();
    }

    void refused(Active& active, std::string reason) {
        active.error = std::move(reason);
        show(active);
        _refused = Refused{.seq = _refused.seq + 1, .text = std::move(active.said)};
        _active.reset();
        notify();
    }

    void readState() {
        if (!_active || _active->turnId == 0) {
            return;
        }
        std::uint64_t const turnId = _active->turnId;
        ++_active->reads;
        send(std::string{kStateKind}, writeMessage(StateRequest{.turnId = turnId}),
             [this, turnId](ExchangeReply const& reply) { stateRead(turnId, reply); });
    }

    // NOLINTNEXTLINE(readability-function-cognitive-complexity): one case per state a turn can be read in
    void stateRead(std::uint64_t turnId, ExchangeReply const& reply) {
        if (!_active || _active->turnId != turnId) {
            return;
        }
        std::vector<TurnEvent> const during = _active->during;
        if (_active->reads > 0) {
            --_active->reads;
            if (_active->reads == 0) {
                _active->during.clear();
            }
        }
        if (!reply || reply->kind != "ok") {
            endReadFailed(reply ? reply->message : reply.error());
            return;
        }
        auto const state = readTurnState(reply->body);
        if (!state) {
            endReadFailed(state.error());
            return;
        }
        if (state->turnId != turnId) {
            // The server keeps a few finished turns of a person: this one ended and no read will tell how.
            _active->error = "the server no longer holds this turn, so its end is not known";
            show(*_active);
            settle();
            return;
        }
        // An earlier read's answer: a later one was shown already.
        if (state->seq < _active->read && state->status == TurnStatus::Running) {
            return;
        }
        _active->failedReads = 0;
        _active->read = state->seq;
        _active->error = state->error;
        _active->parts = state->parts;
        if (_active->parts.empty()) {
            // A server that sends no parts is shown as it always was: the tool calls, then the text.
            for (ToolStep const& step : state->steps) {
                _active->parts.push_back(TurnPart{.kind = "tool", .text = {}, .step = step});
            }
            if (!state->text.empty()) {
                _active->parts.push_back(TurnPart{.kind = "text", .text = state->text, .step = {}});
            }
        }
        if (state->draft) {
            _active->draft = state->draft;
        }
        // The events the answer does not cover came while it was on its way.
        for (TurnEvent const& event : during) {
            if (event.seq > state->seq) {
                apply(*_active, event);
                if (event.kind == "draft") {
                    _active->draft = event.text;
                }
            }
        }
        _active->seq = std::max(_active->seq, state->seq);
        show(*_active);
        // `show` tells the host, which may have let the turn go.
        if (_active && state->status != TurnStatus::Running) {
            settle();
        }
    }

    // A read of the running turn's state failed, so it is made again: the event that asked for it may have been the
    // turn's last. Past `kEndReads` failures in a row a turn whose end was announced ends with the reason, rather than
    // running on with its last text missing; any other waits for its next event.
    void endReadFailed(std::string reason) {
        // NOLINTBEGIN(bugprone-unchecked-optional-access): called only while a turn is active
        if (++_active->failedReads < kEndReads) {
            readState();
            return;
        }
        // Without an announced end the turn may still run, and its next event reads it.
        if (!_active->ended) {
            _active->failedReads = 0;
            return;
        }
        // NOLINTEND(bugprone-unchecked-optional-access)
        _active->error = "the end of this turn could not be read: " + reason;
        show(*_active);
        settle();
    }

    // Redraws the running turn's entries. Notes added since the turn began are the client's own lines: they are kept,
    // after the turn's.
    void show(Active const& active) {
        Conversation& conversation = _conversations[active.key];
        std::vector<Entry> notes;
        for (std::size_t index = active.base; index < conversation.size(); ++index) {
            if (conversation.at(index).kind == "note") {
                notes.push_back(std::move(conversation.at(index)));
            }
        }
        conversation.resize(active.base);
        for (TurnPart const& part : active.parts) {
            if (part.kind == "tool") {
                conversation.push_back(Entry{
                    .kind = "tool", .text = part.step.name, .arguments = part.step.arguments, .ok = part.step.ok});
            } else if (!part.text.empty()) {
                conversation.push_back(Entry{.kind = "assistant", .text = part.text, .arguments = {}, .ok = false});
            }
        }
        if (!active.error.empty()) {
            conversation.push_back(Entry{.kind = "error", .text = active.error, .arguments = {}, .ok = false});
        }
        for (Entry& kept : notes) {
            conversation.push_back(std::move(kept));
        }
        notify();
    }

    Exchange _exchange;
    std::function<session::Context()> _session;
    std::function<void()> _changed;
    std::function<std::string()> _undelivered;
    std::function<void(DraftProposal const&)> _onDraft;
    std::function<std::optional<TurnRequest>(std::uint64_t)> _onModels;
    std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
    std::map<Key, Conversation> _conversations;
    Key _selected;
    std::optional<Active> _active;
    bool _available = false;
    std::optional<DictationLimits> _dictation;
    std::size_t _maxDraftBytes = ChatLimits{}.maxDraftBytes;
    Refused _refused;
    std::function<std::uint64_t()> _connection;
    std::optional<Transcribing> _transcribing;
    std::uint64_t _transcribeSeq = 0;
    std::uint64_t _startSeq = 0;
};

}  // namespace morph::ui::chat
