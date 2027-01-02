// SPDX-License-Identifier: Apache-2.0
//
// Parts: a piece of a view written once under `parts` and shown by each `place` node. What a part sees, what each of
// its places has of its own, what reaches into one, and what the loader refuses.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <format>
#include <morph/testing/owner_probe_recorder.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/document.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;

namespace {

using ui::testing::Harness;

/// A screen with a state `shared`, the parts @p parts and the children @p children in its root column.
std::string screenOf(std::string_view parts, std::string_view children, std::string_view more = {}) {
    return std::format(
        R"({{"vocab": "ui/1", "id": "parts", "state": {{"shared": {{"init": "s"}}, "on": {{"init": "a"}}{}}},
             "parts": {{{}}}, "view": {{"kind": "column", "children": [{}]}}}})",
        more, parts, children);
}

/// Why @p text does not load, as `path: reason`; empty when it does.
std::string refusal(std::string_view text) {
    auto const loaded = ui::loadDocumentText(text);
    return loaded ? std::string{} : loaded.error().path + ": " + loaded.error().reason;
}

/// A part with a text input of its own, whose value and the screen's `shared` a text shows.
constexpr std::string_view kEntry = R"("entry": {"params": {"title": "string", "hint": "string?"},
    "scope": {"state": {"typed": {"type": "string", "init": ""}}},
    "view": {"kind": "column", "children": [
      {"kind": "textInput", "id": "field", "label": {"ref": "args.title"}, "value": {"ref": "typed"},
       "onChange": [{"set": "typed", "value": {"ref": "event"}}]},
      {"kind": "text", "a11y": {"name": {"ref": "args.title"}},
       "text": {"fn": "concat", "args": [{"ref": "args.title"}, ":", {"ref": "typed"}, ":", {"ref": "shared"}, ":",
                                         {"fn": "coalesce", "args": [{"ref": "args.hint"}, "none"]}]}}]}})";

/// Every text shown, in the order of the widgets.
std::vector<std::string> texts(Harness const& h) {
    std::vector<std::string> shown;
    for (int const id : h.backend.all("Text")) {
        shown.push_back(h.backend.prop(id, "text"));
    }
    return shown;
}

using Texts = std::vector<std::string>;

}  // namespace

// Mutations: lower both places in one scope (the second shows what was typed in the first); give the part no parent
// (`shared` reads null); read `args` once and not as a computation (the title stays "s").
TEST_CASE("ui parts: each place has states of its own, sees the screen's and follows its arguments",
          "[ui][interpreter][parts]") {
    Harness h;
    auto const screen = h.mount(
        screenOf(kEntry, R"({"kind": "place", "part": "entry", "args": {"title": {"ref": "shared"}, "hint": "h"}},
                   {"kind": "place", "part": "entry", "args": {"title": "B"}},
                   {"kind": "button", "label": "go", "onClick": [{"set": "shared", "value": "t"}]})"));
    CHECK(texts(h) == Texts{"s::s:h", "B::s:none"});
    h.backend.edit(h.find("TextInput", "caption", "B"), "typed");
    h.settle();
    CHECK(texts(h) == Texts{"s::s:h", "B:typed:s:none"});
    h.backend.click(h.find("Button", "label", "go"));
    h.settle();
    CHECK(texts(h) == Texts{"t::t:h", "B:typed:t:none"});
    CHECK(h.diagnostics.empty());
}

// Mutations: list the part's scope with the screen's and not with its place's (the dialog is ready at once, and its
// `reset` leaves the text); leave `drawn` false (ready at once too).
TEST_CASE("ui parts: a dialog around a place waits for the part's inputs and resets them",
          "[ui][interpreter][parts]") {
    Harness h;
    auto const screen = h.mount(screenOf(
        R"("must": {"scope": {"state": {"typed": {"type": "string", "init": ""}}},
            "view": {"kind": "textInput", "id": "field", "label": "must", "required": true, "value": {"ref": "typed"},
                     "onChange": [{"set": "typed", "value": {"ref": "event"}}]}})",
        R"({"kind": "button", "label": "open", "onClick": [{"open": "d"}]},
           {"kind": "button", "label": "reset", "onClick": [{"reset": "d"}]},
           {"kind": "text", "text": {"fn": "format", "args": ["{0}", {"ref": "d.ready"}]}},
           {"kind": "dialog", "id": "d", "title": "D", "children": [{"kind": "place", "part": "must"}]})"));
    h.backend.click(h.find("Button", "label", "open"));
    h.settle();
    CHECK(ui::testing::readJson(*screen, R"({"ref": "d.ready"})") == "false");
    int const input = h.find("TextInput", "caption", "must");
    h.backend.edit(input, "x");
    h.settle();
    CHECK(ui::testing::readJson(*screen, R"({"ref": "d.ready"})") == "true");
    h.backend.click(h.find("Button", "label", "reset"));
    h.settle();
    CHECK(h.backend.prop(input, "text").empty());
    CHECK(ui::testing::readJson(*screen, R"({"ref": "d.ready"})") == "false");
}

