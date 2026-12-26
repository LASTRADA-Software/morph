// SPDX-License-Identifier: Apache-2.0

// Dialogs and drawers of a document: what their readiness counts, what a second opening and a `reset` start from, and
// what a command list that closes and opens one sees.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <string_view>

#include "test_support.hpp"
#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

void press(Harness& h, std::string const& testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

void type(Harness& h, std::string const& testId, std::string const& text) {
    h.backend.edit(h.byTestId("TextInput", testId), text);
    h.settle();
}

std::string ref(ui::Screen const& screen, std::string_view name) {
    return readJson(screen, R"({"ref": ")" + std::string{name} + "\"}");
}

}  // namespace

// Mutation: walk a switch's `default` whether a case is shown or not, and the dialog stays unready for a field nobody
// can see.
TEST_CASE("interpreter dialogs: a switch's default holds the dialog back only while it is shown",
          "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d", "state": { "step": { "init": "a" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "button", "testId": "other", "label": "o", "onClick": { "set": "step", "value": "z" } },
        { "kind": "dialog", "id": "dlg", "children": [
          { "kind": "switch", "on": { "ref": "step" },
            "cases": [ { "when": "a", "children": [ { "kind": "text", "text": "nothing to fill" } ] } ],
            "default": [ { "kind": "textInput", "id": "name", "required": true } ] } ] } ] } })");
    press(h, "open");
    CHECK(ref(*screen, "dlg.ready") == "true");
    press(h, "other");
    CHECK(ref(*screen, "dlg.ready") == "false");
}

// Mutation: keep the touched flags over a second opening when `open` is bound, and the second opening shows `Required`
// on a field nobody touched.
TEST_CASE("interpreter dialogs: a second opening starts with no field touched, whoever opens it",
          "[ui][interpreter]") {
    auto const run = [](std::string const& open, std::string const& show, std::string const& hide) {
        Harness h;
        auto const screen = h.mount(R"({
          "vocab": "ui/1", "id": "d", "state": { "shown": { "init": false } },
          "view": { "kind": "column", "children": [
            { "kind": "button", "testId": "show", "label": "s", "onClick": )" +
                                    show + R"( },
            { "kind": "button", "testId": "hide", "label": "h", "onClick": )" +
                                    hide + R"( },
            { "kind": "dialog", "id": "dlg", )" +
                                    open + R"( "children": [
              { "kind": "textInput", "id": "name", "testId": "name", "required": true },
              { "kind": "text", "testId": "marks", "text": { "fn": "format", "args": [ "{0}", { "fn": "count", "args": [ { "ref": "name.shownErrors" } ] } ] } } ] } ] } })");
        press(h, "show");
        type(h, "name", "x");
        type(h, "name", "");
        h.backend.commit(h.byTestId("TextInput", "name"));
        h.settle();
        CHECK(h.text("marks") == "1");
        press(h, "hide");
        press(h, "show");
        CHECK(h.text("marks") == "0");
    };
    SECTION("its own state") { run("", R"({ "open": "dlg" })", R"({ "close": "dlg" })"); }
    SECTION("a bound `open`") {
        run(R"("open": { "ref": "shown" },)", R"({ "set": "shown", "value": true })",
            R"({ "set": "shown", "value": false })");
    }
}

// Mutation: reset the states in declaration order, and `second` takes the value `first` had before the reset.
TEST_CASE("interpreter dialogs: a reset reads the values the reset gives", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d",
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg",
          "scope": { "state": { "second": { "type": "int", "init": { "ref": "first" } }, "first": { "init": 1 } } },
          "children": [
            { "kind": "text", "testId": "seen", "text": { "fn": "format", "args": [ "{0} {1}", { "ref": "first" }, { "ref": "second" } ] } },
            { "kind": "button", "testId": "change", "label": "c", "onClick": [ { "set": "first", "value": 5 }, { "set": "second", "value": 9 } ] },
            { "kind": "button", "testId": "reset", "label": "r", "onClick": { "reset": "dlg" } } ] } ] } })");
    press(h, "open");
    CHECK(h.text("seen") == "1 1");
    press(h, "change");
    CHECK(h.text("seen") == "5 9");
    press(h, "reset");
    CHECK(h.text("seen") == "1 1");
}

// Mutation: leave the nested dialog's `submitted`, or the rows chosen in the dialog's table, out of the reset.
TEST_CASE("interpreter dialogs: a reset reaches what the dialog's content keeps", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d", "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg", "children": [
          { "kind": "table", "id": "rows", "testId": "rows", "selectionMode": "multiple", "a11y": { "name": "Rows" },
            "rows": { "lit": [ { "id": 1 }, { "id": 2 } ] }, "key": { "row": "id" },
            "columns": [ { "id": "id", "label": "Id", "value": { "row": "id" } } ] },
          { "kind": "text", "testId": "chosen", "text": { "fn": "format", "args": [ "{0}", { "fn": "count", "args": [ { "ref": "rows.selection" } ] } ] } },
          { "kind": "text", "testId": "sent", "text": { "fn": "format", "args": [ "{0}", { "ref": "inner.submitted" } ] } },
          { "kind": "button", "testId": "reset", "label": "r", "onClick": { "reset": "dlg" } },
          { "kind": "button", "testId": "nest", "label": "n", "onClick": { "open": "inner" } },
          { "kind": "dialog", "id": "inner",
            "scope": { "mutations": { "save": { "model": "sample", "action": "Lims_Save" } } },
            "children": [
              { "kind": "textInput", "id": "name", "required": true },
              { "kind": "button", "testId": "save", "label": "s", "onClick": { "run": "save" } } ] } ] } ] } })");
    press(h, "open");
    h.backend.selectRows(h.byTestId("Table", "rows"), {ui::Key{std::int64_t{1}}});
    h.settle();
    CHECK(h.text("chosen") == "1");
    press(h, "nest");
    press(h, "save");
    std::string const sent = h.text("sent");
    press(h, "reset");
    CHECK(h.text("chosen") == "0");
    CHECK(h.text("sent") != sent);
}

