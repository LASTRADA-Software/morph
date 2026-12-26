// SPDX-License-Identifier: Apache-2.0
//
// A `form` document mounted on the terminal backend: the forms engine's view tree drawn on a headless screen, typed
// into through key events, submitting the exact body through the model alias.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <core/net/PlatformLoop.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/KeyCode.hpp>
#include <core/tui/MockTerminalOutput.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Terminal.hpp>
#include <core/tui/TestHelpers.hpp>
#include <cstddef>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/reactive/testing/manual_scheduler.hpp>
#include <morph/tui/backend.hpp>
#include <morph/tui/loop_executor.hpp>
#include <morph/ui/interpreter.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "tui_harness.hpp"
#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using core::tui::KeyCode;
using morph::tui::testing::rowsOf;

namespace {

/// One client on the terminal backend: a loop-owned runtime, a session, a scripted dispatcher and a headless screen.
struct TuiClient {
    core::net::PlatformLoop loop;
    morph::tui::LoopExecutor executor{loop};
    morph::reactive::Runtime runtime{executor};
    morph::reactive::testing::ManualScheduler scheduler;
    ui::Session session{runtime, ui::SessionOptions{.scheduler = &scheduler,
                                                    .clock = [this] { return scheduler.now(); },
                                                    .keepUnused = std::chrono::minutes{5},
                                                    .catalog = ui::testing::corpusCatalog(),
                                                    .classify = {}}};
    ui::testing::ScriptedDispatcher dispatcher{executor};
    core::tui::Terminal terminal{std::make_unique<core::tui::MockTerminalOutput>(60, 30)};
    core::tui::Screen screen{terminal};
    morph::tui::Backend backend{screen};
    ui::Interpreter interpreter{session, dispatcher, ui::InterpreterOptions{}};

    void settle() {
        static_cast<void>(loop.runUntilIdle());
        backend.fit();
        screen.draw();
    }

    void type(std::string_view text) {
        for (char const character : text) {
            static_cast<void>(screen.dispatchEvent(core::tui::test::charKey(character)));
            settle();
        }
    }

    void key(KeyCode code) {
        static_cast<void>(screen.dispatchEvent(core::tui::test::specialKey(code)));
        settle();
    }

    [[nodiscard]] std::string drawn() const {
        std::string text;
        for (std::string const& row : rowsOf(screen)) {
            text += row + "\n";
        }
        return text;
    }

    [[nodiscard]] bool shows(std::string const& text) const {
        auto const rows = rowsOf(screen);
        return std::ranges::any_of(rows, [&](std::string const& row) { return row.contains(text); });
    }
};

}  // namespace

TEST_CASE("tui forms: a form document draws on the terminal and submits what is typed", "[tui][forms]") {
    TuiClient client;
    client.dispatcher.autoReply.emplace("Lims_CaptureConcentration", R"({"ok":true})");
    auto screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "capture",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "form", "id": "cap", "model": "sample", "action": "Lims_CaptureConcentration",
                "fields": { "note": { "label": "Remarks" } } } })",
                                                                   ui::testing::corpusCatalog()),
                                           {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    CHECK(client.shows("Sample"));
    CHECK(client.shows("Concentration"));
    CHECK(client.shows("Remarks"));
    // The two required fields are marked once each, by their controls; the labels carry no mark. The status line
    // names the mark, and is not counted.
    CHECK_FALSE(client.shows("Sample *"));
    std::size_t marks = 0;
    for (std::string const& row : rowsOf(client.screen)) {
        if (!row.contains("fill the required")) {
            marks += static_cast<std::size_t>(std::ranges::count(row, '*'));
        }
    }
    INFO(client.drawn());
    CHECK(marks == 2);
    client.backend.focusFirst();
    client.settle();
    client.type("9007199254740993");
    client.backend.focusNext();  // what the frontend does on Tab
    client.settle();
    client.type("12.5");
    std::string drawn;
    for (std::string const& row : rowsOf(client.screen)) {
        drawn += row + "\n";
    }
    INFO(drawn);
    REQUIRE(client.dispatcher.count("Lims_CaptureConcentration") >= 1);
    auto const& call = client.dispatcher.calls.at(client.dispatcher.last("Lims_CaptureConcentration"));
    CHECK(call.body == R"({"sampleId":9007199254740993,"concentration":{"num":1250,"den":100,"dp":2}})");
}