namespace {

/// A list of two rows, each with a place given the row's name and a button that runs @p command in the row's scope.
std::string rowsScreen(std::string_view command) {
    return screenOf(
        kEntry,
        std::format(R"({{"kind": "forEach", "rows": {{"ref": "list"}}, "key": {{"row": "id"}}, "children": [
                          {{"kind": "place", "part": "entry", "args": {{"title": {{"row": "name"}}}}}},
                          {{"kind": "button", "label": {{"row": "name"}}, "onClick": [{}]}}]}})",
                    command),
        R"(, "list": {"init": {"lit": [{"id": 1, "name": "one"}, {"id": 2, "name": "two"}]}})");
}

}  // namespace

// Mutations: key a part's elements without the rows around its place (both commands focus the first row's field); let
// `focusPlace` walk on past the part (the keys of the field and of the target differ, so nothing is focused).
TEST_CASE("ui parts: a command in a row focuses a field of the part in that row", "[ui][interpreter][parts]") {
    Harness h;
    auto const screen = h.mount(rowsScreen(R"({"focus": "field"})"));
    CHECK(texts(h) == Texts{"one::s:none", "two::s:none"});
    for (std::string_view const row : {"two", "one"}) {
        h.backend.click(h.find("Button", "label", row));
        h.settle();
        CHECK(h.backend.focused() == h.find("TextInput", "caption", row));
    }
    CHECK(h.diagnostics.empty());
}

// Mutations: stop at the first candidate whether it is mounted or not (nothing is focused while `a` is hidden); do not
// look into a switch's case for places.
TEST_CASE("ui parts: of several places a focus takes the first that is mounted", "[ui][interpreter][parts]") {
    Harness h;
    auto const screen =
        h.mount(screenOf(kEntry, R"({"kind": "switch", "on": {"ref": "on"}, "cases": [{"when": "a", "children": [
                      {"kind": "place", "part": "entry", "args": {"title": "first"}}]}]},
                   {"kind": "place", "part": "entry", "args": {"title": "second"}},
                   {"kind": "button", "label": "focus", "onClick": [{"focus": "field"}]},
                   {"kind": "button", "label": "other", "onClick": [{"set": "on", "value": "b"}]})"));
    h.backend.click(h.find("Button", "label", "focus"));
    h.settle();
    CHECK(h.backend.focused() == h.find("TextInput", "caption", "first"));
    h.backend.click(h.find("Button", "label", "other"));
    h.settle();
    h.backend.click(h.find("Button", "label", "focus"));
    h.settle();
    CHECK(h.backend.focused() == h.find("TextInput", "caption", "second"));
}

// Mutations: start the way at the command's own part (neither target is found); leave out the outer step of a place
// inside a part (`inner` is not found).
TEST_CASE("ui parts: a command in a part focuses a field of the screen and one in a part inside it",
          "[ui][interpreter][parts]") {
    Harness h;
    auto const screen = h.mount(screenOf(
        R"("inside": {"view": {"kind": "textInput", "id": "deep", "label": "deep", "value": "x"}},
           "outside": {"view": {"kind": "column", "children": [
              {"kind": "place", "part": "inside"},
              {"kind": "button", "label": "to deep", "onClick": [{"focus": "deep"}]},
              {"kind": "button", "label": "to top", "onClick": [{"focus": "top"}]}]}})",
        R"({"kind": "textInput", "id": "top", "label": "top", "value": "x"}, {"kind": "place", "part": "outside"},
           {"kind": "button", "label": "from top", "onClick": [{"focus": "deep"}]})"));
    for (auto const& [button, field] :
         {std::pair{"to deep", "deep"}, std::pair{"to top", "top"}, std::pair{"from top", "deep"}}) {
        h.backend.click(h.find("Button", "label", button));
        h.settle();
        CHECK(h.backend.focused() == h.find("TextInput", "caption", field));
    }
    CHECK(h.diagnostics.empty());
}

