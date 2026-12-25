// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <glaze/glaze.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "conversations.hpp"

/// @file
/// @brief What a chat is configured with, and an optional reader that fills it from a JSON file. An application may
///        fill `ChatConfig` from anywhere: the file is one way, not the way. Specified in `docs/spec/ui/chat.md`.

namespace morph::ui::chat {

/// @brief Which model provider a chat uses, and how to reach it.
struct ProviderConfig {
    /// @brief The provider's name, as whatever makes providers knows it.
    std::string name;
    /// @brief Where it is reached; empty for its public address.
    std::string baseUrl;
    /// @brief The secret it is called with. It appears in no log and no chat message.
    std::string apiKey;
    /// @brief The model. It has no default: which model a deployment pays for is the deployer's choice.
    std::string model;
    /// @brief The longest answer one call may give; empty leaves it to the provider's own handling.
    std::optional<int> maxTokens;
};

/// @brief Which speech-to-text provider a chat's dictation uses, and how to reach it.
struct TranscriptionConfig {
    /// @brief The provider's name, as whatever makes transcribers knows it.
    std::string name;
    /// @brief Where it is reached; empty for its public address.
    std::string baseUrl;
    /// @brief The model.
    std::string model;
    /// @brief The secret it is called with. It appears in no log and no message.
    std::string apiKey;
    /// @brief The language a clip is transcribed in when its request names none; absent leaves it to the provider.
    std::optional<std::string> language;
};

/// @brief Everything a chat is configured with.
struct ChatConfig {
    /// @brief The provider.
    ProviderConfig provider;
    /// @brief The bounds.
    ChatLimits limits;
    /// @brief What the assistant is told about how to behave; empty for the framework's default.
    std::string systemPrompt;
    /// @brief The dictation's provider; absent when the chat offers no dictation.
    std::optional<TranscriptionConfig> transcription;
};

/// @brief Looks an environment variable up; nothing when it is not set.
using EnvironmentLookup = std::function<std::optional<std::string>(std::string_view)>;

namespace detail {

// The file's shape. Separate from `ChatConfig`, so a limit left out can be told from one given, and so the time limit
// can be spelled in minutes.
struct ProviderFile {
    std::string name;
    std::string baseUrl;
    std::optional<std::string> apiKey;
    std::optional<std::string> apiKeyEnv;
    std::string model;
    std::optional<int> maxTokens;
};

struct TranscriptionFile {
    std::string name;
    std::string baseUrl;
    std::optional<std::string> apiKey;
    std::optional<std::string> apiKeyEnv;
    std::string model;
    std::optional<std::string> language;
};

struct LimitsFile {
    std::optional<std::size_t> maxToolCallsPerTurn;
    std::optional<std::size_t> maxTurnsPerPrincipal;
    std::optional<std::size_t> maxTurnsPerConnection;
    std::optional<std::size_t> maxConversationsPerPrincipal;
    std::optional<std::size_t> maxMessagesPerConversation;
    std::optional<std::size_t> maxTextBytes;
    std::optional<std::size_t> maxContextBytes;
    std::optional<std::size_t> maxToolResultBytes;
    std::optional<std::size_t> maxConversationBytes;
    std::optional<std::size_t> maxProposalBytes;
    std::optional<std::size_t> maxDraftBytes;
    std::optional<std::size_t> maxInlineDocumentBytes;
    std::optional<std::size_t> maxProposalsPerTurn;
    std::optional<std::int64_t> idleRetentionMinutes;
    std::optional<std::int64_t> toolCallTimeoutSeconds;
    std::optional<std::size_t> maxDictationSeconds;
    std::optional<std::size_t> maxDictationBytes;
    std::optional<std::size_t> maxTranscriptionsPerPrincipal;
    std::optional<std::int64_t> transcriptionRetentionSeconds;
};

/// How a configuration is read: strictly, and to its end, so a stray closing brace cannot drop what follows it.
struct ConfigOpts : glz::opts {
    /// Glaze's option, by its name: refuses text after the document other than whitespace.
    // NOLINTNEXTLINE(readability-identifier-naming): Glaze reads the option by this name
    bool validate_trailing_whitespace = true;
};
/// @brief The one set of options every configuration is read with.
inline constexpr ConfigOpts kConfigOpts{{glz::opts{.null_terminated = false, .error_on_unknown_keys = true}}};

struct ConfigFile {
    ProviderFile provider;
    std::optional<TranscriptionFile> transcription;
    LimitsFile limits;
    std::string systemPrompt;
};

/// @brief Looks a variable up in the process's environment.
/// @param name The variable.
/// @return Its value; nothing when it is not set.
[[nodiscard]] inline std::optional<std::string> processEnvironment(std::string_view name) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read at startup, before a server's threads run.
    char const* const value = std::getenv(std::string{name}.c_str());
    return value == nullptr ? std::nullopt : std::optional<std::string>{std::string{value}};
}

/// @brief The key a provider block names: inline, from the environment, or none.
/// @param given       The inline `apiKey`.
/// @param variable    The `apiKeyEnv`.
/// @param environment How the variable is looked up.
/// @param where       What the block is, for the refusal.
/// @return The key, empty for none, or why not: both named, or a variable that is not set.
[[nodiscard]] inline std::expected<std::string, std::string> keyOf(std::optional<std::string> given,
                                                                   std::optional<std::string> const& variable,
                                                                   EnvironmentLookup const& environment,
                                                                   std::string_view where) {
    if (given && variable) {
        return std::unexpected(std::string{where} + " names both `apiKey` and `apiKeyEnv`");
    }
    if (given) {
        return std::move(*given);
    }
    if (!variable) {
        return std::string{};
    }
    auto key = environment ? environment(*variable) : std::nullopt;
    if (!key) {
        return std::unexpected("the environment variable `" + *variable + "` named by `apiKeyEnv` is not set");
    }
    return std::move(*key);
}

}  // namespace detail

