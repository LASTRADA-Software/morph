// SPDX-License-Identifier: Apache-2.0

// What a document reads from its elements by name: one document, each element asked for the properties it has.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/ui/document.hpp>
#include <morph/ui/mount.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;

namespace {

constexpr std::string_view kElementsDocument = R"({
  "vocab": "ui/1", "id": "elements",
  "state": { "items": { "init": { "lit": [ { "id": 1, "n": "a" }, { "id": 2, "n": "b" } ] } },
             "isOpen": { "init": false }, "pick": { "init": "two" } },
  "view": { "kind": "column", "children": [
    { "kind": "table", "id": "grid", "testId": "grid", "rows": { "ref": "items" }, "key": { "row": "id" }, "selectionMode": "multiple",
      "columns": [ { "id": "n", "label": "N", "sortable": true } ] },
    { "kind": "tabs", "id": "pages", "tabs": [
      { "id": "one", "label": "One", "children": [ { "kind": "text", "text": "1" } ] },
      { "id": "two", "label": "Two", "children": [ { "kind": "text", "text": "2" } ] } ] },
    { "kind": "tabs", "id": "bound", "selected": { "ref": "pick" }, "tabs": [
      { "id": "one", "label": "One", "children": [ { "kind": "text", "text": "1" } ] },
      { "id": "two", "label": "Two", "children": [ { "kind": "text", "text": "2" } ] } ] },
    { "kind": "dialog", "id": "dlg", "open": { "ref": "isOpen" }, "title": "T", "children": [ { "kind": "text", "text": "x" } ] },
    { "kind": "dialog", "id": "dlg0", "title": "T", "children": [ { "kind": "text", "text": "x" } ] },
    { "kind": "drawer", "id": "dr", "side": "start", "children": [ { "kind": "spacer" } ] },
    { "kind": "textInput", "id": "name", "value": "abc", "visible": false, "enabled": { "ref": "isOpen" } },
    { "kind": "checkbox", "id": "chk", "label": "C", "checked": true },
    { "kind": "button", "testId": "go", "label": "go",
      "onClick": [ { "set": "isOpen", "value": true }, { "set": "pick", "value": "one" } ] } ] } })";

}  // namespace

TEST_CASE("cov elements: each element answers for the properties it has", "[ui][interpreter][cov][r2]") {
    ui::testing::Harness h;
    auto const screen = h.mount(kElementsDocument);
    auto const read = [&screen](std::string_view ref) {
        return ui::testing::readJson(*screen, R"({"ref": ")" + std::string{ref} + "\"}");
    };
    SECTION("before anything happens") {
        for (auto const& [ref, expected] : std::vector<std::pair<std::string_view, std::string_view>>{
                 {"grid.selection", "[]"},
                 {"grid.selectedCount", "0"},
                 {"grid.selectedCountKind", R"("exact")"},
                 {"grid.selectionSet", R"({"keys":[]})"},
                 {"grid.activeKey", "null"},
                 {"grid.sort", "[]"},
                 {"grid.viewCount", "2"},
                 {"grid.sourceCount", "2"},
                 {"grid.pending", "false"},
                 {"grid.error", "null"},
                 {"grid.modifiedCount", "0"},
                 {"grid.busyCount", "0"},
                 {"pages.selected", R"("one")"},
                 {"bound.selected", R"("two")"},
                 {"dlg.open", "false"},
                 {"dlg0.open", "false"},
                 {"dr.open", "false"},
                 {"name.visible", "false"},
                 {"name.enabled", "false"},
                 {"name.errors", "[]"},
                 {"name.valid", "true"},
                 {"name.shownErrors", "[]"},
                 {"name.draft", R"("abc")"},
                 {"name.dirty", "false"},
                 {"name.focused", "false"},
                 {"name.touched", "false"},
                 {"name.value", R"("abc")"},
                 {"chk.checked", "true"},
                 {"chk.value", "true"},
                 {"chk.nothing", "null"},
             }) {
            INFO(ref);
            CHECK(read(ref) == expected);
        }
    }
    SECTION("after a click sets what the properties are bound to") {
        h.backend.click(h.byTestId("Button", "go"));
        h.settle();
        CHECK(read("dlg.open") == "true");
        CHECK(read("name.enabled") == "true");
        CHECK(read("bound.selected") == R"("one")");
        CHECK(read("pages.selected") == R"("one")");
        CHECK(read("dlg0.open") == "false");
    }
    SECTION("a table's selection and sort follow the rows the user picks") {
        int const grid = h.byTestId("Table", "grid");
        h.backend.selectRows(grid, {ui::Key{std::int64_t{2}}});
        h.settle();
        CHECK(read("grid.selection") == "[2]");
        CHECK(read("grid.selectedCount") == "1");
        h.backend.clickHeader(grid, 0, ui::HeaderClick::Plain);
        h.settle();
        CHECK(read("grid.sort") == R"([{"column":"n","direction":"asc"}])");
    }
}

