// SPDX-License-Identifier: Apache-2.0

// The relations corpus of spec 5 §14: cascading watches with `source: "user"` against a server write, check
// targets and `ready`, the `showErrors` policies, dependent options with `onStale`, derived values, and the cycle
// refusal.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

constexpr char const* kWatch = R"({
  "vocab": "ui/1", "id": "watch",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "pick": { "init": "a" }, "unit": { "init": "mg" }, "dilution": { "init": 2 }, "anyRuns": { "init": 0 } },
  "mutations": { "load": { "model": "sample", "action": "Lims_Save",
                           "onSuccess": [ { "set": "pick", "value": { "result": "load" } } ] } },
  "watch": [
    { "on": { "ref": "pick" }, "source": "user", "do": [ { "set": "unit", "value": null } ] },
    { "on": { "ref": "unit" }, "source": "user", "do": [ { "set": "dilution", "value": null } ] },
    { "on": { "ref": "pick" }, "do": [ { "set": "anyRuns", "value": { "fn": "add", "args": [ { "ref": "anyRuns" }, 1 ] } } ] } ],
  "view": { "kind": "column", "children": [
    { "kind": "select", "testId": "pick", "options": { "lit": [ "a", "b", "c" ] }, "selected": { "ref": "pick" },
      "onChoose": [ { "set": "pick", "value": { "ref": "event" } } ] },
    { "kind": "button", "testId": "load", "label": "load", "onClick": { "run": "load" } } ] } })";

}  // namespace

TEST_CASE("interpreter relations: a user watch cascades on the user's edit and not on a server write",
          "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(kWatch);
    CHECK(readJson(*screen, R"({"ref": "anyRuns"})") == "0");

    SECTION("a server write runs only the `any` watch") {
        h.backend.click(h.byTestId("Button", "load"));
        h.settle();
        h.reply(h.dispatcher.last("Lims_Save"), R"("b")");
        CHECK(readJson(*screen, R"({"ref": "pick"})") == R"("b")");
        CHECK(readJson(*screen, R"({"ref": "unit"})") == R"("mg")");
        CHECK(readJson(*screen, R"({"ref": "dilution"})") == "2");
        CHECK(readJson(*screen, R"({"ref": "anyRuns"})") == "1");
    }
    SECTION("the user's choice cascades through both user watches") {
        h.backend.choose(h.byTestId("Select", "pick"), ui::Key{std::string{"c"}});
        h.settle();
        CHECK(readJson(*screen, R"({"ref": "pick"})") == R"("c")");
        CHECK(readJson(*screen, R"({"ref": "unit"})") == "null");
        CHECK(readJson(*screen, R"({"ref": "dilution"})") == "null");
        CHECK(readJson(*screen, R"({"ref": "anyRuns"})") == "1");
    }
}

TEST_CASE("interpreter relations: a watch cycle is refused at load", "[ui][interpreter]") {
    auto refused = ui::loadDocumentText(R"({
      "vocab": "ui/1", "id": "cycle", "state": { "a": { "init": 0 }, "b": { "init": 0 } },
      "watch": [ { "on": { "ref": "a" }, "do": [ { "set": "b", "value": 1 } ] },
                 { "on": { "ref": "b" }, "do": [ { "set": "a", "value": 1 } ] } ],
      "view": { "kind": "spacer" } })");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().reason.contains("cycle"));
}

namespace {

constexpr char const* kDialog = R"({
  "vocab": "ui/1", "id": "dialog",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "limit": { "init": 5 } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
    { "kind": "text", "testId": "ready", "text": { "fn": "format", "args": [ "{0}", { "ref": "dlg.ready" } ] } },
    { "kind": "text", "testId": "submitted", "text": { "fn": "format", "args": [ "{0}", { "ref": "dlg.submitted" } ] } },
    { "kind": "dialog", "id": "dlg", "title": "Capture", "showErrors": "POLICY",
      "scope": { "mutations": { "save": { "model": "sample", "action": "Lims_Save", "body": { "obj": { "dilution": { "ref": "dilution.value" } } } } },
                 "checks": [ { "id": "range", "assert": { "fn": "le", "args": [ { "ref": "dilution.value" }, { "ref": "limit" } ] },
                               "message": "above the limit", "targets": [ "dilution" ], "blocking": true } ] },
      "children": [
        { "kind": "slider", "id": "dilution", "testId": "dilution", "required": true, "min": 0, "max": 10 },
        { "kind": "text", "testId": "valid", "text": { "fn": "format", "args": [ "{0}", { "ref": "dilution.valid" } ] } },
        { "kind": "textInput", "id": "note", "testId": "note", "required": true },
        { "kind": "button", "testId": "save", "label": "save", "onClick": { "run": "save" } } ] } ] } })";

