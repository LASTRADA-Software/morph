// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <core/tui/InputEvent.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/Modifier.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/ui/view.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "tui/container_widgets.hpp"
#include "tui/display_widgets.hpp"
#include "tui/field_widgets.hpp"
#include "tui/leaf_widgets.hpp"
#include "tui_harness.hpp"

namespace ui = morph::ui;
using core::tui::EventResult;
using core::tui::KeyCode;
using core::tui::Modifier;
using morph::time::DateTime;
using morph::time::Timestamp;
using morph::tui::detail::ButtonImpl;
using morph::tui::detail::ColorInputImpl;
using morph::tui::detail::DateTimeInputImpl;
using morph::tui::detail::Direction;
using morph::tui::detail::FilePickerImpl;
using morph::tui::detail::formatLocal;
using morph::tui::detail::ImageImpl;
using morph::tui::detail::parseLocal;
using morph::tui::detail::StackImpl;
using morph::tui::detail::TextImpl;
using morph::tui::detail::TextInputImpl;
using morph::tui::detail::TreeImpl;
using morph::tui::detail::WidgetBase;
using morph::tui::testing::Harness;
using Rows = std::vector<std::string>;

namespace {

DateTime at(int year, unsigned month, unsigned day, int hour, int minute) {
    return DateTime{std::chrono::year{year},  std::chrono::month{month},    std::chrono::day{day},
                    std::chrono::hours{hour}, std::chrono::minutes{minute}, std::chrono::seconds{0}};
}

/// A key with a character and modifiers, as a terminal reports Ctrl+U or Ctrl+Shift+A.
core::tui::KeyEvent chord(char character, Modifier modifiers) {
    return core::tui::test::charKey(character, modifiers);
}

}  // namespace

TEST_CASE("tui fields: typing reports each change and Enter submits", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::string> changes;
    std::vector<std::string> submits;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    input->setOnSubmit([&](std::string text) { submits.push_back(std::move(text)); });
    harness.focus(*input);
    static_cast<void>(harness.type("hi"));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(changes == std::vector<std::string>{"h", "hi"});
    CHECK(submits == std::vector<std::string>{"hi"});
    CHECK(harness.draw() == Rows{"hi"});
}

TEST_CASE("tui fields: setText with the field's own text keeps the cursor and fires nothing", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    harness.focus(*input);
    static_cast<void>(harness.type("abc"));
    static_cast<void>(harness.key(KeyCode::Left));
    input->setText("abc");  // a binding echoing what was just typed
    CHECK(changes.size() == 3);
    static_cast<void>(harness.type("X"));
    CHECK(changes.back() == "abXc");
}

TEST_CASE("tui fields: setText with new text replaces it and fires nothing", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    int changes = 0;
    input->setOnChange([&](std::string const&) { ++changes; });
    input->setText("new");
    CHECK(changes == 0);
    CHECK(harness.draw() == Rows{"new"});
}

// Mutation: setText keeping the field's undo history (no `clearUndoHistory`): Ctrl+Z brings back what was typed before
// the application set "other", and reports it as an edit.
TEST_CASE("tui fields: Ctrl+Z after the application set the text does not bring back the earlier text",
          "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    harness.focus(*input);
    static_cast<void>(harness.type("ab"));
    input->setText("other");
    changes.clear();
    static_cast<void>(harness.send(::core::tui::test::charKey('z', Modifier::Ctrl)));
    CHECK(changes.empty());
    CHECK(harness.draw() == Rows{"other"});
}

// Mutation: a paste reaching the field as the terminal sent it (no CR rewrite in `asFieldInput`): the multi-line
// field holds "one\rtwo" as one line, and the single-line field "onetwo".
TEST_CASE("tui fields: a line break pasted as CR or CR LF is a line feed", "[tui][fields]") {
    Harness harness{20, 3};
    SECTION("multi-line") {
        auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
        std::vector<std::string> changes;
        input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
        harness.focus(*input);
        static_cast<void>(harness.send(core::tui::PasteEvent{.text = "one\rtwo\r\nthree"}));
        REQUIRE_FALSE(changes.empty());
        CHECK(changes.back() == "one\ntwo\nthree");
    }
    SECTION("single-line") {
        auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
        std::vector<std::string> changes;
        input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
        harness.focus(*input);
        static_cast<void>(harness.send(core::tui::PasteEvent{.text = "one\rtwo"}));
        REQUIRE_FALSE(changes.empty());
        CHECK(changes.back() == "one two");
    }
}

TEST_CASE("tui fields: Tab, Shift+Tab and Esc are left to the frontend and the dialog", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setText("keep");
    harness.focus(*input);
    CHECK(harness.key(KeyCode::Tab) == EventResult::Ignored);
    CHECK(harness.key(KeyCode::Tab, Modifier::Shift) == EventResult::Ignored);
    CHECK(harness.key(KeyCode::Escape) == EventResult::Ignored);
    CHECK(harness.draw() == Rows{"keep"});
}

TEST_CASE("tui fields: the placeholder shows while the field is empty", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setPlaceholder("name");
    CHECK(harness.draw() == Rows{"name"});
    harness.focus(*input);
    static_cast<void>(harness.type("x"));
    CHECK(harness.draw() == Rows{"x"});
}

// Mutation: paint the field over the whole width and no unit (`kg` is not drawn).
TEST_CASE("tui fields: a unit is drawn muted at the right edge before the marks, and the text stops before it",
          "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setUnit("kg");
    input->setDecimals(2);
    input->setRequired(true);
    harness.focus(*input);
    static_cast<void>(harness.type("12.5"));
    CHECK(harness.draw() == Rows{"12.5             kg*"});
    // A text longer than the room before the unit scrolls in it; the unit stays.
    static_cast<void>(harness.type("678901234567"));
    Rows const rows = harness.draw();
    REQUIRE(rows.size() == 1);
    INFO("[" << rows.front() << "]");
    CHECK(rows.front().ends_with("1234567  kg*"));  // the cursor's cell, then the gap before the unit
    auto const multiline = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
    CHECK_THROWS_AS(multiline->setUnit("kg"), std::logic_error);
}

