// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

/// @file
/// @brief The one chord grammar every reader of a chord shares (docs/spec/ui/chords.md): the backends map its result
///        to their own key codes, and the document loader checks its subset of it.

namespace morph::ui::detail {

/// @brief A modifier a chord names, as a bit of `Chord::modifiers`.
enum class ChordModifier : std::uint8_t {
    /// @brief `Ctrl`.
    Ctrl = 1,
    /// @brief `Shift`.
    Shift = 2,
    /// @brief `Alt`.
    Alt = 4,
    /// @brief `Meta`.
    Meta = 8,
};

/// @brief The key a chord names.
enum class ChordKey : std::uint8_t {
    /// @brief One printable ASCII character, in `Chord::character`.
    Character,
    /// @brief A function key, numbered in `Chord::function`.
    Function,
    /// @brief `Enter`.
    Enter,
    /// @brief `Esc`, or `Escape`.
    Escape,
    /// @brief `Tab`.
    Tab,
    /// @brief `Space`.
    Space,
    /// @brief `Backspace`.
    Backspace,
    /// @brief `Delete`.
    Delete,
    /// @brief `Insert`.
    Insert,
    /// @brief `Home`.
    Home,
    /// @brief `End`.
    End,
    /// @brief `PageUp`.
    PageUp,
    /// @brief `PageDown`.
    PageDown,
    /// @brief `Up`.
    Up,
    /// @brief `Down`.
    Down,
    /// @brief `Left`.
    Left,
    /// @brief `Right`.
    Right,
};

/// @brief A chord as written, read into modifiers and one key, before any backend's key codes.
struct Chord {
    /// @brief The `ChordModifier` bits the chord names.
    std::uint8_t modifiers = 0;
    /// @brief The key.
    ChordKey key = ChordKey::Character;
    /// @brief For `ChordKey::Character`, the character from `!` to `~`, a letter in upper case; otherwise `'\0'`.
    char character = '\0';
    /// @brief For `ChordKey::Function`, the number from 1 to 24; otherwise 0.
    std::uint8_t function = 0;

    /// @brief Whether the chord names @p modifier.
    /// @param modifier The modifier.
    /// @return True when it is among `modifiers`.
    [[nodiscard]] constexpr bool has(ChordModifier modifier) const noexcept {
        return (modifiers & static_cast<std::uint8_t>(modifier)) != 0;
    }