// Mutation: walk past the part for `close: self` (the screen is asked to close).
TEST_CASE("ui parts: close self in a part closes no dialog around its place", "[ui][interpreter][parts]") {
    Harness h;
    auto const screen =
        h.mount(screenOf(R"("bye": {"view": {"kind": "button", "label": "bye", "onClick": [{"close": "self"}]}})",
                         R"({"kind": "button", "label": "open", "onClick": [{"open": "d"}]},
           {"kind": "dialog", "id": "d", "title": "D", "children": [{"kind": "place", "part": "bye"}]})"));
    h.backend.click(h.find("Button", "label", "open"));
    h.settle();
    h.backend.click(h.find("Button", "label", "bye"));
    h.settle();
    CHECK(ui::testing::readJson(*screen, R"({"ref": "d.open"})") == "true");
    REQUIRE(h.diagnostics.size() == 1);
    CHECK(h.diagnostics.front().reason == "`close: self` inside a part names no dialog or drawer of the part");
    CHECK(h.diagnostics.front().path == "/parts/bye/view/onClick/0");
}

// Mutation: drop the column around a place that gives a common property (the part stays shown).
TEST_CASE("ui parts: a place carries the common properties for its part", "[ui][interpreter][parts]") {
    Harness h;
    auto const screen =
        h.mount(screenOf(kEntry, R"({"kind": "place", "part": "entry", "args": {"title": "A"}, "testId": "around",
                    "visible": {"fn": "eq", "args": [{"ref": "on"}, "b"]}})"));
    CHECK(h.backend.prop(h.byTestId("Column", "around"), "visible") == "false");
}

// Each case names what the loader must say. Mutation: drop the check a case is about.
TEST_CASE("ui parts: what the loader refuses", "[ui][document][parts]") {
    std::string_view const place = R"({"kind": "place", "part": "entry", "args": {"title": "A"}})";
    REQUIRE(refusal(screenOf(kEntry, place)).empty());
    struct Case {
        std::string document;
        std::string_view says;
    };
    std::vector<Case> const cases{
        {.document = screenOf(kEntry, R"({"kind": "text", "text": "x"})"),
         .says = "/parts/entry: the part `entry` is placed nowhere"},
        {.document = screenOf(kEntry, R"({"kind": "place", "part": "nope"})"),
         .says = "/view/children/0/part: `nope` is not a part of this document"},
        {.document = screenOf(kEntry, R"({"kind": "place", "part": "entry"})"),
         .says = "/view/children/0: the part `entry` needs `title`, which this place does not give"},
        {.document = screenOf(kEntry, R"({"kind": "place", "part": "entry", "args": {"title": 1}})"),
         .says = "/view/children/0/args/title: the param `title` of the part `entry` is string; the value is int"},
        {.document = screenOf(kEntry, R"({"kind": "place", "part": "entry", "args": {"title": "A", "no": 1}})"),
         .says = "/view/children/0/args/no: the part `entry` declares no param `no`"},
        {.document = screenOf(R"("p": {"view": {"kind": "text", "text": {"ref": "args.no"}}})",
                              R"({"kind": "place", "part": "p"})"),
         .says = "/parts/p/view/text: the part `p` declares no param `no`"},
        {.document = screenOf(R"("p": {"scope": {"state": {"args": {}}}, "view": {"kind": "text", "text": "x"}})",
                              R"({"kind": "place", "part": "p"})"),
         .says = "/parts/p/scope/state/args: `args` is what a part's place gives it and cannot be declared"},
        {.document = screenOf(R"("p": {})", R"({"kind": "place", "part": "p"})"),
         .says = "/parts/p: a part has a `view`"},
        {.document = screenOf(R"("p": {"view": {"kind": "text", "text": {"row": "id"}}})",
                              R"({"kind": "forEach", "rows": {"lit": []}, "key": {"row": "id"},
                      "children": [{"kind": "place", "part": "p"}]})"),
         .says = "/parts/p/view/text: `row` is read only inside a forEach or table row"},
        {.document = screenOf(R"("a": {"view": {"kind": "column", "children": [{"kind": "place", "part": "b"}]}},
                     "b": {"view": {"kind": "column", "children": [{"kind": "place", "part": "a"}]}})",
                              R"({"kind": "place", "part": "a"})"),
         .says = "/parts/b/view/children/0: the parts form a cycle: a → b → a"},
        {.document = screenOf(R"("p": {"view": {"kind": "text", "text": "x", "alignSelf": "end"}})",
                              R"({"kind": "place", "part": "p"})"),
         .says = "/parts/p/view/alignSelf: `alignSelf` places a node in its row, column or grid"},
        {.document = screenOf(R"("a": {"view": {"kind": "textInput", "id": "f", "value": "x"}},
                     "b": {"view": {"kind": "textInput", "id": "f", "value": "x"}})",
                              R"({"kind": "place", "part": "a"}, {"kind": "place", "part": "b"},
                     {"kind": "button", "label": "x", "onClick": [{"focus": "f"}]})"),
         .says =
             "/view/children/2/onClick/0: `f` is declared in two parts this command reaches, `a` and `b`; both may be "
             "mounted, so a focus cannot choose"},
        {.document = screenOf(R"("a": {"view": {"kind": "textInput", "id": "f", "value": "x"}})",
                              R"({"kind": "place", "part": "a"}, {"kind": "text", "text": {"ref": "f.value"}})"),
         .says = "/view/children/1/text: `f` does not resolve in this scope"},
        {.document = R"({"vocab": "ui/1", "id": "app", "parts": {}})",
         .says = "/parts: `parts` are a screen's; the app document has no view to place them in"},
        {.document = R"({"vocab": "ui/1", "id": "t", "parts": {"p": {"view": {"kind": "text", "text": "x"}}},
             "components": {"C": {"host": "C", "version": 1, "fallback": {"kind": "place", "part": "p"}}},
             "view": {"kind": "place", "part": "p"}})",
         .says = "/components/C/fallback: a component's fallback sees no name of the screen, so it places no part"},
    };
    for (Case const& one : cases) {
        INFO(one.document);
        CHECK(refusal(one.document) == one.says);
    }
}

