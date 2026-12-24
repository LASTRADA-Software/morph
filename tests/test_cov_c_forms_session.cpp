// SPDX-License-Identifier: Apache-2.0
//
// How a form session reads the field errors of a save's reply, and what a reply that names them does to what was
// sent.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <memory>
#include <morph/core/completion.hpp>
#include <morph/forms/derive.hpp>
#include <morph/forms/engine/field_control.hpp>
#include <morph/forms/engine/form_session.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "forms_engine_support.hpp"

namespace {

using morph::test::formsengine::Harness;

constexpr std::string_view kThree = R"({"properties":{"a":{"type":"integer","x-order":0},
  "b":{"type":"integer","x-order":1},"c":{"type":"integer","x-order":2}},"required":["a","b","c"],
  "x-submitMode":"explicit"})";

}  // namespace

TEST_CASE("a reply's field errors show at the fields they name, in either of two shapes", "[covc][forms][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) {
        return std::optional<std::string>{
            R"({"errors":{"a":"too big","b":["first","second"],"c":[],"zz":"no such field","a2":5}})"};
    });
    auto const form = harness.session("TestAction", kThree);
    harness.type(*form, "a", "1");
    harness.type(*form, "b", "2");
    harness.type(*form, "c", "3");
    form->submit();
    harness.settle();
    CHECK(form->refusal("a") == std::optional<std::string>{"too big"});
    CHECK(form->refusal("b") == std::optional<std::string>{"first"});
    CHECK_FALSE(form->refusal("c"));
    CHECK_FALSE(form->refusal("zz"));
}

TEST_CASE("a reply with no errors member, or one that is not an object, refuses nothing", "[covc][forms][session]") {
    for (std::string const reply : {R"({"ok":true})", R"({"errors":[1]})", R"(not json)", R"({"errors":{"a":""}})"}) {
        CAPTURE(reply);
        Harness harness;
        harness.server.replyWith([reply](auto const&) { return std::optional<std::string>{reply}; });
        auto const form = harness.session("TestAction", kThree);
        harness.type(*form, "a", "1");
        harness.type(*form, "b", "2");
        harness.type(*form, "c", "3");
        form->submit();
        harness.settle();
        CHECK_FALSE(form->refusal("a"));
    }
}

TEST_CASE("a save refused for a field stays an edit while a clean save is taken as loaded", "[covc][forms][session]") {
    Harness harness;
    bool refuse = true;
    harness.server.replyWith([&refuse](auto const&) {
        return std::optional<std::string>{refuse ? R"({"errors":{"a":"no"}})" : R"({"ok":true})"};
    });
    auto const form = harness.session("TestAction", kThree);
    harness.type(*form, "a", "1");
    harness.type(*form, "b", "2");
    harness.type(*form, "c", "3");
    form->submit();
    harness.settle();
    form->refill(R"({"a":9,"b":9,"c":9})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "1");
    refuse = false;
    form->submit();
    harness.settle();
    form->refill(R"({"a":9,"b":9,"c":9})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "9");
}

namespace {

constexpr std::string_view kDerived = R"({"type":"object","properties":{
  "name":{"type":"string","x-order":0},
  "limit":{"type":"integer","x-derived":true,"x-order":1},
  "sum":{"type":"integer","x-computed":{"inputs":["boxes"]},"x-order":2},
  "crate":{"type":"object","x-order":3,"properties":{
    "width":{"type":"integer","x-order":0},
    "area":{"type":"integer","x-computed":{},"x-order":1}}},
  "boxes":{"type":"array","x-order":4,"items":{"type":"object","properties":{
    "count":{"type":"integer","x-order":0},
    "cap":{"type":"integer","x-derived":true,"x-order":1},
    "total":{"type":"integer","x-computed":{},"x-order":2}}}}},
  "required":["name"]})";

}  // namespace

