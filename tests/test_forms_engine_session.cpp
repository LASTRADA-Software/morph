// SPDX-License-Identifier: Apache-2.0

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <morph/forms/engine/form_session.hpp>
#include <morph/reactive/signal.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "forms_engine_support.hpp"

namespace {

using morph::forms::FieldState;
using morph::forms::FormSessionOptions;
using morph::test::formsengine::Harness;

constexpr std::string_view kProbe = R"({"type":"object","properties":{
  "slot":{"type":["integer","null"],"x-order":0},
  "mass":{"$ref":"#/$defs/q","x-order":1,"x-decimalPlaces":3,
          "x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000}]},
  "when":{"type":["string","null"],"format":"date-time","x-order":2}},
  "$defs":{"q":{"type":["object","null"],"ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"}}},
  "required":["slot","mass","when"]})";

constexpr std::string_view kTwoInts =
    R"({"properties":{"a":{"type":"integer","x-order":0},"b":{"type":"integer","x-order":1}},"required":["a","b"]})";

}  // namespace

TEST_CASE("FormSession: readiness gates on required fields, precision and date syntax; the body is byte-exact",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Probe", kProbe);
    CHECK_FALSE(form->ready());
    harness.type(*form, "slot", "4");
    harness.type(*form, "when", "2026-07-05T14:30");
    CHECK_FALSE(form->ready());
    harness.type(*form, "mass", "2650.5");
    REQUIRE(form->ready());
    CHECK(form->body() == R"({"slot":4,"mass":{"num":2650500,"den":1000,"dp":3},"when":"2026-07-05T14:30:00Z"})");
    harness.type(*form, "mass", "2650.5001");
    CHECK_FALSE(form->ready());
    CHECK_FALSE(form->body().has_value());
    CHECK(form->field("mass").error().get()->code == "too-precise");
    harness.type(*form, "mass", "2650.5");
    harness.type(*form, "when", "not-a-date");
    CHECK_FALSE(form->ready());
    harness.type(*form, "when", "2026-07-05T14:30:15");
    CHECK(form->ready());
    form->field("mass").switchUnit(1);
    harness.settle();
    CHECK(form->field("mass").text().peek() == "2650500.0");
    CHECK(form->body() == R"({"slot":4,"mass":{"num":26505000,"den":10000,"dp":3},"when":"2026-07-05T14:30:15Z"})");
}

TEST_CASE("FormSession: automatic mode submits once when the body becomes valid, and again only when it changes",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    harness.type(*form, "a", "3");
    CHECK(harness.server.submits().empty());
    harness.type(*form, "b", "4");
    REQUIRE(harness.server.submits().size() == 1);
    CHECK(harness.server.submits()[0].action == "TestAction");
    CHECK(harness.server.lastBody() == R"({"a":3,"b":4})");
    CHECK(form->lastReply() == R"({"ok":true})");
    harness.type(*form, "b", "4");
    CHECK(harness.server.submits().size() == 1);
    harness.type(*form, "b", "5");
    CHECK(harness.server.submits().size() == 2);
}

TEST_CASE("FormSession: explicit mode submits only on submit(), and only while ready", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session(
        "CFR_BookRoom",
        R"({"properties":{"name":{"type":"string","x-order":0}},"required":["name"],"x-submitMode":"explicit"})");
    CHECK(form->model().submitMode() == morph::forms::SubmitMode::Explicit);
    form->submit();
    harness.settle();
    CHECK(harness.server.submits().empty());
    harness.type(*form, "name", "Alice");
    CHECK(form->ready());
    CHECK(harness.server.submits().empty());
    form->submit();
    harness.settle();
    REQUIRE(harness.server.submits().size() == 1);
    CHECK(harness.server.lastBody() == *form->body());
}

TEST_CASE("FormSession: a ready form with nothing to type submits as constructed", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Test_UnknownRuleKind",
                                      R"({"properties":{"email":{"type":["string","null"],"x-order":0}},"required":[],
          "x-rules":[{"kind":"quantumEntangled","fields":["email"]}]})");
    harness.settle();
    CHECK(form->ready());
    CHECK(harness.server.submits().size() == 1);
}

TEST_CASE("FormSession: prefilling a complete payload never submits; the next user edit does",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    form->prefill(R"({"a":1,"b":2})");
    harness.settle();
    CHECK(form->ready());
    CHECK(harness.server.submits().empty());
    form->assign("b", "7");
    harness.settle();
    CHECK(form->body() == R"({"a":1,"b":7})");
    CHECK(harness.server.submits().empty());
    harness.type(*form, "a", "9");
    REQUIRE(harness.server.submits().size() == 1);
    CHECK(harness.server.lastBody() == R"({"a":9,"b":7})");
}

// Mutation: drop assign's reload of the field's loaded cells -> `modified` still reports the assigned field.
TEST_CASE("FormSession: an assigned value counts as loaded, so the field reads as unmodified",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    form->prefill(R"({"a":1,"b":2})");
    harness.settle();
    std::uint64_t const loads = form->loadGeneration();
    form->assign("b", "7");
    harness.settle();
    CHECK_FALSE(form->modified("b"));
    CHECK(form->loadGeneration() > loads);
    CHECK_FALSE(form->modified("a"));
}

// Mutation: make refill load every field (as prefill does) -> the typed "9" is replaced by the record's 1.
TEST_CASE("FormSession: refill keeps the fields the user changed since the last load, and loads the rest",
          "[forms-engine][session]") {
    Harness harness;
    // Every save stays in flight, so what it sent stays an edit and the refills below judge it as one.
    harness.server.replyWith([](morph::test::formsengine::Call const&) { return std::optional<std::string>{}; });
    auto const form = harness.session("TestAction", kTwoInts);
    harness.type(*form, "a", "9");
    form->refill(R"({"a":1,"b":2})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "9");
    CHECK(form->field("b").text().peek() == "2");
    // The record completed a body that carries the typed "9", which was never sent: it is saved now.
    REQUIRE(harness.server.submits().size() == 1);
    CHECK(harness.server.lastBody() == R"({"a":9,"b":2})");
    // A field it loaded counts as loaded, so the next value of the record loads it again.
    form->refill(R"({"a":1,"b":3})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "9");
    CHECK(form->field("b").text().peek() == "3");
    // A programmatic value is not an edit.
    form->assign("a", "4");
    form->refill(R"({"a":5,"b":3})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "5");
    // prefill loads every field, edited or not.
    harness.type(*form, "b", "8");
    form->prefill(R"({"a":6,"b":7})");
    harness.settle();
    CHECK(form->field("b").text().peek() == "7");
    // The loads sent nothing of their own; the "8" waited for the save in flight and is sent after it, for the record
    // it was typed on.
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    REQUIRE(harness.server.submits().size() == 2);
    CHECK(harness.server.lastBody() == R"({"a":5,"b":8})");
}

// Mutation: leave the baseline where the last load put it -> the saved "9" counts as an edit and the record's 5 is
// lost.
TEST_CASE("FormSession: a field saved by explicit submit takes the record's later value", "[forms-engine][session]") {
    Harness harness;
    auto const form =
        harness.session("TestAction",
                        R"({"properties":{"a":{"type":"integer","x-order":0},"b":{"type":"integer","x-order":1}},
            "required":["a","b"],"x-submitMode":"explicit"})");
    harness.type(*form, "a", "9");
    harness.type(*form, "b", "2");
    form->submit();
    harness.settle();
    REQUIRE(form->successCount() == 1);
    form->refill(R"({"a":5,"b":6})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "5");
    CHECK(form->field("b").text().peek() == "6");
}

// Mutation: take each field's text at the success as saved, rather than what was sent -> the "7" typed while the save
// was in flight is replaced.
TEST_CASE("FormSession: a field edited while its save was in flight keeps the edit", "[forms-engine][session]") {
    Harness harness;
    auto const form =
        harness.session("TestAction",
                        R"({"properties":{"a":{"type":"integer","x-order":0},"b":{"type":"integer","x-order":1}},
            "required":["a","b"],"x-submitMode":"explicit"})");
    harness.type(*form, "a", "9");
    harness.type(*form, "b", "2");
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    form->submit();
    harness.settle();
    harness.type(*form, "a", "7");
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    REQUIRE(form->successCount() == 1);
    form->refill(R"({"a":5,"b":6})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "7");
    CHECK(form->field("b").text().peek() == "6");
}

// Mutation: accept what was sent whatever the field holds now -> the record loaded while the save was in flight counts
// as an edit, and its later value is refused.
TEST_CASE("FormSession: a record loaded while a save was in flight takes its later values",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session(
        "TestAction",
        R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"],"x-submitMode":"explicit"})");
    harness.type(*form, "a", "9");
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    form->submit();
    harness.settle();
    form->prefill(R"({"a":1})");
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    REQUIRE(form->successCount() == 1);
    form->refill(R"({"a":5})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "5");
}

// Mutation: leave a saved automatic field an edit forever -> another client's value never reaches it.
TEST_CASE("FormSession: an automatic form's saved field takes the record's later value", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    harness.type(*form, "a", "9");
    harness.type(*form, "b", "2");
    REQUIRE(form->successCount() == 1);
    // The explicit trigger, which an automatic form also has, ends an edit the same way.
    form->submit();
    harness.settle();
    REQUIRE(form->successCount() == 2);
    form->refill(R"({"a":5,"b":6})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "5");
    CHECK(form->field("b").text().peek() == "6");
}

// Mutation: load the record's form of the saved value -> `1` becomes `1.000` under the cursor.
TEST_CASE("FormSession: an automatic form's saved field keeps its text when the record echoes the same value",
          "[forms-engine][session]") {
    constexpr std::string_view kNumber =
        R"({"properties":{"mass":{"type":["object","null"],"x-decimalPlaces":3,)"
        R"("ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},"x-order":0}},"required":["mass"]})";
    Harness harness;
    auto const form = harness.session("TestAction", kNumber);
    harness.type(*form, "mass", "1");
    REQUIRE(form->successCount() == 1);
    form->refill(R"({"mass":{"num":1,"den":1,"dp":3}})");
    harness.settle();
    CHECK(form->field("mass").text().peek() == "1");
    form->refill(R"({"mass":{"num":5,"den":2,"dp":3}})");
    harness.settle();
    CHECK(form->field("mass").text().peek() == "2.500");
}