// Mutation: judge `close` and `open` of one list by the state before the list, and the content is kept, with the text
// typed for the record before.
TEST_CASE("interpreter dialogs: closing and opening in one list starts the content anew", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d",
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg", "children": [
          { "kind": "textInput", "id": "name", "testId": "name" },
          { "kind": "button", "testId": "next", "label": "n", "onClick": [ { "close": "dlg" }, { "open": "dlg" } ] } ] } ] } })");
    press(h, "open");
    type(h, "name", "first");
    press(h, "next");
    CHECK(ref(*screen, "dlg.open") == "true");
    CHECK(h.backend.prop(h.byTestId("TextInput", "name"), "text").empty());
}

// Mutation: judge the run by the case that was shown when the list began, and the required field that is going away
// refuses it.
TEST_CASE("interpreter dialogs: a run after a set is judged by the case the set shows", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d", "models": { "sample": { "type": "Lims_SampleModel" } },
      "state": { "step": { "init": "a" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg",
          "scope": { "mutations": { "save": { "model": "sample", "action": "Lims_Save" } } },
          "children": [
            { "kind": "switch", "on": { "ref": "step" }, "cases": [
              { "when": "a", "children": [ { "kind": "textInput", "id": "name", "required": true } ] },
              { "when": "b", "children": [ { "kind": "text", "text": "done" } ] } ] },
            { "kind": "button", "testId": "go", "label": "g", "onClick": [ { "set": "step", "value": "b" }, { "run": "save" } ] } ] } ] } })");
    press(h, "open");
    press(h, "go");
    CHECK(h.dispatcher.count("Lims_Save") == 1);
}

// Mutation: count the field errors a reply named as the fields' own, and the dialog is unready until the text changes,
// so the person cannot send it again.
TEST_CASE("interpreter dialogs: a reply's field errors do not hold the dialog back", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d", "models": { "sample": { "type": "Lims_SampleModel" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg",
          "scope": { "mutations": { "save": { "model": "sample", "action": "Lims_Save", "body": { "obj": { "name": { "ref": "name.value" } } } } } },
          "children": [
            { "kind": "textInput", "id": "name", "testId": "name" },
            { "kind": "text", "testId": "refused", "text": { "fn": "coalesce", "args": [ { "fn": "first", "args": [ { "ref": "name.errors" } ] }, "none" ] } },
            { "kind": "button", "testId": "save", "label": "s", "onClick": { "run": "save" } } ] } ] } })");
    press(h, "open");
    press(h, "save");
    REQUIRE(h.dispatcher.count("Lims_Save") == 1);
    h.reply(h.dispatcher.last("Lims_Save"), R"({"errors":{"name":["taken"]}})");
    CHECK(h.text("refused") == "taken");
    CHECK(ref(*screen, "dlg.ready") == "true");
    press(h, "save");
    CHECK(h.dispatcher.count("Lims_Save") == 2);
}

// Mutation: walk the content of a component's fallback while a real component is drawn in its place, or of a table's
// `empty` while there are rows, and the dialog waits for a field nobody can see.
TEST_CASE("interpreter dialogs: what is not shown does not hold the dialog back", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d", "state": { "rows": { "init": { "lit": [ { "id": 1 } ] } } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "o", "onClick": { "open": "dlg" } },
        { "kind": "button", "testId": "clear", "label": "c", "onClick": { "set": "rows", "value": { "lit": [] } } },
        { "kind": "dialog", "id": "dlg", "children": [
          { "kind": "table", "id": "t", "a11y": { "name": "Rows" }, "rows": { "ref": "rows" }, "key": { "row": "id" },
            "columns": [ { "id": "id", "label": "Id", "value": { "row": "id" } } ],
            "empty": [ { "kind": "textInput", "id": "name", "required": true } ] } ] } ] } })");
    press(h, "open");
    CHECK(ref(*screen, "dlg.ready") == "true");
    press(h, "clear");
    CHECK(ref(*screen, "dlg.ready") == "false");
}

// Mutation: focus the target once, as the command runs, and the field the same list shows is not there yet.
TEST_CASE("interpreter dialogs: focus reaches a field the same command list shows", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "d", "state": { "more": { "init": false } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "go", "label": "g", "onClick": [ { "set": "more", "value": true }, { "focus": "name" } ] },
        { "kind": "button", "testId": "bad", "label": "b", "onClick": { "focus": "other" } },
        { "kind": "switch", "on": { "ref": "more" }, "cases": [
          { "when": true, "children": [ { "kind": "textInput", "id": "name", "testId": "name" } ] },
          { "when": 7, "children": [ { "kind": "textInput", "id": "other" } ] } ] } ] } })");
    press(h, "go");
    CHECK(h.backend.focused() == h.byTestId("TextInput", "name"));
    CHECK(h.diagnostics.empty());
    press(h, "bad");
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().reason.contains("is not mounted"));
}