std::string dialog(std::string const& policy) {
    std::string text = kDialog;
    text.replace(text.find("POLICY"), 6, policy);
    return text;
}

}  // namespace

TEST_CASE("interpreter relations: checks target elements and decide a dialog's ready", "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(dialog("always"));
    CHECK(h.text("ready") == "false");
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    int const slider = h.byTestId("Slider", "dilution");
    CHECK(h.backend.prop(slider, "errors") == "[Required]");
    h.backend.slide(slider, 7);
    h.settle();
    CHECK(h.backend.prop(slider, "errors") == "[above the limit]");
    CHECK(h.text("valid") == "false");
    h.backend.slide(slider, 3);
    h.settle();
    CHECK(h.backend.prop(slider, "errors") == "[]");
    CHECK(h.text("valid") == "true");
    CHECK(h.text("ready") == "false");
    h.backend.edit(h.byTestId("TextInput", "note"), "ok");
    h.settle();
    CHECK(h.text("ready") == "true");
    h.backend.click(h.byTestId("Button", "save"));
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_Save") == 1);
    CHECK(h.dispatcher.calls.at(0).body == R"({"dilution":3})");
}

TEST_CASE("interpreter relations: a run from a dialog that is not ready is refused, and marks it submitted",
          "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(dialog("submit"));
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    int const note = h.byTestId("TextInput", "note");
    CHECK(h.backend.prop(note, "errors") == "[]");
    h.backend.click(h.byTestId("Button", "save"));
    h.settle();
    CHECK(h.dispatcher.calls.empty());
    CHECK(h.text("submitted") == "true");
    CHECK(h.backend.prop(note, "errors") == "[Required]");
}

namespace {

// A dialog whose inputs sit in scopes nested in its content: a switch case inside a container that can be hidden, a
// case holding a blocking check, a case holding a forEach row, and a nested dialog with an input of its own.
constexpr char const* kNestedReady = R"({
  "vocab": "ui/1", "id": "nested.ready",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "step": { "init": "a" }, "hideBox": { "init": false }, "okay": { "init": false } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
    { "kind": "button", "testId": "toA", "label": "a", "onClick": { "set": "step", "value": "a" } },
    { "kind": "button", "testId": "toB", "label": "b", "onClick": { "set": "step", "value": "b" } },
    { "kind": "button", "testId": "toC", "label": "c", "onClick": { "set": "step", "value": "c" } },
    { "kind": "button", "testId": "toD", "label": "d", "onClick": { "set": "step", "value": "d" } },
    { "kind": "button", "testId": "hide", "label": "hide", "onClick": { "set": "hideBox", "value": true } },
    { "kind": "button", "testId": "okay", "label": "okay", "onClick": { "set": "okay", "value": true } },
    { "kind": "text", "testId": "ready", "text": { "fn": "format", "args": [ "{0}", { "ref": "dlg.ready" } ] } },
    { "kind": "dialog", "id": "dlg", "title": "Capture",
      "scope": { "mutations": { "save": { "model": "sample", "action": "Lims_Save" } } },
      "children": [
        { "kind": "column", "visible": { "fn": "not", "args": [ { "ref": "hideBox" } ] }, "children": [
          { "kind": "switch", "on": { "ref": "step" }, "cases": [
            { "when": "a", "children": [ { "kind": "textInput", "id": "name", "testId": "name", "required": true } ] },
            { "when": "b", "children": [ { "kind": "text", "text": "nothing to fill" } ] },
            { "when": "c", "scope": { "checks": [
                { "id": "gate", "assert": { "ref": "okay" }, "message": "not okay", "blocking": true } ] },
              "children": [ { "kind": "text", "text": "gated" } ] },
            { "when": "d", "children": [
              { "kind": "forEach", "rows": { "lit": [ 1 ] }, "children": [
                { "kind": "textInput", "id": "cell", "testId": "cell", "required": true } ] } ] } ] } ] },
        { "kind": "button", "testId": "openInner", "label": "more", "onClick": { "open": "inner" } },
        { "kind": "text", "testId": "innerReady", "text": { "fn": "format", "args": [ "{0}", { "ref": "inner.ready" } ] } },
        { "kind": "dialog", "id": "inner", "title": "More",
          "children": [ { "kind": "textInput", "id": "extra", "testId": "extra", "required": true } ] },
        { "kind": "button", "testId": "save", "label": "save", "onClick": { "run": "save" } } ] } ] } })";

void press(Harness& h, std::string const& testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

}  // namespace