// Mutation: end the edit of a field changed after the save was sent -> the record's value replaces what was typed.
TEST_CASE("FormSession: an automatic form's field typed after the save was sent stays an edit",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    harness.type(*form, "a", "9");
    harness.type(*form, "b", "2");
    harness.type(*form, "a", "12");
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    REQUIRE(form->successCount() >= 1);
    form->refill(R"({"a":5,"b":6})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "12");
}

// Mutation: advance the baseline when the save is sent rather than when it succeeds -> a refused save loses what was
// typed to the next refill.
TEST_CASE("FormSession: a refused save stays an edit", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session(
        "TestAction",
        R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"],"x-submitMode":"explicit"})");
    harness.type(*form, "a", "9");
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    form->submit();
    harness.settle();
    harness.server.rejectSubmit(0, "refused");
    harness.settle();
    REQUIRE(form->lastError() != nullptr);
    form->refill(R"({"a":5})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "9");
}

TEST_CASE("FormSession: reset clears every draft and does not submit a form that stays ready",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session(
        "ResetResubmit", R"({"properties":{"note":{"type":["string","null"],"x-order":0}},"required":[]})");
    harness.type(*form, "note", "hello");
    auto const before = harness.server.submits().size();
    (*form).reset();
    harness.settle();
    CHECK(form->ready());
    CHECK(form->field("note").text().peek().empty());
    CHECK(harness.server.submits().size() == before);
}

TEST_CASE("FormSession: a stored payload round-trips, absent members start blank, the unit resets",
          "[forms-engine][session]") {
    Harness harness;
    constexpr std::string_view kSample =
        R"({"$defs":{"double":{"type":"number"},"int64_t":{"type":"integer"}},"properties":{
      "id":{"$ref":"#/$defs/int64_t","x-order":0},
      "density":{"type":["object","null"],"ExtUnits":{"unitAscii":"kg_per_m3","unitUnicode":"kg/m³"},"x-decimalPlaces":2,"x-order":1,
                 "x-unitAlternatives":[{"id":"g_per_cm3","display":"g/cm³","decimals":5,"num":1000,"den":1}]},
      "temperature":{"$ref":"#/$defs/double","x-order":2},
      "takenAt":{"type":"string","format":"date-time","x-order":3},
      "done":{"type":"boolean","x-order":4},
      "role":{"type":"string","oneOf":[{"title":"A","const":"A"},{"title":"B","const":"B"}],"x-order":5},
      "note":{"type":["string","null"],"x-order":6},
      "tags":{"type":"array","items":{"type":"string"},"x-order":7}},
      "required":["id","density","temperature","takenAt","done","role"]})";
    constexpr std::string_view kStored =
        R"({"id":9007199254740993,"density":{"num":245050,"den":100,"dp":2},)"
        R"("temperature":21.5,"takenAt":"2026-07-20T09:00:00Z","done":true,"role":"B",)"
        R"("note":"retest","tags":["a","b"]})";
    auto const form = harness.session("T_Sample", kSample);
    form->field("density").switchUnit(1);
    form->prefill(kStored);
    harness.settle();
    CHECK(form->body() == kStored);
    CHECK(harness.server.submits().empty());
    CHECK(form->field("id").text().peek() == "9007199254740993");
    CHECK(form->field("density").text().peek() == "2450.50");
    CHECK(form->field("density").unit().peek() == 0);
    CHECK(form->field("takenAt").text().peek() == "2026-07-20T09:00:00");
    CHECK(form->field("role").text().peek() == R"("B")");
    CHECK(form->field("tags").text().peek() == "a, b");
    harness.type(*form, "temperature", "22.00");
    CHECK(form->body()->contains(R"("temperature":22.00)"));

    form->prefill(R"({"id":5})");
    harness.settle();
    CHECK(form->field("temperature").text().peek().empty());
    CHECK_FALSE(form->ready());
    std::string const before = form->field("id").text().peek();
    form->prefill("not json");
    form->prefill("[1,2]");
    harness.settle();
    CHECK(form->field("id").text().peek() == before);

    Harness german;
    auto const germanForm = german.session(
        "T_Sample", kSample, FormSessionOptions{.locale = {.decimalSeparator = ",", .groupSeparator = "."}});
    germanForm->prefill(kStored);
    german.settle();
    CHECK(germanForm->field("density").text().peek() == "2450,50");
    CHECK(germanForm->field("temperature").text().peek() == "21,5");
    CHECK(germanForm->body() == kStored);

    Harness zoned;
    auto const shifted = zoned.session("T_Sample", kSample, FormSessionOptions{.displayOffsetMinutes = 120});
    shifted->prefill(kStored);
    zoned.settle();
    CHECK(shifted->field("takenAt").text().peek() == "2026-07-20T11:00:00");
    CHECK(shifted->body()->contains(R"("takenAt":"2026-07-20T09:00:00Z")"));
}

// Mutation: leave the locale out of `SessionCore::setFormat` -> the body keeps reading the old decimal separator.
TEST_CASE("FormSession: setFormat moves the number locale and the date patterns of a built form",
          "[forms-engine][session]") {
    constexpr std::string_view kSchema = R"({"$defs":{"double":{"type":"number"}},"properties":{
      "reading":{"$ref":"#/$defs/double","x-order":0},
      "day":{"type":"string","format":"date","x-order":1}},"required":["reading"],"x-submitMode":"explicit"})";
    Harness harness;
    auto const form = harness.session("TestAction", kSchema);
    harness.type(*form, "reading", "1,5");
    CHECK_FALSE(form->ready());
    CHECK(form->pattern(true).empty());

    form->setFormat({.decimalSeparator = ",", .groupSeparator = "."}, "dd.MM.yyyy", "dd.MM.yyyy HH:mm");
    harness.settle();
    CHECK(form->ready());
    CHECK(form->body() == R"({"reading":1.5})");
    CHECK(form->pattern(true) == "dd.MM.yyyy");
    CHECK(form->pattern(false) == "dd.MM.yyyy HH:mm");
}

