// SPDX-License-Identifier: Apache-2.0

// The interpreter's building blocks, one at a time: the defaults of InterpreterHost, the failure texts and error
// kinds, the row helpers `patch` and `optimistic` are built on, and BridgeDispatcher's refusal of an `evaluate` query
// it has no evaluator for.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <morph/core/backend.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/changes.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/interpreter.hpp>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::Value;
using ui::ValueList;
using ui::ValueRecord;

namespace {

Value record(std::initializer_list<std::pair<std::string const, Value>> fields) {
    ValueRecord made;
    for (auto const& [name, value] : fields) {
        made.insert_or_assign(name, value);
    }
    return Value{std::move(made)};
}

Value row(std::int64_t id, std::string const& name) { return record({{"id", Value{id}}, {"name", Value{name}}}); }

}  // namespace

// Mutation: make any InterpreterHost default answer `true`, or act on its arguments.
TEST_CASE("InterpreterHost: every default answers not supported and changes nothing", "[ui][interpreter][host]") {
    ui::InterpreterHost host;
    bool called = false;
    CHECK_FALSE(host.navigate(
        ui::NavigateRequest{.screen = "s", .route = {}, .params = {}, .as = {}}, [&](Value const&) { called = true; },
        [&] { called = true; }));
    CHECK_FALSE(host.closeSelf("s", Value{"r"}));
    CHECK_FALSE(host.hostCommand("beep", Value{}));
    CHECK_FALSE(host.switchBackend("staging", [&](std::expected<void, std::string> const&) { called = true; }));
    host.resetPrefs("s", "all");
    host.setLocale("de");
    CHECK_FALSE(host.notify("hi", "info"));
    CHECK_FALSE(host.signIn(Value{}));
    host.signOut();
    CHECK_FALSE(host.setAppValue("banner", Value{"hey"}));
    auto const progress = [&](Value const&) { called = true; };
    auto const done = [&](std::expected<Value, std::string> const&) { called = true; };
    CHECK_FALSE(host.upload(Value{"/tmp/a"}, progress, done));
    // uploadFor's default is upload, with the mutation dropped.
    CHECK_FALSE(
        host.uploadFor(ui::UploadRequest{.file = Value{"/tmp/a"}, .modelType = "M", .action = "A"}, progress, done));
    CHECK_FALSE(host.download(Value{"ref"}, "dialog", Value{"a.csv"}, done));
    host.preferenceChanged("s", "density", Value{"compact"});
    host.permissionsStale();
    CHECK_FALSE(called);
}

// Mutation: drop a catch arm from defaultErrorKind (that failure is classified `error`).
TEST_CASE("interpreter: the default error kinds name the bridge's own failures", "[ui][interpreter]") {
    using ui::detail::defaultErrorKind;
    CHECK(defaultErrorKind(std::make_exception_ptr(morph::backend::DisconnectedError{})) == "offline");
    CHECK(defaultErrorKind(std::make_exception_ptr(morph::backend::TimeoutError{})) == "timeout");
    CHECK(defaultErrorKind(std::make_exception_ptr(morph::backend::ClientTimeoutError{})) == "timeout");
    CHECK(defaultErrorKind(std::make_exception_ptr(morph::backend::BackendChangedError{})) == "backendChanged");
    CHECK(defaultErrorKind(std::make_exception_ptr(std::runtime_error{"x"})) == "error");
    CHECK(defaultErrorKind(std::make_exception_ptr(42)) == "error");
}

// Mutation: drop the unauthorized arm of defaultErrorKind (a server's refusal is classified `error`, so a shell part
// the signed-out sign-in screen asks for is reported as a failure).
TEST_CASE("interpreter: a server's refusal is the error kind denied, and only that exact text", "[ui][interpreter]") {
    using ui::detail::defaultErrorKind;
    CHECK(defaultErrorKind(std::make_exception_ptr(std::runtime_error{"unauthorized"})) == "denied");
    CHECK(defaultErrorKind(std::make_exception_ptr(std::runtime_error{"unauthorized: the ledger is closed"})) ==
          "error");
    CHECK(defaultErrorKind(std::make_exception_ptr(std::runtime_error{""})) == "error");
}

// Mutation: drop the UnauthorizedError arm of defaultErrorKind (a refused register or attach is then `error`).
TEST_CASE("interpreter: a refused register or attach is the error kind denied", "[ui][interpreter]") {
    using ui::detail::defaultErrorKind;
    CHECK(defaultErrorKind(morph::wire::controlFailure("register", "unauthorized")) == "denied");
    CHECK(defaultErrorKind(morph::wire::controlFailure("attach", "unauthorized")) == "denied");
    CHECK(defaultErrorKind(morph::wire::controlFailure("register", "server busy")) == "error");
    CHECK(defaultErrorKind(morph::wire::controlFailure("register", "unauthorized: closed")) == "error");
}

// Mutation: move the ActionRefusal arm of defaultErrorKind after the runtime_error arm (a refusal worded
// `unauthorized` is then classified `denied`).
TEST_CASE("interpreter: an action's own refusal keeps the error kind whatever it says", "[ui][interpreter]") {
    using ui::detail::defaultErrorKind;
    morph::model::ActionRefusal const refusal{"app.closed", {}, "unauthorized"};
    CHECK(defaultErrorKind(std::make_exception_ptr(refusal)) == "error");
}

// Mutation: report a non-standard exception's text as empty instead of `unknown error`.
TEST_CASE("interpreter: a failure's text is what() or `unknown error`", "[ui][interpreter]") {
    using ui::detail::failureText;
    CHECK(failureText(std::make_exception_ptr(std::runtime_error{"it broke"})) == "it broke");
    CHECK(failureText(std::make_exception_ptr(42)) == "unknown error");
}

// Mutation: merge a non-record `with` into a record row (the row keeps its fields).
TEST_CASE("interpreter: a row merge writes record fields over a record, anything else replaces the row",
          "[ui][interpreter]") {
    using ui::detail::mergeRow;
    CHECK(mergeRow(row(1, "a"), record({{"name", Value{"b"}}})) == row(1, "b"));
    CHECK(mergeRow(row(1, "a"), Value{"gone"}) == Value{"gone"});
    CHECK(mergeRow(Value{std::int64_t{3}}, row(2, "c")) == row(2, "c"));
}

// Mutation: let patchRows treat a null key as matching rows without an id (the row without one is replaced).
TEST_CASE("interpreter: a patch finds its row by id in the list or in the record member holding it",
          "[ui][interpreter]") {
    using ui::detail::PatchMiss;
    using ui::detail::patchRows;
    Value const list{ValueList{row(1, "a"), row(2, "b"), record({{"name", Value{"no id"}}})}};
    auto const patched = patchRows(list, "", Value{std::int64_t{2}}, record({{"name", Value{"B"}}}));
    REQUIRE(patched.has_value());
    CHECK(*patched == Value{ValueList{row(1, "a"), row(2, "B"), record({{"name", Value{"no id"}}})}});

    auto const nullKey = patchRows(list, "", Value{}, record({{"name", Value{"x"}}}));
    REQUIRE_FALSE(nullKey.has_value());
    CHECK(nullKey.error() == PatchMiss::NoRow);
    auto const missing = patchRows(list, "", Value{std::int64_t{9}}, record({}));
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error() == PatchMiss::NoRow);

    Value const holder = record({{"rows", list}, {"total", Value{std::int64_t{3}}}});
    auto const inMember = patchRows(holder, "rows", Value{std::int64_t{1}}, record({{"name", Value{"A"}}}));
    REQUIRE(inMember.has_value());
    CHECK(*inMember->field("total") == Value{std::int64_t{3}});
    CHECK(inMember->field("rows")->asList()->front() == row(1, "A"));
    CHECK(patchRows(holder, "absent", Value{std::int64_t{1}}, record({})).error() == PatchMiss::NoList);
    CHECK(patchRows(list, "rows", Value{std::int64_t{1}}, record({})).error() == PatchMiss::NoList);
    CHECK(patchRows(record({{"rows", Value{"flat"}}}), "rows", Value{std::int64_t{1}}, record({})).error() ==
          PatchMiss::NoList);
    CHECK(patchRows(Value{"flat"}, "", Value{std::int64_t{1}}, record({})).error() == PatchMiss::NoList);
}

