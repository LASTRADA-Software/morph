// SPDX-License-Identifier: Apache-2.0

#if defined(__GNUC__) && !defined(__clang__)
// GCC 16 at -O3 reports a memcpy of 2^63 bytes from the std::string copy inside `readMessage`'s refusal path once it
// inlines into a turn's callbacks. The length is a std::string's, bounded by max_size(); the report is a false
// positive.
#pragma GCC diagnostic ignored "-Wrestrict"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/effects.hpp>
#include <morph/core/executor.hpp>
#include <morph/core/logger.hpp>
#include <morph/core/registry.hpp>
#include <morph/core/remote.hpp>
#include <morph/core/timeout_scheduler.hpp>
#include <morph/core/wire.hpp>
#include <morph/session/session.hpp>
#include <morph/ui/bundle.hpp>
#include <morph/ui/chat/config.hpp>
#include <morph/ui/chat/conversations.hpp>
#include <morph/ui/chat/extra_tool.hpp>
#include <morph/ui/chat/protocol.hpp>
#include <morph/ui/chat/provider.hpp>
#include <morph/ui/chat/screen_tools.hpp>
#include <morph/ui/chat/service.hpp>
#include <morph/ui/chat/transcriber.hpp>
#include <morph/ui/document.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/service.hpp>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace morph::ui::chat {

void ChatOptions::configure(ChatConfig const& config) {
    limits = config.limits;
    if (!config.systemPrompt.empty()) {
        systemPrompt = config.systemPrompt;
    }
    transcriptionLanguage = config.transcription ? config.transcription->language : std::nullopt;
}

namespace {

// Whose chat a request is: its principal's, or, for the empty principal every visitor of a server that does not
// authenticate has, its connection's alone. No principal starts with a unit separator, so none names a connection.
std::string ownerOf(session::Context const& session, backend::ConnectionId cid) {
    return session.principal.empty() ? "\x1F"
                                       "connection:" +
                                           std::to_string(cid)
                                     : session.principal;
}

// A failure whose sentence is meant for the person. Any other exception comes from the host's code: its text is
// logged, and the person is told only that the turn failed.
struct Shown : std::runtime_error {
    using std::runtime_error::runtime_error;
};

constexpr std::string_view kTurnFailed = "the turn failed";

}  // namespace

// A turn's fields other than `state`, `seq` and `call` belong to whichever worker task is running its one next
// step.
struct ChatService::Turn {
    std::uint64_t id = 0;
    backend::ConnectionId cid = 0;
    session::Context session;
    // Whose turn it is (`ownerOf`).
    std::string owner;
    TurnRequest request;
    std::string system;
    std::vector<BoundTool> tools;
    // The extra tools this turn offers, which point into the service's options.
    std::vector<ChatTool const*> extras;
    // How many calls of each extra tool failed this turn.
    std::map<std::string, std::size_t, std::less<>> extraFailures;
    // What the document source read for a screen outside the bundle; read once, for every tool.
    std::optional<ChatScreenSource> external;
    // The schemas the turn read, by action id, for every extra tool.
    std::shared_ptr<std::map<std::string, Json, std::less<>> const> schemas;
    // What each offered tool's `offer` carried to its handler, by tool name.
    std::map<std::string, std::shared_ptr<void const>, std::less<>> carried;
    std::vector<Message> messages;
    std::deque<ToolCall> pending;
    std::vector<ToolCall> roundCalls;
    std::string roundText;
    bool roundStreamed = false;
    std::size_t toolCalls = 0;
    // What the person said, until a round of the model's answer goes into the conversation with it. Guarded by
    // Shared::mutex.
    std::optional<Message> said;
    // The round whose calls are running: the model's message, the results so far, and how many of its calls started.
    // Guarded by Shared::mutex, so a stop from another thread part way through the round can still keep it.
    struct Round {
        Message asked;
        std::vector<ToolResult> results;
        std::size_t started = 0;
    };
    std::optional<Round> round;
    // The pending extra call's answer for when its deadline passes, and the timer that fires it. Guarded by
    // Shared::mutex; `deadlineSeq` tells a timer that fired late from the call it was set for.
    std::function<void()> deadline;
    std::uint64_t deadlineSeq = 0;
    // Takes the client's answer to a `models` event while a call waits for one. Guarded by Shared::mutex.
    std::function<void(std::vector<ModelRef>)> awaitingModels;
    ::morph::async::detail::TimeoutScheduler::Handle deadlineHandle = 0;
    // Guarded by Shared::mutex.
    TurnState state;
    std::uint64_t seq = 0;
    std::shared_ptr<IProviderCall> call;
    // The rounds asked of the provider, and the last of them that answered. A provider may answer before `stream`
    // returns its call, which is then over and is not kept in place of a later round's.
    std::size_t asked = 0;
    std::size_t answeredRound = 0;
    // When it ended, by the options' clock. Guarded by Shared::mutex.
    std::chrono::steady_clock::time_point finishedAt;
};

// A dictated clip being transcribed, or one that ended and is kept for `transcriptionRetention`. `id`, `owner` and
// `cid` never change; the rest is guarded by Shared::mutex.
struct ChatService::Transcription {
    std::uint64_t id = 0;
    // Whose transcription it is (`ownerOf`).
    std::string owner;
    backend::ConnectionId cid = 0;
    TranscriptionStatus status = TranscriptionStatus::Running;
    std::string text;
    std::string error;
    std::shared_ptr<ITranscriberCall> call;
    ::morph::async::detail::TimeoutScheduler::Handle deadline = 0;
    std::chrono::steady_clock::time_point finishedAt;
};

// Everything a turn's callbacks need, kept alive by them after the service is gone.
struct ChatService::Shared {
    explicit Shared(ChatOptions given) : options{std::move(given)}, conversations{options.limits} {}

    // Finished turns are kept so a client that lost the last event can still read how one ended.
    static constexpr std::size_t kFinishedTurnsKept = 8;
    // A tool step is shown in a turn's state, which must fit one envelope, whatever the tool returned.
    static constexpr std::size_t kStepMessageBytes = 512;

    ChatOptions options;
    std::mutex mutex;
    // Guarded by `mutex`.
    ConversationStore conversations;
    std::weak_ptr<backend::RemoteServer> server;
    // Made at the first deadline, since a chat with no extra tool has none. Its thread only posts to the worker.
    std::unique_ptr<::morph::async::detail::TimeoutScheduler> timers;
    // Set once the service is going away: no deadline is armed after it. Guarded by `mutex`.
    bool closed = false;
    std::map<std::uint64_t, TurnPtr> turns;
    std::map<std::string, std::vector<std::uint64_t>, std::less<>> finished;
    std::atomic<std::uint64_t> nextTurn{1};
    std::atomic<std::uint64_t> nextCall{1};

    // Guarded by `mutex`.
    std::map<std::uint64_t, std::shared_ptr<Transcription>> transcriptions;
    std::atomic<std::uint64_t> nextTranscription{1};

    using TranscriptionPtr = std::shared_ptr<Transcription>;
    // Whether ending a transcription cancels its call, and whether its connection hears of it.
    enum class CancelCall : std::uint8_t { No, Yes };
    enum class Tell : std::uint8_t { No, Yes };

    void warnAboutOptOuts() const {
        if (options.bundle == nullptr) {
            return;
        }
        for (ActionRef const& action : options.bundle->allActions) {
            if (changesData(action.action) && !options.dispatcher->isLoggable(action.modelType, action.action)) {
                log::logWarn(
                    "[chat] {} changes data but opts out of logging, so what an assistant does with it "
                    "is not journaled",
                    action.action);
            }
        }
    }

    [[nodiscard]] static bool changesData(std::string_view action) {
        auto const declared = effects::effectsOf(action);
        return declared && std::ranges::any_of(*declared, [](effects::Effect const& effect) {
                   return effect.kind != effects::Kind::None;
               });
    }

    [[nodiscard]] std::string readState(wire::Envelope const& request, backend::ConnectionId cid) {
        auto const asked = readStateRequest(request.body);
        if (!asked) {
            return err(request, asked.error());
        }
        TurnState state;
        if (!asked->turnId) {
            state.maxDraftBytes = static_cast<std::uint64_t>(options.limits.maxDraftBytes);
        }
        if (asked->turnId) {
            std::scoped_lock const lock{mutex};
            auto const found = turns.find(*asked->turnId);
            // The same answer for another principal's turn and for none, so ids reveal nothing.
            if (found != turns.end() && found->second->owner == ownerOf(request.session, cid)) {
                state = found->second->state;
                state.seq = found->second->seq;
            }
        } else if (options.transcriber != nullptr) {
            state.dictation =
                DictationOffer{.maxSeconds = static_cast<std::uint64_t>(options.limits.maxDictationSeconds),
                               .maxBytes = static_cast<std::uint64_t>(options.limits.maxDictationBytes)};
        }
        return wire::encode(wire::makeOk(request.callId, writeMessage(state)));
    }