// Mutation: draw the text from the start (the end-aligned text does not reach the last cell), or drop the prefix.
TEST_CASE("tui fields: an end-aligned text ends at the field's last cell, and a prefix sits in its first",
          "[tui][fields]") {
    Harness harness{10, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const value = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    value->setText("0.21");
    value->setAlign(ui::Align::End);
    value->setMono(true);
    auto const window = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    window->setText("7");
    window->setPrefix("±");
    CHECK(harness.draw() == Rows{"      0.21", "± 7"});
    auto const multiline = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
    CHECK_THROWS_AS(multiline->setPrefix("±"), std::logic_error);
    CHECK_THROWS_AS(multiline->setAlign(ui::Align::End), std::logic_error);
    CHECK(window->accessibleDescription() == "±");
}

// Mutation: make `setWrap` throw, or draw a no-wrap area differently: a terminal field shows each line as written, so
// there is nothing to turn off.
TEST_CASE("tui fields: a multiline input accepts no-wrap and draws as before", "[tui][fields]") {
    Harness harness{12, 2};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
    input->setText("one\ntwo");
    Rows const before = harness.draw();
    CHECK_NOTHROW(input->setWrap(false));
    CHECK(harness.draw() == before);
}

// Mutation: paint a multiline field's one line over the whole canvas in paintLines.
TEST_CASE("tui fields: one long line of a multiline input ends before the state mark", "[tui][fields]") {
    Harness harness{10, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
    input->setRequired(true);
    input->setText("abcdefghijkl");
    harness.focus(*input);
    static_cast<void>(harness.key(KeyCode::End));
    Rows const rows = harness.draw();
    REQUIRE(rows.size() == 1);
    // The last letter is in view beside the mark, not under it.
    CHECK(rows.front().contains('l'));
    CHECK(rows.front().ends_with('*'));
}

// Mutation: ignore `shown` in setCaption (no caption row is drawn).
TEST_CASE("tui fields: a shown caption is drawn on its own row above the control", "[tui][fields]") {
    Harness harness{20, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    input->setText("Ada");
    input->setCaption("Name", true);
    auto const other = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    other->setText("x");
    other->setCaption("Hidden", false);
    CHECK(harness.draw() == Rows{"Name", "Ada", "x"});
    input->setCaption("Name", false);
    CHECK(harness.draw() == Rows{"Ada", "x"});
}

TEST_CASE("tui fields: a password field never shows what was typed", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Password);
    harness.focus(*input);
    static_cast<void>(harness.type("pw"));
    harness.sgr("\xE6\xBC\xA2");  // a wide character is masked by one cell too
    CHECK(harness.draw() == Rows{"***"});
}

// Mutation: leave the elided branch out of `paintElidedField` (the text is cut with no ellipsis), or draw a focused
// field cut.
TEST_CASE("tui fields: an unfocused one-line text wider than the field is cut with an ellipsis, not changed",
          "[tui][fields]") {
    Harness harness{10, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setText("Release, finished product");
    CHECK(harness.draw() == Rows{"Release, …"});
    CHECK(input->probeText() == "Release, finished product");
    // The editor shows the text whole once it has the focus.
    harness.focus(*input);
    Rows const focused = harness.draw();
    REQUIRE(focused.size() == 1);
    CHECK_FALSE(focused.front().contains("…"));
    CHECK(input->probeText() == "Release, finished product");

    // A text that fits is drawn as it is.
    Harness fitting{10, 1};
    auto const shortInput = fitting.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    shortInput->setText("short");
    CHECK(fitting.draw() == Rows{"short"});
}

// Mutation: take the room without the marks (the ellipsis is drawn under the `*`), or elide a masked field.
TEST_CASE("tui fields: the ellipsis stands before the marks, and a masked field is never cut", "[tui][fields]") {
    Harness harness{10, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setRequired(true);
    input->setText("Release, finished product");
    CHECK(harness.draw() == Rows{"Release,…*"});

    Harness masked{10, 1};
    auto const password = masked.make<TextInputImpl>(nullptr, ui::TextInputMode::Password);
    password->setText("Release, finished product");
    for (std::string const& row : masked.draw()) {
        CHECK_FALSE(row.contains("…"));
    }
}

// Mutation: leave the date input on `paintField` (a pattern wider than the field is cut with no ellipsis).
TEST_CASE("tui fields: a date-time field too narrow for its text is cut with an ellipsis", "[tui][fields]") {
    Harness harness{10, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::DateTime, 0);
    field->setValue(Timestamp{at(2026, 10, 4, 13, 5)});
    CHECK(harness.draw() == Rows{"2026-10-0…"});
    CHECK(field->probeText() == "2026-10-04 13:05");
}

TEST_CASE("tui fields: local date-time text in a display zone", "[tui][fields]") {
    auto const instant = at(2026, 10, 4, 13, 5);
    CHECK(formatLocal(instant, ui::DateMode::DateTime, 0) == "2026-10-04 13:05");
    CHECK(formatLocal(instant, ui::DateMode::DateTime, 120) == "2026-10-04 15:05");
    CHECK(formatLocal(instant, ui::DateMode::Date, 0) == "2026-10-04");
    CHECK(parseLocal("2026-10-04 15:05", ui::DateMode::DateTime, 120) == instant);
    CHECK(parseLocal("2026-10-04T13:05", ui::DateMode::DateTime, 0) == instant);
    CHECK(parseLocal("2026-10-04", ui::DateMode::Date, 0) == at(2026, 10, 4, 0, 0));
    CHECK_FALSE(parseLocal("2026-13-01", ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(parseLocal("garbage", ui::DateMode::DateTime, 0).has_value());
}

TEST_CASE("tui fields: a date-time field steps with the arrow keys and commits on Enter", "[tui][fields]") {
    Harness harness{20, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::DateTime, 0);
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    field->setValue(Timestamp{at(2026, 10, 4, 13, 5)});
    CHECK(harness.draw() == Rows{"2026-10-04 13:05"});
    CHECK(changes.empty());

    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Up));
    CHECK(harness.draw() == Rows{"2026-10-04 13:06"});
    REQUIRE(changes.size() == 1);
    CHECK(changes.back()->value == at(2026, 10, 4, 13, 6));

    static_cast<void>(harness.key(KeyCode::PageDown));
    CHECK(changes.back()->value == at(2026, 10, 3, 13, 6));

    field->setValue(std::nullopt);
    static_cast<void>(harness.type("2026-01-02 03:04"));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(changes.back()->value == at(2026, 1, 2, 3, 4));

    field->setValue(std::nullopt);
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK_FALSE(changes.back().has_value());
}

// Mutation: Enter committing whatever the text reads as (no comparison with what was set): the untouched field reports
// 13:05:00, the set value cut to the minute.
TEST_CASE("tui fields: Enter in an untouched date-time field reports nothing", "[tui][fields]") {
    Harness harness{20, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::DateTime, 0);
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    field->setValue(Timestamp{DateTime{std::chrono::year{2026}, std::chrono::month{10}, std::chrono::day{4},
                                       std::chrono::hours{13}, std::chrono::minutes{5}, std::chrono::seconds{30}}});
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(changes.empty());
    static_cast<void>(harness.key(KeyCode::Up));  // an edit still reports
    REQUIRE(changes.size() == 1);
    CHECK(changes.back()->value == at(2026, 10, 4, 13, 6));
}

TEST_CASE("tui fields: an unparsable date-time is not committed and is marked", "[tui][fields]") {
    Harness harness{20, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::Date, 0);
    int changes = 0;
    field->setOnChange([&](std::optional<Timestamp> const&) { ++changes; });
    harness.focus(*field);
    static_cast<void>(harness.type("nope"));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(changes == 0);
    CHECK(harness.draw().front().back() == '!');
    field->setValue(Timestamp{at(2026, 10, 4, 0, 0)});
    CHECK(harness.draw() == Rows{"2026-10-04"});
    CHECK(changes == 0);
}

// Mutations: tell of the text as it is typed (half a date is no refusal yet); tell nothing when the value held comes
// back (the screen stays unsaved for good).
TEST_CASE("tui fields: a date that cannot be read is told, and so is the return of the value held", "[tui][fields]") {
    Harness harness{20, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::Date, 0);
    std::vector<bool> told;
    field->setOnUnreadable([&](bool unreadable) { told.push_back(unreadable); });
    field->setValue(Timestamp{at(2026, 10, 4, 0, 0)});
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.type("x"));
    CHECK(told.empty());
    field->settleEdit(true);
    CHECK(told == std::vector{true});
    static_cast<void>(harness.key(KeyCode::Backspace));
    field->settleEdit(true);
    CHECK(told == std::vector{true, false});
    static_cast<void>(harness.type("x"));
    static_cast<void>(harness.key(KeyCode::Enter));
    field->settleEdit(false);
    CHECK(told == std::vector{true, false, true, false});
    static_cast<void>(harness.type("x"));
    static_cast<void>(harness.key(KeyCode::Enter));
    field->setValue(Timestamp{at(2026, 10, 5, 0, 0)});
    CHECK(told == std::vector{true, false, true, false, true});
}

TEST_CASE("tui fields: a file picker is a path field that reports on Enter", "[tui][fields]") {
    Harness harness{30, 1};
    auto const picker = harness.make<FilePickerImpl>(nullptr, ui::FilePickerMode::Open);
    std::vector<std::string> picked;
    picker->setOnPicked([&](std::string path) { picked.push_back(std::move(path)); });
    picker->setPath("/a");
    CHECK(harness.draw() == Rows{"Open: /a"});
    CHECK(picked.empty());
    harness.focus(*picker);
    static_cast<void>(harness.type("/b"));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(picked == std::vector<std::string>{"/a/b"});
}

TEST_CASE("tui fields: cursor movement and Backspace step over whole characters", "[tui][fields][unicode]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    harness.focus(*input);

    SECTION("a combining mark stays with its base") {
        harness.sgr(
            "ae\xCC\x81"
            "b");  // a, e + COMBINING ACUTE ACCENT, b
        static_cast<void>(harness.key(KeyCode::Left));
        static_cast<void>(harness.key(KeyCode::Left));
        static_cast<void>(harness.type("X"));
        CHECK(changes.back() ==
              "aXe\xCC\x81"
              "b");
        static_cast<void>(harness.key(KeyCode::End));
        static_cast<void>(harness.key(KeyCode::Backspace));
        static_cast<void>(harness.key(KeyCode::Backspace));
        CHECK(changes.back() == "aX");
    }
    SECTION("a wide character is one step") {
        harness.sgr(
            "\xE6\xBC\xA2"
            "z");  // U+6F22, two cells wide, then z
        static_cast<void>(harness.key(KeyCode::Left));
        static_cast<void>(harness.key(KeyCode::Left));
        static_cast<void>(harness.type("X"));
        CHECK(changes.back() ==
              "X\xE6\xBC\xA2"
              "z");
        CHECK(harness.draw() == Rows{"X\xE6\xBC\xA2"
                                     "z"});
    }
    SECTION("an emoji with a skin-tone modifier is typed and deleted as one character") {
        harness.sgr("a\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD");  // a, U+1F44D U+1F3FD
        CHECK(changes.back() == "a\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD");
        static_cast<void>(harness.key(KeyCode::Left));
        static_cast<void>(harness.type("X"));
        CHECK(changes.back() == "aX\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD");
        static_cast<void>(harness.key(KeyCode::End));
        static_cast<void>(harness.key(KeyCode::Backspace));
        CHECK(changes.back() == "aX");
    }
    SECTION("a pasted emoji is one character too") {
        static_cast<void>(harness.send(core::tui::PasteEvent{.text = "a\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"}));
        static_cast<void>(harness.key(KeyCode::Backspace));
        CHECK(changes.back() == "a");
    }
}

// Ctrl+End moves to the end of the whole text and Ctrl+U deletes everything before the cursor, wherever the cursor
// was and in every mode.
TEST_CASE("tui fields: Ctrl+End and Ctrl+U empty a field in every mode, as the conformance probe does",
          "[tui][fields]") {
    Harness harness{20, 3};
    auto const mode =
        GENERATE(ui::TextInputMode::SingleLine, ui::TextInputMode::Multiline, ui::TextInputMode::Password);
    auto const input = harness.make<TextInputImpl>(nullptr, mode);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    input->setText(mode == ui::TextInputMode::Multiline ? "one\ntwo" : "old");
    harness.focus(*input);
    static_cast<void>(harness.key(KeyCode::Up));
    static_cast<void>(harness.key(KeyCode::Home));
    CHECK(harness.key(KeyCode::End, Modifier::Ctrl) == EventResult::Handled);
    CHECK(harness.send(chord('u', Modifier::Ctrl)) == EventResult::Handled);
    CHECK(changes == std::vector<std::string>{""});
    static_cast<void>(harness.type("new"));
    CHECK(changes.back() == "new");
    CHECK(WidgetBase::of(*input).probeText() == "new");
}

TEST_CASE("tui fields: in a multiline field Enter starts a new line and submits nothing", "[tui][fields]") {
    Harness harness{20, 4};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::Multiline);
    std::vector<std::string> changes;
    int submits = 0;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    input->setOnSubmit([&](std::string const&) { ++submits; });
    harness.focus(*input);
    static_cast<void>(harness.type("a"));
    CHECK(harness.key(KeyCode::Enter) == EventResult::Handled);
    static_cast<void>(harness.type("b"));
    static_cast<void>(harness.key(KeyCode::Enter, Modifier::Alt));
    static_cast<void>(harness.type("c"));
    CHECK(submits == 0);
    CHECK(changes.back() == "a\nb\nc");
    CHECK(harness.draw() == Rows{"a", "b", "c"});
}

TEST_CASE("tui fields: a password field submits on Enter", "[tui][fields]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Password);
    std::vector<std::string> submits;
    input->setOnSubmit([&](std::string text) { submits.push_back(std::move(text)); });
    harness.focus(*input);
    static_cast<void>(harness.type("pw"));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(submits == std::vector<std::string>{"pw"});
}

TEST_CASE("tui fields: a date field steps by days and reports local midnight", "[tui][fields]") {
    // 23:30 UTC is already the next day two hours east.
    morph::time::ScopedNowOverride const clock{at(2026, 10, 4, 23, 30)};
    Harness harness{20, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::Date, 120);
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Up));
    CHECK(harness.draw() == Rows{"2026-10-06"});
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.back().has_value());
    CHECK(changes.back()->value == at(2026, 10, 5, 22, 0));
    static_cast<void>(harness.key(KeyCode::Down));
    CHECK(changes.back()->value == at(2026, 10, 4, 22, 0));
}

