// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

/// @file
/// @brief The chord cases every chord reader runs (docs/spec/ui/chords.md): the shared parser, the document's check
/// and
///        each backend's matcher read the same strings and must agree on which of them name a chord.

namespace morph::ui::testing {

/// @brief What a document's `keys` does with a chord.
enum class DocumentChord : std::uint8_t {
    /// @brief Loads.
    Accepted,
    /// @brief Refused: a modifier is unknown or repeated ("is not a chord").
    NotAChord,
    /// @brief Refused: the key is not one a document may name ("does not end in a key name").
    NoKeyName,
    /// @brief Refused: the workspace shell takes it ("reserved for the workspace shell").
    Reserved,
};

/// @brief One chord as written, and what each reader makes of it.
struct ChordCase {
    /// @brief The chord as written.
    std::string_view chord;
    /// @brief Whether a backend recognises it.
    bool recognised;
    /// @brief What a document does with it.
    DocumentChord document;
};

// NOLINTBEGIN(modernize-use-designated-initializers): a table of positional rows, one chord to a line, reads as one.
/// @brief The union of the names and forms any chord reader has accepted, each with the verdict the spec gives it.
inline constexpr std::array kChordCases = std::to_array<ChordCase>({
    // The four modifiers, in any order, each at most once.
    {"Ctrl+S", true, DocumentChord::Accepted},
    {"Shift+Ctrl+S", true, DocumentChord::Accepted},
    {"Alt+Meta+Delete", true, DocumentChord::Accepted},
    {"Ctrl+Alt+Shift+Meta+F5", true, DocumentChord::Accepted},
    {"Ctrl+Ctrl+S", false, DocumentChord::NotAChord},
    // Names are spelled one way: other spellings and other cases are refused, never read as the nearest name.
    {"ctrl+s", false, DocumentChord::NotAChord},
    {"CTRL+S", false, DocumentChord::NotAChord},
    {"Control+S", false, DocumentChord::NotAChord},
    {"Super+K", false, DocumentChord::NotAChord},
    {"Cmd+K", false, DocumentChord::NotAChord},
    {"Hyper+S", false, DocumentChord::NotAChord},
    {"enter", false, DocumentChord::NoKeyName},
    {"escape", false, DocumentChord::NoKeyName},
    {"pagedown", false, DocumentChord::NoKeyName},
    {"Return", false, DocumentChord::NoKeyName},
    {"Control+Return", false, DocumentChord::NotAChord},
    {"Del", false, DocumentChord::NoKeyName},
    {"Ins", false, DocumentChord::NoKeyName},
    {"Ctrl+Banana", false, DocumentChord::NoKeyName},
    // A letter is the same key in either case; Shift is written, never implied by a capital.
    {"Ctrl+s", true, DocumentChord::Accepted},
    {"Shift+S", true, DocumentChord::Accepted},
    {"A", true, DocumentChord::Accepted},
    {"z", true, DocumentChord::Accepted},
    {"Ctrl+1", true, DocumentChord::Accepted},
    {"9", true, DocumentChord::Accepted},
    // The named keys a document may write.
    {"Enter", true, DocumentChord::Accepted},
    {"Esc", true, DocumentChord::Accepted},
    {"Tab", true, DocumentChord::Accepted},
    {"Shift+Tab", true, DocumentChord::Accepted},
    {"Space", true, DocumentChord::Accepted},
    {"Delete", true, DocumentChord::Accepted},
    {"Up", true, DocumentChord::Accepted},
    {"Down", true, DocumentChord::Accepted},
    {"Left", true, DocumentChord::Accepted},
    {"Right", true, DocumentChord::Accepted},
    {"F1", true, DocumentChord::Accepted},
    {"Shift+F12", true, DocumentChord::Accepted},
    {"F24", true, DocumentChord::Accepted},
    // Named keys a backend recognises and a document may not write.
    {"Escape", true, DocumentChord::NoKeyName},
    {"Ctrl+Home", true, DocumentChord::NoKeyName},
    {"End", true, DocumentChord::NoKeyName},
    {"PageUp", true, DocumentChord::NoKeyName},
    {"Shift+PageDown", true, DocumentChord::NoKeyName},
    {"Backspace", true, DocumentChord::NoKeyName},
    {"Insert", true, DocumentChord::NoKeyName},
    // Function keys run from F1 to F24.
    {"F0", false, DocumentChord::NoKeyName},
    {"F25", false, DocumentChord::NoKeyName},
    {"F1x", false, DocumentChord::NoKeyName},
    {"F01", false, DocumentChord::NoKeyName},
    // Punctuation: any printable ASCII character but space, which is `Space`; a plus is a key of its own.
    {"Ctrl+-", true, DocumentChord::NoKeyName},
    {"Ctrl+Shift+=", true, DocumentChord::NoKeyName},
    {"Ctrl+?", true, DocumentChord::NoKeyName},
    {"Ctrl+,", true, DocumentChord::NoKeyName},
    {"Alt+~", true, DocumentChord::NoKeyName},
    {"Ctrl++", true, DocumentChord::NoKeyName},
    {"+", true, DocumentChord::NoKeyName},
    {"Ctrl+ ", false, DocumentChord::NoKeyName},
    {"Ctrl+\x7f", false, DocumentChord::NoKeyName},
    {"Ctrl+\xc3\xa9", false, DocumentChord::NoKeyName},
    // No key at all.
    {"", false, DocumentChord::NoKeyName},
    {"Ctrl+", false, DocumentChord::NoKeyName},
    {"Ctrl+++", false, DocumentChord::NotAChord},
    // The workspace shell's chords parse, and a document may not declare them.
    {"Ctrl+Tab", true, DocumentChord::Reserved},
    {"Ctrl+Shift+Tab", true, DocumentChord::Reserved},
    {"Ctrl+W", true, DocumentChord::Reserved},
    {"Ctrl+w", true, DocumentChord::Reserved},
    {"Ctrl+K", true, DocumentChord::Reserved},
    {"Shift+Ctrl+Tab", true, DocumentChord::Reserved},
    {"Ctrl+Alt+Tab", true, DocumentChord::Accepted},
    {"Ctrl+Shift+W", true, DocumentChord::Accepted},
    {"Alt+K", true, DocumentChord::Accepted},
});
// NOLINTEND(modernize-use-designated-initializers)

}  // namespace morph::ui::testing