    // Stops the principal's turn on this connection and drops their conversations. A turn stopped here remembers
    // nothing afterwards, because `remember` checks that it is still running under the same lock.
    [[nodiscard]] static std::string endChat(std::shared_ptr<Shared> const& self, wire::Envelope const& request,
                                             backend::ConnectionId cid) {
        std::string const owner = ownerOf(request.session, cid);
        stopWhere(self, [&](Turn const& turn) { return turn.cid == cid && turn.owner == owner; });
        stopTranscriptionsWhere(
            self, [&](Transcription const& entry) { return entry.cid == cid && entry.owner == owner; }, "cancelled",
            Tell::Yes);
        {
            std::scoped_lock const lock{self->mutex};
            self->conversations.endAll(owner);
            self->forgetFinished(owner);
        }
        return wire::encode(wire::makeOk(request.callId));
    }

    // Forgets an owner's finished turns. `mutex` is held.
    void forgetFinished(std::string const& owner) {
        if (auto const kept = finished.find(owner); kept != finished.end()) {
            for (std::uint64_t const turnId : kept->second) {
                turns.erase(turnId);
            }
            finished.erase(kept);
        }
    }

    // Forgets every finished turn past the retention idle conversations have. `mutex` is held.
    void forgetIdleTurns() {
        auto const oldest = now() - options.limits.idleRetention;
        std::erase_if(finished, [&](auto& held) {
            std::erase_if(held.second, [&](std::uint64_t turnId) {
                auto const found = turns.find(turnId);
                if (found != turns.end() && found->second->finishedAt >= oldest) {
                    return false;
                }
                turns.erase(turnId);
                return true;
            });
            return held.second.empty();
        });
    }

    [[nodiscard]] std::chrono::steady_clock::time_point now() const {
        return options.now ? options.now() : std::chrono::steady_clock::now();
    }

    [[nodiscard]] static ConversationKey keyOf(Turn const& turn) {
        return ConversationKey{
            .principal = turn.owner, .screenId = turn.request.screenId, .identity = turn.request.identity};
    }

    // Adds complete messages to the turn's conversation, with what the person said ahead of the first. So a turn
    // stopped before the model answered leaves no trace: the next turn must not read a stopped request as still
    // wanted. One stopped later keeps what it did, since those changes happened. Whole rounds only, a call with a
    // result for each of its calls, so nothing is left that a provider would refuse.
    static void remember(Shared& self, Turn& turn, std::vector<Message> const& messages) {
        std::scoped_lock const lock{self.mutex};
        if (turn.state.status != TurnStatus::Running) {
            return;
        }
        rememberHeld(self, turn, messages);
    }

    // `remember`, for a caller that holds the lock and has checked the turn still runs.
    static void rememberHeld(Shared& self, Turn& turn, std::vector<Message> const& messages) {
        if (turn.said) {
            self.conversations.append(keyOf(turn), *turn.said, self.now());
            turn.said.reset();
        }
        for (Message const& message : messages) {
            self.conversations.append(keyOf(turn), recorded(self, message), self.now());
        }
    }

    // A turn stopping part way through a round keeps the round once a call of it started, since that call may have
    // changed data and the model must not be left to repeat it. A call the turn never heard back from is answered as
    // an error saying whether it may have run, so the round is still one a provider takes. Called under the lock,
    // while the turn still runs.
    static void keepStoppedRound(Shared& self, Turn& turn) {
        std::optional<Turn::Round> round = std::exchange(turn.round, std::nullopt);
        if (!round || round->started == 0) {
            return;
        }
        std::vector<ToolResult> results = std::move(round->results);
        for (std::size_t index = results.size(); index < round->asked.calls.size(); ++index) {
            results.push_back(ToolResult{
                .callId = round->asked.calls.at(index).id,
                .text = index < round->started
                            ? std::string{"the turn stopped before this call's result arrived, so it may have run"}
                            : std::string{"the turn stopped before this call ran"},
                .isError = true});
        }
        rememberHeld(self, turn,
                     {round->asked,
                      Message{.role = "user", .text = {}, .calls = {}, .results = std::move(results), .opaque = {}}});
    }

    // @p message as the conversation keeps it: a call of an extra tool with the arguments that tool says to keep.
    [[nodiscard]] static Message recorded(Shared const& self, Message message) {
        for (ToolCall& call : message.calls) {
            ChatTool const* const tool = extraNamed(self, call.name);
            if (tool == nullptr || !tool->record) {
                continue;
            }
            try {
                call.argumentsJson = tool->record(call.argumentsJson);
            } catch (...) {
                call.argumentsJson = "{}";
            }
            // A provider's opaque replay holds the message as it wrote it, calls included, so it would carry what
            // `record` removed; it is valid only for an unedited history, and this edits it.
            message.opaque.clear();
        }
        return message;
    }

    // Why a client's draft cannot be used as the screen's document, or nothing. A draft is text from the client, so it
    // is bounded and parsed before anything reads it; being a JSON object is all this layer asks of it, since the
    // checks that decide whether a document may be saved belong to whatever proposes one.
    [[nodiscard]] static std::optional<std::string> refuseDraft(std::string const& draft, std::size_t limit) {
        if (draft.size() > limit) {
            return "the draft is longer than " + std::to_string(limit) + " bytes";
        }
        auto const parsed = parseJson(draft);
        if (!parsed || !std::holds_alternative<Json::object_t>(parsed->data)) {
            return "the draft is not a JSON object";
        }
        return std::nullopt;
    }

    // What a turn says about where the person is, as `ChatLimits::maxContextBytes` counts it.
    [[nodiscard]] static std::size_t contextBytes(TurnRequest const& request) {
        return request.screenId.size() + request.identity.size() + request.title.size() + request.paramsJson.size() +
               modelBytes(request.models);
    }

    [[nodiscard]] static std::size_t modelBytes(std::vector<ModelRef> const& models) {
        constexpr std::size_t kInstanceIdBytes = 8;
        std::size_t bytes = 0;
        for (ModelRef const& model : models) {
            bytes += model.path.size() + model.alias.size() + model.modelType.size() + model.primary.size() +
                     kInstanceIdBytes;
        }
        return bytes;
    }

    // The client's answer to a `models` event. With no call waiting for it, such as after the call's time was up, it
    // changes nothing.
    [[nodiscard]] static std::string takeModels(std::shared_ptr<Shared> const& self, wire::Envelope const& request,
                                                backend::ConnectionId cid) {
        auto given = readTurnModels(request.body);
        if (!given) {
            return err(request, given.error());
        }
        if (std::size_t const limit = self->options.limits.maxContextBytes; modelBytes(given->models) > limit) {
            return err(request, "the screen's models are longer than " + std::to_string(limit) + " bytes");
        }
        std::function<void(std::vector<ModelRef>)> waiting;
        {
            std::scoped_lock const lock{self->mutex};
            auto const found = self->turns.find(given->turnId);
            if (found != self->turns.end() && found->second->cid == cid &&
                found->second->owner == ownerOf(request.session, cid)) {
                waiting = std::exchange(found->second->awaitingModels, nullptr);
            }
        }
        if (waiting) {
            waiting(std::move(given->models));
        }
        return wire::encode(wire::makeOk(request.callId));
    }

    [[nodiscard]] static std::string startTurn(std::shared_ptr<Shared> const& self, wire::Envelope const& request,
                                               backend::ConnectionId cid) {
        auto parsed = readTurnRequest(request.body);
        if (!parsed) {
            return err(request, parsed.error());
        }
        if (cid == 0) {
            return err(request, "a chat needs a connection");
        }
        if (parsed->text.empty()) {
            return err(request, "the message is empty");
        }
        if (parsed->text.size() > self->options.limits.maxTextBytes) {
            return err(request, "the message is too long");
        }
        if (std::size_t const limit = self->options.limits.maxContextBytes; contextBytes(*parsed) > limit) {
            return err(request, "the screen's context is longer than " + std::to_string(limit) + " bytes");
        }
        if (parsed->draft) {
            if (auto const refused = refuseDraft(*parsed->draft, self->options.limits.maxDraftBytes)) {
                return err(request, *refused);
            }
        }
        auto turn = std::make_shared<Turn>();
        turn->id = self->nextTurn.fetch_add(1);
        turn->cid = cid;
        turn->owner = ownerOf(request.session, cid);
        turn->session = request.session;
        turn->request = std::move(*parsed);
        turn->state.turnId = turn->id;
        {
            std::scoped_lock const lock{self->mutex};
            std::size_t onConnection = 0;
            std::size_t ofPrincipal = 0;
            for (auto const& [turnId, held] : self->turns) {
                static_cast<void>(turnId);
                if (held->state.status == TurnStatus::Running) {
                    onConnection += held->cid == cid ? 1U : 0U;
                    ofPrincipal += held->owner == turn->owner ? 1U : 0U;
                }
            }
            if (onConnection >= self->options.limits.maxTurnsPerConnection) {
                return err(request, "a turn is already running on this connection");
            }
            if (ofPrincipal >= self->options.limits.maxTurnsPerPrincipal) {
                return err(request, "too many turns are running");
            }
            self->turns.insert_or_assign(turn->id, turn);
        }
        step(self, turn, [self, turn] { readCatalog(self, turn); });
        return wire::encode(wire::makeOk(request.callId, writeMessage(TurnAccepted{.turnId = turn->id})));
    }