// A page inside a locale scope draws its region's text in the scope's locale. Mutation: leave the page out of the
// scope's holder (nothing is drawn).
TEST_CASE("tui forms: a page inside a locale scope draws, its money in the scope's locale", "[tui][forms][page]") {
    TuiClient client;
    auto screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "around",
      "view": { "kind": "localeScope", "locale": "de", "children": [
        { "kind": "page", "width": 210000, "height": 297000, "a11y": { "name": "Sheet" }, "children": [
          { "kind": "pageRegion", "anchor": "top", "children": [
            { "kind": "text", "text": { "fn": "money", "args": [ { "lit": { "num": 123450, "den": 100, "dp": 2 } }, "EUR" ] } } ] } ] } ] } })",
                                                                   ui::testing::corpusCatalog()),
                                           {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    INFO(client.drawn());
    CHECK(client.shows("1.234,50"));
}

TEST_CASE("tui forms: a collection document lists rows; Enter on a row opens its editor", "[tui][forms]") {
    TuiClient client;
    client.dispatcher.autoReply.emplace("Lims_ListSamples", R"({"rows":[{"id":9007199254740993,"name":"Water"}]})");
    client.dispatcher.autoReply.emplace("Lims_CaptureConcentration", R"({"ok":true})");
    auto screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "samples",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "collection", "model": "sample", "action": "Lims_ListSamples" } })",
                                                                   ui::testing::corpusCatalog()),
                                           {}, client.backend);
    REQUIRE(screen.has_value());
    // The buttons' column is sized to its cells, which the table measures as it draws them: the mount widens the
    // column for the next frame.
    client.settle();
    client.settle();
    INFO(client.drawn());
    CHECK(client.shows("Samples"));
    CHECK(client.shows("Water"));
    CHECK(client.shows("Delete"));
    CHECK_FALSE(client.shows("Concentration"));  // the editor dialog is closed
    client.backend.focusFirst();
    client.settle();
    client.key(KeyCode::Enter);  // no row is chosen yet
    CHECK_FALSE(client.shows("Concentration"));
    client.key(KeyCode::Down);
    client.key(KeyCode::Enter);
    INFO(client.drawn());
    CHECK(client.shows("9007199254740993"));
    CHECK(client.shows("Concentration"));
}

TEST_CASE("tui forms: a wizard document steps on to its second step with the prefill", "[tui][forms]") {
    TuiClient client;
    client.dispatcher.autoReply.emplace("Lims_CaptureConcentration", R"({"ok":true})");
    auto screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "flow",
      "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "wizard", "model": "sample", "action": "Lims_CaptureConcentration" } })",
                                                                   ui::testing::corpusCatalog()),
                                           {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    CHECK(client.shows("Capture flow  (1 / 2)"));
    client.backend.focusFirst();
    client.settle();
    client.type("9007199254740993");
    client.backend.focusNext();
    client.settle();
    client.type("1");
    REQUIRE(client.dispatcher.count("Lims_CaptureConcentration") >= 1);
    for (int i = 0; i < 3; ++i) {  // past rowIndex and note, to Next (Back is disabled)
        client.backend.focusNext();
        client.settle();
    }
    client.key(KeyCode::Enter);
    INFO(client.drawn());
    CHECK(client.shows("Capture flow  (2 / 2)"));
    REQUIRE(client.dispatcher.count("Lims_ConfirmSample") == 1);
    CHECK(client.dispatcher.calls.at(client.dispatcher.last("Lims_ConfirmSample")).body ==
          R"({"sampleId":9007199254740993})");
}

// Mutation: lower `table` without `empty` (the header bar draws over nothing, and no title).
TEST_CASE("tui forms: a table's empty state is drawn in its place while its rows are an empty list", "[tui][forms]") {
    TuiClient client;
    auto screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "empty", "state": { "rows": { "init": { "lit": [] } } },
      "view": { "kind": "table", "testId": "list", "rows": { "ref": "rows" },
                "columns": [ { "id": "name", "label": "Heading" } ],
                "empty": [ { "kind": "emptyState", "title": "No rows yet" } ] } })",
                                                                   ui::testing::corpusCatalog()),
                                           {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    INFO(client.drawn());
    CHECK(client.shows("No rows yet"));
    CHECK_FALSE(client.shows("Heading"));
}

// Mutation: ignore `fieldLayout` in fieldCell (the label is a row above its control).
TEST_CASE("tui forms: an inline form draws each label on its control's row", "[tui][forms]") {
    for (bool const inlined : {true, false}) {
        TuiClient client;
        std::string const layout = inlined ? R"("fieldLayout": "inline", )" : "";
        auto screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
          "vocab": "ui/1", "id": "capture",
          "models": { "sample": { "type": "Lims_SampleModel" } },
          "view": { "kind": "form", )" + layout + R"("model": "sample", "action": "Lims_CaptureConcentration" } })",
                                                                       ui::testing::corpusCatalog()),
                                               {}, client.backend);
        REQUIRE(screen.has_value());
        client.settle();
        client.backend.focusFirst();
        client.settle();
        client.type("4242");
        INFO(client.drawn());
        auto const rows = rowsOf(client.screen);
        auto const label = std::ranges::find_if(rows, [](std::string const& row) { return row.contains("Sample"); });
        REQUIRE(label != rows.end());
        CHECK(label->contains("4242") == inlined);
        if (inlined) {
            CHECK(label->find("Sample") < label->find("4242"));
        }
    }
}