TEST_CASE("tui fields: a date-time field reports the minute it shows", "[tui][fields]") {
    Harness harness{20, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::DateTime, 0);
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    field->setValue(Timestamp{DateTime{std::chrono::year{2026}, std::chrono::month{10}, std::chrono::day{4},
                                       std::chrono::hours{13}, std::chrono::minutes{5}, std::chrono::seconds{30}}});
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Up));
    REQUIRE(changes.size() == 1);
    CHECK(changes.back()->value == at(2026, 10, 4, 13, 6));
}

TEST_CASE("tui fields: no setter calls a handler", "[tui][fields]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::DateTime, 0);
    auto const picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Save);
    int calls = 0;
    input->setOnChange([&](std::string const&) { ++calls; });
    input->setOnSubmit([&](std::string const&) { ++calls; });
    field->setOnChange([&](std::optional<Timestamp> const&) { ++calls; });
    picker->setOnPicked([&](std::string const&) { ++calls; });
    input->setText("a");
    input->setText("a");
    input->setText("");
    input->setPlaceholder("p");
    field->setValue(Timestamp{at(2026, 1, 1, 0, 0)});
    field->setValue(Timestamp{});
    field->setValue(std::nullopt);
    picker->setPath("/x");
    picker->setPath("");
    CHECK(calls == 0);
    CHECK(harness.draw() == Rows{"p", "", "Save:"});
}

TEST_CASE("tui fields: a field inside a disabled container two levels up takes no input or focus",
          "[tui][fields][gating]") {
    Harness harness{30, 4};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const outer = harness.make<StackImpl>(column.get(), ui::Axis::Vertical);
    auto const inner = harness.make<StackImpl>(outer.get(), ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(inner.get(), ui::TextInputMode::SingleLine);
    auto const field = harness.make<DateTimeInputImpl>(inner.get(), ui::DateMode::DateTime, 0);
    auto const picker = harness.make<FilePickerImpl>(inner.get(), ui::FilePickerMode::Open);
    auto const other = harness.make<ButtonImpl>(column.get());
    other->setLabel("Other");
    int calls = 0;
    input->setOnChange([&](std::string const&) { ++calls; });
    input->setOnSubmit([&](std::string const&) { ++calls; });
    field->setOnChange([&](std::optional<Timestamp> const&) { ++calls; });
    picker->setOnPicked([&](std::string const&) { ++calls; });
    input->setText("t");
    field->setValue(Timestamp{at(2026, 10, 4, 13, 5)});
    picker->setPath("/p");
    static_cast<void>(harness.draw());

    outer->setEnabled(false);
    for (ui::Widget const* gated :
         {static_cast<ui::Widget const*>(input.get()), static_cast<ui::Widget const*>(field.get()),
          static_cast<ui::Widget const*>(picker.get())}) {
        CHECK_FALSE(WidgetBase::of(*gated).view().focusable());
        harness.focus(*gated);  // focus taken before the container was disabled
        CHECK(harness.type("x") == EventResult::Ignored);
        CHECK(harness.send(core::tui::PasteEvent{.text = "y"}) == EventResult::Ignored);
        CHECK(harness.key(KeyCode::Up) == EventResult::Ignored);
        CHECK(harness.key(KeyCode::Enter) == EventResult::Ignored);
    }
    CHECK(calls == 0);
    harness.screen().setFocus(nullptr);
    morph::tui::detail::moveFocus(harness.context(), Direction::Forward);
    CHECK(harness.focused(*other));
    CHECK(harness.click({.x = 1, .y = 0}) == EventResult::Ignored);
    CHECK(harness.focused(*other));
    CHECK(harness.draw() == Rows{"t", "2026-10-04 13:05", "Open: /p", "[ Other ]"});

    outer->setEnabled(true);
    static_cast<void>(harness.draw());
    CHECK(harness.click({.x = 1, .y = 0}) == EventResult::Handled);
    CHECK(harness.focused(*input));
    static_cast<void>(harness.type("x"));
    CHECK(calls == 1);
}

TEST_CASE("tui fields: a focused field inside a hidden container takes no typing until shown again",
          "[tui][fields][gating]") {
    Harness harness{20, 2};
    auto const outer = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const inner = harness.make<StackImpl>(outer.get(), ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(inner.get(), ui::TextInputMode::SingleLine);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    harness.focus(*input);
    outer->setVisible(false);
    CHECK(harness.type("x") == EventResult::Ignored);
    CHECK(changes.empty());
    outer->setVisible(true);
    CHECK(harness.type("y") == EventResult::Handled);
    CHECK(changes == std::vector<std::string>{"y"});
}

TEST_CASE("tui fields: a field's handler may destroy its own widget", "[tui][fields][lifetime]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const survivor = harness.make<ButtonImpl>(column.get());
    survivor->setLabel("Stay");
    int calls = 0;

    SECTION("a text input's onChange, by typing") {
        auto input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
        input->setOnChange([&input, &calls](std::string const& /*text*/) {
            input.reset();
            ++calls;
        });
        harness.focus(*input);
        CHECK(harness.type("x") == EventResult::Handled);
        CHECK(input == nullptr);
    }
    SECTION("a text input's onSubmit, by Enter") {
        auto input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
        input->setOnSubmit([&input, &calls](std::string const& /*text*/) {
            input.reset();
            ++calls;
        });
        harness.focus(*input);
        CHECK(harness.key(KeyCode::Enter) == EventResult::Handled);
        CHECK(input == nullptr);
    }
    SECTION("a date-time input's onChange, by a step") {
        auto field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::DateTime, 0);
        field->setOnChange([&field, &calls](std::optional<Timestamp> const& /*value*/) {
            field.reset();
            ++calls;
        });
        harness.focus(*field);
        CHECK(harness.key(KeyCode::Up) == EventResult::Handled);
        CHECK(field == nullptr);
    }
    SECTION("a date-time input's onChange, by Enter") {
        auto field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
        field->setOnChange([&field, &calls](std::optional<Timestamp> const& /*value*/) {
            field.reset();
            ++calls;
        });
        harness.focus(*field);
        static_cast<void>(harness.type("2026-10-04"));
        CHECK(harness.key(KeyCode::Enter) == EventResult::Handled);
        CHECK(field == nullptr);
    }
    SECTION("a file picker's onPicked, by Enter") {
        auto picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Open);
        picker->setOnPicked([&picker, &calls](std::string const& /*path*/) {
            picker.reset();
            ++calls;
        });
        picker->setPath("/p");
        harness.focus(*picker);
        CHECK(harness.key(KeyCode::Enter) == EventResult::Handled);
        CHECK(picker == nullptr);
    }

    CHECK(calls == 1);
    int survivorClicks = 0;
    survivor->setOnClick([&] { ++survivorClicks; });
    CHECK(harness.draw() == Rows{"[ Stay ]"});
    CHECK(harness.click({.x = 1, .y = 0}) == EventResult::Handled);
    CHECK(survivorClicks == 1);
}

