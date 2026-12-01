// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

/// @file
/// @brief The `#rrggbb` text a `colorInput` holds: one reader that the loader, the interpreter and every backend
///        share, so a colour means the same thing wherever it is typed or checked. Specified in
///        `docs/spec/ui/view_tree.md`.

namespace morph::ui {

namespace detail {

/// @brief Whether a character is a hexadecimal digit of either case.
/// @param letter The character.
/// @return It.
[[nodiscard]] constexpr bool isHexDigit(char letter) noexcept {
    return (letter >= '0' && letter <= '9') || (letter >= 'a' && letter <= 'f') || (letter >= 'A' && letter <= 'F');
}

}  // namespace detail

/// @brief Reads a colour as the hex field of a `colorInput` accepts it: `#rrggbb` or `rrggbb`, either case.
/// @param text The text.
/// @return The colour written `#rrggbb` in lower case, or `std::nullopt` for text that is not a colour.
[[nodiscard]] inline std::optional<std::string> parseHexColor(std::string_view text) {
    constexpr std::size_t kDigits = 6;
    if (!text.empty() && text.front() == '#') {
        text.remove_prefix(1);
    }
    if (text.size() != kDigits) {
        return std::nullopt;
    }
    std::string colour{"#"};
    for (char const letter : text) {
        if (!detail::isHexDigit(letter)) {
            return std::nullopt;
        }
        colour += letter >= 'A' && letter <= 'F' ? static_cast<char>(letter - 'A' + 'a') : letter;
    }
    return colour;
}

/// @brief Whether text is a colour as a document writes one: `#rrggbb`, either case, the `#` required.
/// @param text The text.
/// @return It.
[[nodiscard]] inline bool isHexColorLiteral(std::string_view text) {
    return !text.empty() && text.front() == '#' && parseHexColor(text).has_value();
}

/// @brief The message a hex field shows for text that is not a colour.
/// @param text The text as typed.
/// @return "not a colour: `<text>`".
[[nodiscard]] inline std::string notAColorMessage(std::string_view text) {
    return "not a colour: `" + std::string{text} + "`";
}

}  // namespace morph::ui
