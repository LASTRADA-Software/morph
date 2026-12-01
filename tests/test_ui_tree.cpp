// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/tree.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

ui::Key id(std::int64_t value) { return ui::Key{value}; }

// A(open) > A1(open) > A1a, A1b; A > A2; B(closed, has children); C.
std::vector<ui::TreeRow> const& sampleRows() {
    static std::vector<ui::TreeRow> const rows{
        {.key = id(1), .depth = 0, .hasChildren = true, .expanded = true},    // A
        {.key = id(2), .depth = 1, .hasChildren = true, .expanded = true},    // A1
        {.key = id(3), .depth = 2, .hasChildren = false, .expanded = false},  // A1a
        {.key = id(4), .depth = 2, .hasChildren = false, .expanded = false},  // A1b
        {.key = id(5), .depth = 1, .hasChildren = false, .expanded = false},  // A2
        {.key = id(6), .depth = 0, .hasChildren = true, .expanded = false},   // B
        {.key = id(7), .depth = 0, .hasChildren = false, .expanded = false},  // C
    };
    return rows;
}

ui::TreeStep step(std::size_t focused, ui::TreeKey key, bool movable = true) {
    return ui::treeStep(sampleRows(), focused, key, movable);
}

constexpr char const* kScreen = R"({
  "vocab": "ui/1", "id": "parts",
  "state": { "open": { "init": { "lit": [1] } }, "picked": { "init": null }, "told": { "init": "none" },
             "selected": { "init": "none" }, "moved": { "init": "none" } },
  "view": { "kind": "column", "children": [
    { "kind": "tree", "testId": "tree", "label": "Parts",
      "rows": { "lit": [
        { "id": 1, "name": "A", "kids": [ { "id": 2, "name": "A1", "kids": [] }, { "id": 3, "name": "A2", "kids": [] } ] },
        { "id": 4, "name": "B", "kids": [ { "id": 5, "name": "B1", "kids": [] } ] } ] },
      "nested": { "row": "kids" }, "key": { "row": "id" },
      "expanded": { "ref": "open" }, "selected": { "ref": "picked" },
      "onToggle": [ { "set": "told", "value": { "fn": "format", "args": [ "{0}:{1}", { "ref": "event.key" }, { "ref": "event.open" } ] } } ],
      "onSelect": [ { "set": "selected", "value": { "ref": "event" } } ],
      "onMove": [ { "set": "moved", "value": { "fn": "format", "args": [ "{0}>{1}:{2}", { "ref": "event.key" }, { "ref": "event.target" }, { "ref": "event.position" } ] } } ],
      "children": [ { "kind": "text", "testId": "row", "text": { "row": "name" } } ] },
    { "kind": "button", "testId": "openAll", "label": "Open all", "onClick": [ { "set": "open", "value": { "lit": [ 1, 4 ] } } ] },
    { "kind": "button", "testId": "closeAll", "label": "Close all", "onClick": [ { "set": "open", "value": { "lit": [] } } ] },
    { "kind": "button", "testId": "pick", "label": "Pick", "onClick": [ { "set": "picked", "value": 5 } ] } ] } })";

}  // namespace

TEST_CASE("tree keys: Up, Down, Home and End move the focus between the shown rows", "[ui][tree]") {
    CHECK(step(2, ui::TreeKey::Up).focus == std::optional<std::size_t>{1});
    CHECK_FALSE(step(0, ui::TreeKey::Up).focus.has_value());
    CHECK(step(2, ui::TreeKey::Down).focus == std::optional<std::size_t>{3});
    CHECK_FALSE(step(6, ui::TreeKey::Down).focus.has_value());
    CHECK(step(3, ui::TreeKey::Home).focus == std::optional<std::size_t>{0});
    CHECK(step(3, ui::TreeKey::End).focus == std::optional<std::size_t>{6});
}

TEST_CASE("tree keys: Right opens a closed row or goes to the first child, Left closes or goes to the parent",
          "[ui][tree]") {
    auto const open = step(5, ui::TreeKey::Right);
    REQUIRE(open.toggles.size() == 1);
    CHECK(open.toggles.front().key == id(6));
    CHECK(open.toggles.front().open);
    CHECK_FALSE(open.focus.has_value());
    auto const first = step(0, ui::TreeKey::Right);
    CHECK(first.toggles.empty());
    CHECK(first.focus == std::optional<std::size_t>{1});
    CHECK(step(6, ui::TreeKey::Right).toggles.empty());
    CHECK_FALSE(step(6, ui::TreeKey::Right).focus.has_value());

    auto const close = step(1, ui::TreeKey::Left);
    REQUIRE(close.toggles.size() == 1);
    CHECK(close.toggles.front().key == id(2));
    CHECK_FALSE(close.toggles.front().open);
    CHECK(step(3, ui::TreeKey::Left).focus == std::optional<std::size_t>{1});
    CHECK_FALSE(step(5, ui::TreeKey::Left).focus.has_value());
    CHECK(step(5, ui::TreeKey::Left).toggles.empty());
}