/// @brief Reads a chat's configuration from JSON text.
///
/// A key the format does not have is refused, so a misspelled limit cannot silently leave the default in force. What
/// is left out keeps its default. The key comes from `apiKeyEnv`, the name of an environment variable, or from an
/// inline `apiKey`; naming both is refused. A refusal says what is wrong without quoting the text, which may hold the
/// key.
/// @param text        The JSON text.
/// @param environment How `apiKeyEnv` is looked up; the process's environment by default.
/// @return The configuration, or why not.
[[nodiscard]] inline std::expected<ChatConfig, std::string> parseChatConfig(
    std::string_view text, EnvironmentLookup const& environment = detail::processEnvironment) {
    detail::ConfigFile file;
    if (auto const error = glz::read<detail::kConfigOpts>(file, text)) {
        // Without the text, so the reason cannot quote a key held in it.
        return std::unexpected("the chat configuration cannot be read: " + std::string{glz::format_error(error)});
    }
    ChatConfig config;
    config.provider.name = std::move(file.provider.name);
    config.provider.baseUrl = std::move(file.provider.baseUrl);
    config.provider.model = std::move(file.provider.model);
    config.systemPrompt = std::move(file.systemPrompt);
    auto providerKey =
        detail::keyOf(std::move(file.provider.apiKey), file.provider.apiKeyEnv, environment, "the chat configuration");
    if (!providerKey) {
        return std::unexpected(std::move(providerKey.error()));
    }
    config.provider.apiKey = std::move(*providerKey);
    if (file.transcription) {
        detail::TranscriptionFile& block = *file.transcription;
        auto key = detail::keyOf(std::move(block.apiKey), block.apiKeyEnv, environment,
                                 "the chat configuration's `transcription`");
        if (!key) {
            return std::unexpected(std::move(key.error()));
        }
        config.transcription = TranscriptionConfig{.name = std::move(block.name),
                                                   .baseUrl = std::move(block.baseUrl),
                                                   .model = std::move(block.model),
                                                   .apiKey = std::move(*key),
                                                   .language = std::move(block.language)};
    }
    if (file.provider.maxTokens) {
        if (*file.provider.maxTokens <= 0) {
            return std::unexpected(std::string{"the chat configuration's `maxTokens` must be above 0"});
        }
        config.provider.maxTokens = file.provider.maxTokens;
    }
    // A limit of 0 would refuse every turn, so it can only be a mistake.
    auto const apply = [](std::optional<std::size_t> const& given, std::size_t& into, std::string_view name,
                          std::string& problem) {
        if (given) {
            if (*given == 0 && problem.empty()) {
                problem = "the chat configuration's `" + std::string{name} + "` must be above 0";
            }
            into = *given;
        }
    };
    std::string problem;
    detail::LimitsFile const& limits = file.limits;
    apply(limits.maxToolCallsPerTurn, config.limits.maxToolCallsPerTurn, "maxToolCallsPerTurn", problem);
    apply(limits.maxTurnsPerPrincipal, config.limits.maxTurnsPerPrincipal, "maxTurnsPerPrincipal", problem);
    apply(limits.maxTurnsPerConnection, config.limits.maxTurnsPerConnection, "maxTurnsPerConnection", problem);
    apply(limits.maxConversationsPerPrincipal, config.limits.maxConversationsPerPrincipal,
          "maxConversationsPerPrincipal", problem);
    apply(limits.maxMessagesPerConversation, config.limits.maxMessagesPerConversation, "maxMessagesPerConversation",
          problem);
    apply(limits.maxTextBytes, config.limits.maxTextBytes, "maxTextBytes", problem);
    apply(limits.maxContextBytes, config.limits.maxContextBytes, "maxContextBytes", problem);
    apply(limits.maxToolResultBytes, config.limits.maxToolResultBytes, "maxToolResultBytes", problem);
    apply(limits.maxConversationBytes, config.limits.maxConversationBytes, "maxConversationBytes", problem);
    apply(limits.maxProposalBytes, config.limits.maxProposalBytes, "maxProposalBytes", problem);
    apply(limits.maxDraftBytes, config.limits.maxDraftBytes, "maxDraftBytes", problem);
    apply(limits.maxInlineDocumentBytes, config.limits.maxInlineDocumentBytes, "maxInlineDocumentBytes", problem);
    apply(limits.maxProposalsPerTurn, config.limits.maxProposalsPerTurn, "maxProposalsPerTurn", problem);
    apply(limits.maxDictationSeconds, config.limits.maxDictationSeconds, "maxDictationSeconds", problem);
    apply(limits.maxDictationBytes, config.limits.maxDictationBytes, "maxDictationBytes", problem);
    apply(limits.maxTranscriptionsPerPrincipal, config.limits.maxTranscriptionsPerPrincipal,
          "maxTranscriptionsPerPrincipal", problem);
    if (!problem.empty()) {
        return std::unexpected(std::move(problem));
    }
    if (config.limits.maxDictationBytes > kMaxDictationBytes) {
        return std::unexpected("the chat configuration's `maxDictationBytes` must be at most " +
                               std::to_string(kMaxDictationBytes));
    }
    if (limits.transcriptionRetentionSeconds) {
        if (*limits.transcriptionRetentionSeconds <= 0) {
            return std::unexpected(
                std::string{"the chat configuration's `transcriptionRetentionSeconds` must be above 0"});
        }
        config.limits.transcriptionRetention = std::chrono::seconds{*limits.transcriptionRetentionSeconds};
    }
    if (limits.toolCallTimeoutSeconds) {
        if (*limits.toolCallTimeoutSeconds <= 0) {
            return std::unexpected(std::string{"the chat configuration's `toolCallTimeoutSeconds` must be above 0"});
        }
        config.limits.toolCallTimeout = std::chrono::seconds{*limits.toolCallTimeoutSeconds};
    }
    if (limits.idleRetentionMinutes) {
        if (*limits.idleRetentionMinutes <= 0) {
            return std::unexpected(std::string{"the chat configuration's `idleRetentionMinutes` must be above 0"});
        }
        config.limits.idleRetention = std::chrono::minutes{*limits.idleRetentionMinutes};
    }
    return config;
}

/// @brief Reads a chat's configuration from a JSON file. See `parseChatConfig`.
/// @param path        The file.
/// @param environment How `apiKeyEnv` is looked up; the process's environment by default.
/// @return The configuration, or why not.
[[nodiscard]] inline std::expected<ChatConfig, std::string> loadChatConfig(
    std::filesystem::path const& path, EnvironmentLookup const& environment = detail::processEnvironment) {
    std::ifstream const file{path};
    if (!file) {
        // As UTF-8: the narrow form throws on Windows for a character outside its code page.
        std::u8string const name = path.u8string();
        return std::unexpected("the chat configuration file `" + std::string{name.begin(), name.end()} +
                               "` cannot be opened");
    }
    std::ostringstream text;
    text << file.rdbuf();
    return parseChatConfig(text.str(), environment);
}

}  // namespace morph::ui::chat