// Mutation: the terminal table ignoring its select-all handler (Ctrl+A selects the page's two rows).
TEST_CASE("tui forms: Ctrl+A on a paged table selects every row of the view", "[tui][forms][table]") {
    TuiClient client;
    auto const screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "paged", "state": { "rows": { "init": { "lit": [
        { "id": 1, "n": "one" }, { "id": 2, "n": "two" }, { "id": 3, "n": "three" }, { "id": 4, "n": "four" },
        { "id": 5, "n": "five" } ] } } },
      "view": { "kind": "column", "children": [
        { "kind": "table", "id": "t", "testId": "list", "rows": { "ref": "rows" }, "key": { "row": "id" },
          "selectionMode": "multiple", "pageSize": 2, "columns": [ { "id": "n", "label": "Name" } ] },
        { "kind": "text", "text": { "fn": "format", "args": [ "{0} picked", { "ref": "t.selectedCount" } ] } } ] } })",
                                                                         ui::testing::corpusCatalog()),
                                                 {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    client.backend.focusFirst();
    client.settle();
    static_cast<void>(client.screen.dispatchEvent(core::tui::test::charKey('a', core::tui::Modifier::Ctrl)));
    client.settle();
    INFO(client.drawn());
    CHECK(client.shows("5 picked"));
}

// Mutation: the terminal table's header box over a source sending its range through the mount, the select-all handler
// unused (the page's range selects none of the other page's rows).
TEST_CASE("tui forms: the header box of a paged table selects every row of the view", "[tui][forms][table]") {
    TuiClient client;
    auto const screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "paged", "state": { "rows": { "init": { "lit": [
        { "id": 1, "n": "one" }, { "id": 2, "n": "two" }, { "id": 3, "n": "three" }, { "id": 4, "n": "four" },
        { "id": 5, "n": "five" } ] } } },
      "view": { "kind": "column", "children": [
        { "kind": "table", "id": "t", "testId": "list", "rows": { "ref": "rows" }, "key": { "row": "id" },
          "selectionMode": "multiple", "selectColumn": true, "pageSize": 2,
          "columns": [ { "id": "n", "label": "Name" } ] },
        { "kind": "text", "text": { "fn": "format", "args": [ "{0} picked", { "ref": "t.selectedCount" } ] } } ] } })",
                                                                         ui::testing::corpusCatalog()),
                                                 {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    INFO(client.drawn());
    REQUIRE(client.drawn().starts_with("[ ]"));  // the header box, at the first cell
    using Type = core::tui::MouseEvent::Type;
    for (Type const type : {Type::Press, Type::Release}) {  // screen cell (1, 0), 1-based
        static_cast<void>(
            client.screen.dispatchEvent(core::tui::MouseEvent{.type = type, .button = 0, .x = 2, .y = 1}));
    }
    client.settle();
    INFO(client.drawn());
    CHECK(client.shows("5 picked"));
}

// The table sits in a column above a text, so it is as tall as it asks to be. Mutation: tell a source table that
// realizes every row no window in `realizeWindow` (the terminal learns no row count, asks for the header's line only,
// and the text takes the line its rows would have had).
TEST_CASE("tui forms: a rows table below its threshold draws its rows before any focus", "[tui][forms][table]") {
    TuiClient client;
    auto const screen = client.interpreter.mount(ui::testing::loadOrFail(R"({
      "vocab": "ui/1", "id": "few", "state": { "rows": { "init": { "lit": [
        { "id": 1, "n": "one" }, { "id": 2, "n": "two" }, { "id": 3, "n": "three" } ] } } },
      "view": { "kind": "column", "children": [
        { "kind": "table", "id": "t", "rows": { "ref": "rows" }, "key": { "row": "id" },
          "columns": [ { "id": "n", "label": "Name" } ] },
        { "kind": "text", "text": "after" } ] } })",
                                                                         ui::testing::corpusCatalog()),
                                                 {}, client.backend);
    REQUIRE(screen.has_value());
    client.settle();
    INFO(client.drawn());
    CHECK(client.shows("one"));
    CHECK(client.shows("two"));
    CHECK(client.shows("three"));
    CHECK(client.drawn().find("three") < client.drawn().find("after"));
}