TEST_CASE("tree keys: star opens the closed siblings that have children, and Enter selects", "[ui][tree]") {
    auto const siblings = step(6, ui::TreeKey::OpenSiblings);
    REQUIRE(siblings.toggles.size() == 1);
    CHECK(siblings.toggles.front().key == id(6));
    CHECK(siblings.toggles.front().open);
    CHECK(step(2, ui::TreeKey::OpenSiblings).toggles.empty());
    CHECK(step(4, ui::TreeKey::Enter).select == std::optional<ui::Key>{id(5)});
}

TEST_CASE("tree keys: the Ctrl keys move a row among its siblings, its parent's siblings or into a sibling",
          "[ui][tree]") {
    auto const up = step(3, ui::TreeKey::MoveUp);
    REQUIRE(up.move.has_value());
    CHECK(up.move->key == id(4));
    CHECK(up.move->target == id(3));
    CHECK(up.move->position == ui::DropPosition::Before);
    CHECK_FALSE(step(2, ui::TreeKey::MoveUp).move.has_value());

    auto const down = step(2, ui::TreeKey::MoveDown);
    REQUIRE(down.move.has_value());
    CHECK(down.move->key == id(3));
    CHECK(down.move->target == id(4));
    CHECK(down.move->position == ui::DropPosition::After);
    CHECK_FALSE(step(3, ui::TreeKey::MoveDown).move.has_value());
    // A1 has A2 after it, past its own subtree.
    auto const past = step(1, ui::TreeKey::MoveDown);
    REQUIRE(past.move.has_value());
    CHECK(past.move->target == id(5));

    auto const in = step(3, ui::TreeKey::MoveIn);
    REQUIRE(in.move.has_value());
    CHECK(in.move->target == id(3));
    CHECK(in.move->position == ui::DropPosition::Into);
    CHECK_FALSE(step(2, ui::TreeKey::MoveIn).move.has_value());

    auto const out = step(2, ui::TreeKey::MoveOut);
    REQUIRE(out.move.has_value());
    CHECK(out.move->target == id(2));
    CHECK(out.move->position == ui::DropPosition::After);
    CHECK_FALSE(step(0, ui::TreeKey::MoveOut).move.has_value());

    for (ui::TreeKey const key :
         {ui::TreeKey::MoveUp, ui::TreeKey::MoveDown, ui::TreeKey::MoveIn, ui::TreeKey::MoveOut}) {
        CHECK_FALSE(step(3, key, false).move.has_value());
    }
}

TEST_CASE("tree move: a row cannot go beside or into itself or its own subtree", "[ui][tree]") {
    auto const& rows = sampleRows();
    CHECK_FALSE(ui::treeMoveAllowed(rows, id(1), id(1)));
    CHECK_FALSE(ui::treeMoveAllowed(rows, id(1), id(3)));
    CHECK_FALSE(ui::treeMoveAllowed(rows, id(2), id(4)));
    CHECK(ui::treeMoveAllowed(rows, id(2), id(1)));
    CHECK(ui::treeMoveAllowed(rows, id(2), id(5)));
    CHECK(ui::treeMoveAllowed(rows, id(1), id(6)));
    CHECK_FALSE(ui::treeMoveAllowed(rows, id(1), id(99)));
    CHECK_FALSE(ui::treeMoveAllowed(rows, id(99), id(1)));
}

TEST_CASE("tree: a document with `onToggle` and no `expanded`, or no `children`, is refused at load", "[ui][tree]") {
    auto const load = [](std::string_view keys) {
        return ui::loadDocumentText(R"({"vocab": "ui/1", "id": "t", "view": {"kind": "tree", "rows": {"lit": []}, )" +
                                    std::string{keys} + "}}");
    };
    CHECK(load(R"("children": [{"kind": "text", "text": "x"}])").has_value());
    CHECK(load(R"("children": [{"kind": "text", "text": "x"}], "expanded": {"lit": []}, "onToggle": [])").has_value());
    CHECK(load(R"("children": [])").error().path == "/view/children");
    auto const toggle = load(R"("children": [{"kind": "text", "text": "x"}], "onToggle": [])");
    CHECK(toggle.error().path == "/view/onToggle");
    CHECK(toggle.error().reason.contains("`expanded`"));
}