// Mutation: strip fields from a scalar by returning null (the scalar is lost).
TEST_CASE("interpreter: withoutFields strips records and the records of a list, and keeps a scalar",
          "[ui][interpreter]") {
    using ui::detail::withoutFields;
    std::vector<std::string> const secret{"name"};
    CHECK(withoutFields(row(1, "a"), secret) == record({{"id", Value{std::int64_t{1}}}}));
    CHECK(withoutFields(Value{ValueList{row(1, "a")}}, secret) ==
          Value{ValueList{record({{"id", Value{std::int64_t{1}}}})}});
    CHECK(withoutFields(Value{"plain"}, secret) == Value{"plain"});
    CHECK(withoutFields(row(1, "a"), {}) == row(1, "a"));
}

// Mutation: execute an `evaluate` call as a plain action when no evaluator is given (it reaches the bridge).
TEST_CASE("BridgeDispatcher refuses an evaluate query it has no evaluator for", "[ui][interpreter]") {
    morph::testing::StepExecutor owner;
    morph::bridge::Bridge bridge{std::make_unique<morph::backend::LocalBackend>(owner), owner};
    ui::BridgeDispatcher dispatcher{bridge, &owner};
    std::shared_ptr<ui::ModelChannel> const channel =
        dispatcher.bind("Lims_SampleModel", morph::bridge::BindSharing::Private, "");
    std::optional<std::string> refused;
    auto completion = channel->execute("Lims_Attach", "{}", ui::CallOptions{.evaluate = true, .queueOffline = false});
    completion.onError([&](std::exception_ptr const& error) { refused = ui::detail::failureText(error); });
    owner.runAll();
    CHECK(refused == "evaluate needs the UI service");
}

namespace {

/// A dispatcher whose channels are null, or throw from `execute`.
class BrokenDispatcher final : public ui::Dispatcher {
public:
    explicit BrokenDispatcher(bool nullChannels) : _null{nullChannels} {}

    [[nodiscard]] std::shared_ptr<ui::ModelChannel> bind(std::string const& typeId, morph::bridge::BindSharing sharing,
                                                         std::string const& instanceKey) override {
        static_cast<void>(typeId);
        static_cast<void>(sharing);
        static_cast<void>(instanceKey);
        ++binds;
        return _null ? nullptr : std::make_shared<Throwing>();
    }

    int binds = 0;

private:
    class Throwing final : public ui::ModelChannel {
    public:
        [[nodiscard]] morph::async::Completion<std::string> execute(std::string const& actionId,
                                                                    std::string const& bodyJson,
                                                                    ui::CallOptions options) override {
            static_cast<void>(bodyJson);
            static_cast<void>(options);
            throw std::runtime_error{"wire down for " + actionId};
        }
    };

    bool _null;
};

constexpr std::string_view kBroken = R"({
  "vocab": "ui/1", "id": "broken",
  "models": { "auth": { "type": "Auth_SessionModel" }, "sample": { "type": "Lims_SampleModel" } },
  "queries": { "who": { "model": "auth", "action": "Auth_Token" } },
  "mutations": { "save": { "model": "sample", "action": "Lims_Attach", "body": { "obj": {} } } },
  "view": { "kind": "column", "children": [
    { "kind": "text", "testId": "queryError", "text": { "fn": "coalesce", "args": [ { "error": "who" }, "-" ] } },
    { "kind": "text", "testId": "saveError", "text": { "fn": "coalesce", "args": [ { "error": "save" }, "-" ] } },
    { "kind": "button", "testId": "save", "label": "save", "onClick": [ { "run": "save" } ] } ] } })";

}  // namespace

// Mutation: send a query or a mutation through a null channel (it crashes), or let a throwing channel escape the
// interpreter (the click throws).
TEST_CASE("interpreter: a channel that is missing or throws fails the query and the mutation", "[ui][interpreter]") {
    bool const nullChannels = GENERATE(true, false);
    morph::ui::testing::Harness h;
    BrokenDispatcher dispatcher{nullChannels};
    ui::Interpreter interpreter{h.session, dispatcher, ui::InterpreterOptions{.host = &h.host}};
    auto screen =
        interpreter.mount(morph::ui::testing::loadOrFail(kBroken, morph::ui::testing::corpusCatalog()), {}, h.backend);
    REQUIRE(screen.has_value());
    h.settle();
    h.backend.click(h.byTestId("Button", "save"));
    h.settle();
    CHECK(dispatcher.binds > 0);
    // Internal failures: the screen shows the generic sentence, never the reason, which is logged.
    CHECK(h.text("queryError") == "This could not be completed.");
    CHECK(h.text("saveError") == "This could not be completed.");
}

