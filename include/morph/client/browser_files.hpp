// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

/// @file
/// @brief The files a browser hands the client: a page has no file system paths, so a picked or dropped file is its
///        bytes, held in a table under an opaque token the document carries where it would carry a path elsewhere.
///        Specified in `docs/spec/client/client.md`, "Files in the browser".

namespace morph::client {

/// @brief What a token stands for in the WebAssembly build: `browser-file:` and a number. It names no path, so a
///        document that passes it to a file command reaches the table and never the file system.
inline constexpr std::string_view kBrowserFileScheme = "browser-file:";

/// @brief A file the browser read: its name, media type and bytes.
struct BrowserFile {
    /// @brief The file's name as the browser gave it; no directory.
    std::string name;
    /// @brief Its media type, or empty when the browser had none.
    std::string mediaType;
    /// @brief Its bytes.
    std::string bytes;
};

/// @brief Whether text is a token of the browser file table.
/// @param text The text.
/// @return It.
[[nodiscard]] inline bool isBrowserFileToken(std::string_view text) noexcept {
    return text.starts_with(kBrowserFileScheme) && text.size() > kBrowserFileScheme.size();
}

/// @brief Where a client keeps the files a browser picked or dropped until a transfer has read them.
///
/// The WebAssembly glue fills it from the browser's file input and from a drop; the application host reads it where it
/// would read a path. Behind an interface so the host is tested natively with a table that no browser fills.
class IBrowserFiles {
public:
    IBrowserFiles() = default;
    IBrowserFiles(IBrowserFiles const&) = delete;
    IBrowserFiles& operator=(IBrowserFiles const&) = delete;
    IBrowserFiles(IBrowserFiles&&) = delete;
    IBrowserFiles& operator=(IBrowserFiles&&) = delete;
    virtual ~IBrowserFiles() = default;

    /// @brief Holds a file.
    /// @param file The file.
    /// @return Its token; a token is never given twice.
    [[nodiscard]] virtual std::string add(BrowserFile file) = 0;

    /// @brief The file a token stands for.
    /// @param token A token `add` gave.
    /// @return The file, or null for a token that was released or never given. It stays valid until the token is
    ///         released or the table is destroyed.
    [[nodiscard]] virtual BrowserFile const* find(std::string_view token) const = 0;

    /// @brief Forgets a file: nothing shows its token any more.
    /// @param token A token `add` gave; one already released changes nothing.
    virtual void release(std::string_view token) = 0;

    /// @brief Forgets every file: the client's session ended.
    virtual void releaseAll() = 0;
};

/// @brief An `IBrowserFiles` in memory.
class BrowserFileTable final : public IBrowserFiles {
public:
    /// @brief Holds a file.
    /// @param file The file.
    /// @return Its token.
    [[nodiscard]] std::string add(BrowserFile file) override;

    /// @brief The file a token stands for.
    /// @param token A token `add` gave.
    /// @return The file, or null.
    [[nodiscard]] BrowserFile const* find(std::string_view token) const override;

    /// @brief Forgets a file.
    /// @param token A token `add` gave.
    void release(std::string_view token) override;

    /// @brief Forgets every file.
    void releaseAll() override;

    /// @brief How many files the table holds.
    /// @return The count.
    [[nodiscard]] std::size_t size() const noexcept { return _files.size(); }

private:
    std::uint64_t _next = 1;
    std::map<std::string, BrowserFile, std::less<>> _files;
};

}  // namespace morph::client