TEST_CASE("tree: it lowers to a Tree whose rows are the open keys' rows, flattened depth first", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const tree = h.byTestId("Tree", "tree");
    CHECK(h.backend.prop(tree, "rows") == "[1@0-,2@1,3@1,4@0+]");
    CHECK(h.backend.prop(tree, "label") == "Parts");
    CHECK(h.backend.prop(tree, "movable") == "true");
    CHECK(h.backend.all("Text").size() == 4);
    h.backend.click(h.byTestId("Button", "openAll"));
    h.settle();
    CHECK(h.backend.prop(tree, "rows") == "[1@0-,2@1,3@1,4@0-,5@1]");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("tree: toggling, selecting and keys report the user's doing and change nothing until the data does",
          "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const tree = h.byTestId("Tree", "tree");
    h.backend.toggleTreeRow(tree, id(4));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "told"})") == R"("4:true")");
    CHECK(h.backend.prop(tree, "rows") == "[1@0-,2@1,3@1,4@0+]");
    h.backend.toggleTreeRow(tree, id(1));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "told"})") == R"("1:false")");
    h.backend.pressTreeRow(tree, id(3));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "selected"})") == "3");
    CHECK(h.backend.prop(tree, "focused") == "3");
    h.backend.click(h.byTestId("Button", "pick"));
    h.settle();
    CHECK(h.backend.prop(tree, "selected") == "5");
}

TEST_CASE("tree: with onMove the keyboard moves rows and a drag onto another row reports where", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const tree = h.byTestId("Tree", "tree");
    CHECK(h.backend.prop(tree, "movable") == "true");
    h.backend.click(h.byTestId("Button", "openAll"));
    h.settle();
    // Rows: 1 A, 2 A1, 3 A2, 4 B, 5 B1.
    REQUIRE(h.backend.press(tree, "Down"));
    CHECK(h.backend.press(tree, "Ctrl+Down"));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>3:after")");
    CHECK_FALSE(h.backend.press(tree, "Ctrl+Up"));
    CHECK(h.backend.press(tree, "Ctrl+Left"));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>1:after")");

    std::vector<int> const rows = h.backend.children(tree);
    REQUIRE(rows.size() == 5);
    // Into its own subtree is refused; onto a row outside it is reported.
    CHECK_FALSE(h.backend.drag(rows.at(0), rows.at(1)));
    CHECK(h.backend.drag(rows.at(4), rows.at(2), ui::DropPosition::Before));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("5>3:before")");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("tree: a repeated key is reported once and its row and subtree are left out", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "dup",
      "view": { "kind": "tree", "testId": "tree",
        "rows": { "lit": [ { "id": 1, "kids": [] }, { "id": 1, "kids": [] }, { "id": 2, "kids": [] } ] },
        "nested": { "row": "kids" }, "key": { "row": "id" },
        "children": [ { "kind": "text", "text": { "row": "id" } } ] } })");
    CHECK(h.backend.prop(h.byTestId("Tree", "tree"), "rows") == "[1@0,2@0]");
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().reason.contains("used twice"));
}

TEST_CASE("tree: when the focused row goes, the focus goes to its nearest ancestor that is still shown",
          "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const tree = h.byTestId("Tree", "tree");
    h.backend.pressTreeRow(tree, id(3));
    CHECK(h.backend.prop(tree, "focused") == "3");
    // Closing row 1 hides row 3 under it; closing nothing keeps the focus where it is.
    h.backend.click(h.byTestId("Button", "closeAll"));
    h.settle();
    CHECK(h.backend.prop(tree, "rows") == "[1@0+,4@0+]");
    CHECK(h.backend.prop(tree, "focused") == "1");
}