TEST_CASE("FormSession: x-blankAs empty submits null (cleared) once the field was filled, and only then",
          "[forms-engine][session]") {
    constexpr std::string_view kEdit = R"({"type":"object","properties":{
      "id":{"type":"integer","x-order":0},
      "remark":{"type":["string","null"],"x-order":1,"x-blankAs":"empty"},
      "operatorName":{"anyOf":[{"type":"string"},{"type":"null"}],"x-order":2,"x-blankAs":"empty"},
      "plain":{"type":["string","null"],"x-order":3},
      "weight":{"type":["number","null"],"x-order":4,"x-blankAs":"empty"},
      "title":{"type":"string","x-order":5,"x-blankAs":"empty"}},"required":["id","title"]})";
    constexpr std::string_view kStored =
        R"({"id":7,"remark":"abc","operatorName":"Ann","plain":"keep","weight":1.5,"title":"T"})";
    Harness harness;
    auto const form = harness.session("T_EditSample", kEdit);
    CHECK(form->field("remark").spec().blankAs == morph::forms::BlankAs::Empty);
    CHECK(form->field("weight").spec().blankAs == morph::forms::BlankAs::Omit);  // not a string field
    form->prefill(kStored);
    harness.settle();
    CHECK(harness.server.submits().empty());
    harness.type(*form, "remark", "");
    CHECK(harness.server.lastBody() ==
          R"({"id":7,"remark":null,"operatorName":"Ann","plain":"keep","weight":1.5,"title":"T"})");
    form->prefill(kStored);
    harness.settle();
    harness.type(*form, "plain", "");
    CHECK(harness.server.lastBody() == R"({"id":7,"remark":"abc","operatorName":"Ann","weight":1.5,"title":"T"})");
    form->prefill(kStored);
    harness.settle();
    harness.type(*form, "weight", "");
    CHECK(harness.server.lastBody() == R"({"id":7,"remark":"abc","operatorName":"Ann","plain":"keep","title":"T"})");
    auto const before = harness.server.submits().size();
    harness.type(*form, "title", "");
    CHECK_FALSE(form->ready());
    CHECK(harness.server.submits().size() == before);

    (*form).reset();
    harness.settle();
    harness.type(*form, "id", "8");
    harness.type(*form, "title", "U");
    CHECK(harness.server.lastBody() == R"({"id":8,"title":"U"})");
    harness.type(*form, "operatorName", "Bo");
    harness.type(*form, "operatorName", "");
    CHECK(harness.server.lastBody() == R"({"id":8,"operatorName":null,"title":"U"})");

    form->prefill(R"({"id":7,"remark":"","title":"T"})");
    harness.settle();
    // A stored "" is the one blank state such a field has: it reloads as cleared.
    CHECK(form->body() == R"({"id":7,"remark":null,"title":"T"})");
    // A stored null is cleared, and round-trips.
    form->prefill(R"({"id":7,"remark":null,"title":"T"})");
    harness.settle();
    CHECK(form->body() == R"({"id":7,"remark":null,"title":"T"})");
    // A member the record left out stays out.
    form->prefill(R"({"id":7,"title":"T"})");
    harness.settle();
    CHECK(form->body() == R"({"id":7,"title":"T"})");
}

TEST_CASE("FormSession: booleans are bare literals; a required one answers false, an optional one is omitted",
          "[forms-engine][session]") {
    Harness harness;
    auto const required = harness.session(
        "T_Bool",
        R"({"properties":{"note":{"type":"string","x-order":0},"flag":{"type":"boolean","x-order":1}},"required":["note","flag"]})");
    harness.type(*required, "note", "n");
    CHECK(required->body() == R"({"note":"n","flag":false})");
    harness.type(*required, "flag", "true");
    CHECK(required->body() == R"({"note":"n","flag":true})");
    auto const optional = harness.session(
        "T_NullableBool", R"({"properties":{"flag":{"type":["boolean","null"],"x-order":0}},"required":[]})");
    harness.settle();
    CHECK(optional->body() == "{}");
    harness.type(*optional, "flag", "true");
    CHECK(optional->body() == R"({"flag":true})");
}

TEST_CASE("FormSession: an integer through anyOf keeps every digit and refuses text", "[forms-engine][session]") {
    Harness harness;
    auto const form =
        harness.session("T_AnyOf", R"({"$defs":{"int64_t":{"type":"integer"},"TagId":{"type":"integer"}},"properties":{
      "optI64":{"anyOf":[{"$ref":"#/$defs/int64_t"},{"type":"null"}],"x-order":0},
      "refI64":{"$ref":"#/$defs/TagId","x-order":1}},"required":[]})");
    harness.type(*form, "optI64", "9007199254740993");
    CHECK(form->body() == R"({"optI64":9007199254740993})");
    harness.type(*form, "optI64", "9223372036854775807");
    harness.type(*form, "refI64", "18446744073709551615");
    CHECK(form->body() == R"({"optI64":9223372036854775807,"refI64":18446744073709551615})");
    harness.type(*form, "optI64", "banana");
    CHECK_FALSE(form->ready());
}

TEST_CASE("FormSession: an id beyond 2^53 is exact through encode, body, a rule and prefill",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("RcEqualsBigInt", R"({"$defs":{"int64_t":{"type":"integer"}},"properties":{
      "id":{"anyOf":[{"$ref":"#/$defs/int64_t"},{"type":"null"}],"x-order":0},
      "note":{"type":["string","null"],"x-order":1}},"required":[],
      "x-rules":[{"kind":"requiredWhen","fields":["note"],"when":{"kind":"equals","fields":["id"],"value":9007199254740993,"valueText":"9007199254740993"}}]})");
    harness.type(*form, "id", "9007199254740992");
    CHECK(form->ready());
    harness.type(*form, "id", "9007199254740993");
    CHECK_FALSE(form->ready());
    CHECK(form->field("note").required().get());
    form->prefill(R"({"id":9007199254740993,"note":"why"})");
    harness.settle();
    CHECK(form->body() == R"({"id":9007199254740993,"note":"why"})");
}

TEST_CASE("FormSession: x-rules gate and present live", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("CFR_BookRoom", R"({"properties":{
      "name":{"type":"string","x-order":0},"checkInN":{"type":"integer","x-order":1},"checkOutN":{"type":"integer","x-order":2},
      "email":{"type":"string","x-order":3},"phone":{"type":"string","x-order":4},
      "promo":{"type":"integer","x-order":5},"discount":{"type":"integer","x-order":6}},"required":["name"],
      "x-rules":[{"kind":"greater","fields":["checkOutN","checkInN"]},{"kind":"exactlyOneOf","fields":["email","phone"]},
        {"kind":"requiredWhen","fields":["discount"],"when":{"kind":"engaged","fields":["promo"]}},
        {"kind":"visibleWhen","fields":["discount"],"when":{"kind":"engaged","fields":["promo"]}}]})");
    CHECK_FALSE(form->field("discount").visible().get());
    harness.type(*form, "name", "Alice");
    CHECK_FALSE(form->ready());
    harness.type(*form, "email", "a@b.com");
    CHECK(form->ready());
    CHECK(harness.server.submits().size() == 1);
    harness.type(*form, "promo", "5");
    CHECK(form->field("discount").visible().get());
    CHECK(form->field("discount").required().get());
    CHECK_FALSE(form->ready());
    CHECK(harness.server.submits().size() == 1);
    harness.type(*form, "discount", "2");
    CHECK(form->ready());
    CHECK(harness.server.submits().size() == 2);
    harness.type(*form, "checkInN", "10");
    harness.type(*form, "checkOutN", "3");
    CHECK_FALSE(form->ready());
    harness.type(*form, "checkOutN", "20");
    CHECK(form->ready());
    harness.type(*form, "phone", "555");
    CHECK_FALSE(form->ready());
}