TEST_CASE("a round of derived values is resolved against the rows it was sent for", "[covc][forms][session]") {
    Harness harness;
    auto const form = harness.session("Derived", kDerived);
    auto const first = form->field("boxes").addRow();
    auto const second = form->field("boxes").addRow();
    harness.settle();
    auto const round = form->captureRound();
    REQUIRE(round.rowKeys.contains("boxes"));
    CHECK(round.rowKeys.at("boxes") == std::vector<std::uint64_t>{first, second});
    form->field("boxes").removeRow(first);
    harness.settle();

    auto const value = [](std::string path, std::string json) {
        return morph::forms::Derived::Value{.path = std::move(path), .value = glz::raw_json{std::move(json)}};
    };
    morph::forms::Derived reply;
    reply.values = {value("limit", "9"),
                    value("boxes[0].cap", "5"),
                    value("boxes[1].cap", "6"),
                    value("boxes[1].count", "7"),
                    value("boxes[7].cap", "1"),
                    value("boxes[x].cap", "1"),
                    value("boxes[1.cap", "1"),
                    value("name[0].cap", "1"),
                    value("boxes[1]", "1"),
                    value("nosuch", "1"),
                    value("crate", "{}"),
                    value("limit", "not json"),
                    value("crate.width.deeper", "1")};
    auto const load = form->loadDerived(round, reply);
    CHECK(load.loaded == 2);
    CHECK(load.refused == std::vector<std::string>{"boxes[1].count", "boxes[7].cap", "boxes[x].cap", "boxes[1.cap",
                                                   "name[0].cap", "boxes[1]", "nosuch", "crate", "limit",
                                                   "crate.width.deeper"});
    CHECK(form->field("limit").text().peek() == "9");

    CHECK(form->loadDerived(round, reply).loaded == 2);
    auto const stale = morph::forms::DeriveRound{.sequence = 0, .body = {}, .rowKeys = {}};
    CHECK(form->loadDerived(stale, reply).loaded == 0);
}

// Mutation: let prefill, reset and refill leave the round in flight alone -> its reply lands on the record loaded
// since.
TEST_CASE("a round of derived values sent before a load loads nothing into what the load left",
          "[covc][forms][session]") {
    using Promise = morph::async::Completion<std::string>::Promise;
    enum class Load : std::uint8_t { None, Prefill, Reset, Refill };
    Load const between = GENERATE(Load::None, Load::Prefill, Load::Reset, Load::Refill);
    bool const evaluation = GENERATE(true, false);
    CAPTURE(static_cast<int>(between), evaluation);
    Harness harness;
    auto const form = harness.session("Derived", kDerived);
    std::vector<std::shared_ptr<Promise>> pending;
    auto const call = [&](std::string const&) {
        auto [completion, promise] = morph::async::Completion<std::string>::makeSettleable(&harness.owner);
        pending.push_back(std::make_shared<Promise>(std::move(promise)));
        return std::move(completion);
    };
    morph::forms::DeriveOptions options;
    if (evaluation) {
        options.evaluate = call;
    } else {
        options.derive = call;
    }
    form->deriveWith(std::move(options));
    // An evaluation writes the computed `sum`, a derive call the derived `limit`.
    std::string const target = evaluation ? "sum" : "limit";
    std::string const reply = evaluation ? R"({"name":"A","sum":1})" : R"({"values":[{"path":"limit","value":1}]})";
    form->prefill(R"({"name":"A","sum":5,"limit":5})");
    harness.settle();
    form->noteCommit();
    REQUIRE(pending.size() == 1);
    std::string expected = "1";
    switch (between) {
        case Load::None:
        default:
            break;
        case Load::Prefill:
            form->prefill(R"({"name":"B","sum":2,"limit":2})");
            expected = "2";
            break;
        case Load::Reset:
            (*form).reset();
            expected = "";
            break;
        case Load::Refill:
            form->refill(R"({"name":"A","sum":2,"limit":2})");
            expected = "2";
            break;
    }
    harness.settle();
    pending.front()->resolve(reply);
    harness.settle();
    CHECK(form->field(target).text().peek() == expected);
    if (between == Load::Refill) {
        // What the refill left is evaluated again, and that round's reply loads.
        REQUIRE(pending.size() == 2);
        pending.back()->resolve(evaluation ? R"({"name":"A","sum":3})" : R"({"values":[{"path":"limit","value":3}]})");
        harness.settle();
        CHECK(form->field(target).text().peek() == "3");
    } else {
        CHECK(pending.size() == 1);
    }
    CHECK(form->deriveState() == morph::forms::DeriveState::Current);
    // A round sent after the load loads as usual.
    form->noteCommit();
    REQUIRE_FALSE(pending.empty());
    pending.back()->resolve(evaluation ? R"({"name":"A","sum":4})" : R"({"values":[{"path":"limit","value":4}]})");
    harness.settle();
    CHECK(form->field(target).text().peek() == "4");
}

