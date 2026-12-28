// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// @brief The browser's own file input and save, on WebAssembly only: what a page gives instead of a file dialog that
///        browses a file system of its own.
///
/// Specified in `docs/spec/client/client.md`, "Files in the browser".

#ifdef __EMSCRIPTEN__

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace morph::qt_quick {

/// @brief Why a picked file has no bytes.
enum class PickFailure {
    Unreadable,  ///< The browser could not read it: changed, removed or out of reach since it was picked.
    TooLarge,    ///< It is larger than the program can hold, or than what memory is left.
};

/// @brief A file the user picked: its name, media type and bytes.
struct PickedFile {
    /// @brief The file's name; no directory.
    std::string name;
    /// @brief Its media type, or empty when the browser had none.
    std::string mediaType;
    /// @brief Its bytes; empty for a file with a `failure`.
    std::string bytes;
    /// @brief Why the file could not be read; nothing for one that was.
    std::optional<PickFailure> failure;
};

/// @brief Opens the browser's file chooser (`<input type="file">`) and reads what the user picks. It must be called
///        from the user's click, as a browser allows an input to open only then.
/// @param accept   The `accept` attribute: extensions and media types, comma separated; empty accepts any file.
/// @param multiple Whether the user may pick several files.
/// @param done     Called once on the Qt event loop with the files, in the order picked, also with those that could
///                 not be read (`PickedFile::failure`); empty when the user cancelled.
void pickBrowserFiles(std::string const& accept, bool multiple, std::function<void(std::vector<PickedFile>)> done);

/// @brief Offers a file to the browser's own save: a `Blob` behind a temporary link with a `download` name, which
///        the browser saves where the user chose, or in its downloads.
/// @param name      The suggested file name.
/// @param mediaType The media type; `application/octet-stream` when empty.
/// @param bytes     The file.
void saveBrowserFile(std::string const& name, std::string const& mediaType, std::string const& bytes);

}  // namespace morph::qt_quick

#endif