TEST_CASE("FormSession: compound when-clauses require, release and negate", "[forms-engine][session]") {
    auto const schema = [](std::string_view when) {
        return std::string{
                   R"({"properties":{"name":{"type":"string","x-order":0},"promo":{"type":"integer","x-order":1},
          "loyaltyCode":{"type":"integer","x-order":2},"discount":{"type":"integer","x-order":3}},"required":["name"],
          "x-rules":[{"kind":"requiredWhen","fields":["discount"],"when":)"} +
               std::string{when} + "}]}";
    };
    Harness harness;
    auto const both = harness.session(
        "A",
        schema(
            R"({"kind":"and","conditions":[{"kind":"engaged","fields":["promo"]},{"kind":"engaged","fields":["loyaltyCode"]}]})"));
    harness.type(*both, "name", "Alice");
    harness.type(*both, "promo", "5");
    CHECK(both->ready());
    harness.type(*both, "loyaltyCode", "9");
    CHECK_FALSE(both->ready());
    harness.type(*both, "discount", "2");
    CHECK(both->ready());
    auto const either = harness.session(
        "O",
        schema(
            R"({"kind":"or","conditions":[{"kind":"engaged","fields":["promo"]},{"kind":"engaged","fields":["loyaltyCode"]}]})"));
    harness.type(*either, "name", "Alice");
    CHECK(either->ready());
    harness.type(*either, "promo", "5");
    CHECK_FALSE(either->ready());
    auto const negated =
        harness.session("N", schema(R"({"kind":"not","condition":{"kind":"engaged","fields":["promo"]}})"));
    harness.type(*negated, "name", "Alice");
    CHECK_FALSE(negated->ready());
    harness.type(*negated, "promo", "5");
    CHECK(negated->ready());
}

TEST_CASE("FormSession: an enum starts unselected, encodes the chosen literal and refuses anything else",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });  // record only
    auto const form = harness.session("SetMemberRole", R"({"properties":{
      "principal":{"type":"string","x-order":1},"projectId":{"type":["integer","null"],"x-order":0},
      "role":{"type":"string","oneOf":[{"title":"Viewer","const":"Viewer"},{"title":"Member","const":"Member"},{"title":"Manager","const":"Manager"}],"x-order":2}},
      "required":["projectId","principal","role"]})");
    harness.type(*form, "projectId", "1");
    harness.type(*form, "principal", "bob");
    CHECK_FALSE(form->ready());
    CHECK(form->field("role").options().size() == 3);
    harness.type(*form, "role", R"("Emperor")");
    CHECK_FALSE(form->ready());
    CHECK(harness.server.submits().empty());
    harness.type(*form, "role", "Manager");
    CHECK_FALSE(form->ready());
    harness.type(*form, "role", R"("Manager")");
    CHECK(form->body() == R"({"projectId":1,"principal":"bob","role":"Manager"})");
    (*form).reset();
    harness.settle();
    CHECK(form->field("role").text().peek().empty());
    CHECK(form->field("principal").text().peek().empty());
}

TEST_CASE("FormSession: an array field encodes a JSON array; blank optional is omitted, a required one gates",
          "[forms-engine][session]") {
    Harness harness;
    constexpr std::string_view kProps =
        R"("name":{"type":"string","x-order":0},"tags":{"type":"array","items":{"type":"string"},"x-order":1})";
    auto const optional = harness.session(
        "CFR_TagRoom", std::string{R"({"properties":{)"} + std::string{kProps} + R"(},"required":["name"]})");
    harness.type(*optional, "name", "Alice");
    CHECK(optional->body() == R"({"name":"Alice"})");
    harness.type(*optional, "tags", "solo");
    CHECK(optional->body() == R"({"name":"Alice","tags":["solo"]})");
    auto const required = harness.session(
        "CFR_TagRoom", std::string{R"({"properties":{)"} + std::string{kProps} + R"(},"required":["name","tags"]})");
    harness.type(*required, "name", "Alice");
    CHECK_FALSE(required->ready());
    harness.type(*required, "tags", " , , ");
    CHECK(required->body() == R"({"name":"Alice","tags":[]})");
}

TEST_CASE("FormSession: labels resolve through the translations; numbers read in the session locale",
          "[forms-engine][session]") {
    morph::render::TranslationProvider const catalog = [](std::string_view key,
                                                          std::string_view locale) -> std::optional<std::string> {
        if (locale != "de") {
            return std::nullopt;
        }
        if (key == "Probe.slot.label") {
            return "Steckplatz";
        }
        if (key == "custom.stem.label") {
            return "Übersteuert";
        }
        return std::nullopt;
    };
    constexpr std::string_view kSchema = R"({"properties":{"slot":{"type":["integer","null"],"x-order":0},
      "mass":{"$ref":"#/$defs/q","x-order":1,"x-decimalPlaces":3,"ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"}},
      "other":{"type":"integer","x-order":2,"x-i18nKey":"custom.stem"}},"$defs":{"q":{"type":["object","null"]}},"required":["mass"]})";
    morph::render::NumericLocale const german{.decimalSeparator = ",", .groupSeparator = "."};
    Harness harness;
    auto const form = harness.session("Probe", kSchema,
                                      FormSessionOptions{.locale = german, .bcp47 = "de", .translations = catalog});
    CHECK(form->field("slot").label() == "Steckplatz");
    CHECK(form->field("mass").label() == "mass");
    CHECK(form->field("other").label() == "Übersteuert");
    auto const plain = harness.session("Probe", kSchema);
    CHECK(plain->field("slot").label() == "slot");

    harness.type(*form, "mass", "1.050,25");
    CHECK(form->body() == R"({"mass":{"num":1050250,"den":1000,"dp":3}})");
    for (std::string_view const foreign : {"1.5", "1.50", "1234.050,25"}) {
        harness.type(*form, "mass", foreign);
        CHECK_FALSE(form->ready());
    }
    harness.type(*form, "mass", "+1.050,25");
    CHECK(form->body() == R"({"mass":{"num":1050250,"den":1000,"dp":3}})");
    constexpr std::string_view kMinus = "\xE2\x88\x92";  // U+2212
    morph::render::NumericLocale const basque{.decimalSeparator = ",", .groupSeparator = ".", .negativeSign = kMinus};
    auto const signForm = harness.session("Probe", kSchema, FormSessionOptions{.locale = basque});
    harness.type(*signForm, "mass", std::string{kMinus} + "5");
    CHECK(signForm->body() == R"({"mass":{"num":-5000,"den":1000,"dp":3}})");
    harness.type(*signForm, "mass", "-5");
    CHECK(signForm->body() == R"({"mass":{"num":-5000,"den":1000,"dp":3}})");
}

// Mutations: resolve the texts once at construction (the labels keep their English words); re-resolve without tracking
// (the effect does not rerun); leave a group title or a row's member out of the switch.
TEST_CASE("FormSession: a mounted form's field texts and group titles follow setTranslations",
          "[forms-engine][session]") {
    morph::render::TranslationProvider const german = [](std::string_view key,
                                                         std::string_view locale) -> std::optional<std::string> {
        if (locale != "de") {
            return std::nullopt;
        }
        if (key == "Probe.slot.label") {
            return "Steckplatz";
        }
        if (key == "Probe.slot.help") {
            return "Die Nummer des Platzes";
        }
        if (key == "Probe.slot.placeholder") {
            return "z. B. 4";
        }
        if (key == "Probe.group.0") {
            return "Allgemein";
        }
        if (key == "custom.row.label") {
            return "Zeile";
        }
        if (key == "error.integer") {
            return "keine ganze Zahl";
        }
        return std::nullopt;
    };
    constexpr std::string_view kSchema = R"({"properties":{
      "slot":{"type":["integer","null"],"title":"Slot","description":"The slot's number","x-placeholder":"e.g. 4",
              "x-order":0,"x-section":0},
      "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{
              "line":{"type":"integer","title":"Line","x-i18nKey":"custom.row"}}}}},
      "x-layout":{"groups":[{"title":"General","kind":"section","fields":["slot"]}]}})";
    Harness harness;
    auto const form = harness.session("Probe", kSchema);
    FieldState const& slot = form->field("slot");
    CHECK(slot.label() == "Slot");
    CHECK(slot.help() == "The slot's number");
    CHECK(slot.placeholder() == "e.g. 4");
    CHECK(form->groupTitle(0) == "General");
    // One effect per text, so each accessor is shown to be tracked on its own.
    std::array<std::string, 4> seen;
    auto const watch = [&harness](std::string& into, std::function<std::string()> read) {
        return std::make_unique<morph::reactive::Effect>(harness.rt,
                                                         [&into, read = std::move(read)] { into = read(); });
    };
    std::array const watchers{watch(seen.at(0), [&slot] { return slot.label(); }),
                              watch(seen.at(1), [&slot] { return slot.help(); }),
                              watch(seen.at(2), [&slot] { return slot.placeholder(); }),
                              watch(seen.at(3), [&form] { return form->groupTitle(0); })};
    harness.settle();
    CHECK(seen == std::array<std::string, 4>{"Slot", "The slot's number", "e.g. 4", "General"});

    form->setTranslations(german, "de");
    harness.settle();
    CHECK(form->options().bcp47 == "de");
    CHECK(seen == std::array<std::string, 4>{"Steckplatz", "Die Nummer des Platzes", "z. B. 4", "Allgemein"});

    // A row's member resolves through its own key once it exists, and follows a switch back.
    form->field("rows").addRow();
    harness.settle();
    CHECK(form->field("rows[0].line").label() == "Zeile");

    form->setTranslations({}, "en");
    harness.settle();
    CHECK(seen == std::array<std::string, 4>{"Slot", "The slot's number", "e.g. 4", "General"});
    CHECK(form->field("rows[0].line").label() == "Line");
}