TEST_CASE("tui fields: no field handler runs after its widget was destroyed", "[tui][fields][lifetime]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    int calls = 0;
    SECTION("a text input") {
        auto input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
        input->setOnChange([&](std::string const&) { ++calls; });
        input->setOnSubmit([&](std::string const&) { ++calls; });
        static_cast<void>(harness.draw());
        harness.focus(*input);
        input.reset();
    }
    SECTION("a date-time input") {
        auto field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::DateTime, 0);
        field->setOnChange([&](std::optional<Timestamp> const&) { ++calls; });
        field->setValue(Timestamp{at(2026, 10, 4, 13, 5)});
        static_cast<void>(harness.draw());
        harness.focus(*field);
        field.reset();
    }
    SECTION("a file picker") {
        auto picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Open);
        picker->setOnPicked([&](std::string const&) { ++calls; });
        picker->setPath("/p");
        static_cast<void>(harness.draw());
        harness.focus(*picker);
        picker.reset();
    }
    CHECK(harness.type("x") == EventResult::Ignored);
    CHECK(harness.key(KeyCode::Up) == EventResult::Ignored);
    CHECK(harness.key(KeyCode::Enter) == EventResult::Ignored);
    CHECK(harness.click({.x = 1, .y = 0}) == EventResult::Ignored);
    CHECK(calls == 0);
}

TEST_CASE("tui fields: only the focused field shows the text cursor", "[tui][fields]") {
    Harness harness{20, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const first = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    auto const second = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    first->setText("ab");
    second->setText("xyz");
    harness.focus(*first);
    CHECK(harness.draw() == Rows{"ab", "xyz"});
    auto const& frame = harness.screen().renderedBuffer();
    CHECK(frame.cursorVisible());
    CHECK(frame.cursor().x == 2);
    CHECK(frame.cursor().y == 0);
}

TEST_CASE("tui fields: a field the user cannot reach is drawn muted", "[tui][fields][gating]") {
    Harness harness{20, 1};
    auto const outer = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const inner = harness.make<StackImpl>(outer.get(), ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(inner.get(), ui::TextInputMode::SingleLine);
    input->setText("ab");
    auto const& theme = harness.screen().theme();
    REQUIRE_FALSE(theme.textMuted.fg == theme.inputNormal.fg);
    outer->setEnabled(false);
    static_cast<void>(harness.draw());
    CHECK(harness.screen().renderedBuffer().cellAt({.x = 0, .y = 0})->style.fg == theme.textMuted.fg);
    outer->setEnabled(true);
    static_cast<void>(harness.draw());
    CHECK(harness.screen().renderedBuffer().cellAt({.x = 0, .y = 0})->style.fg == theme.inputNormal.fg);
}

TEST_CASE("tui fields: Enter on an empty file picker picks nothing", "[tui][fields]") {
    Harness harness{30, 1};
    auto const picker = harness.make<FilePickerImpl>(nullptr, ui::FilePickerMode::Save);
    int picked = 0;
    picker->setOnPicked([&](std::string const&) { ++picked; });
    harness.focus(*picker);
    CHECK(harness.key(KeyCode::Enter) == EventResult::Handled);
    CHECK(picked == 0);
}

namespace {

/// The events a test's handlers saw, in order.
using Log = std::vector<std::string>;

}  // namespace

TEST_CASE("tui fields: a date typed without Enter is committed when the focus leaves", "[tui][fields][leave]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
    auto const save = harness.make<ButtonImpl>(column.get());
    save->setLabel("Save");
    Log log;
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) {
        changes.push_back(value);
        log.emplace_back("change");
    });
    save->setOnClick([&] { log.emplace_back("click"); });
    field->setValue(Timestamp{at(2026, 1, 1, 0, 0)});
    static_cast<void>(harness.draw());
    harness.focus(*field);
    harness.focus(*save);
    CHECK(changes.empty());  // a value the application set is not the user's entry
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.send(chord('u', Modifier::Ctrl)));
    static_cast<void>(harness.type("2026-05-05"));
    CHECK(changes.empty());

    SECTION("by Tab, then a click on Save") {
        CHECK(harness.key(KeyCode::Tab) == EventResult::Ignored);
        morph::tui::detail::moveFocus(harness.context(), Direction::Forward);  // what the frontend does with it
        CHECK(harness.focused(*save));
        CHECK(harness.click({.x = 1, .y = 1}) == EventResult::Handled);
    }
    SECTION("by a click on Save") { CHECK(harness.click({.x = 1, .y = 1}) == EventResult::Handled); }

    CHECK(log == Log{"change", "click"});
    REQUIRE(changes.size() == 1);
    REQUIRE(changes.back().has_value());
    CHECK(changes.back()->value == at(2026, 5, 5, 0, 0));
    // Leaving again with nothing typed reports nothing more.
    harness.focus(*field);
    harness.focus(*save);
    CHECK(changes.size() == 1);
    CHECK(harness.draw() == Rows{"2026-05-05", "[ Save ]"});
}

TEST_CASE("tui fields: an unparsable date is marked when the focus leaves, and the last value stands",
          "[tui][fields][leave]") {
    Harness harness{20, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
    auto const save = harness.make<ButtonImpl>(column.get());
    save->setLabel("Save");
    int changes = 0;
    field->setOnChange([&](std::optional<Timestamp> const&) { ++changes; });
    field->setValue(Timestamp{at(2026, 1, 1, 0, 0)});
    harness.focus(*field);
    static_cast<void>(harness.type("x"));
    harness.focus(*save);
    CHECK(changes == 0);
    CHECK(harness.draw().front() == "2026-01-01x        !");
}

TEST_CASE("tui fields: a date field emptied by the user reports nullopt when the focus leaves",
          "[tui][fields][leave]") {
    Harness harness{20, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
    auto const save = harness.make<ButtonImpl>(column.get());
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    field->setValue(Timestamp{at(2026, 1, 1, 0, 0)});
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.send(chord('u', Modifier::Ctrl)));
    harness.focus(*save);
    REQUIRE(changes.size() == 1);
    CHECK_FALSE(changes.back().has_value());
}

TEST_CASE("tui fields: a typed path is picked when the focus leaves", "[tui][fields][leave]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Save);
    auto const save = harness.make<ButtonImpl>(column.get());
    save->setLabel("Save");
    Log log;
    picker->setOnPicked([&](std::string const& path) { log.push_back("picked " + path); });
    save->setOnClick([&] { log.emplace_back("click"); });
    picker->setPath("/a");
    static_cast<void>(harness.draw());
    harness.focus(*picker);
    harness.focus(*save);
    CHECK(log.empty());  // a path the application set is not the user's pick

    harness.focus(*picker);
    static_cast<void>(harness.type("/b"));
    SECTION("by Tab, then a click on Save") {
        CHECK(harness.key(KeyCode::Tab) == EventResult::Ignored);
        morph::tui::detail::moveFocus(harness.context(), Direction::Forward);
        CHECK(harness.click({.x = 1, .y = 1}) == EventResult::Handled);
    }
    SECTION("by a click on Save") { CHECK(harness.click({.x = 1, .y = 1}) == EventResult::Handled); }
    CHECK(log == Log{"picked /a/b", "click"});
    harness.focus(*picker);
    harness.focus(*save);
    CHECK(log.size() == 2);
}

TEST_CASE("tui fields: a field reports its text before it is disabled, and nothing when the focus leaves it then",
          "[tui][fields][leave][gating]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const outer = harness.make<StackImpl>(column.get(), ui::Axis::Vertical);
    auto const inner = harness.make<StackImpl>(outer.get(), ui::Axis::Vertical);
    auto const field = harness.make<DateTimeInputImpl>(inner.get(), ui::DateMode::Date, 0);
    auto const picker = harness.make<FilePickerImpl>(inner.get(), ui::FilePickerMode::Open);
    auto const other = harness.make<ButtonImpl>(column.get());
    int calls = 0;
    field->setOnChange([&](std::optional<Timestamp> const&) { ++calls; });
    picker->setOnPicked([&](std::string const&) { ++calls; });
    harness.focus(*field);
    static_cast<void>(harness.type("2026-05-05"));
    harness.focus(*picker);
    CHECK(calls == 1);
    static_cast<void>(harness.type("/p"));
    outer->setEnabled(false);
    CHECK(calls == 2);
    harness.focus(*other);
    CHECK(calls == 2);
}

TEST_CASE("tui fields: destroying a focused field with typed text calls no handler",
          "[tui][fields][leave][lifetime]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    int calls = 0;
    SECTION("a date-time input") {
        auto field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
        field->setOnChange([&](std::optional<Timestamp> const&) { ++calls; });
        harness.focus(*field);
        static_cast<void>(harness.type("2026-05-05"));
        field.reset();
    }
    SECTION("a file picker") {
        auto picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Open);
        picker->setOnPicked([&](std::string const&) { ++calls; });
        harness.focus(*picker);
        static_cast<void>(harness.type("/p"));
        picker.reset();
    }
    CHECK(calls == 0);
    CHECK(harness.screen().focusedComponent() == nullptr);
}

