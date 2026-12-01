// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <string>
#include <string_view>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

constexpr char const* kScreen = R"({
  "vocab": "ui/1", "id": "drops",
  "state": { "landed": { "init": "none" }, "plain": { "init": "none" } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "card", "text": "card", "drag": { "payload": "c1" } },
    { "kind": "text", "testId": "row", "text": "row",
      "drop": { "positions": { "lit": ["before", "after"] },
                "onDrop": [ { "set": "landed", "value": { "fn": "format", "args": [ "{0}@{1}", { "ref": "event.key" }, { "ref": "event.position" } ] } } ] } },
    { "kind": "text", "testId": "plain", "text": "plain",
      "drop": { "onDrop": [ { "set": "plain", "value": { "ref": "event" } } ] } } ] } })";

}  // namespace

TEST_CASE("drop position: the leading quarter is before, the middle into and the trailing quarter after",
          "[ui][drop]") {
    constexpr ui::DropPositions all{.before = true, .after = true, .into = true};
    CHECK(ui::dropPositionAt(all, 0.0) == ui::DropPosition::Before);
    CHECK(ui::dropPositionAt(all, 0.24) == ui::DropPosition::Before);
    CHECK(ui::dropPositionAt(all, 0.25) == ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(all, 0.5) == ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(all, 0.74) == ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(all, 0.75) == ui::DropPosition::After);
    CHECK(ui::dropPositionAt(all, 1.0) == ui::DropPosition::After);
}

TEST_CASE("drop position: without into the halves split the target", "[ui][drop]") {
    constexpr ui::DropPositions ends{.before = true, .after = true, .into = false};
    CHECK(ui::dropPositionAt(ends, 0.49) == ui::DropPosition::Before);
    CHECK(ui::dropPositionAt(ends, 0.5) == ui::DropPosition::After);
}

TEST_CASE("drop position: a position the target does not take gives way", "[ui][drop]") {
    CHECK(ui::dropPositionAt(ui::DropPositions{}, 0.0) == ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(ui::DropPositions{}, 1.0) == ui::DropPosition::Into);
    constexpr ui::DropPositions beforeOnly{.before = true, .after = false, .into = false};
    CHECK(ui::dropPositionAt(beforeOnly, 0.9) == ui::DropPosition::Before);
    constexpr ui::DropPositions afterOnly{.before = false, .after = true, .into = false};
    CHECK(ui::dropPositionAt(afterOnly, 0.1) == ui::DropPosition::After);
    constexpr ui::DropPositions intoAfter{.before = false, .after = true, .into = true};
    CHECK(ui::dropPositionAt(intoAfter, 0.1) == ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(intoAfter, 0.9) == ui::DropPosition::After);
}

TEST_CASE("drop position: a document whose positions are not a literal list of the three is refused", "[ui][drop]") {
    auto const load = [](std::string_view positions) {
        return ui::loadDocumentText(
            R"({"vocab": "ui/1", "id": "t", "view": {"kind": "text", "text": "x", "drop": {"positions": )" +
            std::string{positions} + R"(, "onDrop": []}}})");
    };
    CHECK(load(R"({"lit": ["before", "into"]})").has_value());
    CHECK(load(R"({"lit": ["after"]})").has_value());
    CHECK(load(R"({"lit": ["above"]})").error().path == "/view/drop/positions");
    CHECK(load(R"({"lit": []})").error().path == "/view/drop/positions");
    CHECK(load(R"({"lit": ["into", "into"]})").error().path == "/view/drop/positions");
    CHECK(load(R"({"lit": "into"})").error().path == "/view/drop/positions");
    CHECK(load(R"({"list": ["into"]})").error().path == "/view/drop/positions");
}

TEST_CASE("drop position: with positions the event is the key and where it landed", "[ui][drop]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const card = h.byTestId("Text", "card");
    int const row = h.byTestId("Text", "row");
    CHECK(h.backend.prop(row, "dropPositions") == "before,after");
    CHECK(h.backend.drag(card, row, ui::DropPosition::Before));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "landed"})") == R"("c1@before")");
    CHECK(h.backend.drag(card, row, ui::DropPosition::After));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "landed"})") == R"("c1@after")");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("drop position: a position the target does not take delivers nothing", "[ui][drop]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const card = h.byTestId("Text", "card");
    CHECK_FALSE(h.backend.drag(card, h.byTestId("Text", "row"), ui::DropPosition::Into));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "landed"})") == R"("none")");
}

TEST_CASE("drop position: without positions the event is the key alone", "[ui][drop]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const card = h.byTestId("Text", "card");
    int const plain = h.byTestId("Text", "plain");
    CHECK_FALSE(h.backend.hasProp(plain, "dropPositions"));
    CHECK(h.backend.drag(card, plain));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "plain"})") == R"("c1")");
    CHECK_FALSE(h.backend.drag(card, plain, ui::DropPosition::After));
}