// Mutation: walk only the dialog's own scope (an empty input in a case, a row or a case's blocking check leaves it
// ready), walk into a nested dialog (its empty input makes the outer one unready), ignore a hidden container (the
// hidden case still blocks), or skip the walk again when a case is swapped (`ready` keeps the case that went).
TEST_CASE("interpreter relations: a dialog's ready counts the scopes nested in its content", "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(kNestedReady);
    press(h, "open");

    SECTION("an empty required input in a switch case keeps it unready, and a run from it is refused") {
        CHECK(h.text("ready") == "false");
        press(h, "save");
        CHECK(h.dispatcher.calls.empty());
        h.backend.edit(h.byTestId("TextInput", "name"), "Ann");
        h.settle();
        CHECK(h.text("ready") == "true");
        press(h, "save");
        CHECK(h.dispatcher.count("Lims_Save") == 1);
    }
    SECTION("the case that is shown decides, as the switch changes") {
        press(h, "toB");
        CHECK(h.text("ready") == "true");
        press(h, "toA");
        CHECK(h.text("ready") == "false");
    }
    SECTION("a hidden container hides the case inside it") {
        press(h, "hide");
        CHECK(h.text("ready") == "true");
        press(h, "save");
        CHECK(h.dispatcher.count("Lims_Save") == 1);
    }
    SECTION("a blocking check declared in a case counts") {
        press(h, "toC");
        CHECK(h.text("ready") == "false");
        press(h, "okay");
        CHECK(h.text("ready") == "true");
    }
    SECTION("an empty required input in a forEach row inside a case counts") {
        press(h, "toD");
        CHECK(h.text("ready") == "false");
        press(h, "save");
        CHECK(h.dispatcher.calls.empty());
        h.backend.edit(h.byTestId("TextInput", "cell"), "x");
        h.settle();
        CHECK(h.text("ready") == "true");
    }
    SECTION("a nested dialog is its own boundary: its empty input leaves the outer one ready") {
        press(h, "toB");
        press(h, "openInner");
        REQUIRE(h.backend.find("TextInput", "testId", "extra").has_value());  // its scope is mounted
        CHECK(h.text("innerReady") == "false");
        CHECK(h.text("ready") == "true");
    }
    CHECK(h.diagnostics.empty());
}

// Mutation: read only an element's own `visible` (the input in the hidden column keeps the dialog unready).
TEST_CASE("interpreter relations: a hidden container in a dialog's own scope hides the inputs inside it",
          "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "hidden.box", "state": { "show": { "init": false } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
        { "kind": "button", "testId": "show", "label": "show", "onClick": { "set": "show", "value": true } },
        { "kind": "text", "testId": "ready", "text": { "fn": "format", "args": [ "{0}", { "ref": "dlg.ready" } ] } },
        { "kind": "dialog", "id": "dlg", "children": [
          { "kind": "column", "visible": { "ref": "show" }, "children": [
            { "kind": "row", "children": [ { "kind": "textInput", "id": "name", "required": true } ] } ] } ] } ] } })");
    press(h, "open");
    CHECK(h.text("ready") == "true");
    press(h, "show");
    CHECK(h.text("ready") == "false");
    CHECK(h.diagnostics.empty());
}