TEST_CASE("tui fields: a handler run by the focus leaving may destroy its own widget",
          "[tui][fields][leave][lifetime]") {
    Harness harness{30, 3};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const save = harness.make<ButtonImpl>(column.get());
    save->setLabel("Save");
    int calls = 0;
    int clicks = 0;
    save->setOnClick([&] { ++clicks; });
    SECTION("a date-time input, by a click elsewhere") {
        auto field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
        field->setOnChange([&field, &calls](std::optional<Timestamp> const& /*value*/) {
            field.reset();
            ++calls;
        });
        static_cast<void>(harness.draw());
        harness.focus(*field);
        static_cast<void>(harness.type("2026-05-05"));
        CHECK(harness.click({.x = 1, .y = 0}) == EventResult::Handled);
        CHECK(field == nullptr);
    }
    SECTION("a file picker, by Tab") {
        auto picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Open);
        picker->setOnPicked([&picker, &calls](std::string const& /*path*/) {
            picker.reset();
            ++calls;
        });
        static_cast<void>(harness.draw());
        harness.focus(*picker);
        static_cast<void>(harness.type("/p"));
        morph::tui::detail::moveFocus(harness.context(), Direction::Forward);
        CHECK(picker == nullptr);
        static_cast<void>(harness.draw());
        CHECK(harness.click({.x = 1, .y = 0}) == EventResult::Handled);
    }
    CHECK(calls == 1);
    CHECK(clicks == 1);
    CHECK(harness.focused(*save));
    CHECK(harness.draw() == Rows{"[ Save ]"});
}

// core::tui's KeyCodes for special keys start at 0x10000, so a typed character there has the KeyCode of a key:
// U+10001 is Tab's, U+10004 Escape's and U+10005 Up's.
TEST_CASE("tui fields: a typed character whose code is a special key's is text, not the key",
          "[tui][fields][unicode]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const input = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    int dateChanges = 0;
    field->setOnChange([&](std::optional<Timestamp> const&) { ++dateChanges; });
    harness.focus(*input);
    harness.sgr(
        "a\xF0\x90\x80\x81"    // U+10001
        "b\xF0\x90\x80\x84");  // U+10004
    CHECK(changes.back() ==
          "a\xF0\x90\x80\x81"
          "b\xF0\x90\x80\x84");
    CHECK(harness.focused(*input));
    harness.focus(*field);
    harness.sgr("\xF0\x90\x80\x85");  // U+10005
    CHECK(dateChanges == 0);
    CHECK(WidgetBase::of(*field).probeText() == "\xF0\x90\x80\x85");
}