TEST_CASE("an evaluation's computed values land on the fields and rows it was sent for", "[covc][forms][session]") {
    Harness harness;
    auto const form = harness.session("Derived", kDerived);
    form->field("boxes").addRow();
    form->field("boxes").addRow();
    harness.settle();
    auto const round = form->captureRound();
    auto const* const body = R"({"sum":3,"crate":{"area":16},"boxes":[{"total":1},{"total":2},{"total":99}]})";
    auto const load = form->loadDerived(round, std::string_view{body});
    CHECK(load.loaded == 4);
    CHECK(form->field("sum").text().peek() == "3");

    auto const later = form->captureRound();
    CHECK(form->loadDerived(later, std::string_view{R"([1])"}).loaded == 0);
    CHECK(form->loadDerived(later, std::string_view{"not json"}).loaded == 0);
    CHECK(form->loadDerived(later, std::string_view{R"({"crate":5,"boxes":{"x":1}})"}).loaded == 1);
    CHECK(form->loadDerived(later, std::string_view{R"({"boxes":[5,{"total":8}]})"}).loaded == 2);
    CHECK(form->loadDerived(round, std::string_view{body}).loaded == 0);
}

namespace {

constexpr std::string_view kRows = R"({"type":"object","properties":{
  "note":{"type":["string","null"],"x-order":0},
  "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{
    "name":{"type":["string","null"],"x-order":0}}}}},
  "required":[]})";

}  // namespace

TEST_CASE("a field is found by its path, by row position or by row key, and refused when it is not there",
          "[covc][forms][session]") {
    Harness harness;
    auto const form = harness.session("Rows", kRows);
    form->prefill(R"({"note":"n","rows":[{"name":"a"},{"name":"b"}]})");
    harness.settle();
    CHECK(form->field("rows[1].name").draft() == "b");
    auto const key = form->field("rows").rows().front()->key();
    CHECK(form->field("rows#" + std::to_string(key) + ".name").draft() == "a");
    for (std::string_view const missing : {"rows[5].name", "rows[x].name", "rows[0", "rows#x.name", "rows#999.name",
                                           "rows[0]", "rows#1", "nosuch", "rows.name", "note.deeper", ""}) {
        CAPTURE(missing);
        CHECK_THROWS_AS(form->field(missing), std::out_of_range);
    }
    CHECK_FALSE(form->refusal("nosuch"));
}

TEST_CASE("rows are inserted, removed and restored where they stood", "[covc][forms][session]") {
    Harness harness;
    auto const form = harness.session("Rows", kRows);
    form->prefill(R"({"rows":[{"name":"a"},{"name":"b"},{"name":"c"}]})");
    harness.settle();
    auto& rows = form->field("rows");
    CHECK(form->field("note").insertRow(0) == 0);
    auto const first = rows.insertRow(0);
    CHECK(first != 0);
    CHECK(rows.rows().front()->key() == first);
    CHECK(rows.insertRow(99) != first);
    CHECK(rows.rows().size() == 5);

    CHECK(rows.removeRows(std::vector<std::uint64_t>{12345}).empty());
    auto const keys = std::vector<std::uint64_t>{rows.rows().at(1)->key(), rows.rows().at(3)->key()};
    auto removed = rows.removeRows(keys);
    REQUIRE(removed.size() == 2);
    CHECK(rows.rows().size() == 3);
    rows.restoreRows({});
    rows.restoreRows(std::move(removed));
    CHECK(rows.rows().size() == 5);
    CHECK(rows.rows().at(1)->key() == keys.front());
}