namespace {

// A dialog holding a custom component whose fallback holds a required input, once inside a container of the case
// that can be hidden and once nested in a second component; and a dialog of the component's own, which is its own
// boundary.
constexpr char const* kComponentReady = R"({
  "vocab": "ui/1", "id": "component.ready",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "hideBox": { "init": false }, "which": { "init": "plain" } },
  "components": {
    "Entry": { "host": "Entry", "version": 1, "props": { "label": "string" },
               "fallback": { "kind": "column", "children": [
                 { "kind": "textInput", "id": "name", "testId": "name", "required": true },
                 { "kind": "switch", "on": { "lit": "only" }, "cases": [
                   { "when": "only", "scope": { "state": { "count": { "init": 0 } } }, "children": [
                     { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "ref": "count" } ] } },
                     { "kind": "button", "testId": "bump", "label": "bump", "onClick": [ { "set": "count", "value": 5 } ] } ] } ] } ] } },
    "Outer": { "host": "Outer", "version": 1,
               "fallback": { "kind": "column", "children": [ { "kind": "custom", "name": "Entry" } ] } },
    "Boxed": { "host": "Boxed", "version": 1,
               "fallback": { "kind": "column", "children": [
                 { "kind": "button", "testId": "openOwn", "label": "own", "onClick": { "open": "own" } },
                 { "kind": "dialog", "id": "own", "children": [
                   { "kind": "textInput", "id": "extra", "testId": "extra", "required": true } ] } ] } } },
  "view": { "kind": "column", "children": [
    { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
    { "kind": "button", "testId": "hide", "label": "hide", "onClick": { "set": "hideBox", "value": true } },
    { "kind": "button", "testId": "toNested", "label": "nested", "onClick": { "set": "which", "value": "nested" } },
    { "kind": "button", "testId": "toBoxed", "label": "boxed", "onClick": { "set": "which", "value": "boxed" } },
    { "kind": "text", "testId": "ready", "text": { "fn": "format", "args": [ "{0}", { "ref": "dlg.ready" } ] } },
    { "kind": "dialog", "id": "dlg", "title": "Capture",
      "scope": { "mutations": { "save": { "model": "sample", "action": "Lims_Save" } } },
      "children": [
        { "kind": "column", "children": [
          { "kind": "switch", "on": { "ref": "which" }, "cases": [
            { "when": "plain", "children": [
              { "kind": "column", "visible": { "fn": "not", "args": [ { "ref": "hideBox" } ] }, "children": [
                { "kind": "custom", "name": "Entry", "props": { "label": "Name" } } ] } ] },
            { "when": "nested", "children": [ { "kind": "custom", "name": "Outer" } ] },
            { "when": "boxed", "children": [ { "kind": "custom", "name": "Boxed" } ] } ] } ] },
        { "kind": "button", "testId": "save", "label": "save", "onClick": { "run": "save" } },
        { "kind": "button", "testId": "reset", "label": "reset", "onClick": [ { "reset": "dlg" } ] } ] } ] } })";

}  // namespace

// Mutation: leave a component fallback's scope out of its use site's nested scopes (the empty input in the fallback
// leaves the dialog ready and a run from it is sent), or count it while the container around the `custom` node is
// hidden.
TEST_CASE("interpreter relations: a dialog's ready counts the inputs in a custom component's fallback",
          "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(kComponentReady);
    INFO((h.diagnostics.empty() ? std::string{} : h.diagnostics.front().message()));
    REQUIRE(screen);
    press(h, "open");

    SECTION("an empty required input in the fallback keeps it unready, and a run from it is refused") {
        CHECK(h.text("ready") == "false");
        press(h, "save");
        CHECK(h.dispatcher.calls.empty());
        h.backend.edit(h.byTestId("TextInput", "name"), "Ann");
        h.settle();
        CHECK(h.text("ready") == "true");
        press(h, "save");
        CHECK(h.dispatcher.count("Lims_Save") == 1);
    }
    SECTION("a hidden container around the custom node hides the fallback's inputs") {
        press(h, "hide");
        CHECK(h.text("ready") == "true");
        press(h, "save");
        CHECK(h.dispatcher.count("Lims_Save") == 1);
    }
    SECTION("a component nested in a component's fallback counts") {
        press(h, "toNested");
        CHECK(h.text("ready") == "false");
        h.backend.edit(h.byTestId("TextInput", "name"), "Ann");
        h.settle();
        CHECK(h.text("ready") == "true");
    }
    SECTION("a dialog of the component's own is its own boundary") {
        press(h, "toBoxed");
        CHECK(h.text("ready") == "true");
        press(h, "openOwn");
        REQUIRE(h.backend.find("TextInput", "testId", "extra").has_value());
        CHECK(h.text("ready") == "true");
    }
    SECTION("reset of the dialog reaches the fallback's inputs and state") {
        h.backend.edit(h.byTestId("TextInput", "name"), "Ann");
        press(h, "bump");
        CHECK(h.text("count") == "5");
        press(h, "reset");
        CHECK(h.backend.prop(h.byTestId("TextInput", "name"), "text").empty());
        CHECK(h.text("count") == "0");
        CHECK(h.text("ready") == "false");
    }
    CHECK(h.diagnostics.empty());
}

TEST_CASE("interpreter relations: showErrors `touched` shows an element's errors once it is committed",
          "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(dialog("touched"));
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    int const note = h.byTestId("TextInput", "note");
    CHECK(h.backend.prop(note, "errors") == "[]");
    h.backend.edit(note, "x");
    h.settle();
    h.backend.edit(note, "");
    h.settle();
    CHECK(h.backend.prop(note, "errors") == "[]");
    h.backend.commit(note);
    h.settle();
    CHECK(h.backend.prop(note, "errors") == "[Required]");
    CHECK(readJson(*screen, R"({"ref": "dlg.open"})") == "true");
}