    // Runs one step of @p turn on the worker, unless it has stopped. A throw fails the turn and goes no further.
    static void step(std::shared_ptr<Shared> const& self, TurnPtr const& turn, std::function<void()> body) {
        try {
            self->options.worker->post([self, turn, body = std::move(body)] {
                if (!running(*self, *turn)) {
                    return;
                }
                try {
                    body();
                } catch (Shown const& error) {
                    finish(self, turn, TurnStatus::Failed, error.what());
                } catch (std::exception const& error) {
                    log::logWarn("[chat] a turn failed: {}", error.what());
                    finish(self, turn, TurnStatus::Failed, std::string{kTurnFailed});
                } catch (...) {
                    log::logWarn("[chat] a turn failed with an exception that is not a std::exception");
                    finish(self, turn, TurnStatus::Failed, std::string{kTurnFailed});
                }
            });
        } catch (std::exception const& error) {
            log::logWarn("[chat] a turn could not be posted to its worker: {}", error.what());
            finish(self, turn, TurnStatus::Failed, std::string{kTurnFailed});
        }
    }

    [[nodiscard]] static bool running(Shared& self, Turn const& turn) {
        std::scoped_lock const lock{self.mutex};
        return turn.state.status == TurnStatus::Running;
    }

    // Takes the turn's pending deadline out, so it cannot fire, and the timer's handle with it. The caller holds the
    // lock and destroys the function outside it, since it holds the call's completion.
    [[nodiscard]] static std::function<void()> takeDeadline(
        Shared const& /*self*/, Turn& turn, std::optional<::morph::async::detail::TimeoutScheduler::Handle>& handle) {
        std::function<void()> pending = std::move(turn.deadline);
        turn.deadline = nullptr;
        ++turn.deadlineSeq;
        if (turn.deadlineHandle != 0) {
            handle = turn.deadlineHandle;
        }
        turn.deadlineHandle = 0;
        return pending;
    }

    static void cancelTimer(Shared& self,
                            std::optional<::morph::async::detail::TimeoutScheduler::Handle> const& handle) {
        if (!handle) {
            return;
        }
        ::morph::async::detail::TimeoutScheduler* timers = nullptr;
        {
            std::scoped_lock const lock{self.mutex};
            timers = self.timers.get();
        }
        if (timers != nullptr) {
            timers->cancel(*handle);
        }
    }

    // Ends a turn, once, with a status. A cancelled one also cancels its provider call.
    static void finish(std::shared_ptr<Shared> const& self, TurnPtr const& turn, TurnStatus status,
                       std::string error = {}) {
        std::shared_ptr<IProviderCall> call;
        std::function<void()> pending;
        std::optional<::morph::async::detail::TimeoutScheduler::Handle> handle;
        std::uint64_t seq = 0;
        {
            std::scoped_lock const lock{self->mutex};
            if (turn->state.status != TurnStatus::Running) {
                return;
            }
            keepStoppedRound(*self, *turn);
            seq = ++turn->seq;
            turn->state.status = status;
            turn->state.error = std::move(error);
            call = std::move(turn->call);
            turn->call = nullptr;
            pending = takeDeadline(*self, *turn, handle);
            // How it ended is all a client still asks for: the messages and tools go with the turn's last worker task.
            auto const ended = std::make_shared<Turn>();
            ended->id = turn->id;
            ended->cid = turn->cid;
            ended->owner = turn->owner;
            ended->state = turn->state;
            ended->seq = turn->seq;
            ended->finishedAt = self->now();
            self->turns.insert_or_assign(ended->id, ended);
            auto& kept = self->finished[turn->owner];
            kept.push_back(turn->id);
            if (kept.size() > kFinishedTurnsKept) {
                self->turns.erase(kept.front());
                kept.erase(kept.begin());
            }
            self->forgetIdleTurns();
        }
        cancelTimer(*self, handle);
        pending = nullptr;
        if (call != nullptr) {
            call->cancel();
        }
        announce(*self, *turn, seq, status == TurnStatus::Failed ? "error" : "done",
                 status == TurnStatus::Failed ? turn->state.error : std::string{});
    }

    // Stops each running turn @p which picks. Never blocks: a service callback runs on the server strand.
    template <typename Which>
    static void stopWhere(std::shared_ptr<Shared> const& self, Which const& which) {
        std::vector<TurnPtr> matched;
        {
            std::scoped_lock const lock{self->mutex};
            for (auto const& [turnId, turn] : self->turns) {
                static_cast<void>(turnId);
                if (turn->state.status == TurnStatus::Running && which(*turn)) {
                    matched.push_back(turn);
                }
            }
        }
        for (TurnPtr const& turn : matched) {
            finish(self, turn, TurnStatus::Cancelled);
        }
    }

    // A hint to the turn's connection. Lost events are expected, so nothing depends on this arriving. Its number is
    // taken under the lock the change it tells of is made under, so a state read at any moment holds exactly the
    // changes up to the number it carries.
    struct EventExtras {
        std::string arguments;
        bool ok = false;
        bool newRound = false;
    };

    static void announce(Shared& self, Turn const& turn, std::uint64_t seq, std::string_view kind, std::string text) {
        announce(self, turn, seq, kind, std::move(text), EventExtras{.arguments = {}, .ok = false, .newRound = false});
    }

    static void announce(Shared& self, Turn const& turn, std::uint64_t seq, std::string_view kind, std::string text,
                         EventExtras extras) {
        auto const server = serverOf(self);
        if (server == nullptr) {
            return;
        }
        server->post(turn.cid, wire::encode(wire::makeEvent(
                                   kChatTopic, writeMessage(TurnEvent{.turnId = turn.id,
                                                                      .seq = seq,
                                                                      .kind = std::string{kind},
                                                                      .text = std::move(text),
                                                                      .arguments = std::move(extras.arguments),
                                                                      .ok = extras.ok,
                                                                      .newRound = extras.newRound}))));
    }

    // Sends an envelope as the turn's client, unscoped, and continues on the worker.
    static void exchange(std::shared_ptr<Shared> const& self, TurnPtr const& turn, wire::Envelope env,
                         EnvelopeReply then) {
        auto const server = serverOf(*self);
        if (server == nullptr) {
            throw Shown{"the server is gone"};
        }
        env.callId = self->nextCall.fetch_add(1);
        env.session = turn->session;
        server->handle(
            wire::encode(env),
            [self, turn, then = std::move(then)](std::string const& text) {
                step(self, turn, [text, then] { then(wire::decode(text)); });
            },
            0);
    }

    [[nodiscard]] static std::shared_ptr<backend::RemoteServer> serverOf(Shared& self) {
        std::scoped_lock const lock{self.mutex};
        return self.server.lock();
    }

    // Drops finished transcriptions past their retention. The caller holds `mutex`.
    void forgetExpired() {
        auto const current = now();
        std::erase_if(transcriptions, [this, current](auto const& held) {
            return held.second->status != TranscriptionStatus::Running &&
                   reachedLimit(current - held.second->finishedAt, options.limits.transcriptionRetention);
        });
    }

    [[nodiscard]] static TranscriptionState stateOf(Transcription const& entry) {
        TranscriptionState state{.id = entry.id, .status = entry.status, .text = std::nullopt, .error = std::nullopt};
        if (entry.status == TranscriptionStatus::Done) {
            state.text = entry.text;
        } else if (entry.status == TranscriptionStatus::Failed) {
            state.error = entry.error;
        }
        return state;
    }

    // A hint to the transcription's connection. Lost events are expected: the client reads the state.
    static void tellTranscription(Shared& self, backend::ConnectionId cid, TranscriptionState state) {
        auto const server = serverOf(self);
        if (server == nullptr) {
            return;
        }
        server->post(cid, wire::encode(wire::makeEvent(
                              kChatTopic, writeMessage(TranscriptionEvent{.kind = std::string{kTranscriptionEventKind},
                                                                          .state = std::move(state)}))));
    }

    // Ends a transcription, once: with its text, or with why it failed. Whatever ends it second finds it ended and
    // does nothing, which is what makes a late answer harmless.
    static void endTranscription(std::shared_ptr<Shared> const& self, TranscriptionPtr const& entry,
                                 std::expected<std::string, std::string> outcome, CancelCall cancel, Tell tell) {
        std::shared_ptr<ITranscriberCall> call;
        std::optional<::morph::async::detail::TimeoutScheduler::Handle> handle;
        TranscriptionState state;
        {
            std::scoped_lock const lock{self->mutex};
            if (entry->status != TranscriptionStatus::Running) {
                return;
            }
            if (outcome) {
                entry->status = TranscriptionStatus::Done;
                entry->text = std::move(*outcome);
            } else {
                entry->status = TranscriptionStatus::Failed;
                entry->error = std::move(outcome.error());
            }
            entry->finishedAt = self->now();
            call = std::move(entry->call);
            entry->call = nullptr;
            if (entry->deadline != 0) {
                handle = entry->deadline;
            }
            entry->deadline = 0;
            state = stateOf(*entry);
        }
        cancelTimer(*self, handle);
        if (call != nullptr && cancel == CancelCall::Yes) {
            call->cancel();
        }
        if (tell == Tell::Yes) {
            tellTranscription(*self, entry->cid, std::move(state));
        }
    }

    [[nodiscard]] static bool transcribing(Shared& self, Transcription const& entry) {
        std::scoped_lock const lock{self.mutex};
        return entry.status == TranscriptionStatus::Running;
    }