// GCC 15 at -O3 loses track of the variant's index once a list's make_shared is inlined, and reports the
// string branch of engaged() as reading an uninitialized length on a value that holds a list -- a branch it
// can never take.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
// Mutation: count an empty list as engaged.
TEST_CASE("interpreter: engaged is false for null, empty text and an empty list", "[ui][interpreter]") {
    using ui::detail::engaged;
    CHECK_FALSE(engaged(Value{}));
    CHECK_FALSE(engaged(Value{""}));
    CHECK_FALSE(engaged(Value{ValueList{}}));
    CHECK(engaged(Value{ValueList{Value{std::int64_t{0}}}}));
    CHECK(engaged(Value{"x"}));
    CHECK(engaged(Value{false}));
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

// Mutation: show a quantity without its unit.
TEST_CASE("interpreter: a quantity's text is its number and its unit", "[ui][interpreter]") {
    ui::FormatContext const format;
    Value const quantity{
        ui::Quantity{.value = morph::math::Rational{morph::math::Numerator{15}, morph::math::Denominator{10},
                                                    morph::math::DecimalPlaces{1}},
                     .unit = "mg"}};
    CHECK(ui::detail::textOf(quantity, format) == "1.5 mg");
    CHECK(ui::detail::textOf(Value{}, format).empty());
    CHECK(ui::detail::textOf(Value{true}, format) == "true");
}

// Mutation: drop a case from commandKey (that command reports as `unknown`).
TEST_CASE("interpreter: every command kind has its key, and an unknown one is `unknown`", "[ui][interpreter]") {
    using ui::CommandKind;
    using ui::detail::commandKey;
    CHECK(commandKey(CommandKind::All) == "all");
    CHECK(commandKey(CommandKind::Seq) == "seq");
    CHECK(commandKey(static_cast<CommandKind>(250)) == "unknown");
}

// Mutation: leave the user depth raised when a user event throws (later writes still count as the user's).
TEST_CASE("Session::asUser restores the user depth when the body throws", "[ui][interpreter]") {
    morph::ui::testing::Harness h;
    CHECK_THROWS_AS(h.session.asUser([] { throw std::runtime_error{"no"}; }), std::runtime_error);
    h.session.noteWrite();
    CHECK_FALSE(h.session.lastWriteByUser());
    h.session.asUser([&] { h.session.noteWrite(); });
    CHECK(h.session.lastWriteByUser());
}

namespace {

morph::math::Rational onePointFive() {
    return morph::math::Rational{morph::math::Numerator{15}, morph::math::Denominator{10},
                                 morph::math::DecimalPlaces{1}};
}

}  // namespace

// Mutation: send an exact quantity prop as formatted text (it loses its places), or drop its unit.
TEST_CASE("interpreter: a custom component's int or exact prop is plain decimal text, units included",
          "[ui][interpreter][custom]") {
    using ui::detail::componentText;
    ui::FormatContext const format;
    Value const quantity{ui::Quantity{.value = onePointFive(), .unit = "mg"}};
    CHECK(componentText(quantity, "exact", format) == "1.5 mg");
    CHECK(componentText(quantity, "int", format) == "1.5 mg");
    CHECK(componentText(Value{ui::Decimal{.value = onePointFive()}}, "exact", format) == "1.5");
    CHECK(componentText(Value{std::int64_t{7}}, "int", format) == "7");
    CHECK(componentText(Value{"x"}, "exact", format) == "x");
    CHECK(componentText(Value{"x"}, "json", format) == R"("x")");
    CHECK(componentText(quantity, "data", format) == R"({"value":1.5,"unit":"mg"})");
    CHECK(componentText(Value{ui::Decimal{.value = onePointFive()}}, "data", format) == "1.5");
    CHECK(componentText(Value{}, "data", format) == "null");
}

// Mutation: make componentNumber read anything that is not an int as zero (a decimal or a quantity loses its value).
TEST_CASE("interpreter: a custom component's number prop is an int, decimal or quantity as a double, else zero",
          "[ui][interpreter][custom]") {
    using ui::detail::componentNumber;
    CHECK(componentNumber(Value{std::int64_t{3}}) == 3.0);
    CHECK(componentNumber(Value{ui::Decimal{.value = onePointFive()}}) == 1.5);
    CHECK(componentNumber(Value{ui::Quantity{.value = onePointFive(), .unit = "mg"}}) == 1.5);
    CHECK(componentNumber(Value{"3"}) == 0.0);
}

// Mutation: read a JSON payload without its declared type (a typed event gets text).
TEST_CASE("interpreter: a custom component's payload is an int, a string, or JSON read as its declared type",
          "[ui][interpreter][custom]") {
    using ui::detail::componentPayload;
    CHECK(componentPayload("i:42", nullptr) == Value{std::int64_t{42}});
    CHECK(componentPayload("i:4x", nullptr) == Value{"i:4x"});
    CHECK(componentPayload("s:hello", nullptr) == Value{"hello"});
    ui::Type const intType = ui::Type::of(ui::TypeKind::Int);
    CHECK(componentPayload("17", &intType) == Value{std::int64_t{17}});
    CHECK(componentPayload("17", nullptr) == Value{"17"});
    ui::Type const boolType = ui::Type::of(ui::TypeKind::Bool);
    CHECK(componentPayload("17", &boolType) == Value{"17"});
    CHECK(componentPayload("{not json", &intType) == Value{"{not json"});
}

// Mutation: read a decimal as the fallback instead of truncating it.
TEST_CASE("interpreter: intOf reads an int, truncates a decimal and falls back for anything else",
          "[ui][interpreter]") {
    using ui::detail::intOf;
    CHECK(intOf(Value{std::int64_t{9}}, -1) == 9);
    CHECK(intOf(Value{ui::Decimal{.value = onePointFive()}}, -1) == 1);
    CHECK(intOf(Value{"9"}, -1) == -1);
}

namespace {

constexpr std::string_view kRequired = R"({
  "vocab": "ui/1", "id": "required",
  "state": { "pressed": { "init": 0 } },
  "keys": { "F7": [ { "set": "pressed", "value": 1 } ] },
  "view": { "kind": "column", "children": [
    { "kind": "checkbox", "id": "agree", "testId": "agree", "label": "agree", "required": true },
    { "kind": "select", "id": "unit", "testId": "unit", "label": "Unit", "options": { "lit": [ "g", "kg" ] },
      "required": true },
    { "kind": "text", "testId": "agreeErrors",
      "text": { "fn": "format", "args": [ "{0}", { "fn": "count", "args": [ { "ref": "agree.errors" } ] } ] } },
    { "kind": "text", "testId": "unitErrors",
      "text": { "fn": "format", "args": [ "{0}", { "fn": "count", "args": [ { "ref": "unit.errors" } ] } ] } },
    { "kind": "text", "testId": "pressed", "text": { "fn": "format", "args": [ "{0}", { "ref": "pressed" } ] } } ] } })";

}  // namespace

// Mutation: read a checkbox's or select's `value` for `required` (null: the checkbox is reported unchecked as
// missing, and a chosen unit never clears its error).
TEST_CASE("interpreter: `required` reads a checkbox's checked and a select's selected", "[ui][interpreter]") {
    morph::ui::testing::Harness h;
    auto const screen = h.mount(kRequired);
    // `false` is engaged (spec: only null, "" and an empty list are not), so an unchecked checkbox is not missing.
    CHECK(h.text("agreeErrors") == "0");
    CHECK(h.text("unitErrors") == "1");
    h.backend.choose(h.byTestId("Select", "unit"), ui::Key{std::string{"kg"}});
    h.settle();
    CHECK(h.text("unitErrors") == "0");
}

// Mutation: drop a node's key bindings (the chord does nothing).
TEST_CASE("interpreter: a key chord on a node runs its commands", "[ui][interpreter]") {
    morph::ui::testing::Harness h;
    auto const screen = h.mount(kRequired);
    CHECK(h.text("pressed") == "0");
    CHECK(h.backend.press(h.backend.idOf(screen->root()), "F7"));
    h.settle();
    CHECK(h.text("pressed") == "1");
}

namespace {

constexpr std::string_view kNodeKeys = R"({
  "vocab": "ui/1", "id": "nodeKeys",
  "state": { "hit": { "init": 0 } },
  "view": { "kind": "column", "testId": "page", "keys": { "F8": [ { "set": "hit", "value": 1 } ] }, "children": [
    { "kind": "text", "testId": "hit", "text": { "fn": "format", "args": [ "{0}", { "ref": "hit" } ] } } ] } })";

}  // namespace

// Mutation: drop a view node's key bindings (the chord does nothing).
TEST_CASE("interpreter: a view node's chord runs its commands", "[ui][interpreter]") {
    morph::ui::testing::Harness h;
    auto const screen = h.mount(kNodeKeys);
    CHECK(h.backend.press(h.byTestId("Column", "page"), "F8"));
    h.settle();
    CHECK(h.text("hit") == "1");
}

