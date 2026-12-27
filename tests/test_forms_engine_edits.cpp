// SPDX-License-Identifier: Apache-2.0

// What a form's fields do with a value that is given to them rather than typed: a cell's edit, a loaded amount the
// draft rounds, an option named by its text, a record that arrives during a save.

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <memory>
#include <morph/forms/engine/form_session.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "forms_engine_support.hpp"

namespace {

using morph::forms::FormSessionOptions;
using morph::forms::SubmitTarget;
using morph::forms::detail::engine::parseJson;
using morph::test::formsengine::Harness;

// One field of each kind a value can be written to.
constexpr std::string_view kKinds = R"({"properties":{
  "count":{"type":["integer","null"],"x-order":0},
  "mass":{"$ref":"#/$defs/q","x-order":1,"x-decimalPlaces":3},
  "name":{"type":"string","x-order":2},
  "on":{"type":"boolean","x-order":3},
  "obj":{"type":["object","null"],"x-order":4,"properties":{"c":{"type":"integer"}}},
  "rows":{"type":"array","x-order":5,"items":{"type":"object","properties":{"x":{"type":"integer"}}}},
  "day":{"type":["string","null"],"format":"date","x-order":6}},
  "$defs":{"q":{"type":["object","null"],"ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"}}},
  "required":[],"x-submitMode":"explicit"})";

// Answers the session's fetches of options with nothing until the test settles them.
void leaveOptionsPending(Harness& harness) {
    harness.server.optionsWith([](auto const&) { return std::nullopt; });
}

constexpr std::string_view kSlot = R"({"properties":{"slot":{"type":["integer","null"],"x-order":0,
  "x-optionsAction":"ListSlots","x-optionValue":"id","x-optionLabel":"name"}},"x-submitMode":"explicit"})";

}  // namespace

// Mutations: write a value as it is given, never read as the field's wire form; empty a field given a value it has no
// draft for.
TEST_CASE("FormSession: an edited value is read in the field's own wire form, or refused", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Kinds", kKinds);
    auto const edit = [&](std::string_view field, std::string_view json) {
        auto const value = parseJson(json);
        REQUIRE(value.has_value());
        auto const done = form->field(field).edit(*value);
        harness.settle();
        return done ? form->field(field).text().peek() : "refused: " + done.error();
    };
    std::string const refused = "refused: it is not a value this field takes";
    CHECK(edit("count", "12") == "12");
    CHECK(edit("count", R"(" 13 ")") == "13");
    CHECK(edit("count", R"("thirteen")") == refused);
    CHECK(edit("count", "true") == refused);
    CHECK(form->field("count").text().peek() == "13");
    CHECK(edit("count", "null").empty());

    CHECK(edit("mass", "1.5") == "1.500");
    CHECK(edit("mass", R"("2.25")") == "2.250");
    CHECK(edit("mass", R"({"num":7,"den":2,"dp":3})") == "3.500");
    CHECK(edit("mass", R"("heavy")") == refused);
    CHECK(edit("mass", "false") == refused);
    CHECK(form->field("mass").text().peek() == "3.500");

    CHECK(edit("name", R"("Ada")") == "Ada");
    CHECK(edit("name", R"("")").empty());
    CHECK(edit("day", R"("2026-07-05")") == "2026-07-05");

    CHECK(edit("obj", "[1]") == "refused: an object field takes a JSON object");
    CHECK(edit("rows", R"({"x":1})") == "refused: a list field takes a JSON array");
    CHECK(edit("obj", R"({"c":4})").empty());
    CHECK(edit("rows", R"([{"x":1},{"x":2}])").empty());
    REQUIRE(form->ready());
    CHECK(form->body()->contains(R"("obj":{"c":4},"rows":[{"x":1},{"x":2}])"));
}

// Mutation: send what the draft reads as for a loaded amount or instant whatever the wire held.
TEST_CASE("FormSession: a loaded value that is no amount or instant is sent as its draft reads",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Kinds", R"({"properties":{
        "sum":{"type":["object","null"],"x-order":0,"x-readonly":true,
               "properties":{"num":{"type":"integer"},"den":{"type":"integer"},"dp":{"type":"integer"}},
               "x-decimalPlaces":2},
        "at":{"type":["string","null"],"format":"date-time","x-order":1},
        "n":{"type":"integer","x-order":2}},"required":[],"x-submitMode":"explicit"})");
    form->prefill(R"({"at":"2026-07-05T14:30:15Z","n":1})");
    harness.settle();
    CHECK(form->body() == R"({"at":"2026-07-05T14:30:15Z","n":1})");
    form->prefill(R"({"at":"2026-07-05T14:30:15.5Z","n":1})");
    harness.settle();
    CHECK(form->body() == R"({"at":"2026-07-05T14:30:15.500Z","n":1})");
}