namespace {

// Why @p view (with @p top keys before it) is refused, as `path: reason`; `loads` when it is not.
std::string cycleRefusal(std::string_view view, std::string_view top = "") {
    auto const loaded = ui::loadDocumentText(R"({"vocab":"ui/1","id":"c",)" + std::string{top} + R"("view":)" +
                                             std::string{view} + "}");
    return loaded ? std::string{"loads"} : loaded.error().path + ": " + loaded.error().reason;
}

}  // namespace

// "The let graph, the state inits and the watch graph are acyclic": a state's init is part of the graph whether or
// not the state declares its type, and a cycle through one is refused like any other.
// Mutation: leave a typed state's init out of the graph -> the typed cycle loads, and mount reads a null signal.
TEST_CASE("cov interp elements: a cycle through a typed state's init is refused", "[ui][interpreter][cov]") {
    std::string_view const view = R"({"kind":"text","text":"x"})";
    for (std::string_view const state :
         {R"("state":{"a":{"type":"any","init":{"ref":"b"}},"b":{"type":"any","init":{"ref":"a"}}},)",
          R"("state":{"a":{"type":"any","init":{"ref":"b"}},"b":{"init":{"ref":"a"}}},)",
          R"("state":{"a":{"type":"int","init":{"ref":"l"}}},"let":{"l":{"ref":"a"}},)",
          R"("state":{"a":{"type":"any","init":{"ref":"a"}}},)"}) {
        CAPTURE(state);
        CHECK(cycleRefusal(view, state).contains("a cycle: "));
    }
    CHECK(cycleRefusal(view, R"("state":{"a":{"type":"int","init":1},"b":{"type":"int","init":{"ref":"a"}}},)") ==
          "loads");
}

