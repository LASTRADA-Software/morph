// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <morph/ui/hex_color.hpp>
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
  "vocab": "ui/1", "id": "tints",
  "state": { "seen": { "init": "none" }, "committed": { "init": "none" }, "tint": { "init": "#336699" } },
  "view": { "kind": "column", "children": [
    { "kind": "colorInput", "id": "free", "testId": "free", "label": "Free",
      "swatches": { "lit": ["#FF0000", { "color": "#00ff00", "label": "Green" }] },
      "onChange": [ { "set": "seen", "value": { "ref": "event" } } ],
      "onCommit": [ { "set": "committed", "value": { "ref": "event" } } ] },
    { "kind": "colorInput", "id": "bound", "testId": "bound", "label": "Bound", "value": { "ref": "tint" } },
    { "kind": "text", "testId": "seen", "text": { "ref": "seen" } },
    { "kind": "text", "testId": "committed", "text": { "ref": "committed" } } ] } })";

}  // namespace

TEST_CASE("hex colour: the field reads #rrggbb or rrggbb in either case and writes lower case", "[ui][color]") {
    CHECK(ui::parseHexColor("#FF8800") == "#ff8800");
    CHECK(ui::parseHexColor("ff8800") == "#ff8800");
    CHECK(ui::parseHexColor("#aBcDeF") == "#abcdef");
    CHECK_FALSE(ui::parseHexColor("").has_value());
    CHECK_FALSE(ui::parseHexColor("#12").has_value());
    CHECK_FALSE(ui::parseHexColor("#12345").has_value());
    CHECK_FALSE(ui::parseHexColor("#1234567").has_value());
    CHECK_FALSE(ui::parseHexColor("#gg0000").has_value());
    CHECK_FALSE(ui::parseHexColor("##ff0000").has_value());
    CHECK(ui::isHexColorLiteral("#ff0000"));
    CHECK_FALSE(ui::isHexColorLiteral("ff0000"));
    CHECK(ui::notAColorMessage("#12") == "not a colour: `#12`");
}