    /// @brief Whether two chords name the same modifiers and key.
    /// @param left One chord.
    /// @param right The other.
    /// @return True when they are the same chord.
    friend constexpr bool operator==(Chord const& left, Chord const& right) noexcept = default;
};

/// @brief Why a text is not a chord.
enum class ChordError : std::uint8_t {
    /// @brief A part before the key is not `Ctrl`, `Shift`, `Alt` or `Meta`, or names one of them twice.
    Modifier,
    /// @brief The last part is not a key name.
    KeyName,
};

/// @brief The part of @p text that names the key: what follows the last `+` that is not the key itself.
/// @param text The chord as written.
/// @return The key's name, such as `"S"` for `"Ctrl+S"` and `"+"` for `"Ctrl++"`; empty for `"Ctrl+"`.
[[nodiscard]] constexpr std::string_view chordKeyName(std::string_view text) noexcept {
    if (text == "+" || text.ends_with("++")) {
        return text.substr(text.size() - 1);
    }
    std::size_t const plus = text.rfind('+');
    return plus == std::string_view::npos ? text : text.substr(plus + 1);
}

namespace chord_names {

/// @brief A named key and the name a chord writes for it.
struct NamedKey {
    /// @brief The name, spelled exactly.
    std::string_view name;
    /// @brief The key.
    ChordKey key;
};

/// @brief Every key name a chord may write. `Escape` stands beside `Esc` because the framework's own chords use it.
inline constexpr std::array kNamedKeys = {
    NamedKey{.name = "Enter", .key = ChordKey::Enter},   NamedKey{.name = "Esc", .key = ChordKey::Escape},
    NamedKey{.name = "Escape", .key = ChordKey::Escape}, NamedKey{.name = "Tab", .key = ChordKey::Tab},
    NamedKey{.name = "Space", .key = ChordKey::Space},   NamedKey{.name = "Backspace", .key = ChordKey::Backspace},
    NamedKey{.name = "Delete", .key = ChordKey::Delete}, NamedKey{.name = "Insert", .key = ChordKey::Insert},
    NamedKey{.name = "Home", .key = ChordKey::Home},     NamedKey{.name = "End", .key = ChordKey::End},
    NamedKey{.name = "PageUp", .key = ChordKey::PageUp}, NamedKey{.name = "PageDown", .key = ChordKey::PageDown},
    NamedKey{.name = "Up", .key = ChordKey::Up},         NamedKey{.name = "Down", .key = ChordKey::Down},
    NamedKey{.name = "Left", .key = ChordKey::Left},     NamedKey{.name = "Right", .key = ChordKey::Right},
};

/// @brief The modifier @p name spells, exactly.
/// @param name A part before the key.
/// @return The modifier, or none.
[[nodiscard]] constexpr std::optional<ChordModifier> modifierNamed(std::string_view name) noexcept {
    if (name == "Ctrl") {
        return ChordModifier::Ctrl;
    }
    if (name == "Shift") {
        return ChordModifier::Shift;
    }
    if (name == "Alt") {
        return ChordModifier::Alt;
    }
    if (name == "Meta") {
        return ChordModifier::Meta;
    }
    return std::nullopt;
}

/// @brief The function key @p name spells: `F` and a number from 1 to 24 without a leading zero.
/// @param name The key's name.
/// @return The number, or none.
[[nodiscard]] constexpr std::optional<std::uint8_t> functionNamed(std::string_view name) noexcept {
    if (name.size() < 2 || name.size() > 3 || name.front() != 'F' || name.at(1) == '0') {
        return std::nullopt;
    }
    unsigned number = 0;
    for (char const digit : name.substr(1)) {
        if (digit < '0' || digit > '9') {
            return std::nullopt;
        }
        number = (number * 10U) + static_cast<unsigned>(digit - '0');
    }
    if (number < 1U || number > 24U) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(number);
}

/// @brief The key @p name spells: one printable ASCII character but space, a named key, or a function key.
/// @param name The key's name.
/// @return The chord with only its key set, or none.
[[nodiscard]] constexpr std::optional<Chord> keyNamed(std::string_view name) noexcept {
    if (name.size() == 1) {
        char const chr = name.front();
        if (chr <= ' ' || chr >= '\x7f') {
            return std::nullopt;
        }
        bool const lower = chr >= 'a' && chr <= 'z';
        return Chord{.modifiers = 0,
                     .key = ChordKey::Character,
                     .character = lower ? static_cast<char>(chr - 'a' + 'A') : chr,
                     .function = 0};
    }
    for (NamedKey const& named : kNamedKeys) {
        if (named.name == name) {
            return Chord{.modifiers = 0, .key = named.key, .character = '\0', .function = 0};
        }
    }
    if (std::optional<std::uint8_t> const number = functionNamed(name)) {
        return Chord{.modifiers = 0, .key = ChordKey::Function, .character = '\0', .function = *number};
    }
    return std::nullopt;
}

}  // namespace chord_names

/// @brief Reads a chord: modifiers joined to one key name by `+`, every name spelled exactly.
///
/// The modifiers are `Ctrl`, `Shift`, `Alt` and `Meta`, in any order, each at most once. The key is one printable
/// ASCII character but space (a letter in either case is the same key), `F1` to `F24`, or one of `Enter`, `Esc`,
/// `Escape`, `Tab`, `Space`, `Backspace`, `Delete`, `Insert`, `Home`, `End`, `PageUp`, `PageDown`, `Up`, `Down`,
/// `Left` and `Right`. A `+` right after the last separating `+` is the key itself, so `Ctrl++` is Ctrl and plus.
/// Any other spelling, case included, is refused rather than read as the nearest name.
/// @param text The chord as written, such as `"Ctrl+Shift+S"`.
/// @return The chord, or why it is not one.
[[nodiscard]] constexpr std::expected<Chord, ChordError> parseChord(std::string_view text) noexcept {
    std::string_view const keyName = chordKeyName(text);
    std::string_view rest = text.substr(0, text.size() - keyName.size());
    std::uint8_t modifiers = 0;
    while (!rest.empty()) {
        std::size_t const plus = rest.find('+');
        if (plus == std::string_view::npos) {
            return std::unexpected{ChordError::Modifier};
        }
        std::optional<ChordModifier> const modifier = chord_names::modifierNamed(rest.substr(0, plus));
        auto const bit = modifier ? static_cast<std::uint8_t>(*modifier) : std::uint8_t{0};
        if (bit == 0 || (modifiers & bit) != 0) {
            return std::unexpected{ChordError::Modifier};
        }
        modifiers = static_cast<std::uint8_t>(modifiers | bit);
        rest.remove_prefix(plus + 1);
    }
    std::optional<Chord> chord = chord_names::keyNamed(keyName);
    if (!chord) {
        return std::unexpected{ChordError::KeyName};
    }
    chord->modifiers = modifiers;
    return *chord;
}

/// @brief Whether @p text is the plain Escape key, however it is spelled: what gives up an edit instead of committing
/// it.
/// @param text The chord as written.
/// @return True for `Esc` and `Escape` without a modifier.
[[nodiscard]] constexpr bool isEscapeChord(std::string_view text) noexcept {
    std::expected<Chord, ChordError> const parsed = parseChord(text);
    return parsed && parsed->key == ChordKey::Escape && parsed->modifiers == 0;
}

/// @brief Why a document may not declare a chord.
enum class DocumentChordError : std::uint8_t {
    /// @brief A part before the key is not one modifier, once.
    Modifier,
    /// @brief The key is not one a document may name.
    KeyName,
    /// @brief The workspace shell takes the chord: `Ctrl+Tab`, `Ctrl+Shift+Tab`, `Ctrl+W` or `Ctrl+K`.
    Reserved,
};

/// @brief Whether a document may declare @p text in its `keys`: a chord of the subset `ui/1` documents write, and not
///        one the workspace shell reserves.
///
/// The subset keeps the modifiers and narrows the key to a letter or a digit, `F1` to `F24`, or one of `Enter`, `Esc`,
/// `Tab`, `Space`, `Delete`, `Up`, `Down`, `Left` and `Right`.
/// @param text The chord as written.
/// @return The chord, or why a document may not declare it.
[[nodiscard]] constexpr std::expected<Chord, DocumentChordError> checkDocumentChord(std::string_view text) noexcept {
    std::expected<Chord, ChordError> const parsed = parseChord(text);
    if (!parsed) {
        return std::unexpected{parsed.error() == ChordError::Modifier ? DocumentChordError::Modifier
                                                                      : DocumentChordError::KeyName};
    }
    Chord const& chord = *parsed;
    bool inSubset = false;
    switch (chord.key) {
        case ChordKey::Character:
            inSubset = (chord.character >= 'A' && chord.character <= 'Z') ||
                       (chord.character >= '0' && chord.character <= '9');
            break;
        case ChordKey::Escape:
            // A document writes the one spelling `ui/1` has always had; `Escape` is the framework's.
            inSubset = chordKeyName(text) == "Esc";
            break;
        case ChordKey::Function:
        case ChordKey::Enter:
        case ChordKey::Tab:
        case ChordKey::Space:
        case ChordKey::Delete:
        case ChordKey::Up:
        case ChordKey::Down:
        case ChordKey::Left:
        case ChordKey::Right:
            inSubset = true;
            break;
        case ChordKey::Backspace:
        case ChordKey::Insert:
        case ChordKey::Home:
        case ChordKey::End:
        case ChordKey::PageUp:
        case ChordKey::PageDown:
        default:
            // `default:` only for -Wswitch-default; every enumerator is listed, so -Wswitch-enum still names this
            // switch when one is added.
            inSubset = false;
            break;
    }
    if (!inSubset) {
        return std::unexpected{DocumentChordError::KeyName};
    }
    auto const ctrl = static_cast<std::uint8_t>(ChordModifier::Ctrl);
    auto const ctrlShift = static_cast<std::uint8_t>(ctrl | static_cast<std::uint8_t>(ChordModifier::Shift));
    bool const reserved = (chord.key == ChordKey::Tab && (chord.modifiers == ctrl || chord.modifiers == ctrlShift)) ||
                          (chord.key == ChordKey::Character && chord.modifiers == ctrl &&
                           (chord.character == 'W' || chord.character == 'K'));
    if (reserved) {
        return std::unexpected{DocumentChordError::Reserved};
    }
    return chord;
}

}  // namespace morph::ui::detail