TEST_CASE("reverting a row restores its loaded cells, or removes a row added since the load",
          "[covc][forms][session]") {
    Harness harness;
    auto const form = harness.session("Rows", kRows);
    form->prefill(R"({"rows":[{"name":"a"}]})");
    harness.settle();
    auto const loaded = form->field("rows").rows().front()->key();
    form->field("rows[0].name").text().set("changed");
    harness.settle();
    CHECK(form->modified("rows#" + std::to_string(loaded) + ".name"));
    form->revert("rows#" + std::to_string(loaded));
    harness.settle();
    CHECK(form->field("rows[0].name").draft() == "a");
    CHECK_FALSE(form->modified("rows#" + std::to_string(loaded) + ".name"));

    auto const added = form->field("rows").addRow();
    harness.settle();
    CHECK(form->field("rows").rows().size() == 2);
    form->revert("rows#" + std::to_string(added));
    harness.settle();
    CHECK(form->field("rows").rows().size() == 1);
    form->revert("rows#999");
    form->revert("rows#x");
    CHECK(form->field("rows").rows().size() == 1);
}

// Mutation: leave the collection engaged when a revert removes its last added row -> the body gains "rows":[].
TEST_CASE("reverting every row added since the load gives back the collection the record had",
          "[covc][forms][session]") {
    constexpr std::string_view kList = R"({"properties":{
      "n":{"type":"integer","x-order":0},
      "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{"x":{"type":"integer"}}}}},
      "x-submitMode":"explicit"})";
    struct Loaded {
        std::string_view record;
        std::string_view body;
    };
    auto const loaded =
        GENERATE(Loaded{.record = R"({"n":1})", .body = R"({"n":1})"},
                 Loaded{.record = R"({"n":1,"rows":null})", .body = R"({"n":1})"},
                 Loaded{.record = R"({"n":1,"rows":[]})", .body = R"({"n":1,"rows":[]})"},
                 Loaded{.record = R"({"n":1,"rows":[{"x":3}]})", .body = R"({"n":1,"rows":[{"x":3}]})"});
    int const added = GENERATE(1, 2);
    CAPTURE(loaded.record, added);
    Harness harness;
    auto const form = harness.session("List", kList);
    form->prefill(loaded.record);
    harness.settle();
    REQUIRE(form->body() == std::optional<std::string>{loaded.body});
    auto const before = form->field("rows").rows().size();
    std::vector<std::uint64_t> keys;
    keys.reserve(static_cast<std::size_t>(added));
    for (int row = 0; row < added; ++row) {
        keys.push_back(form->field("rows").addRow());
    }
    harness.settle();
    for (std::uint64_t const key : keys) {
        form->revert("rows#" + std::to_string(key));
        harness.settle();
    }
    CHECK(form->field("rows").rows().size() == before);
    CHECK(form->body() == std::optional<std::string>{loaded.body});
    form->refill(R"({"n":1,"rows":[{"x":5},{"x":6}]})");
    harness.settle();
    CHECK(form->field("rows").rows().size() == 2);
}

TEST_CASE("a row a person removes by hand leaves the collection engaged; only a revert gives the record's back",
          "[covc][forms][session]") {
    constexpr std::string_view kList = R"({"properties":{
      "n":{"type":"integer","x-order":0},
      "rows":{"type":"array","x-order":1,"items":{"type":"object","properties":{"x":{"type":"integer"}}}}},
      "x-submitMode":"explicit"})";
    Harness harness;
    auto const form = harness.session("List", kList);
    form->prefill(R"({"n":1})");
    harness.settle();
    auto const key = form->field("rows").addRow();
    form->field("rows").removeRow(key);
    harness.settle();
    CHECK(form->body() == std::optional<std::string>{R"({"n":1,"rows":[]})"});
}

