// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <chrono>
#include <compare>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../core/wire.hpp"
#include "elapsed.hpp"
#include "provider.hpp"

/// @file
/// @brief What a chat remembers between turns. Specified in `docs/spec/ui/chat.md`.

namespace morph::ui::chat {

/// @brief What a `transcribe` request carries beyond the base64 audio, in bytes: the request body's own JSON
///        (`mediaType`, the optional `language`, the framing) escaped once more inside the envelope, and the
///        envelope's other fields, among them the session context. The session token has no bound in code, so the
///        margin is the one the inline file cap leaves for the same envelope (`kMaxInlineFileBytes`), far above a
///        signed token's few hundred bytes.
inline constexpr std::size_t kDictationEnvelopeOverhead = std::size_t{64} * 1024;

/// @brief The largest dictated clip a server may accept, in bytes before base64: what fits one envelope once grown by
///        4/3 and wrapped in `kDictationEnvelopeOverhead`. Past it the transport, not the chat, would refuse the
///        request, and the person would not learn which bound they crossed.
inline constexpr std::size_t kMaxDictationBytes = (wire::kMaxEnvelopeBytes - kDictationEnvelopeOverhead) * 3 / 4;

/// @brief Bounds on what chats may consume.
struct ChatLimits {
    /// @brief Tool calls one turn may make, malformed ones included. A record's contents reach the model and could
    ///        steer it, so this is also what bounds the harm one turn can do.
    std::size_t maxToolCallsPerTurn = 16;
    /// @brief Turns one principal may have running.
    std::size_t maxTurnsPerPrincipal = 2;
    /// @brief Turns one connection may have running.
    std::size_t maxTurnsPerConnection = 1;
    /// @brief Conversations kept per principal; past it the least recently used is dropped.
    std::size_t maxConversationsPerPrincipal = 32;
    /// @brief Messages kept per conversation; past it the oldest are dropped.
    std::size_t maxMessagesPerConversation = 200;
    /// @brief The longest text one turn may carry.
    std::size_t maxTextBytes = std::size_t{64} * 1024;
    /// @brief The most a turn may say about where the person is: its screen id, identity, title and params, and each
    ///        model's path, alias, type and primary key with 8 bytes for its instance id, together. All of it goes
    ///        into the system text on every round, so it is bounded like the text.
    std::size_t maxContextBytes = std::size_t{32} * 1024;
    /// @brief The most of one tool's result the model is given; past it the result is cut, and the model told.
    std::size_t maxToolResultBytes = std::size_t{64} * 1024;
    /// @brief The most one conversation holds; past it the oldest messages are dropped. Without it, one large result
    ///        kept in a conversation would make every later request on that record too large.
    std::size_t maxConversationBytes = std::size_t{1024} * 1024;
    /// @brief The longest patch the assistant sends to change a screen. It bounds the proposal only: the document it
    ///        is applied to, the document while it applies and the draft that results are bounded by
    ///        `maxDraftBytes`.
    std::size_t maxProposalBytes = std::size_t{64} * 1024;
    /// @brief The longest document the assistant is given as a draft or offered to edit, and the longest draft a turn
    ///        carries or accepts. A turn carrying a larger draft is refused, and a larger screen is not offered for
    ///        editing.
    std::size_t maxDraftBytes = std::size_t{256} * 1024;
    /// @brief The longest document the system text carries whole. A larger one is described by an outline, and the
    ///        assistant reads the rest through the screen's read tools.
    std::size_t maxInlineDocumentBytes = std::size_t{16} * 1024;
    /// @brief The refused proposals one turn may make. The turn that makes this many ends, with the last refusal
    ///        told to the person, and leaves the window as it was.
    std::size_t maxProposalsPerTurn = 3;
    /// @brief How long the chat waits for one extra tool's offer or handler, for the document source, or for the
    ///        transcriber, to answer. Past it the call counts as failed (an offer as declined, the source as failing
    ///        the turn, a transcription as failed) and a late answer is ignored, so a tool that never answers cannot
    ///        hold a turn or a dictation. Zero or less: no deadline, and a transcriber that never answers holds its
    ///        slots until `ui-chat-end` or the connection closing.
    std::chrono::milliseconds toolCallTimeout{std::chrono::seconds{30}};
    /// @brief How long an untouched conversation is kept.
    std::chrono::minutes idleRetention{std::chrono::hours{8}};
    /// @brief The longest clip a person may dictate, in seconds; the client stops recording there.
    std::size_t maxDictationSeconds = 60;
    /// @brief The largest clip the server takes, in bytes after decoding; the client stops recording before a clip
    ///        would pass it. At most `kMaxDictationBytes`.
    std::size_t maxDictationBytes = std::size_t{4} * 1024 * 1024;
    /// @brief Transcriptions one principal may have running across connections. One connection may have one.
    std::size_t maxTranscriptionsPerPrincipal = 2;
    /// @brief How long a finished transcription stays readable before it is forgotten.
    std::chrono::seconds transcriptionRetention{60};
};

/// @brief Which conversation a turn belongs to.
struct ConversationKey {
    /// @brief The verified principal.
    std::string principal;
    /// @brief The screen's id.
    std::string screenId;
    /// @brief The screen's identity value, which is already what "this record" means to a document; empty for none.
    std::string identity;