// Mutation: count the containers of the screen's view alone (a part's `box` is drawn in the order stored for the
// screen's).
TEST_CASE("ui parts: an arrange point names a container of the screen, whose id no part uses",
          "[ui][document][parts]") {
    auto const arranged = [](std::string_view inPart, std::string_view inView) {
        auto const box = [](std::string_view id) {
            return std::format(
                R"({{"kind": "column", "id": "{}", "children": [{{"kind": "text", "id": "t", "text": "x"}}]}})", id);
        };
        return refusal(std::format(
            R"({{"vocab": "ui/1", "id": "s", "customize": {{"order": {{"kind": "arrange", "of": "box"}}}},
                 "parts": {{"p": {{"view": {}}}}},
                 "view": {{"kind": "column", "children": [{}, {{"kind": "place", "part": "p"}}]}}}})",
            box(inPart), box(inView)));
    };
    CHECK(arranged("other", "box").empty());
    CHECK(arranged("box", "other").starts_with("/customize/order/of: "));
    CHECK(arranged("box", "box").starts_with("/customize/order/of: "));
}

// Mutations: read `args` as nothing in the watch graph, or in the graph of element values (each loads).
TEST_CASE("ui parts: a cycle through an argument is refused", "[ui][document][parts]") {
    CHECK(refusal(screenOf(R"("p": {"params": {"v": "any"}, "scope": {"watch": [
                                 {"on": {"ref": "args.v"}, "do": [{"set": "shared", "value": "x"}]}]},
                               "view": {"kind": "text", "text": "x"}})",
                           R"({"kind": "place", "part": "p", "args": {"v": {"ref": "shared"}}})"))
              .contains("/parts/p/scope/watch/0"));
    CHECK(refusal(screenOf(R"("p": {"params": {"v": "any"}, "view": {"kind": "textInput", "id": "f", "value": "x",
                                     "required": {"ref": "args.v"}}})",
                           R"({"kind": "dialog", "id": "d", "title": "D", "children": [
                                 {"kind": "place", "part": "p", "args": {"v": {"ref": "d.ready"}}}]})"))
              .contains("the element values form a cycle"));
}