TEST_CASE("interpreter relations: closing a dialog releases its scope; reopening starts afresh", "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(dialog("always"));
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    h.backend.edit(h.byTestId("TextInput", "note"), "kept?");
    h.settle();
    h.backend.dismiss(h.backend.all("Dialog").front());
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "dlg.open"})") == "false");
    CHECK(h.text("ready") == "false");
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    CHECK(h.backend.prop(h.byTestId("TextInput", "note"), "text").empty());
}

namespace {

constexpr char const* kOptions = R"({
  "vocab": "ui/1", "id": "options",
  "models": { "catalog": { "type": "Lims_CatalogModel" } },
  "queries": { "analyses": { "model": "catalog", "action": "Lims_CatalogAnalyses",
                             "body": { "obj": { "matrix": { "ref": "matrix.selected" } } } } },
  "let": { "total": { "fn": "sum", "args": [ { "map": { "query": "analyses" }, "as": "a", "to": { "ref": "a.cost" } } ] } },
  "view": { "kind": "column", "children": [
    { "kind": "select", "id": "matrix", "testId": "matrix", "options": { "lit": [ "water", "soil" ] } },
    { "kind": "select", "id": "analysis", "testId": "analysis", "options": { "query": "analyses" }, "onStale": "STALE" },
    { "kind": "text", "testId": "chosen", "text": { "fn": "format", "args": [ "{0}", { "fn": "coalesce", "args": [ { "ref": "analysis.selectedOption.label" }, "none" ] } ] } },
    { "kind": "text", "testId": "total", "text": { "fn": "format", "args": [ "{0}", { "ref": "total" } ] } } ] } })";

std::string options(std::string const& onStale) {
    std::string text = kOptions;
    text.replace(text.find("STALE"), 5, onStale);
    return text;
}

}  // namespace

TEST_CASE("interpreter relations: options that depend on another element, with onStale", "[ui][interpreter]") {
    for (std::string const policy : {"clear", "keep"}) {
        Harness h;
        auto screen = h.mount(options(policy));
        REQUIRE(h.dispatcher.calls.size() == 1);
        CHECK(h.dispatcher.calls.at(0).body == R"({"matrix":null})");
        h.reply(0, R"([{"id":"ph","label":"pH","cost":2},{"id":"pb","label":"Lead","cost":5}])");
        CHECK(h.text("total") == "7");
        int const analysis = h.byTestId("Select", "analysis");
        h.backend.choose(analysis, ui::Key{std::string{"pb"}});
        h.settle();
        CHECK(h.text("chosen") == "Lead");
        h.backend.choose(h.byTestId("Select", "matrix"), ui::Key{std::string{"soil"}});
        h.settle();
        REQUIRE(h.dispatcher.calls.size() == 2);
        CHECK(h.dispatcher.calls.at(1).body == R"({"matrix":"soil"})");
        h.reply(1, R"([{"id":"ph","label":"pH","cost":3}])");
        CHECK(h.text("total") == "3");
        if (policy == "clear") {
            CHECK(readJson(*screen, R"({"ref": "analysis.selected"})") == "null");
        } else {
            CHECK(readJson(*screen, R"({"ref": "analysis.selected"})") == R"("pb")");
        }
        CHECK(h.text("chosen") == "none");
    }
}

TEST_CASE("interpreter relations: element values read the input's draft, state and decorations", "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(R"({
      "vocab": "ui/1", "id": "values",
      "state": { "name": { "init": "ann" }, "shown": { "init": true } },
      "view": { "kind": "column", "children": [
        { "kind": "textInput", "id": "who", "testId": "who", "value": { "ref": "name" }, "mode": "password",
          "visible": { "ref": "shown" }, "commitOn": "enter",
          "onChange": [ { "set": "name", "value": { "ref": "event" } } ] },
        { "kind": "textInput", "id": "note", "testId": "note", "mode": "multiline", "commitOn": "blur",
          "errors": { "lit": [ "server says no" ] } },
        { "kind": "select", "id": "pick", "testId": "pick", "style": "radio", "options": { "lit": [ { "key": 1, "label": "one" } ] } },
        { "kind": "button", "testId": "set", "label": "set", "onClick": [ { "set": "note", "value": "typed" }, { "set": "shown", "value": false } ] },
        { "kind": "button", "testId": "reset", "label": "reset", "onClick": [ { "reset": "name" } ] } ] } })");
    int const who = h.byTestId("TextInput", "who");
    CHECK(h.backend.prop(who, "mode") == "Password");
    CHECK(h.backend.prop(h.byTestId("TextInput", "note"), "mode") == "Multiline");
    CHECK(h.backend.prop(h.byTestId("Select", "pick"), "style") == "Radio");
    h.backend.edit(who, "bob");
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "who.draft"})") == R"("bob")");
    CHECK(readJson(*screen, R"({"ref": "who.dirty"})") == "true");
    CHECK(readJson(*screen, R"({"ref": "who.value"})") == R"("ann")");
    CHECK(readJson(*screen, R"({"ref": "who.focused"})") == "false");
    h.backend.submit(who, "bob");
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "who.value"})") == R"("bob")");
    CHECK(readJson(*screen, R"({"ref": "who.dirty"})") == "false");
    CHECK(readJson(*screen, R"({"ref": "who.touched"})") == "true");
    CHECK(readJson(*screen, R"({"ref": "who.visible"})") == "true");
    CHECK(readJson(*screen, R"({"ref": "note.errors"})") == R"(["server says no"])");
    CHECK(readJson(*screen, R"({"ref": "note.valid"})") == "false");
    h.backend.click(h.byTestId("Button", "set"));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "note.value"})") == R"("typed")");
    CHECK(h.backend.prop(h.byTestId("TextInput", "note"), "text") == "typed");
    CHECK(readJson(*screen, R"({"ref": "who.visible"})") == "false");
    h.backend.commit(h.byTestId("TextInput", "note"));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "note.touched"})") == "true");
    h.backend.click(h.byTestId("Button", "reset"));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "name"})") == R"("ann")");
}