// Mutation: map a lower-case digit as an upper-case one (`chr - 'A'`), or drop `+` or `/` (each decodes wrongly).
TEST_CASE("interpreter: inline bytes are base64 text over the whole alphabet, or a list of bytes",
          "[ui][interpreter][transfer]") {
    using ui::detail::base64Decode;
    using ui::detail::inlineBytes;
    CHECK(base64Decode("TWFu") == std::string{"Man"});
    CHECK(base64Decode("bWFu") == std::string{"man"});
    CHECK(base64Decode("MTIz") == std::string{"123"});
    CHECK(base64Decode("+/8=") == std::string{"\xFB\xFF"});
    CHECK(base64Decode("TWE=") == std::string{"Ma"});
    CHECK(base64Decode("") == std::string{});
    CHECK_FALSE(base64Decode("TWFuT").has_value());  // one digit past a group carries no whole byte
    CHECK_FALSE(base64Decode("TW-u").has_value());

    CHECK(inlineBytes(Value{"YSxi"}) == std::string{"a,b"});
    CHECK(inlineBytes(Value{"not base64!"}).error() == "the text is not base64");
    CHECK(inlineBytes(Value{ValueList{Value{std::int64_t{97}}, Value{std::int64_t{0}}, Value{std::int64_t{255}}}}) ==
          std::string{"a\0\xFF", 3});
    CHECK(inlineBytes(Value{ValueList{Value{std::int64_t{256}}}}).error() == "a byte list holds integers 0 to 255");
    CHECK(inlineBytes(Value{ValueList{Value{std::int64_t{-1}}}}).error() == "a byte list holds integers 0 to 255");
    CHECK(inlineBytes(Value{ValueList{Value{"a"}}}).error() == "a byte list holds integers 0 to 255");
    CHECK(inlineBytes(Value{std::int64_t{1}}).error() == "inline bytes are base64 text or a list of bytes");
}

// Mutation: accept any JSON for a typed prop (a string payload passes as an int).
TEST_CASE("interpreter: a field component's change is its payload read as the value prop's type",
          "[ui][interpreter][custom]") {
    using ui::detail::changeWire;
    auto const text = [](std::string const& payload, std::string_view type) {
        auto const wire = changeWire(payload, type);
        REQUIRE(wire.has_value());
        REQUIRE(wire->is_string());
        return wire->get<std::string>();
    };
    CHECK(text("s:hello", "string") == "hello");
    CHECK(text("plain", "string") == "plain");
    CHECK(text("\"12.50\"", "exact") == "12.50");

    CHECK(changeWire("i:42", "int")->is_number());
    CHECK(changeWire("4.5", "number")->is_number());
    CHECK(changeWire("7", "exact")->is_number());
    CHECK(changeWire("true", "bool")->is_boolean());
    CHECK(changeWire("null", "int")->is_null());
    CHECK(changeWire("[1,2]", "json")->is_array());
    CHECK(changeWire("[1.5]", "data")->is_array());
    CHECK(text("file:one", "file") == "file:one");

    CHECK(changeWire("{not", "json").error() == "it is not JSON");
    CHECK(changeWire("\"x\"", "int").error() == "it is not an int");
    CHECK(changeWire("\"x\"", "number").error() == "it is not a number");
    CHECK(changeWire("1", "bool").error() == "it is not a bool");
    CHECK(changeWire("true", "exact").error() == "it is not an exact");
}

// Mutation: stop at a record without the key field instead of reading its members as rows (the map's rows are lost).
TEST_CASE("interpreter: held rows are found and patched in a list, under a member, and as a map's values",
          "[ui][interpreter]") {
    using ui::detail::keyedRowsOf;
    using ui::detail::patchHeldRows;
    using ui::detail::RowsByKey;
    Value const byName = record({{"first", row(1, "a")}, {"second", row(2, "b")}, {"note", Value{"not a row"}}});
    Value const held = record({{"rows", Value{ValueList{row(3, "c")}}}, {"byName", byName}});

    std::vector<Value const*> const found = keyedRowsOf(held, {"rows", "byName", "absent"}, "id");
    REQUIRE(found.size() == 3);
    CHECK(*found.at(0) == row(3, "c"));
    CHECK(keyedRowsOf(Value{"flat"}, {"rows"}, "id").empty());

    Value const newer = row(2, "B");
    Value const unrelated = row(9, "z");
    RowsByKey const rows{
        {ui::detail::canonicalJson(Value{std::int64_t{2}}), &newer},
        {ui::detail::canonicalJson(Value{std::int64_t{9}}), &unrelated},
    };
    std::optional<Value> const patched = patchHeldRows(held, {"rows", "byName", "absent"}, "id", rows);
    REQUIRE(patched.has_value());
    CHECK(*patched->field("byName")->field("second") == row(2, "B"));
    CHECK(*patched->field("byName")->field("first") == row(1, "a"));
    CHECK(*patched->field("rows") == Value{ValueList{row(3, "c")}});

    RowsByKey const none{{ui::detail::canonicalJson(Value{std::int64_t{9}}), &unrelated}};
    CHECK_FALSE(patchHeldRows(held, {"rows", "byName", "absent"}, "id", none).has_value());
    CHECK_FALSE(patchHeldRows(Value{"flat"}, {""}, "id", rows).has_value());
}

// Mutation: stop at a record's member without also following its values (a map whose key spells the next member
// loses the rows of its other values, and the client patches fewer rows than core reports changed).
TEST_CASE("interpreter: held rows are found and patched through every container a result can hold them in",
          "[ui][interpreter]") {
    // The rows 1 and 2 of `groups.rows`, and of `groups` for a map at the end, held by each container shape a result
    // type can have on the way: a struct member, a list, a map, a map of lists, and a map in a map. A map's keys are
    // data, so the shapes include maps whose key spells a member of the path.
    using ui::detail::keyedRowsOf;
    using ui::detail::patchHeldRows;
    using ui::detail::RowsByKey;
    auto const group = [](Value rows) { return record({{"rows", std::move(rows)}}); };
    Value const both{ValueList{row(1, "a"), row(2, "b")}};
    Value const one{ValueList{row(1, "a")}};
    Value const two{ValueList{row(2, "b")}};
    struct Shape {
        std::string name;
        Value held;
        std::string path;
    };
    std::vector<Shape> const shapes = {
        {.name = "a struct", .held = record({{"groups", group(both)}}), .path = "groups.rows"},
        {.name = "a list",
         .held = record({{"groups", Value{ValueList{group(one), group(two)}}}}),
         .path = "groups.rows"},
        {.name = "a map",
         .held = record({{"groups", record({{"g1", group(one)}, {"g2", group(two)}})}}),
         .path = "groups.rows"},
        {.name = "a map of lists",
         .held = record(
             {{"groups", record({{"g1", Value{ValueList{group(one)}}}, {"g2", Value{ValueList{group(two)}}}})}}),
         .path = "groups.rows"},
        {.name = "a map in a map",
         .held = record(
             {{"groups", record({{"north", record({{"g1", group(one)}})}, {"south", record({{"g2", group(two)}})}})}}),
         .path = "groups.rows"},
        {.name = "a map of rows at the end",
         .held = record({{"groups", record({{"g1", row(1, "a")}, {"g2", row(2, "b")}})}}),
         .path = "groups"},
        {.name = "a map of row lists at the end",
         .held = record({{"groups", record({{"g1", one}, {"g2", two}})}}),
         .path = "groups"},
        {.name = "a map whose key spells the next member",
         .held = record({{"groups", record({{"rows", group(one)}, {"g2", group(two)}})}}),
         .path = "groups.rows"},
        {.name = "a map in a map whose key spells a member",
         .held = record(
             {{"groups", record({{"groups", record({{"g1", group(one)}})}, {"rows", record({{"g2", group(two)}})}})}}),
         .path = "groups.rows"},
    };
    // The keys core reports changed for the same result, read from its JSON: the client patches exactly those rows.
    auto const coreKeys = [](Value const& held, std::string const& path) {
        morph::effects::detail::ResultJson json;
        REQUIRE_FALSE(glz::read_json(json, ui::detail::canonicalJson(held)));
        std::vector<glz::raw_json> keys;
        morph::effects::detail::collectKeysAtPath(json, path, "id", keys);
        std::set<std::string> out;
        for (glz::raw_json const& key : keys) {
            out.insert(key.str);
        }
        return out;
    };
    Value const newer = row(2, "B");
    RowsByKey const rows{{ui::detail::canonicalJson(Value{std::int64_t{2}}), &newer}};
    for (Shape const& shape : shapes) {
        CAPTURE(shape.name);
        std::vector<Value const*> const found = keyedRowsOf(shape.held, {shape.path}, "id");
        std::set<std::string> clientKeys;
        for (Value const* const held : found) {
            clientKeys.insert(ui::detail::canonicalJson(*held->field("id")));
        }
        CHECK(clientKeys == coreKeys(shape.held, shape.path));
        std::optional<Value> const patched = patchHeldRows(shape.held, {shape.path}, "id", rows);
        CHECK(found.size() == 2);
        CHECK(patched.has_value());
        if (found.size() != 2 || !patched) {
            continue;
        }
        // The order rows are found in is the walk's, which differs between shapes; they are compared by key.
        auto const byKey = [](std::vector<Value const*> held) {
            std::ranges::sort(held, [](Value const* left, Value const* right) {
                return *left->field("id")->asInt() < *right->field("id")->asInt();
            });
            return held;
        };
        std::vector<Value const*> const sorted = byKey(found);
        CHECK(*sorted.at(0) == row(1, "a"));
        CHECK(*sorted.at(1) == row(2, "b"));
        std::vector<Value const*> const after = byKey(keyedRowsOf(*patched, {shape.path}, "id"));
        REQUIRE(after.size() == 2);
        CHECK(*after.at(0) == row(1, "a"));
        CHECK(*after.at(1) == row(2, "B"));
    }
}

