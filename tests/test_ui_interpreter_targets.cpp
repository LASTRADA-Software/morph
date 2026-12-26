// SPDX-License-Identifier: Apache-2.0

// Which record a call goes to when the document picks another one meanwhile: a form's prefill under a new key, an edit
// an automatic form holds back, a mutation that waits its turn, an upload, a refetch after the key moved, and a
// collection whose model alias names another instance.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

/// A screen over a keyed model, the record picked by the buttons `one`, `two` and `none`, around @p rest.
std::string keyed(std::string_view queries, std::string_view children) {
    return std::string{R"({ "vocab": "ui/1", "id": "keyed",
      "models": { "rec": { "type": "Lims_SampleModel", "instance": { "ref": "picked" } } },
      "state": { "picked": { "type": "int?", "init": 1 } }, )"} +
           std::string{queries} + R"( "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "one", "label": "1", "onClick": [ { "set": "picked", "value": 1 } ] },
        { "kind": "button", "testId": "two", "label": "2", "onClick": [ { "set": "picked", "value": 2 } ] },
        { "kind": "button", "testId": "none", "label": "0", "onClick": [ { "set": "picked", "value": null } ] }, )" +
           std::string{children} + " ] } }";
}

void press(Harness& h, std::string_view testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

constexpr std::string_view kNoteQuery =
    R"("queries": { "loaded": { "model": "rec", "action": "Lims_ReadNote", "body": { "obj": {} } } },)";

std::string noteForm(std::string_view more) {
    return std::string{R"({ "kind": "form", "id": "f", "model": "rec", "action": "Push_ResetForm", )"} +
           std::string{more} + R"( "key": { "ref": "picked" }, "prefill": { "query": "loaded" } })";
}

std::string note(Harness const& h) { return h.backend.prop(h.byTestId("TextInput", "field_note"), "text"); }

}  // namespace

// Mutations: drop `carried()` from the prefill effect (record 1's text shows under record 2); keep the form when the
// key moves and no value is there (the same, once the read fails).
TEST_CASE("form node: under a new key the form is blank until that record's own value is there",
          "[ui][interpreter][forms][targets]") {
    Harness h;
    auto const screen = h.mount(keyed(kNoteQuery, noteForm(R"("submit": "explicit",)")));
    h.reply(h.dispatcher.last("Lims_ReadNote"), R"({"note":"first"})");
    REQUIRE(note(h) == "first");
    press(h, "two");
    CHECK(note(h).empty());
    SECTION("the value loads the form") {
        h.reply(h.dispatcher.last("Lims_ReadNote"), R"({"note":"second"})");
        CHECK(note(h) == "second");
    }
    SECTION("a failed read leaves it blank") {
        h.fail(h.dispatcher.last("Lims_ReadNote"));
        CHECK(note(h).empty());
    }
}

// Mutation: read the key untracked in the prefill effect (the text typed for record 1 stays under record 2).
TEST_CASE("form node: a new key loads the form again when both records hold the same values",
          "[ui][interpreter][forms][targets]") {
    Harness h;
    auto const screen =
        h.mount(keyed(R"("let": { "blank": { "obj": { "note": "" } } },)",
                      R"({ "kind": "form", "id": "f", "model": "rec", "action": "Push_ResetForm", "submit": "explicit",
                   "key": { "ref": "picked" }, "prefill": { "ref": "blank" } })"));
    h.backend.edit(h.byTestId("TextInput", "field_note"), "for one");
    h.settle();
    press(h, "two");
    CHECK(note(h).empty());
}