TEST_CASE("interpreter relations: reset of a dialog restores its content and clears submitted", "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(R"({
      "vocab": "ui/1", "id": "resetdlg",
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
        { "kind": "button", "testId": "close", "label": "close", "onClick": { "close": "dlg" } },
        { "kind": "dialog", "id": "dlg",
          "scope": { "state": { "count": { "init": 0 } } },
          "default": [ { "set": "count", "value": 1 } ],
          "cancel": [ { "reset": "dlg" } ],
          "children": [
            { "kind": "checkbox", "id": "c", "testId": "c", "checked": true },
            { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "ref": "count" } ] } },
            { "kind": "textInput", "id": "t", "testId": "t" },
            { "kind": "button", "testId": "reset", "label": "reset", "onClick": [ { "reset": "dlg" } ] } ] } ] } })");
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    int const input = h.byTestId("TextInput", "t");
    h.backend.edit(input, "x");
    h.backend.press(input, "Enter");
    h.settle();
    CHECK(h.text("count") == "1");
    h.backend.click(h.byTestId("Button", "reset"));
    h.settle();
    CHECK(h.text("count") == "0");
    CHECK(h.backend.prop(h.byTestId("TextInput", "t"), "text").empty());
    CHECK(readJson(*screen, R"({"ref": "dlg.submitted"})") == "false");
    h.backend.press(input, "Esc");
    h.backend.click(h.byTestId("Button", "close"));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "dlg.open"})") == "false");
    CHECK(readJson(*screen, R"({"ref": "dlg.ready"})") == "false");
}

// Mutation: bind a dialog's `cancel` under any chord but the grammar's `Esc` (count stays 1).
TEST_CASE("interpreter relations: Esc, as a document spells it, runs a dialog's cancel", "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(R"({
      "vocab": "ui/1", "id": "canceldlg",
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg",
          "scope": { "state": { "count": { "init": 1 } } },
          "cancel": [ { "set": "count", "value": 2 } ],
          "children": [
            { "kind": "textInput", "id": "t", "testId": "t" },
            { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "ref": "count" } ] } } ] } ] } })");
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    CHECK(h.text("count") == "1");
    CHECK(h.backend.press(h.byTestId("TextInput", "t"), "Esc"));
    h.settle();
    CHECK(h.text("count") == "2");
}

namespace {

constexpr char const* kConditions = R"({
  "vocab": "ui/1", "id": "receipt",
  "state": {"intact": {"init": false}, "sealed": {"init": true}, "labelled": {"init": false},
            "ambient": {"init": false}},
  "view": {"kind": "column", "children": [
    {"kind": "button", "testId": "open", "label": "open", "onClick": {"open": "dlg"}},
    {"kind": "text", "testId": "ready", "text": {"fn": "format", "args": ["{0}", {"ref": "dlg.ready"}]}},
    {"kind": "dialog", "id": "dlg", "title": "Receive",
     "scope": {"checks": [{"id": "mandatory",
                           "assert": {"fn": "and", "args": [{"ref": "intact"}, {"ref": "sealed"}, {"ref": "labelled"}]},
                           "message": "Container, seal and label must be checked.", "targets": ["conditions"]}]},
     "children": [
       {"kind": "group", "id": "conditions", "testId": "conditions", "label": "Condition on receipt",
        "required": true, "gap": 1, "description": "Container, seal and label must be checked to receive the sample.",
        "children": [{"kind": "grid", "columns": 2, "gap": 1, "children": [
          {"kind": "checkbox", "id": "intactBox", "testId": "intact", "label": "Container intact",
           "checked": {"ref": "intact"}, "onToggle": [{"set": "intact", "value": {"ref": "event"}}]},
          {"kind": "checkbox", "label": "Seal unbroken", "checked": {"ref": "sealed"}},
          {"kind": "checkbox", "label": "Label legible", "checked": {"ref": "labelled"}},
          {"kind": "checkbox", "label": "Ambient", "checked": {"ref": "ambient"}}]}]},
       {"kind": "text", "testId": "valid", "text": {"fn": "format", "args": ["{0}", {"ref": "conditions.valid"}]}},
       {"kind": "button", "testId": "label", "label": "label", "onClick": [{"set": "labelled", "value": true}]}]}]}})";

}  // namespace