// Mutation: accept a record with a second member (`{"fixed": 3, "stretch": 1}` reads as fixed and hides the slip).
TEST_CASE("interpreter: a sizing is \"content\", or one fixed or stretch member holding an int", "[ui][interpreter]") {
    using ui::detail::isSizing;
    CHECK(isSizing(Value{"content"}));
    CHECK_FALSE(isSizing(Value{"wide"}));
    CHECK(isSizing(record({{"fixed", Value{std::int64_t{3}}}})));
    CHECK(isSizing(record({{"stretch", Value{std::int64_t{2}}}})));
    CHECK_FALSE(isSizing(record({{"fixed", Value{"3"}}})));
    CHECK_FALSE(isSizing(record({{"fill", Value{std::int64_t{1}}}})));
    CHECK_FALSE(isSizing(record({{"fixed", Value{std::int64_t{3}}}, {"stretch", Value{std::int64_t{1}}}})));
    CHECK_FALSE(isSizing(Value{std::int64_t{3}}));
}

// Mutation: leave `percent` out of `sizingOf` (the share reads as content), or out of `isSizing` (it is reported).
TEST_CASE("interpreter: a sizing may be a percent from 1 to 100", "[ui][interpreter]") {
    using ui::detail::isSizing;
    using ui::detail::sizingOf;
    CHECK(isSizing(record({{"percent", Value{std::int64_t{28}}}})));
    CHECK(isSizing(record({{"percent", Value{std::int64_t{100}}}})));
    CHECK_FALSE(isSizing(record({{"percent", Value{std::int64_t{0}}}})));
    CHECK_FALSE(isSizing(record({{"percent", Value{std::int64_t{101}}}})));
    CHECK_FALSE(isSizing(record({{"percent", Value{"28"}}})));
    CHECK(sizingOf(record({{"percent", Value{std::int64_t{28}}}})) == ui::Sizing::percent(28));
}

namespace {

/// @brief The `layout=` of the widget a slot shows, the slot's direct child, from the backend's dump.
/// @param dump  The dump.
/// @param slot  The line prefix of the slot whose child to read.
/// @return The layout text; `content/content` for a child that records none, empty when the slot shows nothing.
std::string slotChildLayout(std::string const& dump, std::string const& slot) {
    std::size_t const at = dump.find(slot);
    if (at == std::string::npos) {
        return {};
    }
    std::size_t const child = dump.find('\n', at);
    std::size_t const end = dump.find('\n', child + 1);
    std::string const line = dump.substr(child + 1, end - child - 1);
    std::size_t const key = line.find("layout=");
    if (key == std::string::npos) {
        return "content/content";  // A default request is never recorded.
    }
    std::size_t const stop = line.find(' ', key);
    return line.substr(key + 7, stop == std::string::npos ? std::string::npos : stop - key - 7);
}

}  // namespace

