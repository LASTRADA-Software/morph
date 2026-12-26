// SPDX-License-Identifier: Apache-2.0

// What an element's state is when more than one place of the document touches it: one element laid out twice, a group
// over everything inside it, a dialog reset with its tables and forms, and commands that reach a row's element.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

void press(Harness& h, std::string_view testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

// A button that sets a state.
std::string setter(std::string_view testId, std::string_view name, std::string_view value) {
    return R"({"kind": "button", "testId": ")" + std::string{testId} + R"(", "label": "b", "onClick": [{"set": ")" +
           std::string{name} + R"(", "value": )" + std::string{value} + "}]}";
}

std::string screen(std::string_view top, std::string_view children) {
    return R"({"vocab": "ui/1", "id": "s", )" + std::string{top} + R"("view": {"kind": "column", "children": [)" +
           std::string{children} + "]}}";
}

}  // namespace

// Mutation: compare a case's element with the default's by id, or by the address of its expressions (every pair of
// layouts has two selections).
TEST_CASE("switch node: a select is one element in both layouts while both offer the same",
          "[ui][interpreter][switch]") {
    struct Pair {
        std::string_view wide;
        std::string_view narrow;
        bool one;
    };
    constexpr std::string_view kList = R"("options": {"list": [{"ref": "first"}, "b"]})";
    auto const pair = GENERATE_COPY(
        Pair{.wide = kList, .narrow = kList, .one = true},
        Pair{.wide = kList, .narrow = R"("options": {"list": [{"ref": "second"}, "b"]})", .one = false},
        Pair{.wide = kList, .narrow = R"("options": {"list": [{"ref": "first"}]})", .one = false},
        Pair{.wide = kList, .narrow = R"("options": {"lit": ["a", "b"]})", .one = false},
        Pair{.wide = R"("options": {"lit": ["a", "b"]})", .narrow = R"("options": {"lit": ["a", "b"]})", .one = true},
        Pair{.wide = R"("options": {"lit": ["a", "b"]})", .narrow = R"("options": {"lit": ["b", "a"]})", .one = false},
        Pair{.wide = R"("options": {"fn": "coalesce", "args": [{"ref": "both"}, {"ref": "other"}]})",
             .narrow = R"("options": {"fn": "coalesce", "args": [{"ref": "both"}, {"ref": "other"}]})",
             .one = true},
        Pair{.wide = R"("options": {"list": [{"obj": {"value": "a"}}, {"obj": {"value": "b"}}]})",
             .narrow = R"("options": {"list": [{"obj": {"value": "a"}}, {"obj": {"value": "b"}}]})",
             .one = true},
        Pair{.wide = R"("options": {"list": [{"obj": {"value": "a"}}, {"obj": {"value": "b"}}]})",
             .narrow = R"("options": {"list": [{"obj": {"value": "a"}}, {"obj": {"value": "b", "label": "B"}}]})",
             .one = false});
    CAPTURE(pair.wide, pair.narrow);
    Harness h;
    auto const mounted = h.mount(screen(
        R"("state": {"narrow": {"init": false}, "first": {"init": "a"}, "second": {"init": "a"},
                     "both": {"init": {"lit": ["b", "a"]}}, "other": {"init": {"lit": ["c"]}}},)",
        setter("flip", "narrow", "true") +
            R"(, {"kind": "switch", "on": {"ref": "narrow"}, "cases": [{"when": true, "children": [
                {"kind": "select", "id": "pick", "testId": "narrowPick", )" +
            std::string{pair.narrow} + R"(}]}], "default": [{"kind": "select", "id": "pick", "testId": "widePick", )" +
            std::string{pair.wide} + "}]}"));
    h.backend.choose(h.byTestId("Select", "widePick"), "b");
    h.settle();
    REQUIRE(readJson(*mounted, R"({"ref": "pick.selected"})") == R"("b")");
    press(h, "flip");
    std::string const shown = h.backend.prop(h.byTestId("Select", "narrowPick"), "selected");
    CHECK((shown != "none" && !shown.empty()) == pair.one);
}