// Mutation: leave `touchedWithin` out of `shownErrors` (the message stays hidden after the toggle).
TEST_CASE("interpreter relations: a check targets a group, shows once a box inside is touched, and decides ready",
          "[ui][interpreter]") {
    Harness h;
    auto const screen = h.mount(kConditions);
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    CHECK(h.text("ready") == "false");
    CHECK(h.text("valid") == "false");
    int const group = h.byTestId("Column", "conditions");
    std::vector<int> const lines = h.backend.children(group);
    REQUIRE_FALSE(lines.empty());
    int const messages = lines.back();
    CHECK(h.backend.prop(messages, "visible") == "false");
    h.backend.toggle(h.byTestId("Checkbox", "intact"));
    h.settle();
    CHECK(h.backend.prop(messages, "visible") != "false");
    CHECK(h.backend.prop(messages, "text") == "Container, seal and label must be checked.");
    CHECK(h.backend.prop(messages, "role") == "Error");
    h.backend.click(h.byTestId("Button", "label"));
    h.settle();
    CHECK(h.text("ready") == "true");
    CHECK(h.backend.prop(messages, "visible") == "false");
    // The column is the group: named by its legend, announced as a group, its first child the legend with the mark.
    CHECK(h.backend.prop(group, "a11yRole") == "group");
    CHECK(h.backend.prop(group, "a11yName") == "Condition on receipt");
    CHECK(h.backend.prop(lines.front(), "required") == "true");
    CHECK(h.backend.prop(lines.front(), "text") == "Condition on receipt");
    // The legend is drawn in the label role, the caption of a field.
    CHECK(h.backend.prop(lines.front(), "role") == "Label");
}

TEST_CASE("interpreter relations: the context is a string or an integer, and a document uses it as either",
          "[ui][interpreter]") {
    // The switcher's option values are strings or integers, so the context loads where either kind is taken, and
    // reads at run time as the kind the option has.
    std::string const doc = R"({
      "vocab": "ui/1", "id": "scoped",
      "state": { "n": { "type": "int?", "init": { "env": "context" } },
                 "s": { "type": "string?", "init": { "env": "context" } },
                 "k": { "type": "key?", "init": { "env": "context" } } },
      "view": { "kind": "column", "children": [
        { "kind": "text", "testId": "next",
          "text": { "fn": "format", "args": [ "{0}", { "fn": "add", "args": [ { "env": "context" }, 1 ] } ] } },
        { "kind": "text", "testId": "named",
          "text": { "fn": "concat", "args": [ "scope ", { "env": "context" } ] } } ] } })";
    {
        Harness h;
        h.session.setContext(ui::Value{std::int64_t{7}});
        auto const screen = h.mount(doc);
        CHECK(readJson(*screen, R"({"env": "context"})") == "7");
        CHECK(readJson(*screen, R"({"ref": "n"})") == "7");
        CHECK(readJson(*screen, R"({"ref": "k"})") == "7");
        CHECK(h.text("next") == "8");
    }
    {
        Harness h;
        h.session.setContext(ui::Value{"north"});
        auto const screen = h.mount(doc);
        CHECK(readJson(*screen, R"({"env": "context"})") == R"("north")");
        CHECK(readJson(*screen, R"({"ref": "s"})") == R"("north")");
        CHECK(h.text("named") == "scope north");
    }
}