namespace {

/// A screen of @p count parts, each of which places the next @p times; the last is a text.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): how many parts, then how often each is placed.
std::string nested(std::size_t count, std::size_t times) {
    std::string parts;
    for (std::size_t at = 0; at < count; ++at) {
        std::string inside;
        for (std::size_t place = 0; place < times; ++place) {
            inside += std::format(R"({}{{"kind": "place", "part": "p{}"}})", place == 0 ? "" : ",", at + 1);
        }
        parts += std::format(R"("p{}": {{"view": {{"kind": "column", "children": [{}]}}}},)", at, inside);
    }
    parts += std::format(R"("p{}": {{"view": {{"kind": "text", "text": "x"}}}})", count);
    return screenOf(parts, R"({"kind": "place", "part": "p0"})");
}

}  // namespace

// Mutations: count a part once however often it is placed (the document loads); count by walking every place (ten
// parts that place ten each are ten thousand million nodes, and the load does not end).
TEST_CASE("ui parts: the view with its parts put in is bounded before anything is built", "[ui][document][parts]") {
    auto const started = std::chrono::steady_clock::now();
    CHECK(refusal(nested(10, 10)).contains("with its parts put in, the view holds more than 50000 nodes"));
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds{5});
    // A column and its list are two levels, and so is a place: the screen's column and place have five, each part four
    // and the text one.
    std::size_t const fits = (ui::kMaxPlacedDepth - 6) / 4;
    CHECK(refusal(nested(fits, 1)).empty());
    std::string const deeper = "with its parts put in, the view nests deeper than 80 levels here";
    CHECK(refusal(nested(fits + 1, 1)).contains(deeper));
}

