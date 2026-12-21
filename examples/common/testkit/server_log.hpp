// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <exception>
#include <morph/core/logger.hpp>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// @file
/// What a test needs to check a failure that crossed a `RemoteServer`. The server answers an exception that is not
/// an `ActionRefusal` with `internal error (reference <16 hex digits>)` and logs the exception's text under that
/// reference, so a test proves the failure reached the caller by finding the reference in the reply and the text
/// beside it in the server's log.

namespace morph::ladder::testkit {

/// @brief The text of what @p call throws.
/// @tparam Call A callable taking no arguments.
/// @param call The call.
/// @return The exception's `what()`; empty when the call returns.
template <typename Call>
[[nodiscard]] std::string failureOf(Call&& call) {
    try {
        static_cast<void>(std::forward<Call>(call)());
    } catch (std::exception const& error) {
        return error.what();
    }
    return {};
}

/// @brief Captures every log line while it lives.
///
/// It replaces the process's log sink for its lifetime, so the lines a test captures some other way do not reach
/// that capture while one of these lives.
class ServerLog {
public:
    ServerLog() = default;
    ServerLog(ServerLog const&) = delete;
    ServerLog& operator=(ServerLog const&) = delete;
    ServerLog(ServerLog&&) = delete;
    ServerLog& operator=(ServerLog&&) = delete;
    ~ServerLog() = default;

    /// @brief Whether @p failure is a server's redacted reply for an exception whose text holds @p text.
    ///
    /// True when @p failure is `internal error (reference <r>)`, does not itself hold @p text, and a line logged
    /// since this was made holds both `<r>` and @p text.
    /// @param failure The text the caller read.
    /// @param text Part of the exception's text, as the server logged it.
    /// @return Whether all three hold.
    [[nodiscard]] bool redacted(std::string_view failure, std::string_view text) const {
        constexpr std::string_view prefix = "internal error (reference ";
        constexpr std::size_t referenceSize = 16;
        if (!failure.starts_with(prefix) || failure.size() < prefix.size() + referenceSize || failure.contains(text)) {
            return false;
        }
        std::string const reference{failure.substr(prefix.size(), referenceSize)};
        std::scoped_lock const lock{_mutex};
        return std::ranges::any_of(
            _lines, [&](std::string const& line) { return line.contains(reference) && line.contains(text); });
    }

private:
    mutable std::mutex _mutex;
    std::vector<std::string> _lines;
    // Last: installed once the members it writes to exist, and removed before they go.
    ::morph::log::ScopedLoggerOverride _capture{[this](::morph::log::LogLevel /*level*/, std::string_view line) {
                                                    std::scoped_lock const lock{_mutex};
                                                    _lines.emplace_back(line);
                                                },
                                                ::morph::log::LogLevel::debug};
};

}  // namespace morph::ladder::testkit