// An element's value read from its own properties is part of the graph too: an element whose `visible`, `enabled`,
// bound value or `required` reads that same value, directly, through a `let`, or through another element, is refused
// at load rather than recursing or reading itself at mount. Reads that end at another value load and mount.
// Mutation: leave element values out of the cycle check -> `x.visible` reading itself loads and mount overflows.
TEST_CASE("cov interp elements: an element value that reads itself is refused", "[ui][interpreter][cov]") {
    for (std::string_view const view : {
             R"({"kind":"text","id":"x","text":"t","visible":{"ref":"x.visible"}})",
             R"({"kind":"button","id":"b","label":"b","enabled":{"ref":"b.enabled"}})",
             R"({"kind":"column","children":[{"kind":"text","id":"p","text":"p","visible":{"ref":"q.visible"}},
                                              {"kind":"text","id":"q","text":"q","visible":{"ref":"p.visible"}}]})",
             R"({"kind":"column","id":"g","visible":{"ref":"k.visible"},
                 "children":[{"kind":"text","id":"k","text":"k","visible":{"ref":"g.visible"}}]})",
             R"({"kind":"tabs","id":"tb","selected":{"ref":"tb.selected"},
                 "tabs":[{"id":"one","label":"One","children":[{"kind":"text","text":"1"}]}]})",
             R"({"kind":"textInput","id":"x","value":{"ref":"x.value"}})",
             R"({"kind":"textInput","id":"x","value":{"fn":"concat","args":[{"ref":"x.value"},"!"]}})",
             R"({"kind":"checkbox","id":"c","label":"c","checked":{"ref":"c.checked"}})",
             R"({"kind":"slider","id":"s","value":{"ref":"s.value"}})",
             R"({"kind":"textInput","id":"x","required":{"ref":"x.valid"}})",
             R"({"kind":"column","children":[{"kind":"textInput","id":"x","value":{"ref":"y.value"}},
                                              {"kind":"textInput","id":"y","value":{"ref":"x.value"}}]})",
         }) {
        CAPTURE(view);
        CHECK(cycleRefusal(view).contains("the element values form a cycle"));
    }
    CHECK(cycleRefusal(R"({"kind":"textInput","id":"x","value":{"ref":"l"}})", R"("let":{"l":{"ref":"x.value"}},)")
              .contains("the element values form a cycle"));
    // The near misses: each reads a value that does not lead back to itself.
    for (
        std::string_view const view : {
            R"({"kind":"textInput","id":"x","errors":{"if":[{"fn":"eq","args":[{"ref":"x.value"},"bad"]},{"lit":["no"]},{"lit":[]}]}})",
            R"({"kind":"column","children":[{"kind":"textInput","id":"x"},
                 {"kind":"text","id":"t","text":"t","visible":{"fn":"eq","args":[{"ref":"x.value"},"show"]}}]})",
            R"({"kind":"column","children":[{"kind":"textInput","id":"x","required":{"ref":"c.checked"}},
                 {"kind":"checkbox","id":"c","label":"c"}]})",
            R"({"kind":"column","children":[{"kind":"text","id":"p","text":"p","visible":{"ref":"q.enabled"}},
                 {"kind":"button","id":"q","label":"q","enabled":{"ref":"p.enabled"}}]})",
        }) {
        CAPTURE(view);
        CHECK(cycleRefusal(view) == "loads");
        ui::testing::Harness h;
        CHECK(h.mount(R"({"vocab":"ui/1","id":"c","view":)" + std::string{view} + "}") != nullptr);
    }
}

// A component's fallback is lowered where the component is used, so a fallback that uses its own component, directly
// or through another component's fallback, never ends; it is refused at load. Components that use each other without
// a cycle load.
// Mutation: skip the fallback cycle check -> a fallback naming its own component loads and mount overflows.
TEST_CASE("cov interp elements: a component fallback that reaches its own component is refused",
          "[ui][interpreter][cov]") {
    std::string_view const view = R"({"kind":"custom","name":"C"})";
    CHECK(cycleRefusal(view, R"("components":{"C":{"host":"C","version":1,"fallback":{"kind":"custom","name":"C"}}},)")
              .contains("the component fallbacks form a cycle: C → C"));
    CHECK(cycleRefusal(view, R"("components":{"C":{"host":"C","version":1,"fallback":{"kind":"column","children":[
            {"kind":"custom","name":"D"}]}},"D":{"host":"D","version":1,"fallback":{"kind":"custom","name":"C"}}},)")
              .contains("the component fallbacks form a cycle"));
    std::string const chain = R"({"vocab":"ui/1","id":"c","components":{
        "C":{"host":"C","version":1,"fallback":{"kind":"column","children":[{"kind":"custom","name":"D"}]}},
        "D":{"host":"D","version":1,"fallback":{"kind":"text","text":"leaf"}}},"view":{"kind":"custom","name":"C"}})";
    CHECK(ui::loadDocumentText(chain).has_value());
    ui::testing::Harness h;
    CHECK(h.mount(chain) != nullptr);
}