TEST_CASE("FormSession: a failed submission is the last error; a later success clears it", "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });
    auto const form = harness.session("TestAction", kTwoInts);
    harness.type(*form, "a", "1");
    harness.type(*form, "b", "2");
    CHECK(form->pending());
    harness.server.rejectSubmit(0, "denied");
    harness.settle();
    CHECK_FALSE(form->pending());
    CHECK(morph::reactive::errorMessage(form->lastError()) == "denied");
    harness.type(*form, "b", "3");
    harness.server.resolveSubmit(1, R"({"sum":4})");
    harness.settle();
    CHECK(form->lastError() == nullptr);
    CHECK(form->lastReply() == R"({"sum":4})");
}

TEST_CASE("FormSession: field() resolves paths and refuses unknown ones", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    CHECK(form->field("a").path() == "a");
    CHECK_THROWS_AS(form->field("nope"), std::out_of_range);
    CHECK_THROWS_AS(form->field("a.b"), std::out_of_range);
}

TEST_CASE("FormSession: automatic mode sends the latest body once the submission in flight settles",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](morph::test::formsengine::Call const&) { return std::optional<std::string>{}; });
    auto const form =
        harness.session("Typing", R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"]})");
    harness.type(*form, "a", "1");
    REQUIRE(harness.server.submits().size() == 1);
    harness.type(*form, "a", "12");
    harness.type(*form, "a", "125");
    CHECK(harness.server.submits().size() == 1);  // one in flight: nothing more is sent, and nothing is lost
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    REQUIRE(harness.server.submits().size() == 2);
    CHECK(harness.server.lastBody() == R"({"a":125})");
    CHECK(form->submitAttempts() == 2);
}

namespace {

constexpr std::string_view kGroupAndRows = R"({"properties":{
  "n":{"type":"integer","x-order":0},
  "obj":{"type":"object","x-order":1,"properties":{"c":{"type":"integer"}}},
  "rows":{"type":"array","x-order":2,"items":{"type":"object","properties":{"x":{"type":"integer"}}}}}})";

/// An action whose only property is an object nested @p levels deep, the innermost holding a string, or a
/// collection of rows when @p rowsInside.
[[nodiscard]] std::string deepSchema(int levels, bool collections, bool rowsInside = false) {
    std::string inner = rowsInside
                            ? R"({"type":"array","items":{"type":"object","properties":{"z":{"type":"string"}}}})"
                            : R"({"type":"string"})";
    for (int level = 0; level < levels; ++level) {
        std::string const object = R"({"type":"object","properties":{"c":)" + inner + "}}";
        inner = collections ? R"({"type":"array","items":)" + object + "}" : object;
    }
    return R"({"properties":{"c":)" + inner + "}}";
}

/// The path of the first field the model kept as text instead of describing.
[[nodiscard]] std::string truncatedPath(morph::forms::FormModel const& model) {
    morph::forms::FieldSpec const* current = &model.fields().front();
    while (!current->truncated) {
        current = &current->children.front();
    }
    return current->path;
}

}  // namespace

TEST_CASE("FormSession: a field tells blank, invalid and valid apart to the rules", "[forms-engine][session]") {
    using morph::forms::RuleOperand;
    Harness harness;
    auto const form = harness.session("TestAction", kTwoInts);
    CHECK(form->field("a").blank());
    CHECK(form->field("a").ruleOperand().state == RuleOperand::State::Blank);
    harness.type(*form, "a", "x");
    CHECK_FALSE(form->field("a").blank());
    CHECK(form->field("a").ruleOperand().state == RuleOperand::State::Invalid);
    harness.type(*form, "a", "3");
    CHECK(form->field("a").ruleOperand().state == RuleOperand::State::Valid);
}

TEST_CASE("FormSession: a field the model kept as text is blank until something is entered",
          "[forms-engine][session]") {
    Harness harness;
    auto const objects = harness.session("Deep", deepSchema(8, false));
    std::string const objectPath = truncatedPath(objects->model());
    CHECK(objects->field(objectPath).blank());
    harness.type(*objects, objectPath, R"({"c":"x"})");
    CHECK_FALSE(objects->field(objectPath).blank());
    Harness rowsHarness;
    auto const rows = rowsHarness.session("DeepRows", deepSchema(4, false, true));
    std::string const rowsPath = truncatedPath(rows->model());
    REQUIRE(rows->model().find("c") != nullptr);
    CHECK(rows->field(rowsPath).spec().kind == morph::forms::FieldKind::ObjectArray);
    CHECK(rows->field(rowsPath).blank());
    rowsHarness.type(*rows, rowsPath, R"([{"c":"x"}])");
    CHECK_FALSE(rows->field(rowsPath).blank());
    rows->assign(rowsPath, "[]");
    rowsHarness.settle();
    CHECK(rows->field(rowsPath).text().peek() == "[]");
    CHECK_FALSE(rows->field(rowsPath).blank());
}

TEST_CASE("FormSession: a collection is blank until a row exists or an empty list was loaded",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kGroupAndRows);
    CHECK(form->field("rows").blank());
    form->refill(R"({"rows":null})");
    harness.settle();
    CHECK(form->field("rows").blank());
    form->refill(R"({"rows":[]})");
    harness.settle();
    CHECK_FALSE(form->field("rows").blank());
    form->refill(R"({"rows":[{"x":1}]})");
    harness.settle();
    CHECK_FALSE(form->field("rows").blank());
    form->refill(R"({"rows":null})");
    harness.settle();
    CHECK(form->field("rows").blank());
}

TEST_CASE("FormSession: an object field takes an object, or nothing", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kGroupAndRows);
    auto const parse = [](std::string_view text) {
        auto dom = morph::forms::detail::engine::parseJson(text);
        REQUIRE(dom.has_value());
        return *std::move(dom);
    };
    CHECK(form->field("obj").edit(parse("null")).has_value());
    CHECK(form->field("obj").edit(parse(R"({"c":1})")).has_value());
    auto const refused = form->field("obj").edit(parse("5"));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == "an object field takes a JSON object");
}

TEST_CASE("FormSession: a collection nobody entered is left out of the body, one that was loaded empty is sent",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kGroupAndRows);
    harness.type(*form, "n", "1");
    CHECK(form->body() == R"({"n":1})");
    form->refill(R"({"n":1,"rows":[]})");
    harness.settle();
    CHECK(form->body() == R"({"n":1,"rows":[]})");
}

TEST_CASE("FormSession: assigning any path of a field makes the next refill replace that field",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kGroupAndRows);
    form->prefill(R"({"n":1,"obj":{"c":2},"rows":[{"x":3}]})");
    harness.settle();
    harness.type(*form, "n", "10");
    harness.type(*form, "obj.c", "20");
    harness.type(*form, "rows[0].x", "30");
    form->assign("n", "11");
    form->assign("obj.c", "21");
    form->assign("rows[0].x", "31");
    form->refill(R"({"n":12,"obj":{"c":22},"rows":[{"x":32}]})");
    harness.settle();
    CHECK(form->field("n").text().peek() == "12");
    CHECK(form->field("obj.c").text().peek() == "22");
    CHECK(form->field("rows[0].x").text().peek() == "32");
}