    // Starts the transcriber's call on the worker. The clip moves into the call, so the service holds no audio once
    // it started. An entry that ended before its call existed has the call cancelled at once; cancelling one that
    // already answered does nothing.
    static void callTranscriber(std::shared_ptr<Shared> const& self, TranscriptionPtr const& entry,
                                TranscriptionInput input) {
        if (!transcribing(*self, *entry)) {
            return;
        }
        TranscriberSink sink{
            .done = [weakSelf = std::weak_ptr<Shared>{self}, weakEntry = std::weak_ptr<Transcription>{entry}](
                        std::expected<std::string, std::string> outcome) {
                auto const lockedSelf = weakSelf.lock();
                auto const lockedEntry = weakEntry.lock();
                if (lockedSelf != nullptr && lockedEntry != nullptr) {
                    endTranscription(lockedSelf, lockedEntry, std::move(outcome), CancelCall::No, Tell::Yes);
                }
            }};
        std::shared_ptr<ITranscriberCall> call;
        try {
            call = self->options.transcriber->transcribe(std::move(input), std::move(sink));
        } catch (std::exception const& error) {
            log::logWarn("[chat] the transcriber threw: {}", error.what());
            endTranscription(self, entry, std::unexpected(std::string{"the transcription failed"}), CancelCall::No,
                             Tell::Yes);
            return;
        } catch (...) {
            endTranscription(self, entry, std::unexpected(std::string{"the transcription failed"}), CancelCall::No,
                             Tell::Yes);
            return;
        }
        bool ended = false;
        {
            std::scoped_lock const lock{self->mutex};
            if (entry->status == TranscriptionStatus::Running) {
                entry->call = call;
            } else {
                ended = true;
            }
        }
        if (ended && call != nullptr) {
            call->cancel();
        }
    }

    // Fails the entry when the transcriber has not answered within `toolCallTimeout`, and cancels its call. The timer
    // holds both weakly and hands the ending to the worker, as a turn's deadline does.
    static void armTranscriptionDeadline(std::shared_ptr<Shared> const& self, TranscriptionPtr const& entry) {
        auto const limit = self->options.limits.toolCallTimeout;
        if (limit.count() <= 0) {
            return;
        }
        // NOLINTNEXTLINE(misc-const-correctness): `schedule` is not const.
        ::morph::async::detail::TimeoutScheduler* timers = nullptr;
        {
            std::scoped_lock const lock{self->mutex};
            if (self->closed) {
                return;
            }
            if (self->timers == nullptr) {
                self->timers = std::make_unique<::morph::async::detail::TimeoutScheduler>();
            }
            timers = self->timers.get();
        }
        auto const handle =
            timers->schedule(limit, [weakSelf = std::weak_ptr<Shared>{self},
                                     weakEntry = std::weak_ptr<Transcription>{entry}, worker = self->options.worker] {
                auto lockedSelf = weakSelf.lock();
                auto lockedEntry = weakEntry.lock();
                if (lockedSelf == nullptr || lockedEntry == nullptr) {
                    return;
                }
                try {
                    worker->post([lockedSelf = std::move(lockedSelf), lockedEntry = std::move(lockedEntry)] {
                        endTranscription(lockedSelf, lockedEntry,
                                         std::unexpected(std::string{"the transcription did not answer in time"}),
                                         CancelCall::Yes, Tell::Yes);
                    });
                    // NOLINTNEXTLINE(bugprone-empty-catch): the worker is gone, so the service is being torn down.
                } catch (...) {
                }
            });
        std::optional<::morph::async::detail::TimeoutScheduler::Handle> stale;
        {
            std::scoped_lock const lock{self->mutex};
            if (entry->status == TranscriptionStatus::Running) {
                entry->deadline = handle;
            } else {
                stale = handle;
            }
        }
        cancelTimer(*self, stale);
    }

    // Ends each running transcription @p which picks, cancelling its call. Never blocks: a service callback runs on
    // the server strand.
    template <typename Which>
    static void stopTranscriptionsWhere(std::shared_ptr<Shared> const& self, Which const& which,
                                        std::string const& reason, Tell tell) {
        std::vector<TranscriptionPtr> matched;
        {
            std::scoped_lock const lock{self->mutex};
            for (auto const& [key, held] : self->transcriptions) {
                static_cast<void>(key);
                if (held->status == TranscriptionStatus::Running && which(*held)) {
                    matched.push_back(held);
                }
            }
        }
        for (TranscriptionPtr const& entry : matched) {
            endTranscription(self, entry, std::unexpected(reason), CancelCall::Yes, tell);
        }
    }

    // `handle` runs on the server strand and must not block, so a clip is checked, recorded and accepted here, and
    // transcribed on the worker. The base64 text's size is checked before decoding, so an oversized body is refused
    // for its size, not for what it holds.
    [[nodiscard]] static std::string startTranscription(std::shared_ptr<Shared> const& self,
                                                        wire::Envelope const& request, backend::ConnectionId cid) {
        auto parsed = readTranscribeRequest(request.body);
        if (!parsed) {
            return err(request, parsed.error());
        }
        if (cid == 0) {
            return err(request, "dictation needs a connection");
        }
        ChatLimits const& limits = self->options.limits;
        std::string const bound =
            "the recording is larger than " + std::to_string(limits.maxDictationBytes) + " bytes";
        if (parsed->audio.size() > ((limits.maxDictationBytes + 2) / 3) * 4) {
            return err(request, bound);
        }
        std::optional<std::string> audio = ui::detail::base64Decode(parsed->audio);
        if (!audio) {
            return err(request, "the recording is not base64");
        }
        if (audio->size() > limits.maxDictationBytes) {
            return err(request, bound);
        }
        if (parsed->mediaType != kDictationMediaType) {
            return err(request, "the recording is not " + std::string{kDictationMediaType});
        }
        parsed->audio = std::string{};
        auto entry = std::make_shared<Transcription>();
        entry->id = self->nextTranscription.fetch_add(1);
        entry->owner = ownerOf(request.session, cid);
        entry->cid = cid;
        {
            std::scoped_lock const lock{self->mutex};
            self->forgetExpired();
            std::size_t onConnection = 0;
            std::size_t ofPrincipal = 0;
            for (auto const& [key, held] : self->transcriptions) {
                static_cast<void>(key);
                if (held->status == TranscriptionStatus::Running) {
                    onConnection += held->cid == cid ? 1U : 0U;
                    ofPrincipal += held->owner == entry->owner ? 1U : 0U;
                }
            }
            if (onConnection > 0) {
                return err(request, "busy: a dictation is already being transcribed on this connection");
            }
            if (ofPrincipal >= limits.maxTranscriptionsPerPrincipal) {
                return err(request, "too many dictations are being transcribed");
            }
            self->transcriptions.insert_or_assign(entry->id, entry);
        }
        TranscriptionInput input{
            .audio = std::move(*audio),
            .mediaType = std::move(parsed->mediaType),
            .language = parsed->language ? std::move(parsed->language) : self->options.transcriptionLanguage};
        try {
            self->options.worker->post(
                [self, entry, input = std::move(input)]() mutable { callTranscriber(self, entry, std::move(input)); });
        } catch (std::exception const& error) {
            std::scoped_lock const lock{self->mutex};
            self->transcriptions.erase(entry->id);
            log::logWarn("[chat] a transcription could not be posted to its worker: {}", error.what());
            return err(request, "the transcription failed");
        }
        // The entry is recorded and its call posted, so a deadline that cannot be armed ends the entry as failed: the
        // client hears of it through the event and the state, rather than waiting on a call nothing times.
        try {
            armTranscriptionDeadline(self, entry);
        } catch (...) {
            endTranscription(self, entry, std::unexpected(std::string{"the transcription could not be timed"}),
                             CancelCall::Yes, Tell::Yes);
        }
        return wire::encode(wire::makeOk(request.callId, writeMessage(TranscribeAccepted{.id = entry->id})));
    }

    // The same answer for another principal's transcription, one forgotten and one that never was, so ids reveal
    // nothing.
    [[nodiscard]] std::string readTranscription(wire::Envelope const& request, backend::ConnectionId cid) {
        auto const asked = readTranscriptionQuery(request.body);
        if (!asked) {
            return err(request, asked.error());
        }
        TranscriptionState state{.id = asked->id,
                                 .status = TranscriptionStatus::Failed,
                                 .text = std::nullopt,
                                 .error = std::string{"no such transcription"}};
        {
            std::scoped_lock const lock{mutex};
            forgetExpired();
            auto const found = transcriptions.find(asked->id);
            if (found != transcriptions.end() && found->second->owner == ownerOf(request.session, cid)) {
                state = stateOf(*found->second);
            }
        }
        return wire::encode(wire::makeOk(request.callId, writeMessage(state)));
    }

    static void readCatalog(std::shared_ptr<Shared> const& self, TurnPtr const& turn) {
        wire::Envelope request;
        request.kind = std::string{kCatalogKind};
        exchange(self, turn, std::move(request), [self, turn](wire::Envelope const& reply) {
            if (reply.kind != "ok") {
                throw Shown{"the catalog could not be read: " + reply.message};
            }
            auto catalog = parseCatalogReply(reply.body);
            if (!catalog) {
                throw Shown{catalog.error()};
            }
            readSchemas(self, turn, std::make_shared<CatalogReply>(std::move(*catalog)));
        });
    }