// Mutations: drop `holdUnsent` from `prefill` (the second edit is never sent); send the held edit through the
// session's own submitter (it goes to record 2).
TEST_CASE("form node: an automatic form's edit that waits for the save in flight goes to the record it was made on",
          "[ui][interpreter][forms][targets]") {
    Harness h;
    std::optional<std::unique_ptr<ui::Screen>> screen;
    bool reloaded = false;
    SECTION("the next record's values load meanwhile") {
        reloaded = true;
        screen = h.mount(keyed(kNoteQuery, noteForm(R"("submit": "auto",)")));
        h.reply(h.dispatcher.last("Lims_ReadNote"), R"({"note":"first"})");
    }
    SECTION("the form is not loaded again") {
        screen = h.mount(keyed(
            "", R"({ "kind": "form", "id": "f", "model": "rec", "action": "Push_ResetForm", "submit": "auto" })"));
    }
    int const input = h.byTestId("TextInput", "field_note");
    h.backend.edit(input, "a");
    h.settle();
    REQUIRE(h.dispatcher.count("Push_ResetForm") == 1);
    std::size_t const first = h.dispatcher.last("Push_ResetForm");
    h.backend.edit(input, "ab");
    h.settle();
    REQUIRE(h.dispatcher.count("Push_ResetForm") == 1);
    press(h, "two");
    if (reloaded) {
        h.reply(h.dispatcher.last("Lims_ReadNote"), R"({"note":"second"})");
    }
    h.reply(first, "{}");
    REQUIRE(h.dispatcher.count("Push_ResetForm") == 2);
    auto const& held = h.dispatcher.calls.at(h.dispatcher.last("Push_ResetForm"));
    CHECK(held.instanceKey == "1");
    CHECK(held.body == R"({"note":"ab"})");
    h.reply(h.dispatcher.last("Push_ResetForm"), "{}");
    CHECK(h.dispatcher.count("Push_ResetForm") == 2);
    if (reloaded) {
        CHECK(note(h) == "second");
    }
}

// Mutation: send a waiting run through the alias's instance at its turn (record 1's body goes to record 2).
TEST_CASE("mutations: a serial run that waits goes to the instance it was started for",
          "[ui][interpreter][mutations][targets]") {
    Harness h;
    auto const screen = h.mount(keyed(
        R"("mutations": { "save": { "model": "rec", "action": "Lims_Save", "concurrency": "serial",
                                    "body": { "obj": { "id": { "ref": "picked" } } } } },)",
        R"({ "kind": "button", "testId": "save", "label": "s", "onClick": [ { "run": "save" } ] })"));
    press(h, "save");
    press(h, "save");
    REQUIRE(h.dispatcher.count("Lims_Save") == 1);
    press(h, "two");
    h.reply(h.dispatcher.last("Lims_Save"), "{}");
    REQUIRE(h.dispatcher.count("Lims_Save") == 2);
    auto const& second = h.dispatcher.calls.at(h.dispatcher.last("Lims_Save"));
    CHECK(second.instanceKey == "1");
    CHECK(second.body == R"({"id":1})");
}

// Mutation: evaluate the mutation's declared body when the upload ends (the file is attached to record 2).
TEST_CASE("mutations: an upload's mutation is for the record picked when the upload started",
          "[ui][interpreter][mutations][targets]") {
    Harness h;
    auto const screen = h.mount(keyed(
        R"("mutations": { "attach": { "model": "rec", "action": "Lims_Attach",
                                      "body": { "obj": { "id": { "ref": "picked" } } } } },)",
        R"({ "kind": "button", "testId": "up", "label": "u",
             "onClick": [ { "upload": "/tmp/a.csv", "to": "attach", "as": "ref", "id": "u" } ] })"));
    press(h, "up");
    REQUIRE(h.host.uploadDone);
    press(h, "two");
    h.host.uploadDone(ui::Value{"stored"});
    h.settle();
    REQUIRE(h.dispatcher.count("Lims_Attach") == 1);
    auto const& sent = h.dispatcher.calls.at(h.dispatcher.last("Lims_Attach"));
    CHECK(sent.instanceKey == "1");
    CHECK(sent.body == R"({"id":1,"ref":"stored"})");
}

// Mutation: fetch the entry the query holds instead of its present key's (record 2's reply is cached as record 1's).
TEST_CASE("queries: a refetch after a set that moved the key fetches the new key", "[ui][interpreter][targets]") {
    Harness h;
    auto const screen = h.mount(keyed(kNoteQuery, R"({ "kind": "button", "testId": "both", "label": "b",
                         "onClick": [ { "set": "picked", "value": 2 }, { "refetch": "loaded" } ] })"));
    h.reply(h.dispatcher.last("Lims_ReadNote"), R"({"note":"first"})");
    press(h, "both");
    REQUIRE(h.dispatcher.count("Lims_ReadNote") == 2);
    std::size_t const second = h.dispatcher.last("Lims_ReadNote");
    CHECK(h.dispatcher.calls.at(second).instanceKey == "2");
    h.reply(second, R"({"note":"second"})");
    CHECK(readJson(*screen, R"({"query":"loaded"})") == R"({"note":"second"})");
    press(h, "one");
    CHECK(readJson(*screen, R"({"query":"loaded"})") == R"({"note":"first"})");
}