// Mutation: drop `#` from assign's test of which top-level field holds the path -> a row-key path stays an edit.
TEST_CASE("FormSession: an assigned row cell counts as loaded whether the path names the row by position or by key",
          "[forms-engine][session]") {
    bool const byKey = GENERATE(false, true);
    bool const addedRow = GENERATE(false, true);
    CAPTURE(byKey, addedRow);
    Harness harness;
    auto const form = harness.session("TestAction", kGroupAndRows);
    form->prefill(R"({"n":1,"obj":{"c":2},"rows":[{"x":3}]})");
    harness.settle();
    if (addedRow) {
        static_cast<void>(form->field("rows").addRow());
        harness.settle();
    }
    std::string const position = addedRow ? "rows[1].x" : "rows[0].x";
    std::string const path = byKey ? form->field(position).path() : position;
    CAPTURE(path);
    std::uint64_t const key = form->field("rows").rows().back()->key();
    harness.type(*form, path, "30");
    REQUIRE(form->modified(path));
    form->assign(path, "31");
    harness.settle();
    CHECK_FALSE(form->modified(path));
    CHECK_FALSE(form->rowModified("rows", key));
    CHECK(form->field(path).text().peek() == "31");
    form->refill(R"({"n":1,"obj":{"c":2},"rows":[{"x":3},{"x":32}]})");
    harness.settle();
    REQUIRE(form->field("rows").rows().size() == 2);
    CHECK(form->field("rows[1].x").text().peek() == "32");
}

TEST_CASE("FormSession: a path with an unclosed bracket names no field", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", kGroupAndRows);
    form->prefill(R"({"rows":[{"x":1},{"x":2},{"x":3}]})");
    harness.settle();
    CHECK_NOTHROW(form->field("rows[1].x"));
    CHECK_THROWS(form->field("rows[12"));
    CHECK_THROWS(form->field("rows[3].x"));
}

TEST_CASE("FormSession: a unit past the last one is ignored, and a blank draft stays as typed",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Probe", kProbe);
    harness.type(*form, "mass", "   ");
    form->field("mass").switchUnit(1);
    harness.settle();
    CHECK(form->field("mass").text().peek() == "   ");
    CHECK(form->field("mass").unit().peek() == 1);
    form->field("mass").switchUnit(2);
    harness.settle();
    CHECK(form->field("mass").unit().peek() == 1);
}

TEST_CASE("FormSession: explicit submissions are counted", "[forms-engine][session]") {
    Harness harness;
    auto const form =
        harness.session("TestAction", R"({"x-submitMode":"explicit","properties":{"a":{"type":"integer"}},
      "required":["a"]})");
    CHECK(form->submitAttempts() == 0);
    harness.type(*form, "a", "1");
    form->submit();
    harness.settle();
    CHECK(form->submitAttempts() == 1);
}

TEST_CASE("FormSession: a field shows its own placeholder, else the kind's default", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("TestAction", R"({"properties":{
      "own":{"type":"string","x-placeholder":"e.g. ab","x-order":0},
      "num":{"type":"number","x-displayDecimals":2,"x-order":1}}})");
    CHECK(form->field("own").placeholder() == "e.g. ab");
    CHECK_FALSE(form->field("num").placeholder().empty());
    CHECK(form->field("num").placeholder() == morph::forms::defaultPlaceholder(*form->model().find("num")));
}

TEST_CASE("FormSession: a Choice reports its options as pending only while they are being fetched",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.optionsWith([](auto const&) { return std::nullopt; });
    auto const form = harness.session("TestAction", R"({"properties":{"slot":{"type":["integer","null"],
      "x-optionsAction":"ListSlots","x-optionValue":"id","x-optionLabel":"name"}}})");
    harness.settle();
    CHECK(form->field("slot").optionsPending());
    harness.server.resolveFetch(0, R"([{"id":1,"name":"One"}])");
    harness.settle();
    CHECK_FALSE(form->field("slot").optionsPending());
}

namespace {

// `agree` is an optional Boolean that `promo` makes required; `terms` is required by the schema itself; `self` is
// required by a rule whose condition names `self`.
constexpr std::string_view kCheckboxes = R"({"properties":{
  "promo":{"type":["boolean","null"],"x-order":0},
  "agree":{"type":["boolean","null"],"x-order":1},
  "terms":{"type":"boolean","x-order":2},
  "self":{"type":["boolean","null"],"x-order":3}},
  "required":["terms"],
  "x-rules":[{"kind":"requiredWhen","fields":["agree"],"when":{"kind":"equals","fields":["promo"],"value":true}},
             {"kind":"requiredWhen","fields":["self"],"when":{"kind":"notEngaged","fields":["self"]}}],
  "x-submitMode":"explicit"})";

}  // namespace

// Mutation: encode a blank Boolean as false only when the schema requires it -> a box a rule requires blocks the body.
TEST_CASE("FormSession: an unchecked box answers false whether the schema or a rule makes it required",
          "[forms-engine][session]") {
    struct Case {
        std::string_view name;
        std::string_view promo;  // what `promo` holds: "" blank, "true", "false"
        std::string_view agree;  // what `agree` holds
        std::string_view body;
    };
    auto const step = GENERATE(
        Case{"required by the rule, unchecked", "true", "",
             R"({"promo":true,"agree":false,"terms":false,"self":false})"},
        Case{"required by the rule, checked", "true", "true",
             R"({"promo":true,"agree":true,"terms":false,"self":false})"},
        Case{"required by the rule, answered no", "true", "false",
             R"({"promo":true,"agree":false,"terms":false,"self":false})"},
        Case{"not required, unchecked", "false", "", R"({"promo":false,"terms":false,"self":false})"},
        Case{"not required, rule blank", "", "", R"({"terms":false,"self":false})"},
        Case{"not required, checked", "false", "true", R"({"promo":false,"agree":true,"terms":false,"self":false})"});
    bool const prefilled = GENERATE(false, true);
    CAPTURE(step.name, prefilled);
    Harness harness;
    auto const form = harness.session("TestAction", kCheckboxes);
    if (prefilled) {
        form->prefill(R"({"terms":false})");
        harness.settle();
    }
    harness.type(*form, "promo", step.promo);
    harness.type(*form, "agree", step.agree);
    CHECK(form->field("agree").text().peek() == step.agree);
    CHECK(form->field("agree").required().get() == (step.promo == "true"));
    CHECK(form->body().value_or("<not ready>") == step.body);
}

// Mutation: read the other fields' answered encodings in the rule -> two boxes that require each other read each
// other's encoding while it is being computed, and the read throws.
TEST_CASE("FormSession: two boxes whose rules require each other answer without reading each other in a cycle",
          "[forms-engine][session]") {
    constexpr std::string_view kEachOther = R"({"properties":{
      "a":{"type":["boolean","null"],"x-order":0},
      "b":{"type":["boolean","null"],"x-order":1}},
      "x-rules":[{"kind":"requiredWhen","fields":["a"],"when":{"kind":"notEngaged","fields":["b"]}},
                 {"kind":"requiredWhen","fields":["b"],"when":{"kind":"notEngaged","fields":["a"]}}],
      "x-submitMode":"explicit"})";
    Harness harness;
    auto const form = harness.session("TestAction", kEachOther);
    // Each box reads the other as the person left it: both blank, so each is required and answers false.
    CHECK(form->body().value_or("<not ready>") == R"({"a":false,"b":false})");
    harness.type(*form, "a", "true");
    CHECK(form->body().value_or("<not ready>") == R"({"a":true})");
}

// Mutation: re-encode the record's value in the entry unit rather than the draft's -> a draft typed in grams is
// rewritten in kilograms when the record echoes exactly what was saved.
TEST_CASE("FormSession: an automatic save's echo leaves the draft alone in whichever unit it was typed",
          "[forms-engine][session]") {
    constexpr std::string_view kMass =
        R"({"properties":{"mass":{"type":["object","null"],"x-decimalPlaces":3,)"
        R"("ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},"x-order":0,)"
        R"("x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000}]}},"required":["mass"]})";
    struct Typed {
        std::size_t unit;
        std::string_view text;
        std::string_view sameAmount;  // another wire form of the amount typed
        std::string_view other;       // a different amount, and how the entry unit shows it
        std::string_view otherText;
    };
    auto const typed = GENERATE(Typed{.unit = 0,
                                      .text = "1.5",
                                      .sameAmount = R"({"num":3,"den":2,"dp":3})",
                                      .other = R"({"num":2,"den":1,"dp":3})",
                                      .otherText = "2.000"},
                                Typed{.unit = 1,
                                      .text = "1500",
                                      .sameAmount = R"({"num":3,"den":2,"dp":3})",
                                      .other = R"({"num":2,"den":1,"dp":3})",
                                      .otherText = "2.000"},
                                Typed{.unit = 1,
                                      .text = "1500.0",
                                      .sameAmount = R"({"num":1500,"den":1000,"dp":3})",
                                      .other = R"({"num":2,"den":1,"dp":3})",
                                      .otherText = "2.000"});
    std::string_view const echo =
        GENERATE(std::string_view{"sent"}, std::string_view{"same"}, std::string_view{"other"});
    CAPTURE(typed.unit, typed.text, echo);
    Harness harness;
    auto const form = harness.session("TestAction", kMass);
    form->field("mass").switchUnit(typed.unit);
    harness.type(*form, "mass", typed.text);
    REQUIRE(form->successCount() == 1);
    std::string const sent = harness.server.lastBody();
    INFO("sent: " << sent);
    std::string record = sent;
    if (echo == "same") {
        record = R"({"mass":)" + std::string{typed.sameAmount} + "}";
    } else if (echo == "other") {
        record = R"({"mass":)" + std::string{typed.other} + "}";
    }
    form->refill(record);
    harness.settle();
    if (echo == "other") {
        CHECK(form->field("mass").text().peek() == typed.otherText);
        CHECK(form->field("mass").unit().peek() == 0U);
    } else {
        CHECK(form->field("mass").text().peek() == typed.text);
        CHECK(form->field("mass").unit().peek() == typed.unit);
    }
    CHECK(harness.server.submits().size() == 1);
}