namespace {

// Four object levels hold their members; the fifth is truncated, and its value travels as the JSON it was given.
constexpr std::string_view kDeep = R"({"type":"object","properties":{
  "l1":{"type":"object","x-order":0,"properties":{"l2":{"type":"object","properties":{"l3":{"type":"object","properties":{
    "l4":{"type":"object","properties":{
      "obj":{"type":"object","properties":{"x":{"type":"integer"}}},
      "list":{"type":"array","items":{"type":"object","properties":{"y":{"type":"integer"}}}}}}}}}}}},
  "top":{"type":"integer","x-order":1}},
  "required":["top"]})";

}  // namespace

TEST_CASE("a member below the nesting depth travels as the JSON it was given", "[covc][forms][session]") {
    Harness harness;
    auto const form = harness.session("Deep", kDeep);
    form->prefill(R"({"top":1,"l1":{"l2":{"l3":{"l4":{"obj":{"x":7},"list":[{"y":1},{"y":2}]}}}}})");
    harness.settle();
    auto& deepList = form->field("l1.l2.l3.l4.list");
    auto& deepObject = form->field("l1.l2.l3.l4.obj");
    INFO(deepList.draft());
    CHECK(deepList.spec().truncated);
    CHECK(deepObject.spec().truncated);
    CHECK(deepObject.draft().contains("\"x\":7"));
    CHECK(deepList.draft().contains("\"y\":2"));
    CHECK(deepList.edit(*morph::forms::detail::engine::parseJson(R"([{"y":3}])")).has_value());
    harness.settle();
    CHECK(deepList.draft().contains("\"y\":3"));
    CHECK(deepList.edit(*morph::forms::detail::engine::parseJson("5")).has_value());
}

TEST_CASE("a reply's row error names the row that was sent, wherever it is when the reply arrives",
          "[covc][forms][session]") {
    constexpr std::string_view kSentRows = R"({"properties":{"rows":{"type":"array","x-order":0,
      "items":{"type":"object","properties":{"mass":{"type":"integer"}},"required":["mass"]}}},
      "required":["rows"],"x-submitMode":"explicit"})";
    for (bool const removeFirst : {true, false}) {
        CAPTURE(removeFirst);
        Harness harness;
        harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
        auto const form = harness.session("TestAction", kSentRows);
        form->prefill(R"({"rows":[{"mass":1},{"mass":2}]})");
        harness.settle();
        auto& rows = form->field("rows");
        REQUIRE(rows.rows().size() == 2);
        auto const firstKey = rows.rows().front()->key();
        auto const secondKey = rows.rows().back()->key();
        form->submit();
        harness.settle();
        // While the call is in flight a row is removed: the reply's `rows[1]` is still the second row sent.
        rows.removeRow(removeFirst ? firstKey : secondKey);
        harness.settle();
        std::string const reply = R"({"errors":{"rows[1].mass":"too heavy"}})";
        harness.server.resolveSubmit(0, reply);
        harness.settle();
        CHECK_FALSE(form->saves(reply));
        if (removeFirst) {
            // The second row sent is the first now, and keeps its message.
            CHECK(form->field("rows[0].mass").path() == "rows#" + std::to_string(secondKey) + ".mass");
            CHECK(form->refusal("rows[0].mass") == std::optional<std::string>{"too heavy"});
        } else {
            // The row the error names is gone: no field shows it, and the remaining one is not blamed.
            CHECK_FALSE(form->refusal("rows[0].mass"));
        }
    }
}