// Mutation: resolve a member's own key without falling back to its title.
TEST_CASE("FormSession: a list's member takes its label from the catalog, else its title", "[forms-engine][session]") {
    Harness harness;
    FormSessionOptions options;
    options.translations = [](std::string_view key, std::string_view) -> std::optional<std::string> {
        return key == "row.x.label" ? std::optional<std::string>{"Ix"} : std::nullopt;
    };
    constexpr std::string_view kRows = R"({"properties":{"rows":{"type":"array","items":{"type":"object","properties":{
        "x":{"type":"integer","title":"X","x-i18nKey":"row.x","x-order":0},
        "y":{"type":"integer","title":"Y","x-i18nKey":"row.y","x-order":1},
        "z":{"type":"integer","title":"Z","x-order":2}}}}},"x-submitMode":"explicit"})";
    auto const translated = harness.session("Rows", kRows, std::move(options));
    auto const plain = harness.session("Rows", kRows);
    auto const labels = [](auto const& form) {
        std::string out;
        for (auto const& member : form->field("rows").spec().children) {
            out += form->field("rows").memberLabel(member) + ";";
        }
        return out;
    };
    CHECK(labels(translated) == "Ix;Y;Z;");
    CHECK(labels(plain) == "X;Y;Z;");
}

// Mutation: let an object the person can edit nothing of never be blank, or always.
TEST_CASE("FormSession: an object of read-only members is blank when it was loaded without any",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Fixed", R"({"properties":{
        "sums":{"type":["object","null"],"x-order":0,"properties":{
            "a":{"type":["integer","null"],"x-readonly":true},"b":{"type":["integer","null"],"x-readonly":true}}}},
        "x-submitMode":"explicit"})");
    CHECK(form->field("sums").blank());
    form->prefill(R"({"sums":{"a":1}})");
    harness.settle();
    CHECK_FALSE(form->field("sums").blank());
    CHECK(form->body() == R"({"sums":{"a":1}})");
}

// Mutation: answer a row's refetch with the reply its rows share (ListB is asked once).
TEST_CASE("FormSession: options are asked again in every object and row that has them", "[forms-engine][session]") {
    Harness harness;
    harness.server.optionsWith(
        [](auto const&) { return std::optional<std::string>{R"([{"id":1,"name":"One"},{"id":2,"name":"Two"}])"}; });
    auto const form = harness.session("Nested", R"({"properties":{
        "obj":{"type":["object","null"],"x-order":0,"properties":{"a":{"type":["integer","null"],
            "x-optionsAction":"ListA","x-optionValue":"id","x-optionLabel":"name"}}},
        "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{"b":{"type":["integer","null"],
            "x-optionsAction":"ListB","x-optionValue":"id","x-optionLabel":"name"}}}}},"x-submitMode":"explicit"})");
    form->prefill(R"({"obj":{"a":1},"rows":[{"b":2},{"b":1}]})");
    harness.settle();
    form->field("rows[0].b").openOptions();
    form->field("rows[1].b").openOptions();
    harness.settle();
    auto const asked = [&](std::string_view action) {
        std::size_t count = 0;
        for (auto const& call : harness.server.fetches()) {
            count += call.action == action ? 1U : 0U;
        }
        return count;
    };
    std::size_t const before = asked("ListA");
    std::size_t const beforeRow = asked("ListB");
    REQUIRE(before >= 1);
    REQUIRE(beforeRow >= 1);
    form->reloadOptions();
    harness.settle();
    CHECK(asked("ListA") == before + 1);
    CHECK(asked("ListB") == beforeRow + 1);
    CHECK(form->body() == R"({"obj":{"a":1},"rows":[{"b":2},{"b":1}]})");
}

