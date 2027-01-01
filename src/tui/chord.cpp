// SPDX-License-Identifier: Apache-2.0

#include "tui/chord.hpp"

#include <algorithm>
#include <array>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <cstdint>
#include <expected>
#include <morph/ui/detail/chord.hpp>
#include <optional>
#include <string_view>
#include <utility>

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

/// The character on the key that Shift turns into @p symbol on a US keyboard, or 0 for one Shift does not make.
[[nodiscard]] constexpr char32_t unshifted(char32_t symbol) noexcept {
    constexpr std::string_view shifted = "~!@#$%^&*()_+{}|:\"<>?";
    constexpr std::string_view plain = "`1234567890-=[]\\;',./";
    static_assert(shifted.size() == plain.size());
    if (symbol > 0x7f) {
        return 0;
    }
    auto const found = shifted.find(static_cast<char>(symbol));
    return found == std::string_view::npos ? U'\0' : static_cast<char32_t>(plain.at(found));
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
    // A key of the number pad is the character it types, as the main key with that character is.
    char32_t const typed = ::core::tui::numpadCodepoint(key.key);
    auto code = typed != 0 ? static_cast<std::uint32_t>(typed) : static_cast<std::uint32_t>(key.key);
    if (code >= U'A' && code <= U'Z') {
        code = code - U'A' + U'a';
        pressed = static_cast<std::uint8_t>(pressed | static_cast<std::uint8_t>(Modifier::Shift));
    }
    auto const wantedCode = static_cast<std::uint32_t>(wanted->key);
    auto const wantedModifiers = static_cast<std::uint8_t>(wanted->modifiers);
    if (code == wantedCode && pressed == wantedModifiers) {
        return true;
    }
    // A terminal with the kitty protocol reports the symbol Shift made and no Shift: `Ctrl+Shift+=` arrives as Ctrl
    // with `+`.
    constexpr auto shift = static_cast<std::uint8_t>(Modifier::Shift);
    return pressed != 0 && (pressed & shift) == 0 && unshifted(code) == wantedCode &&
           static_cast<std::uint8_t>(pressed | shift) == wantedModifiers;
}

::core::tui::KeyEvent mainKey(::core::tui::KeyEvent key) noexcept {
    constexpr std::array<std::pair<KeyCode, KeyCode>, 11> kKeypad = {{
        {KeyCode::KpEnter, KeyCode::Enter},
        {KeyCode::KpLeft, KeyCode::Left},
        {KeyCode::KpRight, KeyCode::Right},
        {KeyCode::KpUp, KeyCode::Up},
        {KeyCode::KpDown, KeyCode::Down},
        {KeyCode::KpPageUp, KeyCode::PageUp},
        {KeyCode::KpPageDown, KeyCode::PageDown},
        {KeyCode::KpHome, KeyCode::Home},
        {KeyCode::KpEnd, KeyCode::End},
        {KeyCode::KpInsert, KeyCode::Insert},
        {KeyCode::KpDelete, KeyCode::Delete},
    }};
    // NOLINTNEXTLINE(readability-qualified-auto): an array iterator is a pointer on some standard libraries only.
    auto const found = std::ranges::find(kKeypad, key.key, &std::pair<KeyCode, KeyCode>::first);
    if (found != kKeypad.end()) {
        key.key = found->second;
    }
    return key;
}

char32_t typedCodepoint(::core::tui::KeyEvent const& key) noexcept {
    bool const shift = (key.modifiers & ::core::tui::Modifier::Shift) != ::core::tui::Modifier::None;
    bool const caps = (key.modifiers & ::core::tui::Modifier::CapsLock) != ::core::tui::Modifier::None;
    if (shift != caps && key.codepoint >= U'a' && key.codepoint <= U'z') {
        return key.codepoint - U'a' + U'A';
    }
    return key.codepoint;
}

std::string utf8Of(char32_t codepoint) {
    std::string out;
    if (codepoint < 0x80) {
        out += static_cast<char>(codepoint);
    } else if (codepoint < 0x800) {
        out += static_cast<char>(0xC0 | (codepoint >> 6));
        out += static_cast<char>(0x80 | (codepoint & 0x3F));
    } else if (codepoint < 0x10000) {
        out += static_cast<char>(0xE0 | (codepoint >> 12));
        out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codepoint & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (codepoint >> 18));
        out += static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (codepoint & 0x3F));
    }
    return out;
}

}  // namespace morph::tui::detail