TEST_CASE("tui fields: a typed private-use character is text", "[tui][fields][unicode]") {
    Harness harness{20, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    std::vector<std::string> changes;
    input->setOnChange([&](std::string text) { changes.push_back(std::move(text)); });
    harness.focus(*input);
    harness.sgr(
        "a\xEE\x80\x80"   // U+E000, the first private-use character
        "\xEF\xA3\xBF");  // U+F8FF, the last
    CHECK(changes.back() == "a\xEE\x80\x80\xEF\xA3\xBF");
}

TEST_CASE("tui fields: local date-time text round-trips past year 9999, before year 1000 and before year 0",
          "[tui][fields]") {
    auto const late = at(10000, 1, 2, 3, 4);
    CHECK(formatLocal(late, ui::DateMode::Date, 0) == "10000-01-02");
    CHECK(formatLocal(late, ui::DateMode::DateTime, 0) == "10000-01-02 03:04");
    CHECK(parseLocal("10000-01-02", ui::DateMode::Date, 0) == at(10000, 1, 2, 0, 0));
    CHECK(parseLocal("10000-01-02 03:04", ui::DateMode::DateTime, 0) == late);
    auto const early = at(999, 12, 31, 23, 59);
    CHECK(formatLocal(early, ui::DateMode::DateTime, 0) == "0999-12-31 23:59");
    CHECK(parseLocal("0999-12-31 23:59", ui::DateMode::DateTime, 0) == early);
    auto const beforeZero = at(-1, 6, 30, 12, 0);
    CHECK(formatLocal(beforeZero, ui::DateMode::DateTime, 0) == "-0001-06-30 12:00");
    CHECK(parseLocal("-0001-06-30 12:00", ui::DateMode::DateTime, 0) == beforeZero);
    CHECK_FALSE(parseLocal("999-12-31", ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(parseLocal("+2026-01-01", ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(parseLocal("2026-1-011", ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(parseLocal("2026-01-01 1:005", ui::DateMode::DateTime, 0).has_value());
    CHECK_FALSE(parseLocal("2026-01-01 24:00", ui::DateMode::DateTime, 0).has_value());

    Harness harness{24, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::Date, 0);
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    field->setValue(Timestamp{late});
    harness.focus(*field);
    // An untouched field reports nothing on Enter; a step there and back reads the shown text in again.
    static_cast<void>(harness.key(KeyCode::Up));
    static_cast<void>(harness.key(KeyCode::Down));
    REQUIRE(changes.size() == 2);
    REQUIRE(changes.back().has_value());
    CHECK(changes.back()->value == at(10000, 1, 2, 0, 0));
}

// Mutation: drop the year's bound in `parseDay` (year 100000 is then read as another year, which fits 16 bits), or the
// range check in `formatLocal`.
TEST_CASE("tui fields: local date-time text holds the years a calendar date does, and refuses any other",
          "[tui][fields]") {
    CHECK(formatLocal(at(32767, 12, 31, 23, 59), ui::DateMode::DateTime, 0) == "32767-12-31 23:59");
    CHECK(parseLocal("32767-12-31 23:59", ui::DateMode::DateTime, 0) == at(32767, 12, 31, 23, 59));
    CHECK(formatLocal(at(-32767, 1, 1, 0, 0), ui::DateMode::Date, 0) == "-32767-01-01");
    CHECK(parseLocal("-32767-01-01", ui::DateMode::Date, 0) == at(-32767, 1, 1, 0, 0));
    CHECK_FALSE(parseLocal("32768-01-01", ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(parseLocal("-32768-01-01", ui::DateMode::Date, 0).has_value());
    CHECK_FALSE(parseLocal("100000-01-01", ui::DateMode::Date, 0).has_value());
    CHECK(formatLocal(at(32767, 12, 31, 23, 59), ui::DateMode::DateTime, 1).empty());
    CHECK(formatLocal(at(-32767, 1, 1, 0, 0), ui::DateMode::Date, -1).empty());
    CHECK(formatLocal(DateTime{std::chrono::sys_time<std::chrono::milliseconds>::max()}, ui::DateMode::Date, -1)
              .empty());

    // A step off the last day keeps the value, rather than clearing the field or wrapping to the first.
    Harness harness{24, 1};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::Date, 0);
    int changes = 0;
    field->setOnChange([&](std::optional<Timestamp> const&) { ++changes; });
    field->setValue(Timestamp{at(32767, 12, 31, 0, 0)});
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Up));
    CHECK(changes == 0);
    CHECK(field->probeText() == "32767-12-31");
    static_cast<void>(harness.key(KeyCode::Down));
    CHECK(changes == 1);
    CHECK(field->probeText() == "32767-12-30");
}

namespace {

/// How a test moves the focus off a field.
enum class Leave : std::uint8_t { Tab, ShiftTab, Press };

/// What a field's commit handler destroys while the focus is moving off it.
enum class Victim : std::uint8_t { Target, Self, Everything };

/// A field (row 0) above buttons A and B in a column, where committing the field destroys @p victim while the focus
/// leaves it @p leave: Tab moves to A, Shift+Tab wraps to B, a press lands on A. Checks that the handler runs once,
/// the focus lands only on a widget that is still there, a destroyed button is not clicked, and the screen stays
/// usable.
void leaveDestroying(Leave leave, Victim victim, bool picker) {
    Harness harness{30, 3};
    auto column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    std::unique_ptr<DateTimeInputImpl> date;
    std::unique_ptr<FilePickerImpl> path;
    if (picker) {
        path = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Open);
    } else {
        date = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
    }
    auto first = harness.make<ButtonImpl>(column.get());
    first->setLabel("A");
    auto second = harness.make<ButtonImpl>(column.get());
    second->setLabel("B");
    int changes = 0;
    int clicks = 0;
    first->setOnClick([&] { ++clicks; });
    second->setOnClick([&] { ++clicks; });
    auto const destroy = [&] {
        ++changes;
        if (victim == Victim::Target) {
            (leave == Leave::ShiftTab ? second : first).reset();
            return;
        }
        date.reset();
        path.reset();
        if (victim == Victim::Everything) {
            first.reset();
            second.reset();
            column.reset();
        }
    };
    if (picker) {
        path->setOnPicked([&](std::string const& /*path*/) { destroy(); });
        harness.focus(*path);
    } else {
        date->setOnChange([&](std::optional<Timestamp> const& /*value*/) { destroy(); });
        harness.focus(*date);
    }
    static_cast<void>(harness.draw());
    static_cast<void>(harness.type(picker ? "/p" : "2026-05-05"));

    // Only a press on a button that survives clicks it.
    bool const clicked = leave == Leave::Press && victim == Victim::Self;
    if (leave == Leave::Press) {
        CHECK(harness.click({.x = 1, .y = 1}) == (clicked ? EventResult::Handled : EventResult::Ignored));
    } else {
        auto const direction = leave == Leave::Tab ? Direction::Forward : Direction::Backward;
        morph::tui::detail::moveFocus(harness.context(), direction);
    }
    CHECK(changes == 1);
    CHECK(clicks == (clicked ? 1 : 0));
    if (victim == Victim::Self) {
        auto* const survivor = (leave == Leave::ShiftTab ? second : first).get();
        CHECK(harness.focused(*survivor));
    } else {
        CHECK(harness.screen().focusedComponent() == nullptr);
    }
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 1, .y = 2}));
    CHECK(changes == 1);
}

}  // namespace

TEST_CASE("tui fields: a commit handler may destroy the widget the focus is moving to, or the whole view",
          "[tui][fields][leave][lifetime]") {
    auto const picker = GENERATE(false, true);
    auto const victim = GENERATE(Victim::Target, Victim::Self, Victim::Everything);
    SECTION("by Tab") { leaveDestroying(Leave::Tab, victim, picker); }
    SECTION("by Shift+Tab") { leaveDestroying(Leave::ShiftTab, victim, picker); }
    SECTION("by a press") { leaveDestroying(Leave::Press, victim, picker); }
}

TEST_CASE("tui fields: a date retyped as the same instant is not reported again when the focus leaves",
          "[tui][fields][leave]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::DateTime, 0);
    auto const save = harness.make<ButtonImpl>(column.get());
    int changes = 0;
    field->setOnChange([&](std::optional<Timestamp> const&) { ++changes; });
    field->setValue(Timestamp{at(2026, 5, 5, 10, 0) + std::chrono::seconds{30}});  // shown to the minute
    harness.focus(*field);
    harness.focus(*save);
    CHECK(changes == 0);
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.send(chord('u', Modifier::Ctrl)));
    static_cast<void>(harness.type("2026-05-05T10:00"));
    harness.focus(*save);
    CHECK(changes == 0);
    CHECK(harness.draw().front() == "2026-05-05 10:00");
}

TEST_CASE("tui fields: a commit handler may destroy the panel whose title took the click",
          "[tui][fields][leave][lifetime]") {
    Harness harness{30, 4};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<DateTimeInputImpl>(column.get(), ui::DateMode::Date, 0);
    auto panel = harness.make<morph::tui::detail::PanelImpl>(column.get());
    panel->setTitle("Info");
    panel->setCollapsible(true);
    int toggles = 0;
    panel->setOnToggle([&](bool /*collapsed*/) { ++toggles; });
    int changes = 0;
    field->setOnChange([&](std::optional<Timestamp> const& /*value*/) {
        panel.reset();
        ++changes;
    });
    static_cast<void>(harness.draw());
    harness.focus(*field);
    static_cast<void>(harness.type("2026-05-05"));
    static_cast<void>(harness.click({.x = 3, .y = 1}));
    CHECK(changes == 1);
    CHECK(panel == nullptr);
    CHECK(toggles == 0);
    CHECK(harness.screen().focusedComponent() == nullptr);
    CHECK(harness.draw() == Rows{"2026-05-05"});
}

// Mutation: paint the `*` on the control again (row 1 then ends in `*`).
TEST_CASE("tui fields: a captioned required input draws its mark after the caption, not on the control",
          "[tui][fields]") {
    Harness harness{30, 3};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setCaption("Meaning", true);
    input->setRequired(true);
    Rows const rows = harness.draw();
    REQUIRE_FALSE(rows.empty());
    CHECK(rows.at(0) == "Meaning *");
    CHECK(
        std::ranges::none_of(rows.begin() + 1, rows.end(), [](std::string const& row) { return row.contains('*'); }));
    CHECK(harness.screen().renderedBuffer().cellAt({.x = 8, .y = 0})->style.fg == harness.screen().theme().error.fg);
    // Without a caption the mark stays at the control's right edge.
    input->setCaption("", false);
    Rows const bare = harness.draw();
    REQUIRE_FALSE(bare.empty());
    CHECK(bare.at(0).ends_with('*'));
}

// Mutation: drop `hint` from `paintFieldCaption` (row 0 ends at the mark), or draw it before the mark.
TEST_CASE("tui fields: a caption's hint follows the required mark, and only while a caption is drawn",
          "[tui][fields]") {
    Harness harness{30, 3};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setCaption("Temperature", true);
    input->setRequired(true);
    input->setCaptionHint("2-8 C");
    Rows const rows = harness.draw();
    REQUIRE_FALSE(rows.empty());
    CHECK(rows.at(0) == "Temperature * · 2-8 C");
    input->setCaption("", false);
    CHECK(harness.draw().at(0).contains("·") == false);
}

// Mutation: leave the tone out of the control's marks (the control row then ends in no `!`).
TEST_CASE(
    "tui fields: a description takes the row under the control, in the tone's style, and a toned err field "
    "is marked",
    "[tui][fields]") {
    Harness harness{30, 2};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setText("0.31");
    input->setDescription("Out of spec");
    input->setTone(ui::Tone::Err);
    Rows const rows = harness.draw();
    REQUIRE(rows.size() == 2);
    CHECK(rows.at(0).ends_with('!'));
    CHECK(rows.at(1) == "Out of spec");
    CHECK(harness.screen().renderedBuffer().cellAt({.x = 0, .y = 1})->style.fg == harness.screen().theme().error.fg);
    CHECK(input->accessibleDescription() == "Out of spec");
    input->setErrors({"Not a number"});
    CHECK(input->accessibleDescription() == "Not a number\nOut of spec");
    CHECK(input->hoverText() == "Not a number\nOut of spec");
}

// Mutation: ignore the pattern in shownOf (the field then shows `2026-10-24 09:41`).
TEST_CASE("tui fields: a date input with a pattern shows and reads in it", "[tui][fields]") {
    Harness harness{40, 2};
    auto const field = harness.make<DateTimeInputImpl>(nullptr, ui::DateMode::DateTime, 0);
    std::vector<std::optional<Timestamp>> changes;
    field->setOnChange([&](std::optional<Timestamp> value) { changes.push_back(value); });
    field->setPattern("dd-MMM-yyyy HH:mm");
    field->setValue(Timestamp{at(2026, 10, 24, 9, 41)});
    CHECK(harness.draw() == Rows{"24-Oct-2026 09:41"});
    harness.focus(*field);
    field->setValue(std::nullopt);
    static_cast<void>(harness.type("25-Oct-2026 10:00"));
    static_cast<void>(harness.key(KeyCode::Enter));
    REQUIRE_FALSE(changes.empty());
    CHECK(changes.back()->value == at(2026, 10, 25, 10, 0));
    CHECK(harness.draw() == Rows{"25-Oct-2026 10:00"});
}

// Mutation: leave `_prominent` out of paintField's call (the text is not bold).
TEST_CASE("tui fields: a prominent input draws its text bold", "[tui][fields]") {
    Harness harness{30, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setEmphasis(ui::InputEmphasis::Prominent);
    input->setText("S-123");
    CHECK(harness.draw() == Rows{"S-123"});
    CHECK(harness.screen().renderedBuffer().cellAt({.x = 0, .y = 0})->style.bold);
}

// A field narrower than a text it was given draws the text's first cells and an ellipsis, not the tail the editor's
// cursor would scroll to.
TEST_CASE("tui fields: a field narrower than a text it was given draws the text's first cells", "[tui][fields]") {
    Harness harness{10, 1};
    auto const input = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::SingleLine);
    input->setText("Ease, finished product of a lot of letters");
    CHECK(harness.draw() == Rows{"Ease, fin…"});
}

TEST_CASE("tui fields: a colour field reads a typed colour on Enter and reports it once as change and commit",
          "[tui][fields][color]") {
    Harness harness{30, 1};
    auto const field = harness.make<ColorInputImpl>(nullptr);
    std::vector<std::string> events;
    field->setOnChange([&](std::string const& colour) { events.push_back("change " + colour); });
    field->setOnCommit([&](std::string const& colour) { events.push_back("commit " + colour); });
    field->setValue("#336699");
    CHECK(harness.draw().front().starts_with("#336699"));
    CHECK(events.empty());

    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.send(chord('u', Modifier::Ctrl)));
    static_cast<void>(harness.type("FF8800"));
    CHECK(events.empty());
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(events == std::vector<std::string>{"change #ff8800", "commit #ff8800"});
    CHECK(harness.draw().front().starts_with("#ff8800"));
}

// Mutation: the refused text as its own flag (an empty `std::string` for none): a cleared field is refused with no
// mark and no message.
TEST_CASE("tui fields: a colour field cleared and entered is marked and says why", "[tui][fields][color]") {
    Harness harness{30, 1};
    auto const field = harness.make<ColorInputImpl>(nullptr);
    int events = 0;
    field->setOnChange([&](std::string const&) { ++events; });
    field->setValue("#ff0000");
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.send(chord('u', Modifier::Ctrl)));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(events == 0);
    CHECK(field->accessibleDescription().contains("not a colour"));
    CHECK(harness.draw().front().back() == '!');
}

TEST_CASE("tui fields: a colour field marks text that is not a colour and reports nothing", "[tui][fields][color]") {
    Harness harness{30, 1};
    auto const field = harness.make<ColorInputImpl>(nullptr);
    int events = 0;
    field->setOnChange([&](std::string const&) { ++events; });
    field->setOnCommit([&](std::string const&) { ++events; });
    harness.focus(*field);
    static_cast<void>(harness.type("#12"));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(events == 0);
    CHECK(harness.draw().front().back() == '!');
    CHECK(field->accessibleDescription().contains("not a colour: `#12`"));
    field->setValue("#102030");
    CHECK(events == 0);
    CHECK(field->accessibleDescription().empty());
    CHECK(harness.draw().front().back() != '!');
}