// Mutations: take a spelled option although something else was entered while the options were fetched; look for the
// value alone, not the label.
TEST_CASE("FormSession: an option named by a text is taken once its options arrive", "[forms-engine][session]") {
    Harness harness;
    leaveOptionsPending(harness);
    auto const form = harness.session("Slot", kSlot);
    harness.settle();
    REQUIRE(harness.server.fetches().size() == 1);
    auto& slot = form->field("slot");
    constexpr std::string_view kOptions = R"([{"id":1,"name":"One"},{"id":2,"name":"Two"}])";

    SECTION("by its label, once they arrive") {
        slot.chooseSpelled("Two", "7");
        CHECK(slot.text().peek() == "7");
        harness.server.resolveFetch(0, std::string{kOptions});
        harness.settle();
        CHECK(slot.text().peek() == "2");
        slot.chooseSpelled("One", "7");
        CHECK(slot.text().peek() == "1");
    }
    SECTION("something else entered since stays") {
        slot.chooseSpelled("Two", "7");
        slot.text().set("1");
        harness.server.resolveFetch(0, std::string{kOptions});
        harness.settle();
        CHECK(slot.text().peek() == "1");
    }
    SECTION("a text no option has leaves nothing chosen") {
        slot.chooseSpelled("Three", "7");
        harness.server.resolveFetch(0, std::string{kOptions});
        harness.settle();
        CHECK(slot.text().peek().empty());
    }
}

// Mutation: judge a read-only selection against the options (it is blanked, and nobody can choose another).
TEST_CASE("FormSession: a read-only selection the options no longer list stays", "[forms-engine][session]") {
    Harness harness;
    harness.server.optionsWith([](auto const&) { return std::optional<std::string>{R"([{"id":1,"name":"One"}])"}; });
    auto const form = harness.session("Slot", R"({"properties":{
        "slot":{"type":["integer","null"],"x-order":0,"x-readonly":true,
            "x-optionsAction":"ListSlots","x-optionValue":"id","x-optionLabel":"name"},
        "own":{"type":["integer","null"],"x-order":1,
            "x-optionsAction":"ListOwn","x-optionValue":"id","x-optionLabel":"name"}},"x-submitMode":"explicit"})");
    form->prefill(R"({"slot":9,"own":9})");
    harness.settle();
    CHECK(form->field("slot").text().peek() == "9");
    CHECK(form->field("own").text().peek().empty());
}

// Mutation: rewrite a list or an instant of the top level alone when the formats change.
TEST_CASE("FormSession: a change of number format rewrites the lists inside objects and rows",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Lists", R"({"properties":{
        "obj":{"type":["object","null"],"x-order":0,"properties":{"xs":{"type":"array","items":{"type":"number"}}}},
        "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{
            "ys":{"type":"array","items":{"type":"number"}}}}},
        "at":{"type":["string","null"],"format":"date-time","x-order":2}},"required":[],"x-submitMode":"explicit"})");
    std::string const record = R"({"obj":{"xs":[1.5]},"rows":[{"ys":[2.5,3]}],"at":"2026-07-05T14:30:00Z"})";
    form->prefill(record);
    harness.settle();
    form->setFormat({.decimalSeparator = ",", .groupSeparator = {}}, {}, {}, 120);
    harness.settle();
    CHECK(form->field("obj.xs").text().peek() == "1,5");
    CHECK(form->field("rows[0].ys").text().peek() == "2,5; 3");
    CHECK(form->field("at").text().peek().contains("16:30"));
    CHECK(form->body() == record);
}

// Mutations: hold back what the record says of a field alone when the record leaves it out; keep it for a field that
// was typed in again.
TEST_CASE("FormSession: a record that leaves a member out during its save clears it once the save succeeds",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });
    auto const form = harness.session("Note", R"({"properties":{"code":{"type":"string","x-order":0},
        "note":{"type":["string","null"],"x-order":1}},"required":["code"]})");
    form->prefill(R"({"code":"a","note":"n"})");
    harness.settle();
    harness.type(*form, "note", "typed");
    REQUIRE(harness.server.submits().size() == 1);
    form->refill(R"({"code":"a"})");
    harness.settle();
    CHECK(form->field("note").text().peek() == "typed");
    harness.server.resolveSubmit(0, "{}");
    harness.settle();
    CHECK(form->field("note").text().peek().empty());
    CHECK_FALSE(form->edited());
}