// Mutations: ask the group's own scope alone (a row's input counts as untouched); count an input beside the group.
TEST_CASE("group node: its message shows once anything inside it was touched, in a row and in a case too",
          "[ui][interpreter][elements]") {
    Harness h;
    auto const mounted = h.mount(
        R"({"vocab": "ui/1", "id": "s", "state": {"wide": {"init": true}, "never": {"init": false}},
            "checks": [{"id": "c", "assert": {"ref": "never"}, "message": "m", "targets": ["g"]}],
            "view": {"kind": "column", "children": [
        {"kind": "textInput", "id": "outside", "testId": "outside"},
        {"kind": "group", "id": "g", "label": "G", "children": [
            {"kind": "textInput", "id": "own", "testId": "own"},
            {"kind": "forEach", "rows": {"lit": [{"k": 1}, {"k": 2}]}, "key": {"row": "k"}, "children": [
                {"kind": "textInput", "id": "inRow", "testId": "inRow"}]},
            {"kind": "switch", "on": {"ref": "wide"}, "cases": [{"when": true, "children": [
                {"kind": "textInput", "id": "inCase", "testId": "inCase"}]}]}]}]}})");
    auto const shown = [&] { return readJson(*mounted, R"({"ref": "g.shownErrors"})"); };
    auto const visit = [&](int input) {
        h.backend.edit(input, "x");
        h.backend.commit(input);
        h.settle();
    };
    CHECK(shown() == "[]");
    visit(h.byTestId("TextInput", "outside"));
    CHECK(shown() == "[]");
    std::string const place = GENERATE("own", "inRow", "inCase");
    CAPTURE(place);
    int found = -1;
    for (int const candidate : h.backend.all("TextInput")) {
        if (h.backend.hasProp(candidate, "testId") && h.backend.prop(candidate, "testId") == place) {
            found = candidate;
        }
    }
    REQUIRE(found >= 0);
    visit(found);
    CHECK(shown() == R"(["m"])");
}