TEST_CASE("tree: a drop after an open row is reported before its first child, and after a closed row after it",
          "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const tree = h.byTestId("Tree", "tree");
    h.backend.click(h.byTestId("Button", "openAll"));
    h.settle();
    // Rows: 1 A (open), 2 A1, 3 A2, 4 B (open), 5 B1.
    std::vector<int> const rows = h.backend.children(tree);
    REQUIRE(rows.size() == 5);
    CHECK(h.backend.drag(rows.at(4), rows.at(0), ui::DropPosition::After));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("5>2:before")");
    CHECK(h.backend.drag(rows.at(1), rows.at(2), ui::DropPosition::After));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>3:after")");
    // Moving the first child below its open parent is no move.
    CHECK(h.backend.drag(rows.at(1), rows.at(0), ui::DropPosition::After));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>3:after")");
}

TEST_CASE("tree: an expanded that is no list, and a row node that drags itself, are reported", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "odd",
      "view": { "kind": "tree", "testId": "tree",
        "rows": { "lit": [ { "id": 1, "kids": [] } ] }, "nested": { "row": "kids" }, "key": { "row": "id" },
        "expanded": 3, "onMove": [],
        "children": [ { "kind": "text", "text": "row", "drag": { "payload": 1 } } ] } })");
    int found = 0;
    for (auto const& refusal : h.diagnostics) {
        found += refusal.path == "/view/expanded" ? 1 : 0;
        found += refusal.path == "/view/children/0/drag" ? 1 : 0;
    }
    CHECK(found == 2);
}

TEST_CASE("tree keys: the walks over the rows stop at the ends and at the edge of a level", "[ui][tree]") {
    auto const& rows = sampleRows();
    CHECK(ui::treeSubtreeEnd(rows, 99) == rows.size());
    CHECK(ui::treeSubtreeEnd(rows, rows.size()) == rows.size());
    CHECK(ui::treeSubtreeEnd(rows, 6) == rows.size());
    CHECK(ui::treeSubtreeEnd(rows, 0) == 5);
    CHECK(ui::treeSubtreeEnd(rows, 1) == 4);

    CHECK_FALSE(ui::treePreviousSibling(rows, 0).has_value());
    CHECK_FALSE(ui::treePreviousSibling(rows, 1).has_value());
    CHECK(ui::treePreviousSibling(rows, 3) == std::optional<std::size_t>{2});
    CHECK(ui::treePreviousSibling(rows, 4) == std::optional<std::size_t>{1});
    // The previous sibling of B is A, whose whole subtree lies between.
    CHECK(ui::treePreviousSibling(rows, 5) == std::optional<std::size_t>{0});
    CHECK(ui::treePreviousSibling(rows, 6) == std::optional<std::size_t>{5});

    CHECK(ui::treeNextSibling(rows, 0) == std::optional<std::size_t>{5});
    CHECK(ui::treeNextSibling(rows, 1) == std::optional<std::size_t>{4});
    // A2 is the last child of A: the row after it is a shallower one.
    CHECK_FALSE(ui::treeNextSibling(rows, 4).has_value());
    CHECK_FALSE(ui::treeNextSibling(rows, 6).has_value());
    // A1a has A1b right after it.
    CHECK(ui::treeNextSibling(rows, 2) == std::optional<std::size_t>{3});
}

TEST_CASE("tree keys: a key on a focus that is no row does nothing", "[ui][tree]") {
    for (ui::TreeKey const key : {ui::TreeKey::Up, ui::TreeKey::Down, ui::TreeKey::Home, ui::TreeKey::End,
                                  ui::TreeKey::Right, ui::TreeKey::Left, ui::TreeKey::Enter, ui::TreeKey::MoveUp}) {
        auto const none = ui::treeStep(sampleRows(), 99, key, true);
        CHECK_FALSE(none.focus.has_value());
        CHECK(none.toggles.empty());
        CHECK_FALSE(none.select.has_value());
        CHECK_FALSE(none.move.has_value());
        CHECK(ui::treeStep({}, 0, key, true).toggles.empty());
    }
    // A value that is no key of the pattern changes nothing either.
    auto const unknown = ui::treeStep(sampleRows(), 1, static_cast<ui::TreeKey>(255), true);
    CHECK_FALSE(unknown.focus.has_value());
    CHECK(unknown.toggles.empty());
    CHECK_FALSE(unknown.select.has_value());
    CHECK_FALSE(unknown.move.has_value());
}

TEST_CASE("tree keys: Right on the last row, open and with children, has nowhere to go", "[ui][tree]") {
    std::vector<ui::TreeRow> const rows{{.key = id(1), .depth = 0, .hasChildren = true, .expanded = true}};
    auto const stuck = ui::treeStep(rows, 0, ui::TreeKey::Right, true);
    CHECK_FALSE(stuck.focus.has_value());
    CHECK(stuck.toggles.empty());
}