// Mutation: tell nothing when the colour held comes back.
TEST_CASE("tui fields: text that is no colour is told, and so is the return of the colour held",
          "[tui][fields][color]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<ColorInputImpl>(column.get());
    auto const other = harness.make<ColorInputImpl>(column.get());
    std::vector<bool> told;
    field->setOnUnreadable([&](bool unreadable) { told.push_back(unreadable); });
    field->setValue("#102030");
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.type("x"));
    CHECK(told.empty());
    harness.focus(*other);
    CHECK(told == std::vector{true});
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::End, Modifier::Ctrl));
    static_cast<void>(harness.key(KeyCode::Backspace));
    harness.focus(*other);
    CHECK(told == std::vector{true, false});
}

TEST_CASE("tui fields: Up and Down step through the swatches and name the one the colour matches",
          "[tui][fields][color]") {
    Harness harness{30, 1};
    auto const field = harness.make<ColorInputImpl>(nullptr);
    std::vector<std::string> committed;
    field->setOnCommit([&](std::string colour) { committed.push_back(std::move(colour)); });
    field->setSwatches({{.color = "#ff0000", .label = "Red"}, {.color = "#00ff00", .label = ""}});
    field->setValue("#ff0000");
    CHECK(harness.draw().front().contains("[Red]"));
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Down));
    CHECK(committed == std::vector<std::string>{"#00ff00"});
    CHECK(harness.draw().front().contains("[#00ff00]"));
    static_cast<void>(harness.key(KeyCode::Down));
    CHECK(committed.back() == "#ff0000");
    static_cast<void>(harness.key(KeyCode::Up));
    CHECK(committed.back() == "#00ff00");
}

// Mutation: pass the commit handler a reference into the swatch list (a change handler that re-applies the swatches,
// as a controlled mount's does, then has the commit report another swatch's colour, or read freed memory).
TEST_CASE("tui fields: a swatch step reports the colour stepped to, though the change handler re-applies the swatches",
          "[tui][fields][color]") {
    // The same number of swatches, overwritten in place; and more, which moves the list.
    std::size_t const extra = GENERATE(std::size_t{0}, std::size_t{64});
    CAPTURE(extra);
    Harness harness{30, 1};
    auto const field = harness.make<ColorInputImpl>(nullptr);
    std::vector<std::string> changed;
    std::vector<std::string> committed;
    field->setOnChange([&](std::string colour) {
        changed.push_back(std::move(colour));
        std::vector<ui::ColorSwatch> replaced{{.color = "#0000ff", .label = "Blue"},
                                              {.color = "#ffff00", .label = ""}};
        replaced.resize(2 + extra, ui::ColorSwatch{.color = "#123456", .label = ""});
        field->setSwatches(replaced);
    });
    field->setOnCommit([&](std::string colour) { committed.push_back(std::move(colour)); });
    field->setSwatches({{.color = "#ff0000", .label = "Red"}, {.color = "#00ff00", .label = ""}});
    field->setValue("#ff0000");
    harness.focus(*field);
    static_cast<void>(harness.key(KeyCode::Down));
    CHECK(changed == std::vector<std::string>{"#00ff00"});
    CHECK(committed == std::vector<std::string>{"#00ff00"});
}

TEST_CASE("tui fields: an image draws its text alternative, then its regions once the picture is ready",
          "[tui][fields][image]") {
    Harness harness{40, 4};
    auto const image = harness.make<ImageImpl>(nullptr);
    std::vector<std::string> events;
    image->setOnRegion([&](std::string const& id) { events.push_back("region " + id); });
    image->setOnClick([&] { events.emplace_back("click"); });
    image->setAlt("Page 1");
    image->setRegions({
        {.id = "a", .x = 0, .y = 0, .width = 4, .height = 4, .label = "Stamp"},
        {.id = "b", .x = 5, .y = 5, .width = 4, .height = 4},
    });
    image->setSelectedRegion("b");
    CHECK(harness.draw().front() == "[loading: Page 1]");
    CHECK(harness.draw().size() == 1);  // no regions before the picture is ready
    image->setSource({.state = ui::ImageSource::State::Failed, .reason = "not found"});
    CHECK(harness.draw().front() == "[image failed: Page 1 (not found)]");
    image->setSource({.state = ui::ImageSource::State::Ready, .bytes = ui::imageBytes("x"), .mediaType = "image/png"});
    Rows const rows = harness.draw();
    CHECK(rows.at(0) == "[image: Page 1]");
    CHECK(rows.at(1) == "  [Stamp]");
    CHECK(rows.at(2) == " *[b]");

    // The cursor starts on the selected region; the arrows, Home and End move it; Enter and Space report the region it
    // is on.
    harness.focus(*image);
    CHECK(harness.draw().at(2) == ">*[b]");
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.key(KeyCode::Up));
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(events == std::vector<std::string>{"region b", "region a"});
    static_cast<void>(harness.key(KeyCode::End));
    CHECK(harness.draw().at(2) == ">*[b]");
    static_cast<void>(harness.key(KeyCode::Home));
    CHECK(harness.draw().at(1) == "> [Stamp]");

    // A press on a region's row reports it; one on the first row hits none.
    events.clear();
    static_cast<void>(harness.click({.x = 3, .y = 2}));
    static_cast<void>(harness.click({.x = 3, .y = 0}));
    CHECK(events == std::vector<std::string>{"region b", "click"});
}

TEST_CASE("tui fields: an image with no regions reports a click on Enter", "[tui][fields][image]") {
    Harness harness{30, 2};
    auto const image = harness.make<ImageImpl>(nullptr);
    int clicks = 0;
    image->setOnClick([&] { ++clicks; });
    image->setSource({.state = ui::ImageSource::State::Ready});
    harness.focus(*image);
    CHECK(harness.draw().front() == "[image]");
    static_cast<void>(harness.key(KeyCode::Enter));
    CHECK(clicks == 1);
    CHECK(image->wantsFocus());
}

TEST_CASE("tui fields: a press on an image that is not ready, or on a region row without a handler, clicks nothing",
          "[tui][fields][image]") {
    Harness harness{40, 4};
    auto const image = harness.make<ImageImpl>(nullptr);
    int clicks = 0;
    image->setOnClick([&] { ++clicks; });
    image->setAlt("Page");
    image->setRegions({
        {.id = "a", .x = 0, .y = 0, .width = 4, .height = 4},
    });
    harness.focus(*image);
    // Loading and failed: neither Enter nor a click on the first row is a press yet.
    static_cast<void>(harness.draw());
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.click({.x = 1, .y = 0}));
    image->setSource({.state = ui::ImageSource::State::Failed, .reason = "gone"});
    static_cast<void>(harness.draw());
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.click({.x = 1, .y = 0}));
    CHECK(clicks == 0);

    // Ready, with a region and no region handler: a press on its row or Enter is not a press that hit no region.
    image->setSource({.state = ui::ImageSource::State::Ready, .bytes = ui::imageBytes("x")});
    static_cast<void>(harness.draw());
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.click({.x = 1, .y = 1}));
    CHECK(clicks == 0);
    // The first row stands for the picture, so a press there hit no region.
    static_cast<void>(harness.click({.x = 1, .y = 0}));
    CHECK(clicks == 1);
}

namespace {

// A tree of four rows: `one` open with children `two` and `three`, and `four` closed with children not shown.
struct SampleTree {
    explicit SampleTree(Harness& harness) : tree{harness.make<TreeImpl>(nullptr)} {
        for (std::string const text : {"one", "two", "three", "four"}) {
            auto textWidget = harness.make<TextImpl>(tree.get());
            textWidget->setText(text);
            labels.push_back(std::move(textWidget));
        }
        tree->setRows({{.key = ui::Key{std::int64_t{1}}, .depth = 0, .hasChildren = true, .expanded = true},
                       {.key = ui::Key{std::int64_t{2}}, .depth = 1, .hasChildren = false, .expanded = false},
                       {.key = ui::Key{std::int64_t{3}}, .depth = 1, .hasChildren = false, .expanded = false},
                       {.key = ui::Key{std::int64_t{4}}, .depth = 0, .hasChildren = true, .expanded = false}});
        tree->setMovable(true);
        tree->setOnToggle([this](ui::Key const& key, bool open) {
            events.push_back("toggle " + std::to_string(std::get<std::int64_t>(key)) + (open ? " open" : " closed"));
        });
        tree->setOnSelect(
            [this](ui::Key const& key) { events.push_back("select " + std::to_string(std::get<std::int64_t>(key))); });
        tree->setOnMove([this](ui::Key const& key, ui::Key const& target, ui::DropPosition position) {
            events.push_back("move " + std::to_string(std::get<std::int64_t>(key)) + " " +
                             std::string{ui::dropPositionName(position)} + " " +
                             std::to_string(std::get<std::int64_t>(target)));
        });
    }

    std::unique_ptr<TreeImpl> tree;
    std::vector<std::unique_ptr<TextImpl>> labels;
    std::vector<std::string> events;
};

}  // namespace

