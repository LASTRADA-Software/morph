// SPDX-License-Identifier: Apache-2.0

#include "tui/chord.hpp"

#include <array>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <cstdint>
#include <expected>
#include <morph/ui/detail/chord.hpp>
#include <optional>
#include <string_view>

namespace morph::tui::detail {

namespace {

using ::core::tui::KeyCode;
using ::core::tui::Modifier;
using ui::detail::ChordKey;
using ui::detail::ChordModifier;

constexpr std::array kFunctionKeys = {
    KeyCode::F1,  KeyCode::F2,  KeyCode::F3,  KeyCode::F4,  KeyCode::F5,  KeyCode::F6,  KeyCode::F7,  KeyCode::F8,
    KeyCode::F9,  KeyCode::F10, KeyCode::F11, KeyCode::F12, KeyCode::F13, KeyCode::F14, KeyCode::F15, KeyCode::F16,
    KeyCode::F17, KeyCode::F18, KeyCode::F19, KeyCode::F20, KeyCode::F21, KeyCode::F22, KeyCode::F23, KeyCode::F24,
};

constexpr auto kChordModifiers =
    static_cast<std::uint8_t>(static_cast<std::uint8_t>(Modifier::Shift) | static_cast<std::uint8_t>(Modifier::Alt) |
                              static_cast<std::uint8_t>(Modifier::Ctrl) | static_cast<std::uint8_t>(Modifier::Super));

[[nodiscard]] constexpr char lower(char letter) noexcept {
    return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
}

/// The terminal's code for the key a chord names; a letter is its lower-case code point, as a terminal reports it.
[[nodiscard]] KeyCode keyCodeOf(ui::detail::Chord const& chord) noexcept {
    switch (chord.key) {
        case ChordKey::Character:
            return ::core::tui::keyCodeFromCodepoint(static_cast<unsigned char>(lower(chord.character)));
        case ChordKey::Function:
            return kFunctionKeys.at(static_cast<std::size_t>(chord.function) - 1);
        case ChordKey::Enter:
            return KeyCode::Enter;
        case ChordKey::Escape:
            return KeyCode::Escape;
        case ChordKey::Tab:
            return KeyCode::Tab;
        case ChordKey::Space:
            return ::core::tui::keyCodeFromCodepoint(U' ');
        case ChordKey::Backspace:
            return KeyCode::Backspace;
        case ChordKey::Delete:
            return KeyCode::Delete;
        case ChordKey::Insert:
            return KeyCode::Insert;
        case ChordKey::Home:
            return KeyCode::Home;
        case ChordKey::End:
            return KeyCode::End;
        case ChordKey::PageUp:
            return KeyCode::PageUp;
        case ChordKey::PageDown:
            return KeyCode::PageDown;
        case ChordKey::Up:
            return KeyCode::Up;
        case ChordKey::Down:
            return KeyCode::Down;
        case ChordKey::Left:
            return KeyCode::Left;
        case ChordKey::Right:
            return KeyCode::Right;
        default:
            // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names this
            // switch when one is added.
            return KeyCode::None;
    }
}

/// The terminal's modifiers for those a chord names; `Meta` is the Super key a terminal reports.
[[nodiscard]] std::uint8_t modifiersOf(ui::detail::Chord const& chord) noexcept {
    std::uint8_t modifiers = 0;
    if (chord.has(ChordModifier::Ctrl)) {
        modifiers = static_cast<std::uint8_t>(modifiers | static_cast<std::uint8_t>(Modifier::Ctrl));
    }
    if (chord.has(ChordModifier::Shift)) {
        modifiers = static_cast<std::uint8_t>(modifiers | static_cast<std::uint8_t>(Modifier::Shift));
    }
    if (chord.has(ChordModifier::Alt)) {
        modifiers = static_cast<std::uint8_t>(modifiers | static_cast<std::uint8_t>(Modifier::Alt));
    }
    if (chord.has(ChordModifier::Meta)) {
        modifiers = static_cast<std::uint8_t>(modifiers | static_cast<std::uint8_t>(Modifier::Super));
    }
    return modifiers;
}

}  // namespace

std::optional<::core::tui::KeyEvent> chordKey(std::string_view chord) noexcept {
    std::expected<ui::detail::Chord, ui::detail::ChordError> const parsed = ui::detail::parseChord(chord);
    if (!parsed) {
        return std::nullopt;
    }
    KeyCode const named = keyCodeOf(*parsed);
    auto const code = static_cast<std::uint32_t>(named);
    return ::core::tui::KeyEvent{.key = named,
                                 .modifiers = static_cast<Modifier>(modifiersOf(*parsed)),
                                 .codepoint = code < 0x10000 ? static_cast<char32_t>(code) : U'\0'};
}

bool matchesChord(std::string_view chord, ::core::tui::KeyEvent const& key) noexcept {
    auto const wanted = chordKey(chord);
    if (!wanted) {
        return false;
    }
    auto pressed = static_cast<std::uint8_t>(static_cast<std::uint8_t>(key.modifiers) & kChordModifiers);
    auto code = static_cast<std::uint32_t>(key.key);
    if (code >= U'A' && code <= U'Z') {
        code = code - U'A' + U'a';
        pressed = static_cast<std::uint8_t>(pressed | static_cast<std::uint8_t>(Modifier::Shift));
    }
    return code == static_cast<std::uint32_t>(wanted->key) && pressed == static_cast<std::uint8_t>(wanted->modifiers);
}

}  // namespace morph::tui::detail