TEST_CASE("tree focus: it stays on a row that is still shown, else on its nearest shown ancestor, else the first",
          "[ui][tree]") {
    auto const& before = sampleRows();
    std::vector<ui::TreeRow> const none;
    CHECK_FALSE(ui::treeFocusAfter(before, none, id(3)).has_value());
    CHECK_FALSE(ui::treeFocusAfter(before, none, std::nullopt).has_value());

    std::vector<ui::TreeRow> const closed{before.at(0), before.at(5), before.at(6)};
    CHECK(ui::treeFocusAfter(before, closed, id(6)) == std::optional<ui::Key>{id(6)});
    CHECK(ui::treeFocusAfter(before, closed, id(3)) == std::optional<ui::Key>{id(1)});
    CHECK(ui::treeFocusAfter(before, closed, std::nullopt) == std::optional<ui::Key>{id(1)});

    // Nothing of the focused row's line is shown any more, and a key that was never shown has no line.
    std::vector<ui::TreeRow> const elsewhere{before.at(5), before.at(6)};
    CHECK(ui::treeFocusAfter(before, elsewhere, id(3)) == std::optional<ui::Key>{id(6)});
    CHECK(ui::treeFocusAfter(before, elsewhere, id(99)) == std::optional<ui::Key>{id(6)});
}

namespace {

std::string treeDocument(std::string_view treeKeys) {
    return R"({"vocab": "ui/1", "id": "t", "state": {"none": {"init": null}, "seven": {"init": 7},
      "label": {"init": "First"}},
      "view": {"kind": "column", "children": [
        {"kind": "tree", "testId": "tree", )" +
           std::string{treeKeys} + R"(,
         "children": [ { "kind": "text", "testId": "row", "text": "x" } ] },
        {"kind": "button", "testId": "relabel", "label": "r", "onClick": [ {"set": "label", "value": "Second"} ]}]}})";
}

}  // namespace

TEST_CASE("tree: with no key given a row is keyed by its id, else by itself", "[ui][tree]") {
    Harness h;
    auto const byId = h.mount(treeDocument(R"("rows": {"lit": [{"id": 10, "name": "x"}, {"id": 20, "name": "y"}]})"));
    CHECK(h.backend.prop(h.byTestId("Tree", "tree"), "rows") == "[10@0,20@0]");
    Harness g;
    auto const byValue = g.mount(treeDocument(R"("rows": {"lit": ["p", "q"]})"));
    CHECK(g.backend.prop(g.byTestId("Tree", "tree"), "rows") == R"(["p"@0,"q"@0])");
    CHECK(h.diagnostics.empty());
    CHECK(g.diagnostics.empty());
}

TEST_CASE("tree: rows that are no list show no rows, and a null `expanded` is quiet", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(treeDocument(R"("rows": {"ref": "none"}, "expanded": {"ref": "none"})"));
    CHECK(h.backend.prop(h.byTestId("Tree", "tree"), "rows") == "[]");
    Harness g;
    auto const number = g.mount(treeDocument(R"("rows": {"ref": "seven"})"));
    CHECK(g.backend.prop(g.byTestId("Tree", "tree"), "rows") == "[]");
    CHECK(h.diagnostics.empty());
    CHECK(g.diagnostics.empty());
}