    /// @brief Orders keys, for the store's map.
    /// @param other The other key.
    /// @return Their order.
    auto operator<=>(ConversationKey const& other) const = default;
};

/// @brief The conversations a server is holding, in memory, bounded by `ChatLimits`.
///
/// Not thread-safe: `ChatService` guards it. Nothing survives a restart, and the journal keeps what actually changed.
class ConversationStore {
public:
    /// @brief An empty store.
    /// @param limits Its bounds.
    explicit ConversationStore(ChatLimits const& limits) : _limits{limits} {}

    /// @brief A conversation's messages, oldest first. Reading it counts as using it.
    /// @param key The conversation.
    /// @param now The current time.
    /// @return Its messages; none when it does not exist or has been idle too long.
    [[nodiscard]] std::vector<Message> history(ConversationKey const& key, std::chrono::steady_clock::time_point now) {
        auto const found = _conversations.find(key);
        if (found == _conversations.end()) {
            return {};
        }
        if (pastLimit(now - found->second.touched, _limits.idleRetention)) {
            _conversations.erase(found);
            return {};
        }
        found->second.touched = now;
        return found->second.messages;
    }

    /// @brief Adds a message, then applies every bound.
    /// @param key     The conversation, made if it does not exist.
    /// @param message The message.
    /// @param now     The current time.
    void append(ConversationKey const& key, Message message, std::chrono::steady_clock::time_point now) {
        std::erase_if(_conversations,
                      [&](auto const& held) { return pastLimit(now - held.second.touched, _limits.idleRetention); });
        Conversation& conversation = _conversations[key];
        conversation.touched = now;
        conversation.messages.push_back(std::move(message));
        trim(conversation.messages);
        evictFor(key);
    }

    /// @brief Ends every conversation of @p principal.
    /// @param principal The principal.
    void endAll(std::string_view principal) {
        std::erase_if(_conversations, [&](auto const& held) { return held.first.principal == principal; });
    }

    /// @brief The conversations held.
    /// @return Their number.
    [[nodiscard]] std::size_t size() const noexcept { return _conversations.size(); }

private:
    struct Conversation {
        std::vector<Message> messages;
        std::chrono::steady_clock::time_point touched;
    };

    [[nodiscard]] static std::size_t bytesOf(Message const& message) {
        std::size_t bytes = message.text.size() + message.opaque.size();
        for (ToolCall const& call : message.calls) {
            bytes += call.id.size() + call.name.size() + call.argumentsJson.size();
        }
        for (ToolResult const& result : message.results) {
            bytes += result.callId.size() + result.text.size();
        }
        return bytes;
    }

    // Past a bound the oldest go. Then, on every append, whatever would leave the history starting with anything but
    // something a person said goes too: a provider refuses a history that opens with a reply, or with a result whose
    // call is gone. Every append and not only one that crossed a bound, because a turn whose own messages pass the
    // byte bound loses its first message part way, and the rest of it is appended after that trim.
    void trim(std::vector<Message>& messages) const {
        std::size_t bytes = 0;
        for (Message const& message : messages) {
            bytes += bytesOf(message);
        }
        std::size_t drop = 0;
        while (drop < messages.size() &&
               (messages.size() - drop > _limits.maxMessagesPerConversation || bytes > _limits.maxConversationBytes)) {
            bytes -= bytesOf(messages.at(drop));
            ++drop;
        }
        messages.erase(messages.begin(), messages.begin() + static_cast<std::ptrdiff_t>(drop));
        auto const start = std::ranges::find_if(
            messages, [](Message const& message) { return message.role == "user" && message.results.empty(); });
        if (drop == 0 && start == messages.begin()) {
            return;
        }
        messages.erase(messages.begin(), start);
        // A provider's opaque parts are valid only in the conversation that produced them, and this edited it.
        for (Message& message : messages) {
            message.opaque.clear();
        }
    }

    // Past the bound, the principal's least recently used conversation goes, but never the one in use.
    void evictFor(ConversationKey const& key) {
        std::size_t held = 0;
        auto oldest = _conversations.end();
        for (auto current = _conversations.begin(); current != _conversations.end(); ++current) {
            if (current->first.principal != key.principal) {
                continue;
            }
            ++held;
            if (current->first != key &&
                (oldest == _conversations.end() || current->second.touched < oldest->second.touched)) {
                oldest = current;
            }
        }
        if (held > _limits.maxConversationsPerPrincipal && oldest != _conversations.end()) {
            _conversations.erase(oldest);
        }
    }

    ChatLimits _limits;
    std::map<ConversationKey, Conversation> _conversations;
};

}  // namespace morph::ui::chat