TEST_CASE("interpreter relations: a select hands back the value of the option picked, whatever its kind",
          "[ui][interpreter]") {
    // Option values of every kind a key can be made of. The pick reaches `selected`, the `event` of `onChoose`, a
    // state typed for the kind, and `selectedOption`, all as the option's own value.
    struct Case {
        std::string type;
        std::string first;
        std::string second;
    };
    std::vector<Case> const cases = {
        {.type = "bool", .first = "true", .second = "false"},
        {.type = "decimal", .first = R"({"num": 3, "den": 2, "dp": 1})", .second = R"({"num": 5, "den": 2, "dp": 1})"},
        {.type = "int", .first = "1", .second = "2"},
        {.type = "string", .first = R"("y")", .second = R"("n")"},
    };
    for (Case const& item : cases) {
        CAPTURE(item.type);
        Harness h;
        auto screen = h.mount(R"({
          "vocab": "ui/1", "id": "kinds",
          "state": { "picked": { "init": null }, "typed": { "type": ")" +
                              item.type + R"(?", "init": null } },
          "view": { "kind": "column", "children": [
            { "kind": "select", "id": "pick", "testId": "pick",
              "options": { "lit": [ { "value": )" +
                              item.first + R"(, "label": "First" },
                                    { "value": )" +
                              item.second + R"(, "label": "Second" } ] },
              "onChoose": [ { "set": "picked", "value": { "ref": "event" } }, { "set": "typed", "value": { "ref": "event" } } ] },
            { "kind": "text", "testId": "chosen",
              "text": { "fn": "coalesce", "args": [ { "ref": "pick.selectedOption.label" }, "none" ] } } ] } })");
        std::string const second = readJson(*screen, R"({"lit": )" + item.second + "}");
        ui::Key key{second};
        if (item.type == "int") {
            key = ui::Key{std::int64_t{2}};
        } else if (item.type == "string") {
            key = ui::Key{std::string{"n"}};
        }
        h.backend.choose(h.byTestId("Select", "pick"), key);
        h.settle();
        CHECK(readJson(*screen, R"({"ref": "pick.selected"})") == second);
        CHECK(readJson(*screen, R"({"ref": "picked"})") == second);
        CHECK(readJson(*screen, R"({"ref": "typed"})") == second);
        CHECK(h.text("chosen") == "Second");
        CHECK(h.diagnostics.empty());
    }
}

// `reset` of a dialog restores its whole content, crossed with where an input or a state sits in it: directly in the
// content, in a `switch` case, in a `forEach` row, and as state a case declares. Every one returns to its opening
// value, not only the content's own scope.
// Mutation: reset only the dialog's own scope -> the input in the case keeps "y".
TEST_CASE("interpreter relations: reset of a dialog reaches the scopes nested in its content", "[ui][interpreter]") {
    Harness h;
    auto screen = h.mount(R"({
      "vocab": "ui/1", "id": "resetcase",
      "state": { "mode": { "init": "a" } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "open", "label": "open", "onClick": { "open": "dlg" } },
        { "kind": "dialog", "id": "dlg", "children": [
          { "kind": "textInput", "id": "outer", "testId": "outer" },
          { "kind": "switch", "on": { "ref": "mode" }, "cases": [
            { "when": "a", "scope": { "state": { "count": { "init": 0 } } }, "children": [
              { "kind": "textInput", "id": "inner", "testId": "inner" },
              { "kind": "text", "testId": "count", "text": { "fn": "format", "args": [ "{0}", { "ref": "count" } ] } },
              { "kind": "button", "testId": "bump", "label": "bump", "onClick": [ { "set": "count", "value": 5 } ] } ] } ] },
          { "kind": "forEach", "rows": { "lit": [ 1 ] }, "children": [
            { "kind": "textInput", "id": "rowInput", "testId": "rowInput" } ] },
          { "kind": "button", "testId": "reset", "label": "reset", "onClick": [ { "reset": "dlg" } ] } ] } ] } })");
    INFO((h.diagnostics.empty() ? std::string{} : h.diagnostics.front().message()));
    REQUIRE(screen);
    h.backend.click(h.byTestId("Button", "open"));
    h.settle();
    h.backend.edit(h.byTestId("TextInput", "outer"), "x");
    h.backend.edit(h.byTestId("TextInput", "inner"), "y");
    h.backend.edit(h.byTestId("TextInput", "rowInput"), "z");
    h.backend.click(h.byTestId("Button", "bump"));
    h.settle();
    CHECK(h.backend.prop(h.byTestId("TextInput", "inner"), "text") == "y");
    CHECK(h.text("count") == "5");
    h.backend.click(h.byTestId("Button", "reset"));
    h.settle();
    CHECK(h.backend.prop(h.byTestId("TextInput", "outer"), "text").empty());
    CHECK(h.backend.prop(h.byTestId("TextInput", "inner"), "text").empty());
    CHECK(h.backend.prop(h.byTestId("TextInput", "rowInput"), "text").empty());
    CHECK(h.text("count") == "0");
}