// Mutation: send an edit that waited through the target of the record shown when it is sent.
TEST_CASE("FormSession: an edit that waits is sent to the record it was made on", "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });
    std::string shown = "first";
    std::string sent;
    FormSessionOptions options;
    options.target = [&] {
        return SubmitTarget{.id = shown,
                            .submit = [&sent, to = shown, server = harness.server.submitter()](std::string_view action,
                                                                                               std::string body) {
                                sent += to + ":" + body + ";";
                                return server(action, std::move(body));
                            }};
    };
    auto const form =
        harness.session("Note", R"({"properties":{"n":{"type":"integer"}},"required":["n"]})", std::move(options));
    form->prefill(R"({"n":1})");
    harness.settle();
    harness.type(*form, "n", "2");
    REQUIRE(harness.server.submits().size() == 1);
    std::string const direct = std::exchange(sent, std::string{});
    // Typed twice while the first save is out, then the form shows another record.
    harness.type(*form, "n", "3");
    harness.type(*form, "n", "4");
    (*form).reset();
    shown = "second";
    form->prefill(R"({"n":10})");
    harness.settle();
    CHECK(harness.server.submits().size() == 1);
    harness.server.resolveSubmit(0, "{}");
    harness.settle();
    CHECK(sent == R"(first:{"n":4};)");
    REQUIRE(harness.server.submits().size() == 2);
    harness.server.resolveSubmit(1, "{}");
    harness.settle();
    CHECK(form->field("n").text().peek() == "10");
    CHECK_FALSE(form->edited());
    CHECK(direct.size() <= sent.size());
}

// Mutation: measure the draft, not the value that is sent.
TEST_CASE("FormSession: a value longer than the model's bound is an error of its field", "[forms-engine][session]") {
    Harness harness;
    auto model = morph::test::formsengine::modelOf(
        "Bound", R"({"properties":{"s":{"type":"string"}},"required":["s"],"x-submitMode":"explicit"})");
    model.boundValues(6);
    morph::forms::FormSession form{harness.rt, std::move(model), harness.server.submitter(), {}, {}};
    harness.type(form, "s", "four");
    CHECK(form.ready());
    harness.type(form, "s", "fiver");
    CHECK_FALSE(form.ready());
    CHECK(form.field("s").error().get().has_value());
}

// Mutation: a load during a submission not counted as what was sent -> the field is an edit once the submission
// succeeds, the next refill leaves it, and a revert puts the older value back.
TEST_CASE("FormSession: a field the record loads during a submission is no edit after it", "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });
    auto const form = harness.session("Note", R"({"properties":{"name":{"type":"string","x-order":0},
        "version":{"type":["integer","null"],"x-order":1}},"required":["name"],"x-submitMode":"explicit"})");
    form->prefill(R"({"name":"a","version":1})");
    harness.settle();
    harness.type(*form, "name", "b");
    form->submit();
    harness.settle();
    REQUIRE(harness.server.submits().size() == 1);
    // The record as the write left it, before the write is answered.
    form->refill(R"({"name":"b","version":2})");
    harness.settle();
    SECTION("the submission succeeds") {
        harness.server.resolveSubmit(0, "{}");
        harness.settle();
        CHECK(form->field("version").text().peek() == "2");
        CHECK_FALSE(form->edited());
        form->refill(R"({"name":"b","version":3})");
        harness.settle();
        CHECK(form->field("version").text().peek() == "3");
        form->revert("version");
        harness.settle();
        CHECK(form->field("version").text().peek() == "3");
        CHECK(form->body().value_or("") == R"({"name":"b","version":3})");
    }
    SECTION("the submission fails: what was sent stays an edit, what was loaded does not become one") {
        harness.server.rejectSubmit(0, "no");
        harness.settle();
        CHECK(form->edited());
        form->refill(R"({"name":"a","version":3})");
        harness.settle();
        CHECK(form->field("name").text().peek() == "b");
        CHECK(form->field("version").text().peek() == "3");
    }
    SECTION("the loaded field is typed into before the reply: it is an edit") {
        harness.type(*form, "version", "9");
        harness.server.resolveSubmit(0, "{}");
        harness.settle();
        CHECK(form->edited());
        form->refill(R"({"name":"b","version":3})");
        harness.settle();
        CHECK(form->field("version").text().peek() == "9");
    }
}
