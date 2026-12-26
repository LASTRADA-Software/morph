// SPDX-License-Identifier: Apache-2.0
//
// How a document's chord, such as "Ctrl+S", is matched against the key a terminal reports.

#include <catch2/catch_test_macros.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <morph/ui/document.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "tui/chord.hpp"
#include "ui/chord_cases.hpp"

using core::tui::KeyCode;
using core::tui::KeyEvent;
using core::tui::Modifier;
using morph::tui::detail::chordKey;
using morph::tui::detail::matchesChord;

namespace {

KeyEvent letter(char32_t codepoint, Modifier modifiers = Modifier::None) {
    return KeyEvent{.key = core::tui::keyCodeFromCodepoint(codepoint), .modifiers = modifiers, .codepoint = codepoint};
}

KeyEvent special(KeyCode code, Modifier modifiers = Modifier::None) {
    return KeyEvent{.key = code, .modifiers = modifiers, .codepoint = 0};
}

}  // namespace

// Mutation: compare the key without the modifiers (plain s and Ctrl+Shift+S then match Ctrl+S).
TEST_CASE("tui chord: the modifiers must be exactly those pressed", "[tui][chord]") {
    CHECK(matchesChord("Ctrl+S", letter(U's', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("Ctrl+S", letter(U's')));
    CHECK_FALSE(matchesChord("Ctrl+S", letter(U's', Modifier::Ctrl | Modifier::Shift)));
    CHECK_FALSE(matchesChord("Ctrl+S", letter(U's', Modifier::Ctrl | Modifier::Alt)));
    CHECK(matchesChord("Ctrl+Alt+Delete", special(KeyCode::Delete, Modifier::Ctrl | Modifier::Alt)));
}

// Mutation: compare the modifiers with the lock keys in (Caps Lock on then breaks every chord).
TEST_CASE("tui chord: the lock keys are not modifiers", "[tui][chord]") {
    CHECK(matchesChord("Ctrl+S", letter(U's', Modifier::Ctrl | Modifier::CapsLock | Modifier::NumLock)));
}

// Mutation: compare names without regard to case (`ctrl+s` then matches), or keep a letter's case (`Ctrl+S` then
// stops matching the lower-case key a terminal reports).
TEST_CASE("tui chord: names are spelled exactly, and a letter is one key in either case", "[tui][chord]") {
    CHECK(matchesChord("Ctrl+S", letter(U's', Modifier::Ctrl)));
    CHECK(matchesChord("Ctrl+s", letter(U's', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("ctrl+s", letter(U's', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("CTRL+S", letter(U's', Modifier::Ctrl)));
    CHECK(matchesChord("Esc", special(KeyCode::Escape)));
    CHECK_FALSE(matchesChord("escape", special(KeyCode::Escape)));
    CHECK_FALSE(matchesChord("Control+Return", special(KeyCode::Enter, Modifier::Ctrl)));
}

// Mutation: drop the capital-letter rule (a terminal's `S` no longer matches Shift+S).
TEST_CASE("tui chord: a capital letter without a reported Shift is Shift and the letter", "[tui][chord]") {
    CHECK(matchesChord("Shift+S", letter(U'S')));
    CHECK(matchesChord("Shift+S", letter(U's', Modifier::Shift)));
    CHECK_FALSE(matchesChord("S", letter(U'S')));
}

TEST_CASE("tui chord: named keys, function keys and space", "[tui][chord]") {
    CHECK(matchesChord("Shift+Tab", special(KeyCode::Tab, Modifier::Shift)));
    CHECK(matchesChord("F5", special(KeyCode::F5)));
    CHECK(matchesChord("PageDown", special(KeyCode::PageDown)));
    CHECK(matchesChord("Space", letter(U' ')));
    CHECK(matchesChord("Meta+K", letter(U'k', Modifier::Super)));
    CHECK_FALSE(matchesChord("Super+K", letter(U'k', Modifier::Super)));
    CHECK_FALSE(matchesChord("Cmd+K", letter(U'k', Modifier::Super)));
}

// Mutation: split the chord at its last `+` (Ctrl++ then names an empty key and matches nothing).
TEST_CASE("tui chord: a plus is a key of its own", "[tui][chord]") {
    CHECK(matchesChord("Ctrl++", letter(U'+', Modifier::Ctrl)));
    CHECK(matchesChord("+", letter(U'+')));
}

// Mutation: treat an unknown modifier as none (Hyper+S then matches a plain s).
TEST_CASE("tui chord: a chord that does not parse matches nothing", "[tui][chord]") {
    CHECK_FALSE(matchesChord("Hyper+S", letter(U's')));
    CHECK_FALSE(matchesChord("Ctrl+Banana", letter(U'b', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("Ctrl+Ctrl+S", letter(U's', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("Ctrl+ ", letter(U' ', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("", letter(U's')));
    CHECK_FALSE(chordKey("Ctrl+").has_value());
}

// Mutation: compare names without regard to case, or drop Home from the key table (the terminal then recognises a
// chord the Qt Quick backend refuses, or refuses one it recognises).
TEST_CASE("tui chord: the terminal recognises exactly the chords of the shared cases", "[tui][chord]") {
    for (morph::ui::testing::ChordCase const& chordCase : morph::ui::testing::kChordCases) {
        INFO(chordCase.chord);
        auto const event = chordKey(chordCase.chord);
        CHECK(event.has_value() == chordCase.recognised);
        if (event) {
            CHECK(matchesChord(chordCase.chord, *event));
        }
    }
}

// Mutation: map PageUp to PageDown, or Meta to Alt (the chord then fires on another key).
TEST_CASE("tui chord: each named key and modifier maps to the terminal's own", "[tui][chord]") {
    struct Named {
        std::string_view chord;
        KeyCode code;
    };
    for (Named const named :
         {Named{.chord = "Enter", .code = KeyCode::Enter}, Named{.chord = "Esc", .code = KeyCode::Escape},
          Named{.chord = "Escape", .code = KeyCode::Escape}, Named{.chord = "Tab", .code = KeyCode::Tab},
          Named{.chord = "Backspace", .code = KeyCode::Backspace}, Named{.chord = "Delete", .code = KeyCode::Delete},
          Named{.chord = "Insert", .code = KeyCode::Insert}, Named{.chord = "Home", .code = KeyCode::Home},
          Named{.chord = "End", .code = KeyCode::End}, Named{.chord = "PageUp", .code = KeyCode::PageUp},
          Named{.chord = "PageDown", .code = KeyCode::PageDown}, Named{.chord = "Up", .code = KeyCode::Up},
          Named{.chord = "Down", .code = KeyCode::Down}, Named{.chord = "Left", .code = KeyCode::Left},
          Named{.chord = "Right", .code = KeyCode::Right}, Named{.chord = "F1", .code = KeyCode::F1},
          Named{.chord = "F24", .code = KeyCode::F24}}) {
        INFO(named.chord);
        CHECK(matchesChord(named.chord, special(named.code)));
    }
    CHECK(matchesChord("Space", letter(U' ')));
    CHECK(matchesChord("Ctrl+-", letter(U'-', Modifier::Ctrl)));
    CHECK(matchesChord("Meta+K", letter(U'k', Modifier::Super)));
    CHECK_FALSE(matchesChord("Meta+K", letter(U'k', Modifier::Alt)));
    CHECK(matchesChord("Ctrl+Alt+Shift+Meta+F5",
                       special(KeyCode::F5, Modifier::Ctrl | Modifier::Alt | Modifier::Shift | Modifier::Super)));
}

// Mutation: leave the codepoint out of a character's event (a field would take it as no character).
TEST_CASE("tui chord: the key event a chord sends is the one it matches", "[tui][chord]") {
    for (char const* const chord : {"Ctrl+S", "Shift+Tab", "F12", "Alt+Enter", "Space", "Ctrl++"}) {
        INFO(chord);
        auto const event = chordKey(chord);
        REQUIRE(event.has_value());
        CHECK(matchesChord(chord, *event));
    }
    auto const save = chordKey("Ctrl+S");
    REQUIRE(save.has_value());
    CHECK(save->codepoint == U's');
    CHECK(save->modifiers == Modifier::Ctrl);
    auto const tab = chordKey("Shift+Tab");
    REQUIRE(tab.has_value());
    CHECK(tab->codepoint == 0);
}

// Mutation: end the key table at F12 (a document binding F13 to F24 loads, and its binding never fires here).
TEST_CASE("tui chord: every chord the document loader accepts names a key the terminal binds", "[tui][chord]") {
    std::vector<std::string> keys = {"Enter",  "Esc", "Tab", "Up", "Down", "Left", "Right", "Space",
                                     "Delete", "A",   "z",   "0",  "9",    "F25",  "Home"};
    for (int number = 1; number <= 24; ++number) {
        keys.push_back("F" + std::to_string(number));
    }
    std::size_t accepted = 0;
    for (std::string const& key : keys) {
        for (std::string const& modifiers : {std::string{}, std::string{"Ctrl+"}, std::string{"Alt+Shift+"}}) {
            std::string const chord = modifiers + key;
            std::string const document =
                R"({"vocab": "ui/1", "id": "chords", "view": {"kind": "text", "text": "x"}, "keys": {")" + chord +
                R"(": []}})";
            if (!morph::ui::loadDocumentText(document).has_value()) {
                continue;
            }
            ++accepted;
            INFO(chord);
            auto const event = chordKey(chord);
            REQUIRE(event.has_value());
            CHECK(matchesChord(chord, *event));
        }
    }
    // The loader's own vocabulary was crossed: every name above but F25 and Home, under each set of modifiers, less
    // Ctrl+Tab, which is the workspace shell's.
    CHECK(accepted == ((keys.size() - 2) * 3) - 1);
}

// Mutation: compare the reported character alone (a terminal with the kitty protocol then never runs the chord).
TEST_CASE("tui chord: Shift and a symbol matches the symbol a terminal reports for it", "[tui][chord]") {
    CHECK(matchesChord("Ctrl+Shift+=", letter(U'+', Modifier::Ctrl)));
    CHECK(matchesChord("Ctrl+Shift+=", letter(U'=', Modifier::Ctrl | Modifier::Shift)));
    CHECK_FALSE(matchesChord("Ctrl+Shift+=", letter(U'=', Modifier::Ctrl)));
    CHECK_FALSE(matchesChord("Shift+=", letter(U'+')));
}

// Mutation: pass the number pad's keys on as they are (Enter there submits nothing and picks nothing).
TEST_CASE("tui chord: the number pad's keys are the main ones", "[tui][chord]") {
    using morph::tui::detail::mainKey;
    CHECK(mainKey(special(KeyCode::KpEnter)).key == KeyCode::Enter);
    CHECK(mainKey(special(KeyCode::KpDown, Modifier::Shift)).key == KeyCode::Down);
    CHECK(mainKey(special(KeyCode::KpDown, Modifier::Shift)).modifiers == Modifier::Shift);
    CHECK(mainKey(special(KeyCode::Tab)).key == KeyCode::Tab);
}