// Mutation: leave `fillHolder` out (the case's percent node reaches the mount as a column's child and throws), or the
// lone-child rule out of `listColumn` (the forEach row's holder keeps no share).
TEST_CASE("interpreter: a share lowers to the backend, and a share inside a case or an overlay is reported and fills",
          "[ui][interpreter][layout]") {
    SECTION("a share in a row") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "row", "children": [
            { "kind": "text", "testId": "pane", "text": "a", "sizing": { "lit": { "percent": 28 } }, "maxWidth": 37 },
            { "kind": "text", "text": "b", "sizing": { "lit": { "stretch": 1 } } } ] } })");
        CHECK(h.backend.prop(h.byTestId("Text", "pane"), "layout") == "percent(28) max=37/content");
        CHECK(h.diagnostics.empty());
    }
    SECTION("a computed share out of range is reported once and lowers to content") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "state": { "share": { "init": 150 } },
            "view": { "kind": "row", "children": [
            { "kind": "text", "testId": "pane", "text": "a", "sizing": { "obj": { "percent": { "ref": "share" } } } } ] } })");
        CHECK(h.backend.hasProp(h.byTestId("Text", "pane"), "layout") == false);
        REQUIRE(h.diagnostics.size() == 1);
        CHECK(h.diagnostics.front().reason.contains("{\"percent\": n}"));
    }
    SECTION("a computed percent height is reported once and lowers to content") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "state": { "share": { "init": 10 } },
            "view": { "kind": "row", "children": [
            { "kind": "text", "testId": "pane", "text": "a",
              "sizing": { "obj": { "height": { "obj": { "percent": { "ref": "share" } } } } } } ] } })");
        CHECK_FALSE(h.backend.hasProp(h.byTestId("Text", "pane"), "layout"));
        REQUIRE(h.diagnostics.size() == 1);
        CHECK(h.diagnostics.front().reason.contains("`percent` sizes a width"));
    }
    SECTION("a switch sized as a share holds a case that fills it") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "row", "children": [
            { "kind": "switch", "on": 1, "sizing": { "lit": { "percent": 30 } }, "cases": [
              { "when": 1, "children": [ { "kind": "text", "testId": "inside", "text": "a" } ] } ] },
            { "kind": "spacer", "sizing": { "lit": { "stretch": 1 } } } ] } })");
        CHECK(slotChildLayout(h.backend.dump(), "Slot") == "content/content");
        CHECK(h.backend.dump().contains("layout=percent(30)/content"));
        CHECK(h.diagnostics.empty());
    }
    SECTION("a case node that is a share is reported once and fills the case") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "row", "children": [
            { "kind": "switch", "on": 1, "cases": [
              { "when": 1, "children": [ { "kind": "text", "testId": "inside", "text": "a",
                                           "sizing": { "lit": { "percent": 30 } } } ] } ] } ] } })");
        CHECK(h.backend.prop(h.byTestId("Text", "inside"), "layout") == "stretch(1)/content");
        REQUIRE(h.diagnostics.size() == 1);
        CHECK(h.diagnostics.front().reason.contains("size the `switch` or the overlay itself"));
    }
    SECTION("the lone node of a horizontal forEach's row gives its share to the row's holder and fills it") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "row", "children": [
            { "kind": "forEach", "rows": { "lit": [ 1, 2 ] }, "key": { "row": "" }, "axis": "horizontal", "children": [
              { "kind": "text", "testId": "cell", "text": "a", "sizing": { "lit": { "percent": 30 } } } ] } ] } })");
        CHECK(h.backend.dump().contains("layout=percent(30)/content"));
        CHECK(h.backend.prop(h.byTestId("Text", "cell"), "layout") == "stretch(1)/content");
        CHECK(h.diagnostics.empty());
    }
    SECTION("a share among several nodes of one holder is reported and takes its content size") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "panel", "children": [
            { "kind": "text", "testId": "pane", "text": "a", "sizing": { "obj": { "percent": 30 } } },
            { "kind": "text", "text": "b" } ] } })");
        CHECK_FALSE(h.backend.hasProp(h.byTestId("Text", "pane"), "layout"));
        REQUIRE(h.diagnostics.size() == 1);
        CHECK(h.diagnostics.front().reason.contains("a percent among several nodes is a share of their holder"));
    }
    SECTION("a splitter whose literal sizes place its panes reports a pane that has a sizing") {
        ui::testing::Harness h;
        auto screen =
            h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "splitter", "orientation": "horizontal",
            "sizes": { "lit": [ 10, 20 ] }, "children": [
            { "kind": "text", "text": "a", "sizing": { "lit": { "percent": 30 } } },
            { "kind": "text", "text": "b" } ] } })");
        REQUIRE(h.diagnostics.size() == 1);
        CHECK(h.diagnostics.front().reason.contains("pane 0's sizing is not used"));
    }
    SECTION("a splitter's sizes name a fixed pane, but leave a stretch pane and a vertical splitter's panes alone") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "column", "children": [
            { "kind": "splitter", "orientation": "horizontal", "sizes": { "lit": [ 10, 20 ] }, "children": [
              { "kind": "text", "text": "a", "sizing": { "lit": { "stretch": 1 } } },
              { "kind": "text", "text": "b", "sizing": { "lit": { "fixed": 8 } } } ] },
            { "kind": "splitter", "orientation": "vertical", "sizes": { "lit": [ 10, 20 ] }, "children": [
              { "kind": "text", "text": "c", "sizing": { "lit": { "fixed": 5 } } },
              { "kind": "text", "text": "d" } ] }
            ] } })");
        REQUIRE(h.diagnostics.size() == 1);
        CHECK(h.diagnostics.front().reason.contains("pane 1's sizing is not used"));
    }
    SECTION("a splitter whose panes give no sizing, or whose sizes do not match, reports nothing") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "column", "children": [
            { "kind": "splitter", "orientation": "horizontal", "sizes": { "lit": [ 10, 20 ] }, "children": [
              { "kind": "text", "text": "a" }, { "kind": "text", "text": "b" } ] },
            { "kind": "splitter", "orientation": "horizontal", "sizes": { "lit": [ 10 ] }, "children": [
              { "kind": "text", "text": "a", "sizing": { "lit": { "percent": 30 } } }, { "kind": "text", "text": "b" } ] }
            ] } })");
        CHECK(h.diagnostics.empty());
    }
}

// A slot reads its direct child's sizing alone, and the node a `switch` mounts is that child; so the holder's own
// sizing is what the checks read. Mutation: build `lazy` without the hints (the inner column still stretches, the
// slot's child does not), or build the column without `listColumn`.
TEST_CASE("interpreter: a switch case, a default and a dialog body pass their children's stretch to the slot",
          "[ui][interpreter][layout]") {
    auto const mounted = [](std::string const& cases, std::string const& fallback, ui::testing::Harness& h) {
        return h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "switch", "on": 2, "cases": [)" + cases +
                       R"(], "default": [)" + fallback + R"(] } })");
    };
    std::string const stretching =
        R"({ "kind": "column", "sizing": { "lit": { "height": { "stretch": 1 } } }, "children": [ { "kind": "spacer" } ] })";
    std::string const text = R"({ "kind": "text", "text": "a" })";
    SECTION("a case holding a column that stretches down") {
        ui::testing::Harness h;
        auto screen = mounted(R"({ "when": 2, "children": [)" + stretching + "] }", text, h);
        CHECK(slotChildLayout(h.backend.dump(), "Slot") == "content/stretch(1)");
    }
    SECTION("a case holding two texts") {
        ui::testing::Harness h;
        auto screen = mounted(R"({ "when": 2, "children": [)" + text + "," + text + "] }", text, h);
        CHECK(slotChildLayout(h.backend.dump(), "Slot") == "content/content");
    }
    SECTION("a default of two nodes, one stretching across by 2") {
        ui::testing::Harness h;
        std::string const wide = R"({ "kind": "spacer", "sizing": { "lit": { "width": { "stretch": 2 } } } })";
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "switch", "on": 9, "cases": [],
            "default": [)" + wide +
                              "," + text + R"(] } })");
        CHECK(slotChildLayout(h.backend.dump(), "Slot") == "stretch(2)/content");
    }
    SECTION("a dialog body holding a stretching text input") {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": "dialog", "open": true,
            "children": [ { "kind": "textInput", "sizing": { "lit": { "stretch": 1 } } } ] } })");
        CHECK(slotChildLayout(h.backend.dump(), "Dialog") == "stretch(1)/content");
    }
    SECTION("a case whose child's sizing reads a name the case declares is held at its content size and reported") {
        ui::testing::Harness h;
        auto screen = mounted(
            R"({ "when": 2, "scope": { "state": { "wide": { "init": true } } }, "children": [
                 { "kind": "spacer", "sizing": { "if": [ { "ref": "wide" }, { "lit": { "stretch": 1 } }, "content" ] } } ] })",
            text, h);
        CHECK(slotChildLayout(h.backend.dump(), "Slot") == "content/content");
        REQUIRE_FALSE(h.diagnostics.empty());
        CHECK(h.diagnostics.front().path.contains("sizing"));
    }
}

// Mutation: skip the report (the diagnostics stay empty), or keep `wrap` on a vertical stack.
TEST_CASE("interpreter: a wrapping forEach whose computed axis is not horizontal is reported and does not wrap",
          "[ui][interpreter][layout]") {
    ui::testing::Harness h;
    auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "state": { "on": { "init": false } },
        "view": { "kind": "forEach", "rows": { "lit": [ 1, 2 ] }, "key": { "row": "" }, "wrap": true,
                  "axis": { "if": [ { "ref": "on" }, "horizontal", "vertical" ] },
                  "children": [ { "kind": "text", "text": "x" } ] } })");
    REQUIRE_FALSE(h.diagnostics.empty());
    CHECK(h.diagnostics.front().path == "/view/wrap");
    CHECK_FALSE(h.backend.dump().contains("wrap=true"));
}