    // The schemas of each model type the context bound, one at a time.
    static void readSchemas(std::shared_ptr<Shared> const& self, TurnPtr const& turn,
                            std::shared_ptr<CatalogReply> const& catalog) {
        auto const remaining = std::make_shared<std::set<std::string>>();
        for (ModelRef const& model : turn->request.models) {
            remaining->insert(model.modelType);
        }
        readNextSchema(self, turn, catalog, remaining, std::make_shared<std::map<std::string, Json, std::less<>>>());
    }

    static void readNextSchema(std::shared_ptr<Shared> const& self, TurnPtr const& turn,
                               std::shared_ptr<CatalogReply> const& catalog,
                               std::shared_ptr<std::set<std::string>> const& remaining,
                               std::shared_ptr<std::map<std::string, Json, std::less<>>> const& schemas) {
        if (remaining->empty()) {
            buildTools(self, turn, *catalog, *schemas);
            return;
        }
        std::string const type = *remaining->begin();
        remaining->erase(remaining->begin());
        exchange(self, turn, wire::makeSchemas(type),
                 [self, turn, catalog, remaining, schemas](wire::Envelope const& reply) {
                     if (reply.kind == "ok") {
                         if (auto parsed = parseJson(reply.body)) {
                             if (auto* const actions = std::get_if<Json::object_t>(&parsed->data)) {
                                 for (auto& [action, schema] : *actions) {
                                     schemas->insert_or_assign(action, std::move(schema));
                                 }
                             }
                         }
                     }
                     readNextSchema(self, turn, catalog, remaining, schemas);
                 });
    }

    // The document of a screen the principal may open, or why not. An unknown screen and a denied one read alike.
    [[nodiscard]] static std::expected<Document, std::string> documentOf(Shared const& self,
                                                                         CatalogReply const& catalog,
                                                                         std::string const& screenId) {
        auto const listed = std::ranges::find_if(
            catalog.entries, [&](CatalogEntry const& entry) { return entry.id == screenId && entry.available; });
        auto const served = std::ranges::find_if(
            self.options.bundle->screens, [&](ServedScreen const& screen) { return screen.entry.id == screenId; });
        if (listed == catalog.entries.end() || served == self.options.bundle->screens.end()) {
            return std::unexpected("this screen is not available to the chat");
        }
        auto const file = self.options.bundle->files.find(served->hash);
        if (file == self.options.bundle->files.end()) {
            return std::unexpected("this screen is not available to the chat");
        }
        auto loaded = loadDocumentText(file->second.bytes);
        if (!loaded) {
            return std::unexpected(loaded.error().message());
        }
        return std::move(*loaded);
    }

    static void buildTools(std::shared_ptr<Shared> const& self, TurnPtr const& turn, CatalogReply const& catalog,
                           std::map<std::string, Json, std::less<>> const& schemas) {
        auto const document = documentOf(*self, catalog, turn->request.screenId);
        if (document) {
            assembleShown(self, turn, catalog, schemas, *document, turn->request.screenId);
            return;
        }
        bool const inBundle = std::ranges::any_of(self->options.bundle->screens, [&](ServedScreen const& screen) {
            return screen.entry.id == turn->request.screenId;
        });
        if (inBundle || !self->options.documentSource) {
            throw Shown{document.error()};
        }
        // A screen outside the bundle: its document comes from the source, under the turn's session.
        auto const held =
            std::make_shared<std::pair<CatalogReply, std::map<std::string, Json, std::less<>>>>(catalog, schemas);
        self->options.documentSource(
            turn->session, turn->request.screenId,
            onWorker<std::expected<ChatScreenSource, std::string>>(
                self, turn,
                [held](std::shared_ptr<Shared> const& liveSelf, TurnPtr const& liveTurn,
                       std::expected<ChatScreenSource, std::string> read) {
                    if (!read) {
                        throw Shown{read.error()};
                    }
                    auto loaded = loadDocumentText(read->document);
                    if (!loaded) {
                        throw Shown{loaded.error().message()};
                    }
                    liveTurn->external = std::move(*read);
                    assembleShown(liveSelf, liveTurn, held->first, held->second, *loaded, liveTurn->external->basedOn);
                },
                std::optional<std::expected<ChatScreenSource, std::string>>{
                    std::unexpected(std::string{"the screen's document could not be read in time"})}));
    }

    // Assembles the turn from the document the person has in front of them: the draft the request carries when the
    // checks a proposal meets pass it, and @p stored, the screen's own document, otherwise. A draft comes from the
    // client, so one that fails them offers nothing.
    static void assembleShown(std::shared_ptr<Shared> const& self, TurnPtr const& turn, CatalogReply const& catalog,
                              std::map<std::string, Json, std::less<>> const& schemas, Document const& stored,
                              std::string const& basedOn) {
        if (!turn->request.draft || !self->options.draftCheck) {
            assemble(self, turn, catalog, schemas, stored);
            return;
        }
        struct Held {
            CatalogReply catalog;
            std::map<std::string, Json, std::less<>> schemas;
            Document stored;
        };
        auto const held = std::make_shared<Held const>(Held{.catalog = catalog, .schemas = schemas, .stored = stored});
        using Checked = std::optional<std::string>;
        self->options.draftCheck(
            turn->session, basedOn, *turn->request.draft,
            onWorker<Checked>(
                self, turn,
                [held](std::shared_ptr<Shared> const& liveSelf, TurnPtr const& liveTurn, Checked refused) {
                    auto draft = loadDocumentText(*liveTurn->request.draft);
                    if (!refused && !draft) {
                        refused = draft.error().message();
                    }
                    if (refused) {
                        log::logInfo("[chat] the tools come from the stored screen: the draft on it is refused: {}",
                                     *refused);
                    }
                    assemble(liveSelf, liveTurn, held->catalog, held->schemas, refused ? held->stored : *draft);
                },
                std::optional<Checked>{Checked{"it could not be checked in time"}}));
    }

    static void assemble(std::shared_ptr<Shared> const& self, TurnPtr const& turn, CatalogReply const& catalog,
                         std::map<std::string, Json, std::less<>> const& schemas, Document const& document) {
        std::set<std::string, std::less<>> const permitted(catalog.permitted.begin(), catalog.permitted.end());
        turn->schemas = std::make_shared<std::map<std::string, Json, std::less<>> const>(schemas);
        turn->tools = screenTools(document, turn->request.models, permitted, schemas,
                                  catalog.actions ? &*catalog.actions : nullptr);
        // An extra tool's name is the one the model is told, so a screen tool that took it is withheld.
        std::erase_if(turn->tools, [&](BoundTool const& tool) {
            bool const taken = extraNamed(*self, tool.spec.name) != nullptr;
            if (taken) {
                log::logWarn("[chat] the screen tool {} is withheld: an extra tool has its name", tool.spec.name);
            }
            return taken;
        });
        turn->system = systemText(*self, turn->request);
        offerExtras(self, turn, 0);
    }

    [[nodiscard]] static ChatTool const* extraNamed(Shared const& self, std::string_view name) {
        auto const found =
            std::ranges::find_if(self.options.tools, [&](ChatTool const& tool) { return tool.spec.name == name; });
        return found == self.options.tools.end() ? nullptr : &*found;
    }

    [[nodiscard]] static ChatToolContext contextOf(Shared& self, Turn const& turn, ChatTool const& tool,
                                                   std::shared_ptr<void const> carried) {
        auto const failed = turn.extraFailures.find(tool.spec.name);
        // The latest accepted draft, else the draft the request began with. `state.draft` is guarded by the mutex.
        std::optional<std::string> document = turn.request.draft;
        {
            std::scoped_lock const lock{self.mutex};
            if (turn.state.draft) {
                document = turn.state.draft;
            }
        }
        return ChatToolContext{.session = turn.session,
                               .request = turn.request,
                               .document = std::move(document),
                               .bundle = self.options.bundle,
                               .limits = self.options.limits,
                               .external = turn.external,
                               .failedCalls = failed == turn.extraFailures.end() ? 0U : failed->second,
                               .carried = std::move(carried),
                               .schemas = turn.schemas};
    }

    // What a completion runs once its answer reaches the worker: the service, the turn and the answer.
    template <typename Value>
    using Continuation = std::function<void(std::shared_ptr<Shared> const&, TurnPtr const&, Value)>;

    // Wraps a completion so it runs once, on the worker, and only while the turn does: a handler, an offer or the
    // document source may answer from any thread, twice, or after the turn stopped. With @p onTimeout, the call is
    // answered with it once `ChatLimits::toolCallTimeout` passes without an answer.
    //
    // The completion holds the service and the turn weakly, and @p then must not own either: a tool may keep the
    // completion for as long as it likes, and one that owned them would keep a stopped turn, or the whole service,
    // alive through its own handler, which the service owns. An answer that finds either gone is dropped.
    template <typename Value>
    [[nodiscard]] static std::function<void(Value)> onWorker(std::shared_ptr<Shared> const& self, TurnPtr const& turn,
                                                             Continuation<Value> then,
                                                             std::optional<Value> onTimeout = std::nullopt) {
        auto const fired = std::make_shared<std::atomic<bool>>(false);
        std::function<void(Value)> deliver = [weakSelf = std::weak_ptr<Shared>{self},
                                              weakTurn = std::weak_ptr<Turn>{turn}, then = std::move(then),
                                              fired](Value value) {
            if (fired->exchange(true)) {
                return;
            }
            auto lockedSelf = weakSelf.lock();
            auto lockedTurn = weakTurn.lock();
            if (lockedSelf == nullptr || lockedTurn == nullptr) {
                return;
            }
            auto const held = std::make_shared<Value>(std::move(value));
            step(lockedSelf, lockedTurn, [lockedSelf, lockedTurn, then, held] {
                disarm(lockedSelf, lockedTurn);
                then(lockedSelf, lockedTurn, std::move(*held));
            });
        };
        if (onTimeout) {
            armDeadline(self, turn, deliver, std::move(*onTimeout));
        }
        return deliver;
    }