// Mutations: drop the effect on the alias's token (record 1's rows stay); show the last reply until the new one is
// there.
TEST_CASE("collection node: another instance's rows replace the ones listed, with nothing kept of the open row",
          "[ui][interpreter][collections][targets]") {
    Harness h;
    auto const screen =
        h.mount(keyed("", R"({ "kind": "collection", "id": "c", "model": "rec", "action": "Lims_ListSamples" })"));
    REQUIRE(h.dispatcher.count("Lims_ListSamples") == 1);
    h.reply(h.dispatcher.last("Lims_ListSamples"), R"([{"id":5,"name":"of one"}])");
    REQUIRE(h.backend.find("Text", "text", "of one").has_value());
    press(h, "two");
    CHECK_FALSE(h.backend.find("Text", "text", "of one").has_value());
    REQUIRE(h.dispatcher.count("Lims_ListSamples") == 2);
    std::size_t const second = h.dispatcher.last("Lims_ListSamples");
    CHECK(h.dispatcher.calls.at(second).instanceKey == "2");
    h.reply(second, R"([{"id":5,"name":"of two"}])");
    CHECK(h.backend.find("Text", "text", "of two").has_value());
    press(h, "none");
    CHECK_FALSE(h.backend.find("Text", "text", "of two").has_value());
    CHECK(h.dispatcher.count("Lims_ListSamples") == 2);
    press(h, "one");
    CHECK(h.dispatcher.count("Lims_ListSamples") == 3);
}

// Mutation: leave the draft as typed when the formatting changes (the next key makes 1.234 a thousand times too
// large).
TEST_CASE("inputs: an entry its value took is shown in the new language after a locale change",
          "[ui][interpreter][inputs][targets]") {
    Harness h;
    auto const screen =
        h.mount(R"({ "vocab": "ui/1", "id": "amount", "state": { "amount": { "type": "decimal?", "init": null } },
      "view": { "kind": "textInput", "testId": "amount", "value": { "ref": "amount" },
                "onChange": [ { "set": "amount", "value": { "fn": "parseDecimal", "args": [ { "ref": "event" } ] } } ] } })");
    int const input = h.byTestId("TextInput", "amount");
    h.backend.edit(input, "1.23");
    h.settle();
    REQUIRE(h.backend.prop(input, "text") == "1.23");
    h.session.setLocale("de");
    h.settle();
    CHECK(h.backend.prop(input, "text") == "1,23");
}

// Mutations: declare the case's element as one of its own (the choice made in the compact layout is not the screen's);
// share it by id alone (the second section's input shows the other one's text).
TEST_CASE("switch node: an element both the default and a case lay out is one element",
          "[ui][interpreter][switch][targets]") {
    constexpr std::string_view kSwitch =
        R"({ "vocab": "ui/1", "id": "widths", "state": { "narrow": { "init": false } },
      "view": { "kind": "column", "children": [
        { "kind": "button", "testId": "flip", "label": "f",
          "onClick": [ { "set": "narrow", "value": { "fn": "not", "args": [ { "ref": "narrow" } ] } } ] },
        { "kind": "text", "testId": "read", "text": { "fn": "format", "args": [ "[{0}]", { "ref": "note.value" } ] } },
        { "kind": "switch", "on": { "ref": "narrow" },
          "cases": [ { "when": true, "children": [ { "kind": "textInput", "id": "note", "testId": "narrowNote"%CASE% } ] } ],
          "default": [ { "kind": "textInput", "id": "note", "testId": "wideNote" } ] } ] } })";
    auto const with = [&](std::string_view more) {
        std::string text{kSwitch};
        return text.replace(text.find("%CASE%"), 6, more);
    };
    SECTION("the same element") {
        Harness h;
        auto const screen = h.mount(with(""));
        h.backend.edit(h.byTestId("TextInput", "wideNote"), "wide");
        h.settle();
        press(h, "flip");
        CHECK(h.backend.prop(h.byTestId("TextInput", "narrowNote"), "text") == "wide");
        h.backend.edit(h.byTestId("TextInput", "narrowNote"), "narrow");
        h.settle();
        CHECK(h.text("read") == "[narrow]");
    }
    SECTION("an input over another value is its own") {
        Harness h;
        auto const screen = h.mount(with(R"(, "value": "own")"));
        h.backend.edit(h.byTestId("TextInput", "wideNote"), "wide");
        h.settle();
        press(h, "flip");
        CHECK(h.backend.prop(h.byTestId("TextInput", "narrowNote"), "text") == "own");
    }
}