// Mutations: test the bound only as the walk returns (ten thousand calls overflow the stack); count nothing for a part
// whose view is a place (a chain of any length loads, and building it overflows the stack).
TEST_CASE("ui parts: a long chain of parts is refused before anything follows it down", "[ui][document][parts]") {
    std::string const deeper = "with its parts put in, the view nests deeper than 80 levels here";
    CHECK(refusal(nested(10'000, 1)).contains(deeper));
    // The chain from its end, and with no node between the places.
    for (bool const fromEnd : {false, true}) {
        CAPTURE(fromEnd);
        auto const name = [fromEnd](std::size_t at) { return std::format("p{:05}", fromEnd ? 99'999 - at : at); };
        std::string parts;
        for (std::size_t at = 0; at < 10'000; ++at) {
            parts += std::format(R"("{}": {{"view": {{"kind": "place", "part": "{}"}}}},)", name(at), name(at + 1));
        }
        parts += std::format(R"("{}": {{"view": {{"kind": "text", "text": "x"}}}})", name(10'000));
        CHECK(refusal(screenOf(parts, std::format(R"({{"kind": "place", "part": "{}"}})", name(0)))).contains(deeper));
    }
}

// Mutation: bound the places one command reaches and not those of all (the document loads).
TEST_CASE("ui parts: the places all focus commands reach are bounded together", "[ui][document][parts]") {
    auto const reaching = [](std::size_t commands) {
        std::string children;
        for (std::size_t at = 0; at < ui::kMaxFocusPlaces; ++at) {
            children += R"({"kind": "place", "part": "p"},)";
        }
        for (std::size_t at = 0; at < commands; ++at) {
            children += std::format(R"({}{{"kind": "button", "label": "b", "onClick": [{{"focus": "f"}}]}})",
                                    at == 0 ? "" : ",");
        }
        return screenOf(R"("p": {"view": {"kind": "textInput", "id": "f", "label": "f", "value": "x"}})", children);
    };
    std::size_t const fits = ui::kMaxFocusPlacesInAll / ui::kMaxFocusPlaces;
    CHECK(refusal(reaching(fits)).empty());
    CHECK(refusal(reaching(fits + 1)).contains("the document's `focus` commands reach more than 4096 places in all"));
}

// Mutation: let nothing hold the part's scope but what its view reads (the watch never runs, the dialog is ready).
TEST_CASE("ui parts: what a part declares runs though its view reads nothing of it", "[ui][interpreter][parts]") {
    std::string_view const moves = GENERATE("", R"("moves": true, )");
    CAPTURE(moves);
    Harness h;
    std::string const watching =
        R"("w": {)" + std::string{moves} +
        R"("scope": {"watch": [{"on": {"ref": "on"}, "do": [{"set": "shared", "value": "seen"}]}]},
                                     "view": {"kind": "text", "text": "x"}})";
    auto const screen = h.mount(screenOf(
        watching + R"(, "c": {"scope": {"checks": [{"id": "no", "assert": false, "message": "no", "blocking": true}]},
                              "view": {"kind": "text", "text": "x"}})",
        R"({"kind": "place", "part": "w"},
           {"kind": "dialog", "id": "d", "title": "D", "open": true, "children": [{"kind": "place", "part": "c"}]},
           {"kind": "button", "label": "b", "onClick": [{"set": "on", "value": "b"}]})"));
    CHECK(ui::testing::readJson(*screen, R"({"ref": "d.ready"})") == "false");
    h.backend.click(h.find("Button", "label", "b"));
    h.settle();
    CHECK(ui::testing::readJson(*screen, R"({"ref": "shared"})") == R"("seen")");
    CHECK(h.diagnostics.empty());
}

namespace {

/// A part that moves with a field of its own, and a switch for the place before it.
constexpr std::string_view kCard =
    R"("card": {"moves": true, "scope": {"state": {"typed": {"type": "string", "init": ""}}},
    "view": {"kind": "column", "children": [
      {"kind": "textInput", "id": "field", "label": "field", "value": {"ref": "typed"},
       "onChange": [{"set": "typed", "value": {"ref": "event"}}]},
      {"kind": "text", "text": {"ref": "typed"}}]}})";

/// The log's entries that say a widget was taken or destroyed.
std::vector<std::string> moves(Harness const& h) {
    std::vector<std::string> found;
    for (std::string const& line : h.backend.log()) {
        if (line.starts_with("take ") || line.starts_with("destroy ")) {
            found.push_back(line);
        }
    }
    return found;
}

}  // namespace

// Mutations: bind each place's `when` on its own (the card is hidden between the two, or moves twice); build the part
// at each place (the field is another widget); take the last place that holds.
TEST_CASE("ui parts: a part that moves is built once and shown by the first place that holds",
          "[ui][interpreter][parts][moves]") {
    Harness h;
    auto const screen = h.mount(screenOf(kCard, R"({"kind": "column", "testId": "left", "children": [
                     {"kind": "place", "part": "card", "testId": "one", "when": {"fn": "eq", "args": [{"ref": "on"}, "b"]}}]},
                  {"kind": "column", "testId": "right", "children": [
                     {"kind": "place", "part": "card", "testId": "two", "when": {"fn": "ne", "args": [{"ref": "on"}, "c"]}}]},
                  {"kind": "button", "label": "a", "onClick": [{"set": "on", "value": "a"}]},
                  {"kind": "button", "label": "b", "onClick": [{"set": "on", "value": "b"}]},
                  {"kind": "button", "label": "c", "onClick": [{"set": "on", "value": "c"}]},
                  {"kind": "button", "label": "focus", "onClick": [{"focus": "field"}]})"));
    auto const shown = [&h](std::string_view place) {
        return h.backend.prop(h.byTestId("Column", place), "visible") != "false";
    };
    auto const press = [&h](std::string_view label) {
        h.backend.click(h.find("Button", "label", label));
        h.settle();
    };
    int const field = h.find("TextInput", "caption", "field");
    CHECK(h.backend.all("TextInput").size() == 1);
    CHECK_FALSE(shown("one"));
    CHECK(shown("two"));
    press("focus");
    CHECK(h.backend.focused() == field);
    h.backend.edit(field, "half");
    h.settle();

    h.backend.clearLog();
    press("b");
    CHECK(shown("one"));
    CHECK_FALSE(shown("two"));
    CHECK(moves(h).size() == 1);
    CHECK(h.find("TextInput", "caption", "field") == field);
    CHECK(h.backend.prop(field, "text") == "half");
    CHECK(h.backend.focused() == field);

    // No place holds: the card stays where it is, out of sight, and comes back as it was.
    h.backend.clearLog();
    press("c");
    CHECK_FALSE(shown("one"));
    CHECK_FALSE(shown("two"));
    CHECK(moves(h).empty());
    press("a");
    CHECK(shown("two"));
    CHECK(moves(h).size() == 1);
    CHECK(h.backend.prop(field, "text") == "half");
    CHECK(h.diagnostics.empty());
}

// Mutations: let the card go with the place that shows it (the field is destroyed); keep it with no place left (it is
// still there at the end).
TEST_CASE("ui parts: a part that moves lives as long as one of its places", "[ui][interpreter][parts][moves]") {
    Harness h;
    auto const screen = h.mount(screenOf(kCard, R"({"kind": "switch", "on": {"ref": "on"}, "cases": [
                     {"when": "a", "children": [{"kind": "place", "part": "card"}]}]},
                  {"kind": "switch", "on": {"ref": "shared"}, "cases": [
                     {"when": "s", "children": [{"kind": "place", "part": "card", "when": false}]}]},
                  {"kind": "button", "label": "first", "onClick": [{"set": "on", "value": "b"}]},
                  {"kind": "button", "label": "second", "onClick": [{"set": "shared", "value": "t"}]})"));
    int const field = h.find("TextInput", "caption", "field");
    h.backend.edit(field, "half");
    h.settle();
    h.backend.click(h.find("Button", "label", "first"));
    h.settle();
    REQUIRE(h.backend.exists(field));
    CHECK(h.backend.prop(field, "text") == "half");
    h.backend.click(h.find("Button", "label", "second"));
    h.settle();
    CHECK_FALSE(h.backend.exists(field));
    CHECK(h.diagnostics.empty());
}