// Mutation: skip the report (the diagnostics stay empty), or report a vertical computed axis too.
TEST_CASE("interpreter: a forEach directly in an action bar whose computed axis is horizontal is reported for its gap",
          "[ui][interpreter][layout]") {
    auto const bar = [](char const* const on) {
        return std::string{R"({ "vocab": "ui/1", "id": "t", "state": { "on": { "init": )"} + on +
               R"( } }, "view": { "kind": "actionBar", "wrap": true, "children": [
          { "kind": "button", "label": "x" },
          { "kind": "forEach", "rows": { "lit": [ 1 ] }, "key": { "row": "" },
            "children": [ { "kind": "button", "label": "x" } ] },
          { "kind": "forEach", "rows": { "lit": [ 1 ] }, "key": { "row": "" }, "gap": 3,
            "children": [ { "kind": "button", "label": "x" } ] },
          { "kind": "forEach", "rows": { "lit": [ 1 ] }, "key": { "row": "" }, "gap": 3, "axis": "vertical",
            "children": [ { "kind": "button", "label": "x" } ] },
          { "kind": "forEach", "rows": { "lit": [ 1, 2 ] }, "key": { "row": "" }, "gap": 3,
            "axis": { "if": [ { "ref": "on" }, "horizontal", "vertical" ] },
            "children": [ { "kind": "button", "label": "x" } ] } ] } })";
    };
    {
        ui::testing::Harness h;
        auto screen = h.mount(bar("true"));
        REQUIRE_FALSE(h.diagnostics.empty());
        CHECK(h.diagnostics.front().path == "/view/children/4/gap");
        CHECK(h.diagnostics.size() == 1);
        CHECK(h.backend.dump().contains("wrap=true"));
    }
    ui::testing::Harness h;
    auto screen = h.mount(bar("false"));
    CHECK(h.diagnostics.empty());
}

// Mutation: pass no gap to `lowerAll` or `holding` (every column records gap=0), or read the default as 0.
TEST_CASE(
    "interpreter: a panel, a collapsible, a dialog and a drawer space their children by gap, and a single child "
    "is not wrapped",
    "[ui][interpreter][layout]") {
    auto const texts = [](std::string const& extra, int count) {
        std::string made = R"("children": [)";
        for (int at = 0; at < count; ++at) {
            made += std::string{at > 0 ? "," : ""} + R"({ "kind": "text", "text": "t" })";
        }
        return extra + made + "]";
    };
    auto const dumpOf = [&](std::string const& kind, std::string const& extra, int count) {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": { "kind": ")" + kind + R"(", )" +
                              texts(extra, count) + " } }");
        return h.backend.dump();
    };
    // The first column under the container that holds the children, its gap as the backend records it.
    auto const gapOf = [](std::string const& dump, std::string const& container) {
        std::size_t const at = dump.find(container);
        // An overlay's body is a one-row ForEach holding the column that carries `visible`; its gap is the column's.
        std::size_t column = dump.find("Column#", at);
        if (std::size_t const held = dump.find("visible=true", at); held != std::string::npos) {
            column = dump.rfind("Column#", held);
        }
        std::size_t const gap = dump.find("gap=", column);
        return dump.substr(gap, dump.find_first_of(" \n", gap) - gap);
    };
    CHECK(gapOf(dumpOf("panel", "", 2), "Panel#") == "gap=2");
    CHECK(gapOf(dumpOf("panel", R"("gap": 0,)", 2), "Panel#") == "gap=0");
    CHECK(gapOf(dumpOf("collapsible", "", 2), "Collapsible#") == "gap=2");
    CHECK(gapOf(dumpOf("dialog", R"("open": true,)", 2), "Dialog#") == "gap=3");
    CHECK(gapOf(dumpOf("drawer", R"("open": true, "gap": 1,)", 2), "Drawer#") == "gap=1");
    // A single child is lowered unwrapped, so a gap has nothing to space.
    CHECK_FALSE(dumpOf("panel", "", 1).contains("Column#"));
}

// Mutation: drop the flag from `lowerAll`'s column (the panel's column records no `passesBleed`), or set it on a
// column the document wrote.
TEST_CASE(
    "interpreter: a panel's or a tab's list of children lowers to a holder column, and a written column is not one",
    "[ui][interpreter][layout]") {
    auto const dumpOf = [](std::string const& view) {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": )" + view + " }");
        return h.backend.dump();
    };
    std::string const two = R"("children": [{ "kind": "text", "text": "a" }, { "kind": "text", "text": "b" }])";
    for (std::string const kind : {"panel", "tabs"}) {
        std::string const view = kind == "panel" ? R"({ "kind": "panel", )" + two + " }"
                                                 : R"({ "kind": "tabs", "tabs": [{ "label": "A", )" + two + " }] }";
        std::string const dump = dumpOf(view);
        INFO(kind << ":\n" << dump);
        CHECK(dump.contains("passesBleed=true"));
    }
    CHECK_FALSE(
        dumpOf(R"({ "kind": "panel", "children": [{ "kind": "text", "text": "a" }] })").contains("passesBleed"));
    CHECK_FALSE(dumpOf(R"({ "kind": "column", )" + two + " }").contains("passesBleed"));
}

// Mutation: skip either report (the diagnostics for the item's spans stay empty), or draw the dropped run.
TEST_CASE("interpreter: a key-value item's spans report a dropped run and a run of an unknown tone, once each",
          "[ui][interpreter]") {
    ui::testing::Harness h;
    auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t",
        "state": { "runs": { "init": { "lit": [ { "text": "x" }, null, { "text": "y", "tone": "loud" } ] } } },
        "view": { "kind": "keyValue", "testId": "kv",
          "items": { "list": [ { "obj": { "label": "A", "spans": { "ref": "runs" } } } ] } } })");
    auto const reasons = [&h](std::string_view part) {
        return std::ranges::count_if(h.diagnostics, [part](ui::Refusal const& refusal) {
            return refusal.path == "/view/items" && refusal.reason.contains(part);
        });
    };
    CHECK(reasons("dropped") == 1);
    CHECK(reasons("drawn untoned") == 1);
}

// Mutation: make `stepStateOf` leave its flag unset for an unknown name, or set it for an absent or known one, or drop
// the report in the `steps` lowering.
TEST_CASE("interpreter: a computed step state of no known name is reported once and drawn pending",
          "[ui][interpreter]") {
    ui::testing::Harness h;
    auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t",
        "state": { "states": { "init": { "lit": [
          { "label": "a", "state": "faild" }, { "label": "b", "state": "Done" }, { "label": "c", "state": "pending" },
          { "label": "d", "state": "active" }, { "label": "e", "state": "done" }, { "label": "f", "state": "failed" },
          { "label": "g" }, { "label": "h", "state": null } ] } } },
        "view": { "kind": "steps", "testId": "route", "items": { "ref": "states" } } })");
    auto const reports = std::ranges::count_if(h.diagnostics, [](ui::Refusal const& refusal) {
        return refusal.path == "/view/items" && refusal.reason.contains("a step's state is");
    });
    CHECK(reports == 1);
    CHECK(h.diagnostics.size() == 1);
    // The two unknown names, the absent state and the null one are pending; the known names keep their states.
    std::string const dump = h.backend.dump();
    INFO(dump);
    CHECK(dump.contains("steps=[a:Pending,b:Pending,c:Pending,d:Active,e:Done,f:Failed,g:Pending,h:Pending]"));
}

