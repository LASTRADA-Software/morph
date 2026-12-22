// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <core/tui/InputEvent.hpp>
#include <optional>
#include <string_view>

namespace morph::tui::detail {

/// Whether @p key is the chord a document wrote as @p chord, such as `"Ctrl+S"`, `"Shift+Tab"` or `"F5"`.
///
/// The chord is read by `ui::detail::parseChord` (docs/spec/ui/chords.md) and its key mapped to the terminal's; `Meta`
/// is the Super key. The modifiers must be exactly those pressed; the lock keys are not modifiers.
/// A capital letter typed without a reported Shift counts as Shift and the letter, since a terminal that speaks no
/// keyboard protocol reports Shift+S as `S`. A chord that does not parse matches nothing.
/// @param chord The chord as written.
/// @param key The key pressed.
/// @return True when they are the same chord.
[[nodiscard]] bool matchesChord(std::string_view chord, ::core::tui::KeyEvent const& key) noexcept;

/// The key event pressing @p chord sends, written as `matchesChord` reads it: the key's code and the modifiers, a
/// letter lowered, and a character's codepoint.
/// @param chord The chord as written.
/// @return The event, or none for a chord that does not parse.
[[nodiscard]] std::optional<::core::tui::KeyEvent> chordKey(std::string_view chord) noexcept;

}  // namespace morph::tui::detail