    // Answers @p deliver with @p onTimeout when the call's time is up. The timer holds the turn and the service weakly
    // and hands the answer to the worker. The timer's thread may still end up releasing the last reference to either,
    // which destroys the scheduler from its own callback; that is safe because `TimeoutScheduler::fire` touches
    // nothing after running the callback, and `~IoLoop` detaches instead of joining when it runs on its own thread.
    template <typename Value>
    static void armDeadline(std::shared_ptr<Shared> const& self, TurnPtr const& turn,
                            std::function<void(Value)> const& deliver, Value onTimeout) {
        auto const limit = self->options.limits.toolCallTimeout;
        if (limit.count() <= 0) {
            return;
        }
        // NOLINTNEXTLINE(misc-const-correctness): `schedule` is not const; the template hides that from the check.
        ::morph::async::detail::TimeoutScheduler* timers = nullptr;
        std::uint64_t seq = 0;
        {
            std::scoped_lock const lock{self->mutex};
            if (self->closed) {
                return;
            }
            if (self->timers == nullptr) {
                self->timers = std::make_unique<::morph::async::detail::TimeoutScheduler>();
            }
            timers = self->timers.get();
            seq = ++turn->deadlineSeq;
            turn->deadline = [deliver, value = std::move(onTimeout)] { deliver(value); };
        }
        auto const handle =
            timers->schedule(limit, [weakSelf = std::weak_ptr<Shared>{self}, weakTurn = std::weak_ptr<Turn>{turn}, seq,
                                     worker = self->options.worker] {
                auto lockedSelf = weakSelf.lock();
                auto lockedTurn = weakTurn.lock();
                if (lockedSelf == nullptr || lockedTurn == nullptr) {
                    return;
                }
                std::function<void()> fire;
                {
                    std::scoped_lock const lock{lockedSelf->mutex};
                    if (lockedTurn->deadlineSeq == seq) {
                        fire = std::move(lockedTurn->deadline);
                        lockedTurn->deadline = nullptr;
                    }
                }
                if (!fire) {
                    return;
                }
                try {
                    worker->post([fire = std::move(fire), lockedSelf = std::move(lockedSelf),
                                  lockedTurn = std::move(lockedTurn)] { fire(); });
                    // NOLINTNEXTLINE(bugprone-empty-catch): the worker is gone, so the turn is being torn down.
                } catch (...) {
                }
            });
        std::scoped_lock const lock{self->mutex};
        if (turn->deadlineSeq == seq) {
            turn->deadlineHandle = handle;
        }
    }

    // The call's answer arrived: its deadline is no longer needed.
    static void disarm(std::shared_ptr<Shared> const& self, TurnPtr const& turn) {
        std::function<void()> pending;
        std::optional<::morph::async::detail::TimeoutScheduler::Handle> handle;
        {
            std::scoped_lock const lock{self->mutex};
            pending = takeDeadline(*self, *turn, handle);
        }
        cancelTimer(*self, handle);
    }

    // Asks each extra tool, one at a time, whether this turn offers it, and then starts the model.
    // NOLINTNEXTLINE(misc-no-recursion): each pass takes the next of the service's fixed list of tools.
    static void offerExtras(std::shared_ptr<Shared> const& self, TurnPtr const& turn, std::size_t index) {
        if (index >= self->options.tools.size()) {
            Message said{.role = "user", .text = turn->request.text, .calls = {}, .results = {}, .opaque = {}};
            {
                std::scoped_lock const lock{self->mutex};
                turn->messages = self->conversations.history(keyOf(*turn), self->now());
                turn->said = said;
            }
            turn->messages.push_back(std::move(said));
            callProvider(self, turn);
            return;
        }
        ChatTool const& tool = self->options.tools.at(index);
        // NOLINTNEXTLINE(misc-no-recursion): each pass takes the next of the service's fixed list of tools.
        auto const accepted = [index, &tool](std::shared_ptr<Shared> const& liveSelf, TurnPtr const& liveTurn,
                                             ChatToolOffer const& offer) {
            if (!offer.system.empty()) {
                liveTurn->system += "\n\n" + offer.system;
            }
            if (offer.offered) {
                liveTurn->extras.push_back(&tool);
                liveTurn->carried.insert_or_assign(tool.spec.name, offer.carried);
            }
            offerExtras(liveSelf, liveTurn, index + 1);
        };
        if (!tool.offer) {
            accepted(self, turn, ChatToolOffer{.offered = true, .system = {}, .carried = nullptr});
            return;
        }
        auto const answered =
            onWorker<ChatToolOffer>(self, turn, accepted,
                                    ChatToolOffer{.offered = false,
                                                  .system = "You cannot use the tool " + tool.spec.name +
                                                            " in this turn: it did not answer in time.",
                                                  .carried = nullptr});
        try {
            tool.offer(contextOf(*self, *turn, tool, nullptr), answered);
        } catch (std::exception const& error) {
            log::logWarn("[chat] the extra tool {} failed to answer whether it is offered: {}", tool.spec.name,
                         error.what());
            answered(ChatToolOffer{.offered = false, .system = {}, .carried = nullptr});
        } catch (...) {
            answered(ChatToolOffer{.offered = false, .system = {}, .carried = nullptr});
        }
    }

    // Adds a piece of the model's text to the turn, which the caller's lock guards. A round's first piece opens a
    // new text part, and a blank line separates it from the rounds before, so one round's end and the next one's
    // start do not run together. Returns whether the piece opens a round that follows tool calls.
    static bool addText(Turn& turn, std::string const& piece) {
        TurnState& state = turn.state;
        bool const opens = !turn.roundStreamed;
        turn.roundStreamed = true;
        if (!opens) {
            state.parts.back().text += piece;
            state.text += piece;
            return false;
        }
        bool const afterTools = !state.parts.empty() && state.parts.back().kind == "tool";
        if (!state.text.empty()) {
            state.text += "\n\n";
        }
        state.parts.push_back(TurnPart{.kind = "text", .text = piece, .step = {}});
        state.text += piece;
        return afterTools;
    }

    [[nodiscard]] static std::string systemText(Shared const& self, TurnRequest const& request) {
        std::string text = self.options.systemPrompt;
        text += "\n\nThe open screen is " + request.screenId + ".";
        if (!request.title.empty()) {
            text += " The person sees it titled \"" + request.title +
                    "\" and knows the record by that name, so call it so, not by a key or an internal number.";
        }
        if (!request.paramsJson.empty()) {
            text += " Its params are " + request.paramsJson + ".";
        }
        for (ModelRef const& model : request.models) {
            if (!model.primary.empty()) {
                text += " Its model " + model.alias + " is working on " + model.primary + ".";
            }
        }
        return text;
    }

    static void callProvider(std::shared_ptr<Shared> const& self, TurnPtr const& turn) {
        turn->roundText.clear();
        turn->roundStreamed = false;
        Request request{.system = turn->system, .messages = turn->messages, .tools = {}};
        request.tools.reserve(turn->tools.size() + turn->extras.size());
        for (BoundTool const& tool : turn->tools) {
            request.tools.push_back(tool.spec);
        }
        for (ChatTool const* const tool : turn->extras) {
            request.tools.push_back(tool->spec);
        }
        std::size_t round = 0;
        {
            std::scoped_lock const lock{self->mutex};
            round = ++turn->asked;
        }
        ProviderSink sink;
        sink.text = [self, turn](std::string const& piece) {
            if (piece.empty()) {
                return;
            }
            bool newRound = false;
            std::uint64_t seq = 0;
            {
                std::scoped_lock const lock{self->mutex};
                if (turn->state.status != TurnStatus::Running) {
                    return;
                }
                newRound = addText(*turn, piece);
                seq = ++turn->seq;
            }
            announce(*self, *turn, seq, "text", piece,
                     EventExtras{.arguments = {}, .ok = false, .newRound = newRound});
        };
        sink.done = [self, turn, round](std::expected<Response, std::string> outcome) {
            auto const held = std::make_shared<std::expected<Response, std::string>>(std::move(outcome));
            step(self, turn, [self, turn, round, held] { answered(self, turn, round, std::move(*held)); });
        };
        auto const call = self->options.provider->stream(std::move(request), std::move(sink));
        bool stale = false;
        {
            std::scoped_lock const lock{self->mutex};
            stale = turn->state.status != TurnStatus::Running;
            if (!stale && turn->answeredRound < round) {
                turn->call = call;
            }
        }
        // The turn stopped while the call was being started, so nothing else will cancel it.
        if (stale && call != nullptr) {
            call->cancel();
        }
    }