// Mutation: mark the body as sent before the Exclusive submission refuses the run -> the body typed during the save
// is never sent.
TEST_CASE("FormSession: submit() during an automatic save sends nothing and swallows nothing",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](morph::test::formsengine::Call const&) { return std::optional<std::string>{}; });
    auto const form =
        harness.session("Typing", R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"]})");
    harness.type(*form, "a", "1");
    REQUIRE(harness.server.submits().size() == 1);
    harness.type(*form, "a", "125");
    form->submit();
    harness.settle();
    CHECK(harness.server.submits().size() == 1);
    CHECK(form->submitAttempts() == 1);
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    REQUIRE(harness.server.submits().size() == 2);
    CHECK(harness.server.lastBody() == R"({"a":125})");
}

namespace {

constexpr std::string_view kThreeInts = R"({"properties":{
  "a":{"type":"integer","x-order":0},"b":{"type":"integer","x-order":1},"c":{"type":"integer","x-order":2}},
  "required":["a"]})";

}  // namespace

// Mutation: record the body every programmatic write leaves as sent -> the person's edit it carries is never sent.
TEST_CASE("FormSession: a programmatic write never submits by itself and never swallows an edit not yet sent",
          "[forms-engine][session]") {
    enum class Write : std::uint8_t { Assign, Refill, Reset };
    enum class Edit : std::uint8_t { None, SameTurn, WhileSaving, NotReady };
    Write const write = GENERATE(Write::Assign, Write::Refill, Write::Reset);
    Edit const edit = GENERATE(Edit::None, Edit::SameTurn, Edit::WhileSaving, Edit::NotReady);
    CAPTURE(static_cast<int>(write), static_cast<int>(edit));
    Harness harness;
    harness.server.replyWith([](morph::test::formsengine::Call const&) { return std::optional<std::string>{}; });
    auto const form = harness.session("Three", kThreeInts);
    form->prefill(R"({"a":1,"b":2,"c":3})");
    harness.settle();
    REQUIRE(harness.server.submits().empty());
    switch (edit) {
        case Edit::None:
        default:
            break;
        case Edit::SameTurn:
            form->field("a").text().set("10");  // not settled: the automatic Effect has not run yet
            break;
        case Edit::WhileSaving:
            harness.type(*form, "a", "10");
            REQUIRE(harness.server.submits().size() == 1);
            harness.type(*form, "a", "11");  // waits for the save in flight
            break;
        case Edit::NotReady:
            harness.type(*form, "a", "");  // the body is not ready, so there is nothing to send yet
            break;
    }
    switch (write) {
        case Write::Assign:
            form->assign("c", "30");
            break;
        case Write::Refill:
            form->refill(R"({"a":1,"b":2,"c":30})");
            break;
        case Write::Reset:
            (*form).reset();
            break;
        default:
            break;
    }
    harness.settle();
    if (edit == Edit::WhileSaving) {
        harness.server.resolveSubmit(0, R"({"ok":true})");
        harness.settle();
    }
    std::size_t const editSends = edit == Edit::WhileSaving ? 1U : 0U;
    if (edit == Edit::None || edit == Edit::NotReady) {
        // A write over a form holding no unsent edit sends nothing.
        CHECK(harness.server.submits().size() == editSends);
    } else {
        REQUIRE(harness.server.submits().size() == editSends + 1);
        std::string const a = edit == Edit::WhileSaving ? "11" : "10";
        // A reset loads another record: the edit goes as it was typed.
        std::string const c = write == Write::Reset ? "3" : "30";
        CHECK(harness.server.lastBody() == R"({"a":)" + a + R"(,"b":2,"c":)" + c + "}");
    }
    if (edit == Edit::NotReady && write != Write::Reset) {
        // The person's next edit sends what the write left.
        harness.type(*form, "a", "5");
        CHECK(harness.server.lastBody() == R"({"a":5,"b":2,"c":30})");
    }
}

// A prefilled string array the user never touches is sent back as it was loaded, item for item.
TEST_CASE("FormSession: a prefilled string array is submitted unchanged when another field is edited",
          "[forms-engine][session][array]") {
    constexpr std::string_view kTagged =
        R"({"properties":{"tags":{"type":"array","items":{"type":"string"},"x-order":0},)"
        R"("n":{"type":"integer","x-order":1}},"required":["tags","n"]})";
    Harness harness;
    auto const form = harness.session("TestAction", kTagged);
    form->prefill(R"({"tags":["Smith, John",""," padded ","\"quoted\""],"n":1})");
    harness.settle();
    harness.type(*form, "n", "2");
    REQUIRE(form->body().has_value());
    CHECK(*form->body() == R"({"tags":["Smith, John",""," padded ","\"quoted\""],"n":2})");
}

// The record's value is read in the unit the draft is in, from its exact value: rounding it to the canonical unit's
// places first would lose the digits the entry unit shows, and the saved field would take the rounded value.
TEST_CASE("FormSession: an automatic form's saved field in a finer unit keeps its text when the record echoes it",
          "[forms-engine][session][units]") {
    Harness harness;
    auto const form = harness.session("Probe", kProbe);
    harness.type(*form, "slot", "4");
    harness.type(*form, "when", "2026-07-05T14:30");
    form->field("mass").switchUnit(1);
    harness.settle();
    harness.type(*form, "mass", "2650500.2");  // grams, one place: finer than the kilograms' three
    REQUIRE(form->successCount() == 1);
    CHECK(form->body() == R"({"slot":4,"mass":{"num":26505002,"den":10000,"dp":3},"when":"2026-07-05T14:30:00Z"})");
    form->refill(R"({"slot":4,"mass":{"num":26505002,"den":10000,"dp":3},"when":"2026-07-05T14:30:00Z"})");
    harness.settle();
    CHECK(form->field("mass").text().peek() == "2650500.2");
    CHECK(form->field("mass").unit().peek() == 1);
}

// Mutation: encode the draft of a field nobody touched (1.2345 kg, shown as 1.235, is saved as 1.235).
TEST_CASE("FormSession: an untouched value finer than its field's places is sent as it was loaded",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Probe", kProbe);
    form->prefill(R"({"slot":1,"mass":{"num":12345,"den":10000,"dp":4},"when":"2026-07-05T14:30:00Z"})");
    harness.settle();
    REQUIRE(form->field("mass").text().peek() == "1.235");
    harness.type(*form, "slot", "2");
    REQUIRE(form->body().has_value());
    CHECK(form->body()->contains(R"("mass":{"num":12345,"den":10000,"dp":4})"));
    // Typed, even as it is shown, it is what the person entered.
    harness.type(*form, "mass", "1.23");
    harness.type(*form, "mass", "1.235");
    CHECK(form->body()->contains(R"("mass":{"num":1235,"den":1000,"dp":3})"));
}