// Mutation: leave the new place shown when the back end throws (it is empty, beside the one that holds the card).
TEST_CASE("ui parts: a part that a back end cannot move stays whole where it is", "[ui][interpreter][parts][moves]") {
    Harness h;
    auto const screen = h.mount(screenOf(
        kCard,
        R"({"kind": "place", "part": "card", "testId": "one", "when": {"fn": "eq", "args": [{"ref": "on"}, "b"]}},
                  {"kind": "place", "part": "card", "testId": "two"},
                  {"kind": "button", "label": "b", "onClick": [{"set": "on", "value": "b"}]},
                  {"kind": "button", "label": "a", "onClick": [{"set": "on", "value": "a"}]})"));
    int const field = h.find("TextInput", "caption", "field");
    h.backend.edit(field, "half");
    h.settle();
    auto const press = [&h](std::string_view label) {
        h.backend.click(h.find("Button", "label", label));
        h.settle();
    };
    h.backend.refuseTakes(true);
    {
        morph::testing::OwnerProbeRecorder const probe{h.owner.coreExecutor()};
        press("b");
        CHECK(probe.count(morph::reactive::detail::site::kEffectThrew) == 1);
    }
    CHECK(h.backend.prop(h.byTestId("Column", "one"), "visible") == "false");
    CHECK(h.backend.prop(h.byTestId("Column", "two"), "visible") != "false");
    CHECK(h.backend.prop(field, "text") == "half");
    h.backend.refuseTakes(false);
    press("a");
    press("b");
    CHECK(h.backend.prop(h.byTestId("Column", "one"), "visible") != "false");
    CHECK(h.backend.prop(h.byTestId("Column", "two"), "visible") == "false");
    CHECK(h.backend.prop(field, "text") == "half");
}

// Mutation: drop the check a case is about.
TEST_CASE("ui parts: what the loader refuses of a part that moves", "[ui][document][parts][moves]") {
    REQUIRE(refusal(screenOf(kCard, R"({"kind": "place", "part": "card", "when": true})")).empty());
    std::string_view const where =
        "a part that moves is placed in the screen's view, not in a row, a dialog, a drawer or another part";
    for (std::string const over : {"dialog", "drawer"}) {
        CAPTURE(over);
        CHECK(refusal(screenOf(kCard, R"({"kind": ")" + over + R"(", "id": "d", "title": "D", "children": [
                                         {"kind": "place", "part": "card"}]})")) ==
              "/view/children/0/children/0: " + std::string{where});
    }
    CHECK(refusal(screenOf(kCard, R"({"kind": "forEach", "rows": {"lit": []}, "key": {"row": "id"}, "children": [
                                         {"kind": "place", "part": "card"}]})"))
              .ends_with(where));
    CHECK(refusal(screenOf(std::string{kCard} + R"(, "p": {"view": {"kind": "place", "part": "card"}})",
                           R"({"kind": "place", "part": "p"})"))
              .ends_with(where));
    CHECK(refusal(screenOf(kCard, R"({"kind": "place", "part": "card", "visible": true})")) ==
          "/view/children/0/visible: `when` decides whether a part that moves is shown here");
    CHECK(refusal(screenOf(kEntry, R"({"kind": "place", "part": "entry", "args": {"title": "A"}, "when": true})")) ==
          "/view/children/0/when: `when` chooses the place of a part that `moves`; use `visible`");
    CHECK(refusal(screenOf(R"("p": {"moves": true, "params": {"a": "any"}, "view": {"kind": "text", "text": "x"}})",
                           R"({"kind": "place", "part": "p"})")) ==
          "/parts/p/params: a part that moves takes no params, since its places may differ; it reads the screen");
    CHECK(refusal(screenOf(R"("p": {"moves": 1, "view": {"kind": "text", "text": "x"}})",
                           R"({"kind": "place", "part": "p"})")) == "/parts/p/moves: `moves` is true or false");
}