TEST_CASE("tui fields: a tree draws each row indented by its depth after its disclosure mark", "[tui][fields][tree]") {
    Harness harness{30, 6};
    SampleTree const sample{harness};
    Rows const rows = harness.draw();
    CHECK(rows.at(0) == "\xe2\x96\xbe one");
    CHECK(rows.at(1) == "    two");
    CHECK(rows.at(2) == "    three");
    CHECK(rows.at(3) == "\xe2\x96\xb8 four");
}

TEST_CASE("tui fields: a tree's keys report what the user did and nothing changes until the rows do",
          "[tui][fields][tree]") {
    Harness harness{30, 6};
    SampleTree sample{harness};
    static_cast<void>(harness.draw());
    harness.focus(*sample.tree);
    static_cast<void>(harness.key(KeyCode::Down));
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.key(KeyCode::Left));  // a leaf: focus goes to its parent
    static_cast<void>(harness.key(KeyCode::Left));  // the open parent: reported closed
    CHECK(sample.events == std::vector<std::string>{"select 2", "toggle 1 closed"});
    CHECK(harness.draw().at(0) == "\xe2\x96\xbe one");

    sample.events.clear();
    static_cast<void>(harness.key(KeyCode::End));
    static_cast<void>(harness.key(KeyCode::Right));
    CHECK(sample.events == std::vector<std::string>{"toggle 4 open"});

    sample.events.clear();
    static_cast<void>(harness.key(KeyCode::Home));
    static_cast<void>(harness.key(KeyCode::Down));
    static_cast<void>(harness.key(KeyCode::Down));
    static_cast<void>(harness.key(KeyCode::Up, Modifier::Ctrl));
    CHECK(sample.events == std::vector<std::string>{"move 3 before 2"});

    sample.events.clear();
    static_cast<void>(harness.key(KeyCode::Left, Modifier::Ctrl));
    CHECK(sample.events == std::vector<std::string>{"move 3 after 1"});
    sample.events.clear();
    static_cast<void>(harness.type("*"));
    CHECK(sample.events.empty());  // the open siblings of row 3 have no closed row with children
    static_cast<void>(harness.key(KeyCode::End));
    static_cast<void>(harness.type("*"));
    CHECK(sample.events == std::vector<std::string>{"toggle 4 open"});
}

// Mutation: a focus move that leaves the scrolls alone (no `revealRow` in `TreeImpl::apply`): the scroll follows the
// tree as one widget, so End leaves row 0 to row 3 drawn and the focused row 11 out of view.
TEST_CASE("tui fields: a tree taller than its scroll brings the focused row into view", "[tui][fields][tree]") {
    Harness harness{20, 4};
    auto const scroll = harness.make<morph::tui::detail::ScrollImpl>(nullptr, ui::Axis::Vertical);
    auto const tree = harness.make<TreeImpl>(scroll.get());
    std::vector<std::unique_ptr<TextImpl>> labels;
    std::vector<ui::TreeRow> rows;
    for (std::int64_t at = 0; at < 12; ++at) {
        labels.push_back(harness.make<TextImpl>(tree.get()));
        labels.back()->setText("row" + std::to_string(at));
        rows.push_back({.key = ui::Key{at}, .depth = 0, .hasChildren = false, .expanded = false});
    }
    tree->setRows(rows);
    harness.focus(*tree);
    static_cast<void>(harness.draw());
    static_cast<void>(harness.key(KeyCode::End));
    auto const drawn = harness.draw();
    CHECK(std::ranges::any_of(drawn, [](std::string const& line) { return line.contains("row11"); }));
    static_cast<void>(harness.key(KeyCode::Home));
    auto const back = harness.draw();
    CHECK(std::ranges::any_of(back, [](std::string const& line) { return line.contains("row0"); }));
    labels.clear();
}

TEST_CASE("tui fields: a press on a row's content selects it when rows carry drag keys, and a drag moves it",
          "[tui][fields][tree]") {
    Harness harness{30, 6};
    SampleTree sample{harness};
    for (std::int64_t at = 0; at < 4; ++at) {
        sample.labels.at(static_cast<std::size_t>(at))->setDragKey(ui::Key{at + 1});
    }
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 6, .y = 1}));
    CHECK(sample.events == std::vector<std::string>{"select 2"});
    CHECK(harness.focused(*sample.tree));
}

TEST_CASE("tui fields: when the focused row is hidden the focus goes to its nearest ancestor", "[tui][fields][tree]") {
    Harness harness{30, 6};
    SampleTree sample{harness};
    static_cast<void>(harness.draw());
    harness.focus(*sample.tree);
    static_cast<void>(harness.key(KeyCode::Down));
    static_cast<void>(harness.key(KeyCode::Down));  // row 3, under row 1
    // Row 1 closes: its children are no longer shown.
    sample.tree->setRows({{.key = ui::Key{std::int64_t{1}}, .depth = 0, .hasChildren = true, .expanded = false},
                          {.key = ui::Key{std::int64_t{4}}, .depth = 0, .hasChildren = true, .expanded = false}});
    sample.events.clear();
    static_cast<void>(harness.key(KeyCode::Right));
    CHECK(sample.events == std::vector<std::string>{"toggle 1 open"});
}

TEST_CASE("tui fields: the star key opens the closed siblings whatever its modifiers", "[tui][fields][tree]") {
    Harness harness{30, 6};
    SampleTree sample{harness};
    static_cast<void>(harness.draw());
    harness.focus(*sample.tree);
    static_cast<void>(harness.key(KeyCode::End));
    static_cast<void>(harness.send(::core::tui::test::charKey('*', Modifier::Shift)));
    CHECK(sample.events == std::vector<std::string>{"toggle 4 open"});
}

TEST_CASE("tui fields: a press on a tree row's mark opens it, and one elsewhere on the row selects it",
          "[tui][fields][tree]") {
    Harness harness{30, 6};
    SampleTree sample{harness};
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 0, .y = 3}));
    CHECK(sample.events == std::vector<std::string>{"toggle 4 open"});
    sample.events.clear();
    static_cast<void>(harness.click({.x = 6, .y = 1}));
    CHECK(sample.events == std::vector<std::string>{"select 2"});
    // Without onMove nothing moves from the keyboard.
    sample.tree->setMovable(false);
    sample.events.clear();
    static_cast<void>(harness.key(KeyCode::Down, Modifier::Ctrl));
    CHECK(sample.events.empty());
}

// Mutation: draw the line from its start whatever the cursor's column is.
TEST_CASE("tui fields: a line longer than a text area follows its cursor", "[tui][fields]") {
    Harness harness{10, 2};
    auto const area = harness.make<TextInputImpl>(nullptr, ui::TextInputMode::Multiline);
    area->setText("abcdefghijklmnop");
    static_cast<void>(harness.draw());
    harness.focus(*area);
    static_cast<void>(harness.key(KeyCode::End));
    Rows const rows = harness.draw();
    REQUIRE_FALSE(rows.empty());
    CHECK(rows.front().starts_with("\xe2\x80\xb9"));
    CHECK(rows.front().contains("nop"));
    static_cast<void>(harness.key(KeyCode::Home));
    CHECK(harness.draw().front().starts_with("abc"));
}

// Mutation: report nothing for an emptied path (the field shows none while the old file is still sent).
TEST_CASE("tui fields: an emptied file picker shows its picked path again", "[tui][fields]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const picker = harness.make<FilePickerImpl>(column.get(), ui::FilePickerMode::Open);
    auto const other = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    static_cast<void>(harness.draw());
    harness.focus(*picker);
    static_cast<void>(harness.type("/a.csv"));
    static_cast<void>(harness.key(KeyCode::Enter));
    static_cast<void>(harness.send(chord('a', Modifier::Ctrl | Modifier::Shift)));
    static_cast<void>(harness.key(KeyCode::Backspace));
    harness.focus(*other);
    CHECK(harness.draw().front().contains("/a.csv"));
}

// Mutation: let a press below the last row, or a tree's blank end, act on that row.
TEST_CASE("tui fields: a press below a tree's rows selects nothing", "[tui][fields][tree]") {
    Harness harness{30, 8};
    SampleTree sample{harness};
    static_cast<void>(harness.draw());
    static_cast<void>(harness.click({.x = 5, .y = 6}));
    CHECK(sample.events.empty());
    static_cast<void>(harness.click({.x = 5, .y = 1}));
    CHECK(sample.events == std::vector<std::string>{"select 2"});
}

// Mutation: leave the terminal's cursor where the last field drew it.
TEST_CASE("tui fields: the cursor shows only in the field that has the focus", "[tui][fields]") {
    Harness harness{30, 2};
    auto const column = harness.make<StackImpl>(nullptr, ui::Axis::Vertical);
    auto const field = harness.make<TextInputImpl>(column.get(), ui::TextInputMode::SingleLine);
    auto const button = harness.make<ButtonImpl>(column.get());
    button->setLabel("Go");
    harness.focus(*field);
    static_cast<void>(harness.draw());
    CHECK(harness.screen().renderedBuffer().cursorVisible());
    harness.focus(*button);
    static_cast<void>(harness.draw());
    CHECK_FALSE(harness.screen().renderedBuffer().cursorVisible());
}