// Mutation: skip a field that holds what is being sent and forget the value that arrived (the form keeps "x ").
TEST_CASE("FormSession: a record that arrives while its save is in flight is loaded once the save succeeds",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    auto const form = harness.session(
        "Note",
        R"({"properties":{"code":{"type":"string","x-order":0},"note":{"type":"string","x-order":1}},"required":["code"]})",
        FormSessionOptions{});
    form->prefill(R"({"code":"a","note":"n"})");
    harness.settle();
    form->field("code").text().set("x ");
    harness.settle();
    REQUIRE(harness.server.submits().size() == 1);
    form->refill(R"({"code":"X","note":"n"})");
    harness.settle();
    SECTION("saved") {
        harness.server.resolveSubmit(0, "{}");
        harness.settle();
        CHECK(form->field("code").text().peek() == "X");
        CHECK(harness.server.submits().size() == 1);
    }
    SECTION("refused") {
        harness.server.rejectSubmit(0, "no");
        harness.settle();
        CHECK(form->field("code").text().peek() == "x ");
    }
    SECTION("typed on") {
        form->field("code").text().set("x y");
        harness.settle();
        harness.server.resolveSubmit(0, "{}");
        harness.settle();
        CHECK(form->field("code").text().peek() == "x y");
    }
}

// Mutation: drop `holdUnsent` from `reset` (the edit typed during the save is lost).
TEST_CASE(
    "FormSession: an automatic form's edit that waits is sent when another record is loaded or the form is reset",
    "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    auto const form = harness.session("Two", kTwoInts);
    harness.type(*form, "a", "1");
    harness.type(*form, "b", "1");
    REQUIRE(harness.server.submits().size() == 1);
    harness.type(*form, "b", "2");
    REQUIRE(harness.server.submits().size() == 1);
    SECTION("loaded") { form->prefill(R"({"a":7,"b":7})"); }
    SECTION("reset") { (*form).reset(); }
    harness.settle();
    harness.server.resolveSubmit(0, "{}");
    harness.settle();
    REQUIRE(harness.server.submits().size() == 2);
    CHECK(harness.server.lastBody() == R"({"a":1,"b":2})");
    harness.server.resolveSubmit(1, "{}");
    harness.settle();
    CHECK(harness.server.submits().size() == 2);
}

// Mutation: take the saved value as loaded only for a field that still holds it (the "1" typed back reads as
// untouched, and the record's 2 replaces it).
TEST_CASE("FormSession: the loaded value typed back during a save stays an edit of what was saved",
          "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](morph::test::formsengine::Call const&) { return std::optional<std::string>{}; });
    auto const form = harness.session(
        "TestAction",
        R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"],"x-submitMode":"explicit"})");
    form->prefill(R"({"a":1})");
    harness.settle();
    harness.type(*form, "a", "2");
    form->submit();
    harness.settle();
    harness.type(*form, "a", "1");
    harness.server.resolveSubmit(0, R"({"ok":true})");
    harness.settle();
    CHECK(form->modified("a"));
    form->refill(R"({"a":2})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "1");
    form->revert("a");
    harness.settle();
    CHECK(form->field("a").text().peek() == "2");
}

// Mutation: leave `DateTime` or `Array` out of `keepWire` (the untouched value is sent rounded, or not at all).
TEST_CASE("FormSession: an untouched instant keeps its fraction and an untouched empty list stays a list",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Keep", R"({"properties":{
        "at":{"type":"string","format":"date-time","x-order":0},
        "tags":{"type":"array","items":{"type":"string"},"x-order":1},
        "note":{"type":"string","x-order":2}},"required":["at","tags"],"x-submitMode":"explicit"})");
    form->prefill(R"({"at":"2026-07-05T14:30:15.250Z","tags":[]})");
    harness.settle();
    harness.type(*form, "note", "x");
    REQUIRE(form->ready());
    CHECK(form->body() == R"({"at":"2026-07-05T14:30:15.250Z","tags":[],"note":"x"})");
    harness.type(*form, "at", "2026-07-05T14:30:16");
    CHECK(form->body() == R"({"at":"2026-07-05T14:30:16Z","tags":[],"note":"x"})");
}

// Mutation: judge a computed or read-only number by the places and bounds of an entry (the form is never ready).
TEST_CASE("FormSession: a number nobody can edit does not keep the form from being ready", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Fixed", R"({"properties":{
        "ratio":{"type":"number","x-displayDecimals":2,"x-readonly":true,"x-order":0},
        "total":{"type":"integer","minimum":10,"x-readonly":true,"x-computed":{"inputs":["n"]},"x-order":1},
        "n":{"type":"integer","x-order":2}},"required":["ratio","n"],"x-submitMode":"explicit"})");
    form->prefill(R"({"ratio":0.123456,"total":3,"n":1})");
    harness.settle();
    CHECK(form->ready());
    CHECK_FALSE(form->field("total").error().get().has_value());
    REQUIRE(form->body().has_value());
    CHECK(form->body()->contains(R"("ratio":0.123456)"));
}

// Mutation: blank the draft a unit switch cannot convert.
TEST_CASE("FormSession: a unit switch keeps a draft that is no number", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Probe", kProbe);
    harness.type(*form, "mass", "12x");
    form->field("mass").switchUnit(1);
    harness.settle();
    CHECK(form->field("mass").text().peek() == "12x");
    CHECK(form->field("mass").error().get()->code == "malformed");
}

// Mutation: let `setFormat` replace the locale alone (the list reads as other numbers, or as none).
TEST_CASE("FormSession: a list of numbers is written again when the number format changes",
          "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("List", R"({"properties":{
        "xs":{"type":"array","items":{"type":"number"},"x-order":0}},"required":["xs"],"x-submitMode":"explicit"})");
    form->prefill(R"({"xs":[1.5,2]})");
    harness.settle();
    form->setFormat({.decimalSeparator = ",", .groupSeparator = {}}, {}, {});
    harness.settle();
    CHECK(form->field("xs").text().peek() == "1,5; 2");
    CHECK(form->body() == R"({"xs":[1.5,2]})");
    CHECK_FALSE(form->modified("xs"));
}

// Mutation: compare a refusal with the draft the field holds when the reply arrives.
TEST_CASE("FormSession: a refusal does not mark a value typed after the submission", "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::nullopt; });
    auto const form = harness.session(
        "Refuse", R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"],"x-submitMode":"explicit"})");
    harness.type(*form, "a", "3");
    form->submit();
    harness.settle();
    harness.type(*form, "a", "4");
    harness.server.resolveSubmit(0, R"({"errors":{"a":"3 is taken"}})");
    harness.settle();
    CHECK_FALSE(form->field("a").shownError().has_value());
    harness.type(*form, "a", "3");
    CHECK(form->field("a").shownError() == "3 is taken");
}

// Mutation: skip a field error whose text is empty.
TEST_CASE("FormSession: a refusal with no text still marks its field", "[forms-engine][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{R"({"errors":{"a":""}})"}; });
    auto const form = harness.session(
        "Refuse", R"({"properties":{"a":{"type":"integer","x-order":0}},"required":["a"],"x-submitMode":"explicit"})");
    harness.type(*form, "a", "3");
    form->submit();
    harness.settle();
    CHECK(form->field("a").shownError() == "Not accepted");
}

// Mutation: read the loaded value of a derived member in the rules (the server clears it before it judges them).
TEST_CASE("FormSession: the rules read a derived member as blank", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Derived", R"({"properties":{
        "stamp":{"type":["string","null"],"x-derived":true,"x-order":0},
        "a":{"type":["integer","null"],"x-order":1}},"required":[],"x-submitMode":"explicit",
        "x-rules":[{"kind":"requiredWhen","fields":["a"],"when":{"kind":"engaged","fields":["stamp"]}}]})");
    form->prefill(R"({"stamp":"yesterday"})");
    harness.settle();
    CHECK_FALSE(form->field("a").required().get());
    CHECK(form->ready());
}

// Mutation: let a member nobody can edit keep the object, or send nothing for one whose members all have an answer.
TEST_CASE("FormSession: an object is blank once every member the person edits is", "[forms-engine][session]") {
    Harness harness;
    auto const form = harness.session("Nest", R"({"properties":{
        "opt":{"type":["object","null"],"x-order":0,"properties":{
            "x":{"type":"integer","x-order":0},"sum":{"type":"integer","x-readonly":true,"x-order":1}},"required":["x"]},
        "flags":{"type":"object","x-order":1,"properties":{"on":{"type":"boolean","x-order":0}},"required":["on"]}},
        "required":["flags"],"x-submitMode":"explicit"})");
    form->prefill(R"({"opt":{"x":1,"sum":5}})");
    harness.settle();
    harness.type(*form, "opt.x", "");
    REQUIRE(form->ready());
    CHECK(form->body() == R"({"flags":{"on":false}})");
}