// Mutations: say nothing; say it although a place outside the switch keeps the content.
TEST_CASE("ui parts: places that cannot hand a part over are warned of", "[ui][document][parts][moves]") {
    auto const warned = [](std::string_view more) {
        auto const loaded = ui::loadDocumentText(
            screenOf(kCard, std::string{more} + R"({"kind": "switch", "on": {"ref": "on"}, "cases": [
                     {"when": "a", "children": [{"kind": "place", "part": "card"}]}],
                     "default": [{"kind": "place", "part": "card"}]})"));
        REQUIRE(loaded.has_value());
        std::vector<std::string> paths;
        for (ui::LoadWarning const& warning : loaded->warnings) {
            CHECK(warning.kind == ui::LoadWarningKind::ContentLost);
            paths.push_back(warning.path);
        }
        return paths;
    };
    CHECK(warned("") == Texts{"/view/children/0/default/0"});
    CHECK(warned(R"({"kind": "place", "part": "card", "when": false},)").empty());
}

// Mutation: compare only the cases of one switch.
TEST_CASE("ui parts: places in two switches that change together are warned of", "[ui][document][parts][moves]") {
    auto const warned = [](std::string_view inFirst, std::string_view inSecond) {
        auto const loaded = ui::loadDocumentText(
            screenOf(kCard, std::format(R"({{"kind": "switch", "on": {{"env": "widthClass"}}, "cases": [
                                  {{"when": "compact", "children": [{}]}}]}},
                                {{"kind": "switch", "on": {{"env": "widthClass"}}, "cases": [
                                  {{"when": "expanded", "children": [{}]}}]}})",
                                        inFirst, inSecond)));
        REQUIRE(loaded.has_value());
        return loaded->warnings.size();
    };
    constexpr std::string_view kPlace = R"({"kind": "place", "part": "card"})";
    constexpr std::string_view kText = R"({"kind": "text", "text": "x"})";
    CHECK(warned(kPlace, kPlace) == 1);
    CHECK(warned(kPlace, kText) == 0);
    // One place around the switch that holds the other.
    CHECK(warned(R"({"kind": "place", "part": "card"}, {"kind": "switch", "on": {"ref": "on"}, "cases": [
                       {"when": "a", "children": [{"kind": "place", "part": "card"}]}]})",
                 kText) == 0);
}

// Mutations: write the part under its own id alone, or the args under `props`.
TEST_CASE("ui parts: the builder writes a part and its places", "[ui][author][parts]") {
    namespace author = ui::author;
    author::Screen const screen{"parts", [](author::Scope& scope) {
                                    auto const title =
                                        scope.part("title", {{"text", "string"}}, [](author::DeclScope& own) {
                                            static_cast<void>(own.state("open", true));
                                            return author::text({.text = author::arg<std::string>("text")});
                                        });
                                    return author::column({author::place(title, {{"text", "A"}}),
                                                           author::place(title, {{"text", "B"}}).testId("b")});
                                }};
    auto const written = screen.write();
    REQUIRE(written.has_value());
    auto const loaded = ui::loadDocumentText(written->text);
    INFO(written->text);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->parts.size() == 1);
    ui::Part const& part = loaded->parts.at("title");
    CHECK(part.view->kind == "text");
    CHECK(part.scope.state.front().name == "open");
    CHECK(part.params == std::vector<std::pair<std::string, ui::Type>>{{"text", ui::Type::of(ui::TypeKind::String)}});
    auto const places = loaded->view->nodes("children");
    REQUIRE(places.size() == 2);
    CHECK(places[1]->name("part") == "title");
    CHECK(places[1]->partList("args").front()->prop("text")->literal == ui::Value{std::string{"B"}});
}