    static void answered(std::shared_ptr<Shared> const& self, TurnPtr const& turn, std::size_t round,
                         std::expected<Response, std::string> outcome) {
        {
            std::scoped_lock const lock{self->mutex};
            turn->answeredRound = std::max(turn->answeredRound, round);
            turn->call = nullptr;
        }
        if (!outcome) {
            finish(self, turn, TurnStatus::Failed, outcome.error());
            return;
        }
        bool announceText = false;
        bool newRound = false;
        std::uint64_t seq = 0;
        {
            std::scoped_lock const lock{self->mutex};
            if (!turn->roundStreamed && !outcome->text.empty()) {
                newRound = addText(*turn, outcome->text);
                seq = ++turn->seq;
                announceText = true;
            }
        }
        if (announceText) {
            announce(*self, *turn, seq, "text", outcome->text,
                     EventExtras{.arguments = {}, .ok = false, .newRound = newRound});
        }
        turn->messages.push_back(Message{.role = "assistant",
                                         .text = outcome->text,
                                         .calls = outcome->calls,
                                         .results = {},
                                         .opaque = std::move(outcome->opaque)});
        if (outcome->calls.empty()) {
            remember(*self, *turn, {turn->messages.back()});
            finish(self, turn, TurnStatus::Done);
            return;
        }
        turn->pending.assign(outcome->calls.begin(), outcome->calls.end());
        {
            std::scoped_lock const lock{self->mutex};
            turn->round = Turn::Round{.asked = turn->messages.back(), .results = {}, .started = 0};
        }
        nextTool(self, turn);
    }

    // NOLINTNEXTLINE(misc-no-recursion): each pass takes one pending call, and maxToolCallsPerTurn bounds them.
    static void nextTool(std::shared_ptr<Shared> const& self, TurnPtr const& turn) {
        if (turn->pending.empty()) {
            {
                // One lock for taking the round and keeping it, so a stop between the two cannot lose it.
                std::scoped_lock const lock{self->mutex};
                if (turn->state.status != TurnStatus::Running || !turn->round) {
                    return;
                }
                Turn::Round round = std::move(*turn->round);
                turn->round.reset();
                turn->messages.push_back(Message{
                    .role = "user", .text = {}, .calls = {}, .results = std::move(round.results), .opaque = {}});
                rememberHeld(*self, *turn, {round.asked, turn->messages.back()});
            }
            callProvider(self, turn);
            return;
        }
        std::size_t const cap = self->options.limits.maxToolCallsPerTurn;
        if (turn->toolCalls >= cap) {
            finish(self, turn, TurnStatus::Failed,
                   "the turn reached its limit of " + std::to_string(cap) + " tool calls");
            return;
        }
        ++turn->toolCalls;
        {
            std::scoped_lock const lock{self->mutex};
            // A stop from another thread has recorded this call as one that never ran.
            if (turn->state.status != TurnStatus::Running) {
                return;
            }
            if (turn->round) {
                ++turn->round->started;
            }
        }
        ToolCall const call = std::move(turn->pending.front());
        turn->pending.pop_front();
        auto const tool = std::ranges::find_if(
            turn->tools, [&](BoundTool const& candidate) { return candidate.spec.name == call.name; });
        auto const extra = std::ranges::find_if(
            turn->extras, [&](ChatTool const* candidate) { return candidate->spec.name == call.name; });
        if (tool == turn->tools.end() && extra == turn->extras.end()) {
            report(self, turn, call, false, "no tool on this screen is named " + call.name);
            return;
        }
        auto arguments = parseJson(call.argumentsJson.empty() ? std::string_view{"{}"} : call.argumentsJson);
        if (!arguments || !std::holds_alternative<Json::object_t>(arguments->data)) {
            report(self, turn, call, false, "the arguments are not a JSON object");
            return;
        }
        if (extra != turn->extras.end()) {
            runExtra(self, turn, call, **extra, std::move(*arguments));
            return;
        }
        run(self, turn, call, *tool, turn->request.answersModels.value_or(false) ? IfGone::AskClient : IfGone::Fail);
    }

    // Runs an extra tool's handler. Whatever it does, the call ends as a result the model reads: a handler that
    // throws is a failed call, not a fault of the turn.
    static void runExtra(std::shared_ptr<Shared> const& self, TurnPtr const& turn, ToolCall const& call,
                         ChatTool const& tool, Json arguments) {
        auto const carried = turn->carried.find(tool.spec.name);
        auto context = contextOf(*self, *turn, tool, carried == turn->carried.end() ? nullptr : carried->second);
        auto const done = onWorker<ChatToolOutcome>(
            self, turn,
            [call](std::shared_ptr<Shared> const& stillSelf, TurnPtr const& stillTurn, ChatToolOutcome outcome) {
                finishExtra(stillSelf, stillTurn, call, std::move(outcome));
            },
            ChatToolOutcome{.text = "the tool did not answer in time",
                            .isError = true,
                            .draft = std::nullopt,
                            .stop = std::nullopt});
        try {
            tool.handler(std::move(context), std::move(arguments), done);
        } catch (std::exception const& error) {
            log::logWarn("[chat] the extra tool {} threw: {}", tool.spec.name, error.what());
            done(ChatToolOutcome{
                .text = "the tool failed", .isError = true, .draft = std::nullopt, .stop = std::nullopt});
        } catch (...) {
            done(ChatToolOutcome{
                .text = "the tool failed", .isError = true, .draft = std::nullopt, .stop = std::nullopt});
        }
    }

    static void finishExtra(std::shared_ptr<Shared> const& self, TurnPtr const& turn, ToolCall const& call,
                            ChatToolOutcome outcome) {
        // A draft is bounded here whatever tool made it, so none can send the client more than the limit.
        std::size_t const limit = self->options.limits.maxDraftBytes;
        if (!outcome.isError && outcome.draft && outcome.draft->size() > limit) {
            outcome = ChatToolOutcome{.text = "the tool's draft is longer than " + std::to_string(limit) + " bytes",
                                      .isError = true,
                                      .draft = std::nullopt,
                                      .stop = std::move(outcome.stop)};
        }
        if (outcome.isError) {
            ++turn->extraFailures[call.name];
        }
        // A failed call accepted nothing, whatever it carries. A turn that stopped meanwhile records nothing, as
        // `remember` does: the status is read under the lock the draft is set under.
        bool const accepted = outcome.draft && !outcome.isError;
        std::uint64_t seq = 0;
        {
            std::scoped_lock const lock{self->mutex};
            if (turn->state.status != TurnStatus::Running) {
                return;
            }
            if (accepted) {
                turn->state.draft = *outcome.draft;
                seq = ++turn->seq;
            }
        }
        if (accepted) {
            announce(*self, *turn, seq, "draft", *outcome.draft);
        }
        report(self, turn, call, !outcome.isError, outcome.text, std::move(outcome.stop));
    }

    // Asks the client for the instances its screen holds now, and runs @p call again on the one that took the place of
    // @p gone. A screen the person mounts again during the turn, such as by a preview, holds new instances. The call
    // that found no instance ran nothing, so running it again repeats nothing; an action that failed in the same words
    // ran on an instance the screen still holds, and is not run again. It fails with @p reason when the
    // client answers with no such instance, or not in time.
    static void runOnNewInstance(std::shared_ptr<Shared> const& self, TurnPtr const& turn, ToolCall const& call,
                                 std::uint64_t gone, std::string const& reason) {
        using Models = std::vector<ModelRef>;
        auto taken = onWorker<Models>(
            self, turn,
            [call, gone, reason](std::shared_ptr<Shared> const& stillSelf, TurnPtr const& stillTurn, Models models) {
                for (BoundTool& tool : stillTurn->tools) {
                    // The record must be the same one: the person asked about that one.
                    auto const now = std::ranges::find_if(models, [&](ModelRef const& model) {
                        return model.path == tool.model.path && model.alias == tool.model.alias &&
                               model.modelType == tool.model.modelType && model.primary == tool.model.primary;
                    });
                    if (now != models.end()) {
                        tool.model.instanceId = now->instanceId;
                    }
                }
                auto const tool = std::ranges::find_if(
                    stillTurn->tools, [&](BoundTool const& candidate) { return candidate.spec.name == call.name; });
                if (tool == stillTurn->tools.end() || tool->model.instanceId == gone) {
                    report(stillSelf, stillTurn, call, false, reason);
                    return;
                }
                run(stillSelf, stillTurn, call, *tool, IfGone::Fail);
            },
            Models{});
        std::uint64_t seq = 0;
        {
            std::scoped_lock const lock{self->mutex};
            if (turn->state.status != TurnStatus::Running) {
                return;
            }
            turn->awaitingModels = std::move(taken);
            seq = ++turn->seq;
        }
        announce(*self, *turn, seq, kModelsEventKind, {});
    }

    // How the server answers a call on an instance it does not hold.
    static constexpr std::string_view kModelGone = "model not found";

    // What a call does when its model instance is gone.
    enum class IfGone : std::uint8_t { Fail, AskClient };