// Mutation: make `axisOf` leave its flag unset for a value that is neither name, or drop the report at any of the
// three lowerings that read a computed axis.
TEST_CASE("interpreter: a computed axis of no known name is reported once at its path", "[ui][interpreter]") {
    auto const reportsOf = [](std::string const& view, std::string const& path) {
        ui::testing::Harness h;
        auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t",
            "state": { "odd": { "init": { "lit": "diagonal" } }, "flat": { "init": { "lit": "horizontal" } } },
            "view": )" + view +
                              " }");
        INFO(view);
        CHECK(h.diagnostics.size() <= 1);
        return std::ranges::count_if(h.diagnostics, [&path](ui::Refusal const& refusal) {
            return refusal.path == path && refusal.reason.contains("an axis is");
        });
    };
    std::string const text = R"({ "kind": "text", "text": "x" })";
    CHECK(reportsOf(R"({ "kind": "scroll", "axis": { "ref": "odd" }, "children": [)" + text + "] }", "/view/axis") ==
          1);
    CHECK(reportsOf(R"({ "kind": "splitter", "orientation": { "ref": "odd" }, "children": [)" + text + "] }",
                    "/view/orientation") == 1);
    CHECK(reportsOf(
              R"({ "kind": "forEach", "rows": { "lit": [1] }, "axis": { "ref": "odd" }, "children": [)" + text + "] }",
              "/view/axis") == 1);
    // A known computed name is no report.
    CHECK(reportsOf(R"({ "kind": "scroll", "axis": { "ref": "flat" }, "children": [)" + text + "] }", "/view/axis") ==
          0);
}

namespace {

// A switch whose case, and whose default, hold two texts; `on` picks which of them mounts.
std::string twoTextSwitch(bool matching) {
    std::string const texts = R"([{ "kind": "text", "text": "a" }, { "kind": "text", "text": "b" }])";
    return R"({ "kind": "switch", "on": )" + std::string{matching ? "1" : "9"} +
           R"(, "cases": [{ "when": 1, "children": )" + texts + R"( }], "default": )" + texts + " }";
}

std::size_t indentOf(std::string const& line) { return line.find_first_not_of(' '); }

// The gaps of the columns that hold a text directly, in document order: the holders of a case or a default.
std::vector<std::string> holderGaps(std::string const& dump) {
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < dump.size();) {
        std::size_t const stop = dump.find('\n', at);
        lines.push_back(dump.substr(at, stop == std::string::npos ? std::string::npos : stop - at));
        at = stop == std::string::npos ? dump.size() : stop + 1;
    }
    std::vector<std::string> gaps;
    for (std::size_t at = 0; at < lines.size(); ++at) {
        std::size_t const depth = indentOf(lines.at(at));
        if (depth == std::string::npos || lines.at(at).substr(depth, 7) != "Column#") {
            continue;
        }
        bool holdsText = false;
        for (std::size_t next = at + 1; next < lines.size() && indentOf(lines.at(next)) > depth; ++next) {
            holdsText =
                holdsText || (indentOf(lines.at(next)) == depth + 2 && lines.at(next).substr(depth + 2, 5) == "Text#");
        }
        if (holdsText) {
            std::size_t const gap = lines.at(at).find("gap=");
            gaps.push_back(lines.at(at).substr(gap, lines.at(at).find(' ', gap) - gap));
        }
    }
    return gaps;
}

std::string dumpOfView(std::string const& view) {
    ui::testing::Harness h;
    auto screen = h.mount(R"({ "vocab": "ui/1", "id": "t", "view": )" + view + " }");
    return h.backend.dump();
}

using Gaps = std::vector<std::string>;

}  // namespace

// Mutation: pass no gap to the case's holder or to the default's `lowerAll` (the holders record gap=0), or leave the
// gap in the context for every kind (a row's or a grid cell's case then takes the grandparent's gap).
TEST_CASE("interpreter: a switch case and a default take the gap of the vertical list the switch sits in",
          "[ui][interpreter][layout]") {
    auto const column = [](std::string const& inside) {
        return R"({ "kind": "column", "gap": 2, "children": [)" + inside + "] }";
    };
    auto const gapsOf = [](std::string const& view) {
        std::string const dump = dumpOfView(view);
        INFO(dump);
        return holderGaps(dump);
    };
    SECTION("a column's case") { CHECK(gapsOf(column(twoTextSwitch(true))) == Gaps{"gap=2"}); }
    SECTION("a column's default") { CHECK(gapsOf(column(twoTextSwitch(false))) == Gaps{"gap=2"}); }
    SECTION("a panel's content, whose gap is the panel's") {
        CHECK(gapsOf(R"({ "kind": "panel", "gap": 4, "children": [)" + twoTextSwitch(true) + "] }") == Gaps{"gap=4"});
    }
    SECTION("a switch in a case of another switch keeps the gap") {
        std::string const outer = R"({ "kind": "switch", "on": 1, "cases": [{ "when": 1, "children": [)" +
                                  twoTextSwitch(true) + R"(, { "kind": "text", "text": "c" }] }] })";
        CHECK(gapsOf(column(outer)) == Gaps{"gap=2", "gap=2"});
    }
    SECTION("a dialog's body takes the body's gap") {
        CHECK(gapsOf(R"({ "kind": "dialog", "open": true, "children": [)" + twoTextSwitch(true) + "] }") ==
              Gaps{"gap=3"});
    }
    SECTION("a drawer's body takes the body's gap") {
        CHECK(gapsOf(R"({ "kind": "drawer", "open": true, "gap": 1, "children": [)" + twoTextSwitch(true) + "] }") ==
              Gaps{"gap=1"});
    }
    SECTION("a switch in a row stays a gap-0 column") {
        CHECK(gapsOf(column(R"({ "kind": "row", "gap": 2, "children": [)" + twoTextSwitch(true) + "] }")) ==
              Gaps{"gap=0"});
    }
    SECTION("a switch in a grid cell stays a gap-0 column") {
        CHECK(gapsOf(column(R"({ "kind": "grid", "columns": 1, "children": [)" + twoTextSwitch(true) + "] }")) ==
              Gaps{"gap=0"});
    }
    SECTION("a switch in a column inside a case takes that column's gap") {
        std::string const inner = R"({ "kind": "column", "gap": 1, "children": [)" + twoTextSwitch(true) + "] }";
        std::string const outer =
            R"({ "kind": "switch", "on": 1, "cases": [{ "when": 1, "children": [)" + inner + "] }] }";
        CHECK(gapsOf(column(outer)) == Gaps{"gap=1"});
    }
}

// Mutation: write with glz::write_json in `ui::detail::canonicalJson` (the text does not read back).
TEST_CASE("interpreter: canonicalJson escapes a control byte so the text reads back",
          "[ui][interpreter][control_byte_escaping]") {
    std::string const name{"line\vbreak"};
    std::string const text = ui::detail::canonicalJson(Value{ValueRecord{{"name", Value{name}}}});
    CHECK_FALSE(text.contains('\v'));
    std::map<std::string, std::string> back;
    REQUIRE_FALSE(glz::read_json(back, text));
    CHECK(back["name"] == name);
}
