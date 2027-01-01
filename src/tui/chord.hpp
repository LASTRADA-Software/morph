// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <core/tui/InputEvent.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace morph::tui::detail {

/// Whether @p key is the chord a document wrote as @p chord, such as `"Ctrl+S"`, `"Shift+Tab"` or `"F5"`.
///
/// The chord is read by `ui::detail::parseChord` (docs/spec/ui/chords.md) and its key mapped to the terminal's; `Meta`
/// is the Super key. The modifiers must be exactly those pressed; the lock keys are not modifiers.
/// A capital letter typed without a reported Shift counts as Shift and the letter, since a terminal that speaks no
/// keyboard protocol reports Shift+S as `S`. A symbol pressed with another modifier but without a reported Shift also
/// counts as Shift and the key it is on in the US layout, since a terminal with the kitty protocol reports
/// Ctrl+Shift+= as Ctrl with `+`. A key of the number pad counts as the character it types. A chord that does not
/// parse matches nothing.
/// @param chord The chord as written.
/// @param key The key pressed.
/// @return True when they are the same chord.
[[nodiscard]] bool matchesChord(std::string_view chord, ::core::tui::KeyEvent const& key) noexcept;

/// @p key with a number-pad key that types no character (its Enter, arrows and editing keys) turned into the main
/// key of the same name; any other key as it is.
/// @param key The key pressed.
/// @return The key to dispatch.
[[nodiscard]] ::core::tui::KeyEvent mainKey(::core::tui::KeyEvent key) noexcept;

/// The key event pressing @p chord sends, written as `matchesChord` reads it: the key's code and the modifiers, a
/// letter lowered, and a character's codepoint.
/// @param chord The chord as written.
/// @return The event, or none for a chord that does not parse.
[[nodiscard]] std::optional<::core::tui::KeyEvent> chordKey(std::string_view chord) noexcept;

/// The character a key types. A terminal may report a letter key as the small letter and Shift or Caps Lock beside it:
/// either of them alone, not both, makes it the capital.
/// @param key The key pressed.
/// @return The character; 0 for a key that types none.
[[nodiscard]] char32_t typedCodepoint(::core::tui::KeyEvent const& key) noexcept;

/// A codepoint as UTF-8.
/// @param codepoint The codepoint.
/// @return Its bytes.
[[nodiscard]] std::string utf8Of(char32_t codepoint);

}  // namespace morph::tui::detail