TEST_CASE("colour input: a document with a literal colour that is not #rrggbb is refused at load", "[ui][color]") {
    auto const load = [](std::string_view input) {
        return ui::loadDocumentText(R"({"vocab": "ui/1", "id": "t", "view": {"kind": "colorInput", "label": "c", )" +
                                    std::string{input} + "}}");
    };
    CHECK(load(R"("value": "#12")").error().reason.contains("`#rrggbb`"));
    CHECK(load(R"("value": "#12")").error().path == "/view/value");
    CHECK(load(R"("value": "ff0000")").error().path == "/view/value");
    CHECK(load(R"("value": 5)").error().path == "/view/value");
    CHECK(load(R"("swatches": {"lit": ["#ff0000", "red"]})").error().path == "/view/swatches");
    CHECK(load(R"("swatches": {"lit": [{"color": "#ff00", "label": "x"}]})").error().path == "/view/swatches");
    CHECK(load(R"("swatches": {"lit": 3})").error().path == "/view/swatches");
    // A colour, none, a null and a computed value or list load.
    CHECK(load(R"("value": "#AABBCC")").has_value());
    CHECK(load(R"("value": "")").has_value());
    CHECK(load(R"("value": null)").has_value());
    CHECK(load(R"("value": {"if": [true, "#ffffff", "red"]}, "swatches": {"list": ["#ff0000"]})").has_value());
    CHECK(load(R"("swatches": {"lit": ["#ff0000", {"color": "#00ff00"}]})").has_value());
}

TEST_CASE("colour input: it lowers to a ColorInput that carries its value, swatches and caption", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const bound = h.byTestId("ColorInput", "bound");
    CHECK(h.backend.prop(bound, "value") == "#336699");
    int const free = h.byTestId("ColorInput", "free");
    CHECK(h.backend.prop(free, "swatches") == "[#ff0000,#00ff00:Green]");
    CHECK(h.diagnostics.empty());
}

TEST_CASE("colour input: a typed colour is shown in lower case and reported as a change and a commit", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const free = h.byTestId("ColorInput", "free");
    CHECK(h.backend.typeColor(free, "FF8800"));
    h.settle();
    CHECK(h.backend.prop(free, "value") == "#ff8800");
    CHECK(h.text("seen") == "#ff8800");
    CHECK(h.text("committed") == "#ff8800");
    CHECK(readJson(*screen, R"({"ref": "free.value"})") == "\"#ff8800\"");
}

TEST_CASE("colour input: text that is not a colour posts nothing and shows the refusal", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const free = h.byTestId("ColorInput", "free");
    REQUIRE(h.backend.typeColor(free, "#00ff00"));
    h.settle();
    for (std::string_view const bad : {"#12", "12", "#gg0000", "", "#1234567"}) {
        CAPTURE(bad);
        CHECK_FALSE(h.backend.typeColor(free, bad));
        h.settle();
        CHECK(h.backend.prop(free, "error") == ui::testing::detail::formatText(ui::notAColorMessage(bad)));
        CHECK(h.text("seen") == "#00ff00");
        CHECK(readJson(*screen, R"({"ref": "free.value"})") == "\"#00ff00\"");
    }
    // A colour after a refusal clears it.
    REQUIRE(h.backend.typeColor(free, "#000000"));
    CHECK(h.backend.prop(free, "error") == "none");
}

// Mutations: leave `unreadable` out of `dirty` (a close drops the text without a question); keep it after a value,
// or after one the application shows.
TEST_CASE("text an input cannot read is unsaved until a value takes its place", "[ui][color][dirty]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "unread", "state": { "tint": { "init": "#336699" }, "day": { "init": "2026-10-04" } },
      "dirty": { "fn": "or", "args": [ { "ref": "colour.dirty" }, { "ref": "date.dirty" } ] },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "id": "colour", "testId": "colour", "label": "Colour", "value": { "ref": "tint" },
          "onChange": [ { "set": "tint", "value": { "ref": "event" } } ] },
        { "kind": "dateTimeInput", "id": "date", "testId": "date", "label": "Date", "mode": "date",
          "value": { "ref": "day" }, "onChange": [ { "set": "day", "value": { "ref": "event" } } ] },
        { "kind": "button", "testId": "set", "label": "Set", "onClick": [
          { "set": "tint", "value": "#112233" }, { "set": "day", "value": "2026-11-05" } ] } ] } })");
    int const colour = h.byTestId("ColorInput", "colour");
    int const date = h.byTestId("DateTimeInput", "date");
    CHECK_FALSE(screen->dirty());
    CHECK_FALSE(h.backend.typeColor(colour, "#12"));
    h.settle();
    CHECK(screen->dirty());
    REQUIRE(h.backend.typeColor(colour, "#abcdef"));
    h.settle();
    CHECK_FALSE(screen->dirty());

    h.backend.typeUnreadableDate(date);
    h.settle();
    CHECK(screen->dirty());
    h.backend.setDateTime(date, morph::time::Timestamp{morph::time::DateTime{
                                    std::chrono::sys_days{std::chrono::year{2026} / 10 / 9}, std::chrono::hours{0}}});
    h.settle();
    CHECK_FALSE(screen->dirty());

    CHECK_FALSE(h.backend.typeColor(colour, "#12"));
    h.backend.typeUnreadableDate(date);
    h.settle();
    CHECK(screen->dirty());
    h.backend.click(h.byTestId("Button", "set"));
    h.settle();
    CHECK_FALSE(screen->dirty());
}

TEST_CASE("colour input: pressing a swatch reports its colour", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const free = h.byTestId("ColorInput", "free");
    h.backend.pickSwatch(free, 1);
    h.settle();
    CHECK(h.backend.prop(free, "value") == "#00ff00");
    CHECK(h.text("seen") == "#00ff00");
    CHECK(h.text("committed") == "#00ff00");
    h.backend.pickSwatch(free, 0);
    h.settle();
    CHECK(h.text("committed") == "#ff0000");
    CHECK_THROWS_AS(h.backend.pickSwatch(free, 2), std::logic_error);
    CHECK_THROWS_AS(h.backend.typeColor(h.byTestId("Text", "seen"), "#ffffff"), std::logic_error);
}

TEST_CASE("colour input: a bound value follows its binding", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(kScreen);
    int const bound = h.byTestId("ColorInput", "bound");
    REQUIRE(h.backend.typeColor(bound, "#102030"));
    h.settle();
    // A bound input's value is what its binding says: the typed colour waits for the application to store it, while
    // the widget keeps showing the user's edit.
    CHECK(readJson(*screen, R"({"ref": "bound.value"})") == "\"#336699\"");
    CHECK(h.backend.prop(bound, "value") == "#102030");
}

TEST_CASE("colour input: a computed colour or swatch that is not valid is reported once and left out", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "bad", "state": { "c": { "init": "blue" } },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "testId": "bad", "label": "Bad", "value": { "ref": "c" },
          "swatches": { "list": [ "#ff0000", "red", { "obj": { "label": "none" } }, { "obj": { "color": "#0000FF", "label": "Blue" } } ] } } ] } })");
    int const input = h.byTestId("ColorInput", "bad");
    CHECK(h.backend.prop(input, "value").empty());
    CHECK(h.backend.prop(input, "swatches") == "[#ff0000,#0000ff:Blue]");
    std::size_t onValue = 0;
    std::size_t onSwatches = 0;
    for (ui::Refusal const& refusal : h.diagnostics) {
        onValue += refusal.path == "/view/children/0/value" ? 1U : 0U;
        onSwatches += refusal.path == "/view/children/0/swatches" ? 1U : 0U;
    }
    CHECK(onValue == 1);
    CHECK(onSwatches == 1);
}

TEST_CASE("colour input: a read-only or disabled input takes no colour", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "ro", "state": { "seen": { "init": "none" } },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "testId": "ro", "label": "Ro", "readonly": true, "onChange": [ { "set": "seen", "value": { "ref": "event" } } ] } ] } })");
    int const input = h.byTestId("ColorInput", "ro");
    CHECK_FALSE(h.backend.typeColor(input, "#ffffff"));
    CHECK(readJson(*screen, R"({"ref": "seen"})") == "\"none\"");
}