    static void run(std::shared_ptr<Shared> const& self, TurnPtr const& turn, ToolCall const& call,
                    BoundTool const& tool, IfGone ifGone) {
        auto const server = serverOf(*self);
        if (server == nullptr) {
            throw Shown{"the server is gone"};
        }
        wire::Envelope env;
        env.modelId = tool.model.instanceId;
        env.modelType = tool.model.modelType;
        env.actionType = tool.action;
        env.body = call.argumentsJson.empty() ? std::string{"{}"} : call.argumentsJson;
        env.callId = self->nextCall.fetch_add(1);
        env.session = turn->session;
        bool const unrecorded =
            changesData(tool.action) && !self->options.dispatcher->isLoggable(tool.model.modelType, tool.action);
        server->executeWithOrigin(
            std::move(env), session::RunOrigin{.kind = "assistant", .text = turn->request.text},
            [self, turn, call, unrecorded, ifGone, instance = tool.model.instanceId](std::string const& text) {
                step(self, turn, [self, turn, call, unrecorded, ifGone, instance, text] {
                    auto const reply = wire::decode(text);
                    if (reply.kind == "ok") {
                        report(self, turn, call, true,
                               unrecorded ? reply.body + "\nThis action is not journaled." : reply.body);
                    } else if (ifGone == IfGone::AskClient && reply.message == kModelGone) {
                        runOnNewInstance(self, turn, call, instance, reply.message);
                    } else {
                        report(self, turn, call, false, reply.message);
                    }
                });
            });
    }

    // @p text, cut at a character's edge when it is longer than @p limit, and saying so, so a model or a person
    // does not take a part for the whole.
    [[nodiscard]] static std::string bounded(std::string const& text, std::size_t limit) {
        if (text.size() <= limit) {
            return text;
        }
        std::size_t end = limit;
        while (end > 0 && (static_cast<unsigned char>(text.at(end)) & 0xC0U) == 0x80U) {
            --end;
        }
        return text.substr(0, end) + "\n[cut off: the whole was " + std::to_string(text.size()) + " bytes]";
    }

    // Records what a tool call came to, and moves on to the next one.
    // NOLINTNEXTLINE(misc-no-recursion): each pass takes one pending call, and maxToolCallsPerTurn bounds them.
    static void report(std::shared_ptr<Shared> const& self, TurnPtr const& turn, ToolCall const& call, bool succeeded,
                       std::string const& text, std::optional<std::string> stop = std::nullopt) {
        std::uint64_t seq = 0;
        {
            std::scoped_lock const lock{self->mutex};
            // The turn's last event is out, and what it did is in the conversation already.
            if (turn->state.status != TurnStatus::Running) {
                return;
            }
            seq = ++turn->seq;
            ToolStep step{.name = call.name,
                          .ok = succeeded,
                          .message = bounded(text, kStepMessageBytes),
                          .arguments = bounded(call.argumentsJson, kStepMessageBytes)};
            turn->state.parts.push_back(TurnPart{.kind = "tool", .text = {}, .step = step});
            turn->state.steps.push_back(std::move(step));
            if (turn->round) {
                turn->round->results.push_back(
                    ToolResult{.callId = call.id,
                               .text = bounded(text, self->options.limits.maxToolResultBytes),
                               .isError = !succeeded});
            }
        }
        announce(*self, *turn, seq, "tool", call.name,
                 EventExtras{
                     .arguments = bounded(call.argumentsJson, kStepMessageBytes), .ok = succeeded, .newRound = false});
        if (stop) {
            finish(self, turn, TurnStatus::Failed, bounded(*stop, kStepMessageBytes));
            return;
        }
        nextTool(self, turn);
    }
};

namespace {

// A tool name a provider's format accepts, without the `__` a screen's own tools carry.
bool validToolName(std::string const& name) {
    constexpr std::size_t kLongestName = 64;
    return !name.empty() && name.size() <= kLongestName && !name.contains("__") &&
           std::ranges::all_of(name, [](char chr) {
               return (chr >= 'a' && chr <= 'z') || (chr >= 'A' && chr <= 'Z') || (chr >= '0' && chr <= '9') ||
                      chr == '_' || chr == '-';
           });
}

}  // namespace

ChatService::ChatService(ChatOptions options) : _shared{std::make_shared<Shared>(std::move(options))} {
    std::set<std::string, std::less<>> names;
    for (ChatTool const& tool : _shared->options.tools) {
        if (!validToolName(tool.spec.name)) {
            throw std::invalid_argument{"ChatService: `" + tool.spec.name + "` is not a name an extra tool may have"};
        }
        if (!names.insert(tool.spec.name).second) {
            throw std::invalid_argument{"ChatService: two extra tools are named `" + tool.spec.name + "`"};
        }
        if (!tool.handler) {
            throw std::invalid_argument{"ChatService: the extra tool `" + tool.spec.name + "` has no handler"};
        }
    }
    if (_shared->options.provider != nullptr &&
        (_shared->options.worker == nullptr || _shared->options.bundle == nullptr)) {
        throw std::invalid_argument{"ChatService: a provider needs a worker and a bundle"};
    }
    if (_shared->options.transcriber != nullptr) {
        ChatLimits const& limits = _shared->options.limits;
        if (_shared->options.provider == nullptr) {
            throw std::invalid_argument{"ChatService: a transcriber needs a provider"};
        }
        if (limits.maxDictationSeconds == 0 || limits.maxDictationBytes == 0 ||
            limits.maxTranscriptionsPerPrincipal == 0 || limits.transcriptionRetention.count() <= 0) {
            throw std::invalid_argument{"ChatService: a dictation limit of 0 would refuse every dictation"};
        }
        if (limits.maxDictationBytes > kMaxDictationBytes) {
            throw std::invalid_argument{"ChatService: maxDictationBytes is above " +
                                        std::to_string(kMaxDictationBytes)};
        }
    }
}

ChatService::~ChatService() {
    // Stopping a turn builds the event that announces it, which can fail to allocate. A destructor must not throw,
    // and that event is only a hint.
    try {
        Shared::stopWhere(_shared, [](Turn const&) { return true; });
        // Nobody is left to read a transcription, so it is cancelled and announced to no one.
        Shared::stopTranscriptionsWhere(
            _shared, [](Transcription const&) { return true; }, "the chat service stopped", Shared::Tell::No);
        // A deadline's callback posts to the worker, which may go as soon as this returns: a running one is waited
        // for and none starts after it. Outside the lock, which that callback takes.
        ::morph::async::detail::TimeoutScheduler* timers = nullptr;
        {
            std::scoped_lock const lock{_shared->mutex};
            _shared->closed = true;
            timers = _shared->timers.get();
        }
        if (timers != nullptr) {
            timers->stop();
        }
        // NOLINTNEXTLINE(bugprone-empty-catch)
    } catch (...) {
    }
}

std::string ChatService::err(wire::Envelope const& request, std::string message) {
    return wire::encode(wire::makeErr(std::move(message), request.callId));
}

bool ChatService::serves(std::string_view kind) const {
    if (_shared->options.provider == nullptr) {
        return false;
    }
    if (kind == kTranscribeKind || kind == kTranscriptionKind) {
        return _shared->options.transcriber != nullptr;
    }
    return kind == kTurnKind || kind == kStateKind || kind == kCancelKind || kind == kModelsKind || kind == kEndKind;
}

std::string ChatService::handle(wire::Envelope const& request, session::IAuthorizer const& authorizer) {
    backend::ConnectionFacts facts;
    return handle(request, authorizer, facts);
}

std::string ChatService::handle(wire::Envelope const& request, session::IAuthorizer const& authorizer,
                                backend::ConnectionFacts& facts) {
    if (!authorizer.authorize(request.session, "ui", "chat")) {
        return err(request, std::string{wire::kUnauthorizedMessage});
    }
    if (request.kind == kTurnKind) {
        return Shared::startTurn(_shared, request, facts.cid);
    }
    if (request.kind == kStateKind) {
        return _shared->readState(request, facts.cid);
    }
    if (request.kind == kTranscribeKind) {
        return Shared::startTranscription(_shared, request, facts.cid);
    }
    if (request.kind == kTranscriptionKind) {
        return _shared->readTranscription(request, facts.cid);
    }
    if (request.kind == kModelsKind) {
        return Shared::takeModels(_shared, request, facts.cid);
    }
    if (request.kind == kCancelKind) {
        std::string const owner = ownerOf(request.session, facts.cid);
        auto const cid = facts.cid;
        Shared::stopWhere(_shared, [&](Turn const& turn) { return turn.cid == cid && turn.owner == owner; });
        return wire::encode(wire::makeOk(request.callId));
    }
    return Shared::endChat(_shared, request, facts.cid);
}

void ChatService::bound(std::weak_ptr<backend::RemoteServer> const& server) {
    {
        std::scoped_lock const lock{_shared->mutex};
        _shared->server = server;
    }
    if (_shared->options.provider != nullptr) {
        _shared->warnAboutOptOuts();
    }
}

void ChatService::connectionClosed(backend::ConnectionId cid) {
    Shared::stopWhere(_shared, [cid](Turn const& turn) { return turn.cid == cid; });
    // No one can read a closed connection's transcriptions: they are cancelled silently and forgotten.
    Shared::stopTranscriptionsWhere(
        _shared, [cid](Transcription const& entry) { return entry.cid == cid; }, "the connection closed",
        Shared::Tell::No);
    std::scoped_lock const lock{_shared->mutex};
    std::erase_if(_shared->transcriptions, [cid](auto const& held) { return held.second->cid == cid; });
    // Nor what belongs to the connection alone: its conversations and its finished turns.
    std::string const alone = ownerOf({}, cid);
    _shared->conversations.endAll(alone);
    _shared->forgetFinished(alone);
}

}  // namespace morph::ui::chat