// Mutation: call the host's evaluate/derive directly instead of through callHost, or tell `refused` before the round
// settles -> the round stays Running and no later round is sent.
TEST_CASE("a derive call that throws, returns an empty Completion or whose refused callback throws ends its round",
          "[covc][forms][session]") {
    enum class Fault : std::uint8_t { Throws, Empty, RefusedThrows };
    Fault const fault = GENERATE(Fault::Throws, Fault::Empty, Fault::RefusedThrows);
    bool const viaEvaluation = GENERATE(true, false);
    // The refused callback is a derive call's alone.
    bool const evaluation = fault != Fault::RefusedThrows && viaEvaluation;
    CAPTURE(static_cast<int>(fault), evaluation);
    Harness harness;
    auto const form = harness.session("Derived", kDerived);
    int calls = 0;
    auto const call = [&](std::string const&) -> morph::async::Completion<std::string> {
        ++calls;
        switch (fault) {
            case Fault::Throws:
                throw std::runtime_error{"channel closed"};
            case Fault::Empty:
                return {};
            case Fault::RefusedThrows:
            default:
                break;
        }
        auto [completion, promise] = morph::async::Completion<std::string>::makeSettleable(&harness.owner);
        // `name` is no derived member, so the round refuses it.
        promise.resolve(R"({"values":[{"path":"name","value":"x"}]})");
        return std::move(completion);
    };
    morph::forms::DeriveOptions options;
    if (evaluation) {
        options.evaluate = call;
    } else {
        options.derive = call;
    }
    options.refused = [](std::vector<std::string> const&) { throw std::runtime_error{"host callback"}; };
    form->deriveWith(std::move(options));
    form->noteCommit();
    harness.settle();
    CHECK(calls == 1);
    CHECK(form->deriveState() ==
          (fault == Fault::RefusedThrows ? morph::forms::DeriveState::Current : morph::forms::DeriveState::Failed));
    form->noteCommit();
    harness.settle();
    CHECK(calls == 2);
}

namespace {

constexpr std::string_view kOneField =
    R"({"properties":{"a":{"type":"integer","x-order":0}},"x-submitMode":"explicit"})";

}  // namespace

// Mutation: leave the outcome's record unchecked when accepting what was sent -> the reply for A marks B's equal
// edit as saved, and the refill overwrites it.
TEST_CASE("a save's reply that lands after another record was loaded marks nothing of that record saved",
          "[covc][forms][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    auto const form = harness.session("TestAction", kOneField);
    form->prefill(R"({"a":1})");
    harness.settle();
    harness.type(*form, "a", "5");
    form->submit();
    harness.settle();
    REQUIRE(harness.server.submits().size() == 1);

    form->prefill(R"({"a":2})");
    harness.settle();
    harness.type(*form, "a", "5");
    harness.server.resolveSubmit(0, "{}");
    harness.settle();
    CHECK(form->modified("a"));
    CHECK_FALSE(form->outcomeCurrent());
    form->refill(R"({"a":2})");
    harness.settle();
    CHECK(form->field("a").text().peek() == "5");
}

// Mutation: show the mutation's last outcome whatever was loaded since -> row 2's refusal shows on row 1.
TEST_CASE("a save's outcome is not shown as the outcome of the next record loaded", "[covc][forms][session]") {
    Harness harness;
    harness.server.replyWith([](auto const&) { return std::optional<std::string>{}; });
    auto const form = harness.session("TestAction", kOneField);
    form->prefill(R"({"a":2})");
    harness.settle();
    harness.type(*form, "a", "7");
    form->submit();
    harness.settle();
    harness.server.rejectSubmit(0, "refused");
    harness.settle();
    REQUIRE(form->lastError() != nullptr);
    CHECK(form->outcomeCurrent());
    CHECK(morph::forms::detail::engine::resultText(*form).starts_with("error: "));

    form->prefill(R"({"a":1})");
    harness.settle();
    CHECK_FALSE(form->outcomeCurrent());
    CHECK(morph::forms::detail::engine::resultText(*form).empty());

    // A field error in a reply that lands after the next load names nothing of the record loaded.
    harness.type(*form, "a", "8");
    form->submit();
    harness.settle();
    REQUIRE(harness.server.submits().size() == 2);
    form->prefill(R"({"a":3})");
    harness.settle();
    harness.type(*form, "a", "8");
    harness.server.resolveSubmit(1, R"({"errors":{"a":"too big"}})");
    harness.settle();
    CHECK_FALSE(form->refusal("a").has_value());
    CHECK(morph::forms::detail::engine::resultText(*form).empty());

    // The record's own submission is current again.
    form->submit();
    harness.settle();
    REQUIRE(harness.server.submits().size() == 3);
    harness.server.resolveSubmit(2, "{}");
    harness.settle();
    CHECK(form->outcomeCurrent());
    CHECK(morph::forms::detail::engine::resultText(*form) == "ok: {}");
}