TEST_CASE("hex colour: a character outside the hexadecimal digits is no colour in any case", "[ui][color]") {
    // The characters either side of each digit range, and the first letter past each.
    for (std::string_view const bad :
         {"/00000", ":00000", "@00000", "G00000", "`00000", "g00000", "00000G", "00000g"}) {
        CAPTURE(bad);
        CHECK_FALSE(ui::parseHexColor(bad).has_value());
    }
    CHECK(ui::parseHexColor("09afAF") == "#09afaf");
    CHECK(ui::parseHexColor("#0A9fFa") == "#0a9ffa");
    CHECK_FALSE(ui::parseHexColor("#").has_value());
    CHECK_FALSE(ui::isHexColorLiteral(""));
    CHECK_FALSE(ui::isHexColorLiteral("#"));
    CHECK_FALSE(ui::isHexColorLiteral("#gg0000"));
    CHECK(ui::isHexColorLiteral("#00FFaa"));
}

TEST_CASE("colour input: a computed value with no `#` is reported even though it is a colour", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "bare", "state": { "c": { "init": "ff8800" } },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "testId": "bare", "label": "Bare", "value": { "ref": "c" } } ] } })");
    int const input = h.byTestId("ColorInput", "bare");
    CHECK(h.backend.prop(input, "value").empty());
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().path == "/view/children/0/value");
    CHECK(h.diagnostics.front().reason.contains("`ff8800`"));
}

TEST_CASE("colour input: swatches that are no list are reported, and none leaves the input without swatches",
          "[ui][color]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "odd", "state": { "n": { "init": 7 }, "none": { "init": null } },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "testId": "number", "label": "Number", "swatches": { "ref": "n" } },
        { "kind": "colorInput", "testId": "nothing", "label": "Nothing", "swatches": { "ref": "none" } } ] } })");
    CHECK(h.backend.prop(h.byTestId("ColorInput", "number"), "swatches") == "[]");
    CHECK(h.backend.prop(h.byTestId("ColorInput", "nothing"), "swatches") == "[]");
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().path == "/view/children/0/swatches");
    CHECK(h.diagnostics.front().reason.contains("list of `#rrggbb` texts"));
}

TEST_CASE("colour input: a refusal shown for typed text goes when the application shows a colour", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "refuse", "state": { "tint": { "init": "#336699" } },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "testId": "in", "label": "In", "value": { "ref": "tint" } },
        { "kind": "button", "testId": "set", "label": "Set", "onClick": [ { "set": "tint", "value": "#112233" } ] } ] } })");
    int const input = h.byTestId("ColorInput", "in");
    CHECK_FALSE(h.backend.typeColor(input, "#12"));
    CHECK(h.backend.prop(input, "error") != "none");
    h.backend.click(h.byTestId("Button", "set"));
    h.settle();
    CHECK(h.backend.prop(input, "value") == "#112233");
    CHECK(h.backend.prop(input, "error") == "none");
}

TEST_CASE("colour input: a swatch pressed on a hidden or read-only input reports nothing", "[ui][color]") {
    Harness h;
    auto const screen = h.mount(R"({
      "vocab": "ui/1", "id": "locked", "state": { "seen": { "init": "none" } },
      "view": { "kind": "column", "children": [
        { "kind": "colorInput", "testId": "ro", "label": "Ro", "readonly": true, "swatches": { "lit": ["#ff0000"] },
          "onChange": [ { "set": "seen", "value": { "ref": "event" } } ] },
        { "kind": "colorInput", "testId": "hidden", "label": "Hidden", "visible": false, "swatches": { "lit": ["#ff0000"] },
          "onChange": [ { "set": "seen", "value": { "ref": "event" } } ] } ] } })");
    CHECK_NOTHROW(h.backend.pickSwatch(h.byTestId("ColorInput", "ro"), 0));
    CHECK_NOTHROW(h.backend.pickSwatch(h.byTestId("ColorInput", "hidden"), 0));
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "seen"})") == "\"none\"");
}