TEST_CASE("tree: with no `nested` every row is a leaf, and a nested that is no list gives none", "[ui][tree]") {
    Harness h;
    auto const flat = h.mount(treeDocument(R"("rows": {"lit": [{"id": 1, "name": "x", "kids": [{"id": 2}]}]},
                                              "key": {"row": "id"}, "expanded": {"lit": [1]})"));
    CHECK(h.backend.prop(h.byTestId("Tree", "tree"), "rows") == "[1@0]");
    Harness g;
    auto const odd = g.mount(treeDocument(R"("rows": {"lit": [{"id": 1, "name": "x", "kids": 5}]},
                                              "key": {"row": "id"}, "nested": {"row": "kids"},
                                              "expanded": {"lit": [1]})"));
    CHECK(g.backend.prop(g.byTestId("Tree", "tree"), "rows") == "[1@0]");
    CHECK(h.diagnostics.empty());
    CHECK(g.diagnostics.empty());
}

TEST_CASE("tree: a computed label is shown and follows its binding", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(
        treeDocument(R"("rows": {"lit": [{"id": 1, "name": "x"}]}, "key": {"row": "id"}, "label": {"ref": "label"})"));
    int const tree = h.byTestId("Tree", "tree");
    CHECK(h.backend.prop(tree, "label") == "First");
    h.backend.click(h.byTestId("Button", "relabel"));
    h.settle();
    CHECK(h.backend.prop(tree, "label") == "Second");
}

TEST_CASE("tree: keys and rows on a tree that is hidden, unfocused or has no such row", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "hid", "state": { "shown": { "init": false }, "told": { "init": "none" } },
      "view": { "kind": "column", "children": [
        { "kind": "tree", "testId": "hidden", "visible": { "ref": "shown" },
          "rows": { "lit": [ { "id": 1, "kids": [ { "id": 2, "kids": [] } ] } ] },
          "nested": { "row": "kids" }, "key": { "row": "id" }, "expanded": { "lit": [1] },
          "onToggle": [ { "set": "told", "value": "toggled" } ], "onSelect": [ { "set": "told", "value": "selected" } ],
          "children": [ { "kind": "text", "text": { "row": "id" } } ] },
        { "kind": "tree", "testId": "empty", "rows": { "lit": [] }, "nested": { "row": "kids" },
          "key": { "row": "id" }, "children": [ { "kind": "text", "text": "x" } ] },
        { "kind": "tree", "testId": "open",
          "rows": { "lit": [ { "id": 1, "kids": [ { "id": 2, "kids": [] } ] }, { "id": 3, "kids": [] } ] },
          "nested": { "row": "kids" }, "key": { "row": "id" }, "expanded": { "lit": [1] },
          "onToggle": [ { "set": "told", "value": "toggled" } ], "onSelect": [ { "set": "told", "value": "selected" } ],
          "children": [ { "kind": "text", "text": { "row": "id" } } ] } ] } })");
    int const hidden = h.byTestId("Tree", "hidden");
    int const open = h.byTestId("Tree", "open");
    // A tree a user cannot reach takes nothing.
    CHECK_FALSE(h.backend.pressTreeKey(hidden, ui::TreeKey::Down));
    CHECK_NOTHROW(h.backend.pressTreeRow(hidden, id(1)));
    CHECK_NOTHROW(h.backend.toggleTreeRow(hidden, id(1)));
    CHECK_NOTHROW(h.backend.pressTreeRow(hidden, id(99)));
    CHECK_NOTHROW(h.backend.toggleTreeRow(hidden, id(99)));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "told"})") == R"("none")");
    // A reachable tree with no rows has no focus to move.
    int const empty = h.byTestId("Tree", "empty");
    CHECK_FALSE(h.backend.pressTreeKey(empty, ui::TreeKey::Down));
    CHECK_FALSE(h.backend.press(empty, "Down"));
    // A row it does not have is a mistake in the test, and so is a toggle of a row with no children.
    CHECK_THROWS_AS(h.backend.pressTreeRow(open, id(99)), std::logic_error);
    CHECK_THROWS_AS(h.backend.toggleTreeRow(open, id(99)), std::logic_error);
    CHECK_THROWS_AS(h.backend.toggleTreeRow(open, id(3)), std::logic_error);
    h.backend.pressTreeRow(open, id(1));
    // A chord the tree has no key for does nothing.
    CHECK_FALSE(h.backend.press(open, "x"));
    CHECK(h.backend.press(open, "Down"));
    CHECK(h.backend.prop(open, "focused") == "2");
}

TEST_CASE("tree: a drop reports where a row lands, below a row with no open children after it", "[ui][tree]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const tree = h.byTestId("Tree", "tree");
    // Rows at first: 1 A (open), 2 A1, 3 A2, 4 B (closed, with children).
    std::vector<int> const rows = h.backend.children(tree);
    REQUIRE(rows.size() == 4);
    CHECK(h.backend.drag(rows.at(1), rows.at(3), ui::DropPosition::After));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>4:after")");
    CHECK(h.backend.drag(rows.at(1), rows.at(3), ui::DropPosition::Into));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>4:into")");
    // A2 has no children: below it is after it.
    CHECK(h.backend.drag(rows.at(1), rows.at(2), ui::DropPosition::After));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "moved"})") == R"("2>3:after")");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("tree: a change to the rows that is followed by the screen closing is not checked", "[ui][tree]") {
    Harness h;
    auto screen = h.mount(kScreen);
    h.backend.click(h.byTestId("Button", "openAll"));
    screen.reset();
    h.settle();
    CHECK(h.diagnostics.empty());
}