TEST_CASE("drop position: each literal list of positions is lowered to the set it names", "[ui][drop]") {
    struct Case {
        std::string_view positions;
        std::string_view shown;  // empty when only `into` is taken, which is the default and is not recorded
    };
    for (Case const& item :
         {Case{.positions = R"("into")", .shown = ""}, Case{.positions = R"("before")", .shown = "before"},
          Case{.positions = R"("after")", .shown = "after"},
          Case{.positions = R"("before", "into")", .shown = "before,into"},
          Case{.positions = R"("into", "before")", .shown = "before,into"},
          Case{.positions = R"("after", "into")", .shown = "into,after"},
          Case{.positions = R"("into", "after")", .shown = "into,after"},
          Case{.positions = R"("after", "before")", .shown = "before,after"}}) {
        CAPTURE(item.positions);
        Harness h;
        auto const screen = h.mount(R"({"vocab": "ui/1", "id": "set", "view": {"kind": "column", "children": [
          {"kind": "text", "testId": "card", "text": "c", "drag": {"payload": 1}},
          {"kind": "text", "testId": "to", "text": "t", "drop": {"positions": {"lit": [)" +
                                    std::string{item.positions} + R"(]}, "onDrop": []}}]}})");
        int const target = h.byTestId("Text", "to");
        CHECK(h.backend.hasProp(target, "dropPositions") == !item.shown.empty());
        if (!item.shown.empty()) {
            CHECK(h.backend.prop(target, "dropPositions") == item.shown);
        }
        // Whatever the set, a position outside it delivers nothing and one inside it does.
        int const card = h.byTestId("Text", "card");
        CHECK(h.backend.drag(card, target, ui::DropPosition::Into) == item.positions.contains("into"));
        CHECK(h.backend.drag(card, target, ui::DropPosition::Before) == item.positions.contains("before"));
        CHECK(h.backend.drag(card, target, ui::DropPosition::After) == item.positions.contains("after"));
    }
}

TEST_CASE("drop position: a drop with no accepts, or whose accepts is null, takes any key, and a list or key filters",
          "[ui][drop]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "acc", "state": {"none": {"init": null},
        "only": {"init": {"lit": ["a"]}}, "one": {"init": "b"}, "told": {"init": ""}},
      "view": {"kind": "column", "children": [
        {"kind": "text", "testId": "a", "text": "a", "drag": {"payload": "a"}},
        {"kind": "text", "testId": "b", "text": "b", "drag": {"payload": "b"}},
        {"kind": "text", "testId": "anything", "text": "x", "drop": {"accepts": {"ref": "none"},
          "onDrop": [ {"set": "told", "value": {"ref": "event"}} ]}},
        {"kind": "text", "testId": "list", "text": "x", "drop": {"accepts": {"ref": "only"}, "onDrop": []}},
        {"kind": "text", "testId": "key", "text": "x", "drop": {"accepts": {"ref": "one"}, "onDrop": []}}]}})");
    int const a = h.byTestId("Text", "a");
    int const b = h.byTestId("Text", "b");
    CHECK(h.backend.drag(a, h.byTestId("Text", "anything")));
    CHECK(h.backend.drag(b, h.byTestId("Text", "anything")));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "told"})") == R"("b")");
    CHECK(h.backend.drag(a, h.byTestId("Text", "list")));
    CHECK_FALSE(h.backend.drag(b, h.byTestId("Text", "list")));
    CHECK_FALSE(h.backend.drag(a, h.byTestId("Text", "key")));
    CHECK(h.backend.drag(b, h.byTestId("Text", "key")));
}

TEST_CASE("drop position: a drag that has no key, no target or a refusing target delivers nothing", "[ui][drop]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "no", "state": {"landed": {"init": "none"}},
      "view": {"kind": "column", "children": [
        {"kind": "text", "testId": "plainSource", "text": "s"},
        {"kind": "text", "testId": "source", "text": "s", "drag": {"payload": 1}},
        {"kind": "text", "testId": "plainTarget", "text": "t"},
        {"kind": "text", "testId": "target", "text": "t", "drop": {"onDrop": [ {"set": "landed", "value": "dropped"} ]}}]}})");
    CHECK_FALSE(h.backend.drag(h.byTestId("Text", "plainSource"), h.byTestId("Text", "target")));
    CHECK_FALSE(h.backend.drag(h.byTestId("Text", "source"), h.byTestId("Text", "plainTarget")));
    CHECK_THROWS_AS(h.backend.drag(h.byTestId("Text", "source"), h.byTestId("Text", "source")), std::logic_error);
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "landed"})") == R"("none")");
    CHECK(h.backend.drag(h.byTestId("Text", "source"), h.byTestId("Text", "target")));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "landed"})") == R"("dropped")");
}

TEST_CASE("drop position: a position with nothing taken, or an empty set, gives way to into", "[ui][drop]") {
    CHECK(ui::dropPositionAt(ui::DropPositions{.before = false, .after = false, .into = false}, 0.1) ==
          ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(ui::DropPositions{.before = false, .after = false, .into = false}, 0.9) ==
          ui::DropPosition::Into);
    CHECK(ui::dropPositionAt(ui::DropPositions{.before = true, .after = false, .into = true}, 0.9) ==
          ui::DropPosition::Into);
}