// Mutations: reset the inputs of a dialog alone (the table keeps its selection); reset a bound selection too.
TEST_CASE("reset: a dialog's reset clears the selections it owns and leaves the bound ones",
          "[ui][interpreter][commands]") {
    Harness h;
    auto const mounted =
        h.mount(screen(R"("state": {"kept": {"init": {"lit": [1]}}},)",
                       R"({"kind": "button", "testId": "open", "label": "o", "onClick": [{"open": "d"}]},
           {"kind": "dialog", "id": "d", "title": "D", "children": [
            {"kind": "checkbox", "id": "c", "testId": "c", "label": "c"},
            {"kind": "textInput", "id": "t", "testId": "t"},
            {"kind": "table", "id": "own", "testId": "own", "rows": {"lit": [{"id": 1}, {"id": 2}]}, "key": {"row": "id"},
             "selectionMode": "multiple", "columns": [{"id": "id", "label": "Id"}]},
            {"kind": "table", "id": "bound", "testId": "bound", "rows": {"lit": [{"id": 1}, {"id": 2}]},
             "key": {"row": "id"}, "selectionMode": "multiple", "selection": {"ref": "kept"},
             "columns": [{"id": "id", "label": "Id"}]},
            {"kind": "text", "testId": "now", "text": {"fn": "format", "args": ["{0}/{1}/{2}",
                {"ref": "own.selectedCount"}, {"ref": "bound.selectedCount"}, {"ref": "c.checked"}]}},
            {"kind": "button", "testId": "reset", "label": "r", "onClick": [{"reset": "d"}]}]})"));
    press(h, "open");
    h.backend.toggle(h.byTestId("Checkbox", "c"));
    h.backend.edit(h.byTestId("TextInput", "t"), "typed");
    h.backend.selectRows(h.byTestId("Table", "own"), {ui::Key{std::int64_t{2}}});
    h.settle();
    REQUIRE(h.text("now") == "1/1/true");
    press(h, "reset");
    CHECK(h.text("now") == "0/1/false");
    CHECK(h.backend.prop(h.byTestId("TextInput", "t"), "text").empty());
}

// Mutation: clear a select whose options are not a list yet (a query that failed takes the user's choice away).
TEST_CASE("select node: a choice goes only when a list no longer offers it", "[ui][interpreter][inputs]") {
    Harness h;
    auto const mounted = h.mount(screen(
        R"("state": {"offered": {"type": "any", "init": {"lit": ["a", "b"]}}},)",
        setter("less", "offered", R"({"lit": ["a"]})") + "," + setter("nothing", "offered", "null") + "," +
            setter("other", "offered", R"({"lit": ["c"]})") + "," + setter("back", "offered", R"({"lit": ["b"]})") +
            R"(, {"kind": "select", "id": "s", "testId": "s", "options": {"ref": "offered"}, "onStale": "clear"})"));
    auto const selected = [&] { return readJson(*mounted, R"({"ref": "s.selected"})"); };
    press(h, "less");
    CHECK(selected() == "null");
    press(h, "back");
    h.backend.choose(h.byTestId("Select", "s"), "b");
    h.settle();
    REQUIRE(selected() == R"("b")");
    press(h, "nothing");
    CHECK(selected() == R"("b")");
    press(h, "other");
    CHECK(selected() == "null");
}

// Mutations: send an exclusive mutation's calls at once (the second is refused); go on after one that failed.
TEST_CASE("run: a call per element goes one after another when the mutation is exclusive, else at once",
          "[ui][interpreter][commands]") {
    bool const exclusive = GENERATE(true, false);
    bool const fails = GENERATE(false, true);
    CAPTURE(exclusive, fails);
    Harness h;
    auto const mounted = h.mount(screen(
        R"("models": {"m": {"type": "Lims_SampleModel"}},
           "mutations": {"save": {"model": "m", "action": "Lims_RegisterSample", "concurrency": ")" +
            std::string{exclusive ? "exclusive" : "parallel"} + R"("}},)",
        R"({"kind": "button", "testId": "all", "label": "a", "onClick": [
            {"run": "save", "each": {"lit": [1, 2]}, "as": "one", "body": {"obj": {"n": {"ref": "one"}}}}]})"));
    press(h, "all");
    CHECK(h.dispatcher.calls.size() == (exclusive ? 1U : 2U));
    if (fails) {
        h.dispatcher.fail(0);
        h.settle();
    } else {
        h.reply(0, "{}");
    }
    if (exclusive && fails) {
        CHECK(h.dispatcher.calls.size() == 1);
        return;
    }
    REQUIRE(h.dispatcher.calls.size() == 2);
    CHECK(h.dispatcher.calls.at(0).body == R"({"n":1})");
    CHECK(h.dispatcher.calls.at(1).body == R"({"n":2})");
    h.reply(1, "{}");
    CHECK(readJson(*mounted, R"({"pending": "save"})") == "false");
}

// Mutation: look for a command's element in the scope it is written in alone (a row's dialog opens nothing).
TEST_CASE("open and close: a button above a list reaches no row's dialog, one in the row its own",
          "[ui][interpreter][commands]") {
    Harness h;
    auto const mounted = h.mount(screen("", R"(
        {"kind": "forEach", "rows": {"lit": [{"k": 1}, {"k": 2}]}, "key": {"row": "k"}, "children": [
            {"kind": "row", "children": [
              {"kind": "button", "testId": "open", "label": "o", "onClick": [{"open": "d"}]},
              {"kind": "dialog", "id": "d", "title": "D", "children": [
                {"kind": "textInput", "id": "name"},
                {"kind": "button", "testId": "close", "label": "c", "onClick": [{"close": "self"}]}]}]}]})"));
    auto const openCount = [&] {
        std::size_t open = 0;
        for (int const dialog : h.backend.all("Dialog")) {
            open += h.backend.prop(dialog, "open") == "true" ? 1U : 0U;
        }
        return open;
    };
    CHECK(openCount() == 0);
    press(h, "open");
    CHECK(openCount() == 1);
    press(h, "close");
    CHECK(openCount() == 0);
}
