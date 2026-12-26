// SPDX-License-Identifier: Apache-2.0

// DefinitionValues: the values of fields a definition declares at run time, carried by one compiled action and
// checked against the named definition version before the handler runs.

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <map>
#include <memory>
#include <morph/core/action_guard.hpp>
#include <morph/core/bridge.hpp>
#include <morph/core/registry.hpp>
#include <morph/forms/definition_check.hpp>
#include <morph/forms/definition_values.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/journal/journal.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "../test_support.hpp"

namespace definition_values_test {

using morph::forms::DefinitionValues;
using morph::forms::DefinitionValuesRefusal;
using morph::forms::IDefinitionSource;
using morph::forms::ValuesViolation;
using morph::forms::ValuesViolationKind;

/// A source over a fixed table of schemas, counting its lookups; it throws while `failing` is set.
class TableSource final : public IDefinitionSource {
public:
    void put(std::string id, std::uint32_t version, std::string schema) {
        _schemas.insert_or_assign(std::pair{std::move(id), version}, std::move(schema));
    }
    [[nodiscard]] std::optional<std::string> schema(std::string_view id, std::uint32_t version) const override {
        ++lookups;
        if (failing) {
            throw std::runtime_error{"the definition store is unreachable"};
        }
        auto const found = _schemas.find(std::pair{std::string{id}, version});
        if (found == _schemas.end()) {
            return std::nullopt;
        }
        return found->second;
    }
    // NOLINTBEGIN(misc-non-private-member-variables-in-classes,cppcoreguidelines-non-private-member-variables-in-classes): test knobs.
    mutable std::atomic<int> lookups{0};
    std::atomic<bool> failing{false};
    // NOLINTEND(misc-non-private-member-variables-in-classes,cppcoreguidelines-non-private-member-variables-in-classes)

private:
    std::map<std::pair<std::string, std::uint32_t>, std::string> _schemas;
};

// Version 1 of `ph`: a required exact reading at two places between 0 and 14, an analyst, a repeat count, a method,
// and a flag.
constexpr std::string_view kPhV1 = R"({"type":"object","required":["reading"],"properties":{
    "reading":{"type":"object","x-decimalPlaces":2,"minimum":0,"maximum":14},
    "analyst":{"type":"string"},
    "repeats":{"type":"integer","minimum":1,"maximum":5},
    "method":{"enum":["A","B"]},
    "valid":{"type":"boolean"},
    "taken":{"type":"string","format":"date-time"}}})";

// Version 2 of `ph`: the reading at one place, and no analyst.
constexpr std::string_view kPhV2 = R"({"type":"object","required":["reading"],"properties":{
    "reading":{"type":"object","x-decimalPlaces":1,"minimum":0,"maximum":14}}})";

// Another model's `ph`: a different definition under the same id.
constexpr std::string_view kOtherPh = R"({"type":"object","properties":{"colour":{"type":"string"}}})";

inline TableSource& labSource() {
    static TableSource source;
    return source;
}

inline TableSource& otherSource() {
    static TableSource source;
    return source;
}

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): counts handler runs across the cases.
inline std::atomic<int> gExecuted{0};

struct SaveResult {
    using guard = morph::forms::DefinitionValuesGuard;
    std::string sample;
    DefinitionValues values;
};

/// The definition version a sample `<id>@<version>` is bound to; a sample without `@` is bound to none.
inline std::optional<morph::forms::DefinitionKey> boundTo(std::string_view sample) {
    auto const at = sample.rfind('@');
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    return morph::forms::DefinitionKey{
        .definition = std::string{sample.substr(0, at)},
        .version = static_cast<std::uint32_t>(std::stoul(std::string{sample.substr(at + 1)}))};
}

struct LabModel {
    [[nodiscard]] IDefinitionSource const& definitions() const { return labSource(); }
    [[nodiscard]] std::optional<morph::forms::DefinitionKey> expectedDefinition(SaveResult const& action) const {
        return boundTo(action.sample);
    }
    std::string execute(SaveResult const& action) {
        ++gExecuted;
        return action.sample;
    }
};

/// The same carrier on another model's action.
struct SaveOther {
    using guard = morph::forms::DefinitionValuesGuard;
    std::string sample;
    DefinitionValues values;
};

struct OtherModel {
    [[nodiscard]] IDefinitionSource const& definitions() const { return otherSource(); }
    [[nodiscard]] std::optional<morph::forms::DefinitionKey> expectedDefinition(SaveOther const& action) const {
        return boundTo(action.sample);
    }
    std::string execute(SaveOther const& action) {
        ++gExecuted;
        return action.sample;
    }
};

inline void reset() {
    gExecuted = 0;
    labSource().lookups = 0;
    labSource().failing = false;
    labSource().put("ph", 1, std::string{kPhV1});
    labSource().put("ph", 2, std::string{kPhV2});
    otherSource().put("ph", 1, std::string{kOtherPh});
}

}  // namespace definition_values_test

BRIDGE_REGISTER_MODEL(definition_values_test::LabModel, "T_DefValLab")
BRIDGE_REGISTER_ACTION(definition_values_test::LabModel, definition_values_test::SaveResult, "T_DefValSave")
BRIDGE_REGISTER_MODEL(definition_values_test::OtherModel, "T_DefValOther")
BRIDGE_REGISTER_ACTION(definition_values_test::OtherModel, definition_values_test::SaveOther, "T_DefValSaveOther")

namespace {

using definition_values_test::DefinitionValues;
using definition_values_test::DefinitionValuesRefusal;
using definition_values_test::ValuesViolation;
using definition_values_test::ValuesViolationKind;

/// A registry-created holder with a log attached, dispatched to as the server does.
struct Dispatched {
    explicit Dispatched(std::string modelId = "T_DefValLab", std::string actionId = "T_DefValSave")
        : model{std::move(modelId)}, action{std::move(actionId)} {
        holder->attachActionLog(log, std::string{});
    }
    std::string model;
    std::string action;
    std::shared_ptr<morph::journal::InMemoryActionLog> log =
        std::make_shared<morph::journal::InMemoryActionLog>(morph::testing::storageOwner());
    std::unique_ptr<morph::model::detail::IModelHolder> holder = morph::model::detail::defaultRegistry().create(model);
    [[nodiscard]] std::string dispatch(std::string_view body) const {
        return morph::model::detail::defaultDispatcher().dispatch(model, action, *holder, body);
    }
};

/// A body whose values name @p definition at @p version, for a sample bound to that same version.
std::string bodyOf(std::string_view fields, std::string_view definition = "ph", int version = 1) {
    std::string const named = std::string{definition} + "@" + std::to_string(version);
    return R"({"sample":")" + named + R"(","values":{"definition":")" + std::string{definition} + R"(","version":)" +
           std::to_string(version) + R"(,"fields":)" + std::string{fields} + "}}";
}

/// The code of the refusal a dispatch of @p body ends in, or "" when it is not refused that way.
std::string refusalCode(Dispatched const& dispatched, std::string const& body) {
    try {
        static_cast<void>(dispatched.dispatch(body));
    } catch (morph::forms::DefinitionValuesRefusal const& refusal) {
        return refusal.code();
    }
    return {};
}

}  // namespace

// Mutation: drop the guard's call from requireDefinitionValues (the handler runs with a value the definition refuses).
TEST_CASE("definition values: a valid body reaches the handler and the journal keeps its values byte for byte",
          "[forms][definition-values]") {
    definition_values_test::reset();
    Dispatched const dispatched;
    std::string const fields =
        R"({"reading":{"num":712,"den":100,"dp":2},"analyst":"ana","repeats":3,"method":"B","valid":true,)"
        R"("taken":"2026-12-01T10:30:00Z"})";
    CHECK(dispatched.dispatch(bodyOf(fields)) == R"("ph@1")");
    CHECK(definition_values_test::gExecuted == 1);
    auto const entries = dispatched.log->entries();
    REQUIRE(entries.size() == 1U);
    CHECK(entries[0].outcome == morph::journal::Outcome::Succeeded);
    CHECK_THAT(entries[0].payload, Catch::Matchers::ContainsSubstring(R"("reading":{"num":712,"den":100,"dp":2})"));
    CHECK_THAT(entries[0].payload, Catch::Matchers::ContainsSubstring(R"("repeats":3)"));
}

// Mutations, each failing one row: drop the UnknownField branch; drop the round-trip comparison in checkOne; drop the
// required loop; drop the lookup's nullopt branch; skip checkable(); return an empty list from checkDefinitionLimits.
TEST_CASE("definition values: each refusal is refused through the guard before the handler, and journaled",
          "[forms][definition-values]") {
    struct Row {
        std::string name;
        std::string body;
        std::string code;
    };
    std::string const longName(morph::forms::kMaxDefinitionFieldNameBytes + 1, 'n');
    std::string manyFields = "{";
    for (std::size_t index = 0; index <= morph::forms::kMaxDefinitionFields; ++index) {
        manyFields += (index == 0 ? "" : ",") + std::string{R"("f)"} + std::to_string(index) + R"(":1)";
    }
    manyFields += "}";
    // NOLINTBEGIN(modernize-use-designated-initializers): a table of cases, one per line.
    std::vector<Row> const rows{
        {"a field the definition does not declare", bodyOf(R"({"reading":{"num":7,"den":1,"dp":2},"colour":"red"})"),
         "morph.forms.values.unknownField"},
        {"a string for an integer", bodyOf(R"({"reading":{"num":7,"den":1,"dp":2},"repeats":"3"})"),
         "morph.forms.values.malformed"},
        {"an exact value given as a plain number", bodyOf(R"({"reading":7})"), "morph.forms.values.malformed"},
        {"below the minimum", bodyOf(R"({"reading":{"num":-1,"den":1,"dp":2}})"), "morph.forms.values.belowMinimum"},
        {"above the maximum", bodyOf(R"({"reading":{"num":15,"den":1,"dp":2}})"), "morph.forms.values.aboveMaximum"},
        {"an integer above its maximum", bodyOf(R"({"reading":{"num":7,"den":1,"dp":2},"repeats":6})"),
         "morph.forms.values.aboveMaximum"},
        {"finer than the field's places", bodyOf(R"({"reading":{"num":7123,"den":1000,"dp":2}})"),
         "morph.forms.values.tooPrecise"},
        {"not one of the options", bodyOf(R"({"reading":{"num":7,"den":1,"dp":2},"method":"C"})"),
         "morph.forms.values.notAnOption"},
        {"a required field missing", bodyOf(R"({"analyst":"ana"})"), "morph.forms.values.required"},
        {"a required field null", bodyOf(R"({"reading":null})"), "morph.forms.values.required"},
        {"an unknown definition", bodyOf(R"({"reading":{"num":7,"den":1,"dp":2}})", "ec"),
         "morph.forms.values.unknownDefinition"},
        {"an unknown version", bodyOf(R"({"reading":{"num":7,"den":1,"dp":2}})", "ph", 3),
         "morph.forms.values.unknownDefinition"},
        {"too many fields", bodyOf(manyFields), "morph.forms.values.tooManyFields"},
        {"a name too long", bodyOf(R"({")" + longName + R"(":1})"), "morph.forms.values.nameTooLong"},
        {"a value nested too deeply", bodyOf(R"({"analyst":[[1]]})"), "morph.forms.values.nestedTooDeep"},
        {"an id too long", bodyOf("{}", std::string(morph::forms::kMaxDefinitionIdBytes + 1, 'd')),
         "morph.forms.values.idTooLong"},
    };
    // NOLINTEND(modernize-use-designated-initializers)
    for (Row const& row : rows) {
        INFO(row.name);
        definition_values_test::reset();
        Dispatched const dispatched;
        CHECK(refusalCode(dispatched, row.body) == row.code);
        CHECK(definition_values_test::gExecuted == 0);
        auto const entries = dispatched.log->entries();
        REQUIRE(entries.size() == 1U);
        CHECK(entries[0].outcome == morph::journal::Outcome::Failed);
    }
}

// Mutation: drop the field argument from DefinitionValuesRefusal::argsOf.
TEST_CASE("definition values: a refusal names the field, the definition and the version",
          "[forms][definition-values]") {
    definition_values_test::reset();
    Dispatched const dispatched;
    try {
        static_cast<void>(dispatched.dispatch(bodyOf(R"({"reading":{"num":7,"den":1,"dp":2},"repeats":9})")));
        FAIL("the body was not refused");
    } catch (DefinitionValuesRefusal const& refusal) {
        CHECK(refusal.violation() == ValuesViolation{.kind = ValuesViolationKind::AboveMaximum, .field = "repeats"});
        std::vector<std::pair<std::string, std::string>> args;
        for (auto const& arg : refusal.args()) {
            args.emplace_back(arg.name, arg.value);
        }
        CHECK(args == std::vector<std::pair<std::string, std::string>>{
                          {"definition", "ph"}, {"version", "1"}, {"field", "repeats"}});
    }
}

// Mutation: check the limits after the lookup in checkDefinitionValues (the source is asked once).
TEST_CASE("definition values: the limits are checked before the source is asked or a value is parsed",
          "[forms][definition-values]") {
    definition_values_test::reset();
    DefinitionValues values{.definition = "ph", .version = 1, .fields = {}};
    for (std::size_t index = 0; index < morph::forms::kMaxDefinitionFields; ++index) {
        values.fields.emplace("f" + std::to_string(index), glz::raw_json{"1"});
    }
    CHECK(morph::forms::checkDefinitionLimits(values).empty());
    values.fields.emplace("one-more", glz::raw_json{"1"});
    CHECK(morph::forms::checkDefinitionValues(definition_values_test::labSource(),
                                              morph::forms::DefinitionKey{.definition = "ph", .version = 1}, values) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::TooManyFields, .field = {}}});
    CHECK(definition_values_test::labSource().lookups == 0);

    DefinitionValues edges{.definition = std::string(morph::forms::kMaxDefinitionIdBytes, 'd'), .version = 1};
    edges.fields.emplace(std::string(morph::forms::kMaxDefinitionFieldNameBytes, 'n'), glz::raw_json{"1"});
    edges.fields.emplace("big",
                         glz::raw_json{"\"" + std::string(morph::forms::kMaxDefinitionValueBytes - 2, 'x') + "\""});
    edges.fields.emplace("flat", glz::raw_json{R"({"num":1,"den":1,"dp":0})"});
    edges.fields.emplace("bracketInText", glz::raw_json{R"("[[[")"});
    CHECK(morph::forms::checkDefinitionLimits(edges).empty());
    edges.fields.at("big") = glz::raw_json{"\"" + std::string(morph::forms::kMaxDefinitionValueBytes - 1, 'x') + "\""};
    CHECK(morph::forms::checkDefinitionLimits(edges) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::ValueTooLarge, .field = "big"}});
}

// Mutation: let requireDefinitionValues catch the source's exception and return (the handler runs).
TEST_CASE("definition values: a source that throws refuses the action with its own exception",
          "[forms][definition-values]") {
    definition_values_test::reset();
    definition_values_test::labSource().failing = true;
    Dispatched const dispatched;
    CHECK_THROWS_WITH(dispatched.dispatch(bodyOf(R"({"reading":{"num":7,"den":1,"dp":2}})")),
                      Catch::Matchers::ContainsSubstring("unreachable"));
    CHECK(definition_values_test::gExecuted == 0);
    auto const entries = dispatched.log->entries();
    REQUIRE(entries.size() == 1U);
    CHECK(entries[0].outcome == morph::journal::Outcome::Failed);
}

// Mutation: check against the newest version in checkDefinitionValues (version 1's two places refuse under 2's one).
TEST_CASE("definition values: values are checked against the version they name, never the newest",
          "[forms][definition-values]") {
    definition_values_test::reset();
    Dispatched const dispatched;
    std::string const twoPlaces = R"({"reading":{"num":712,"den":100,"dp":2},"analyst":"ana"})";
    CHECK_NOTHROW(dispatched.dispatch(bodyOf(twoPlaces, "ph", 1)));
    CHECK(refusalCode(dispatched, bodyOf(twoPlaces, "ph", 2)) == "morph.forms.values.unknownField");
    CHECK(refusalCode(dispatched, bodyOf(R"({"reading":{"num":712,"den":100,"dp":2}})", "ph", 2)) ==
          "morph.forms.values.tooPrecise");
    CHECK_NOTHROW(dispatched.dispatch(bodyOf(R"({"reading":{"num":71,"den":10,"dp":1}})", "ph", 2)));
}

// Mutation: have both models' definitions() return labSource() (the other model refuses its own colour).
TEST_CASE("definition values: an id is scoped to the source of the model the action is addressed to",
          "[forms][definition-values]") {
    definition_values_test::reset();
    Dispatched const lab;
    Dispatched const other{"T_DefValOther", "T_DefValSaveOther"};
    std::string const colour = bodyOf(R"({"colour":"red"})");
    CHECK(refusalCode(lab, colour) == "morph.forms.values.unknownField");
    CHECK_NOTHROW(other.dispatch(colour));
    CHECK(refusalCode(other, bodyOf(R"({"reading":{"num":7,"den":1,"dp":2}})")) == "morph.forms.values.unknownField");
}

// Mutation: read straight into `value` in from<JSON, DefinitionValues> (the stale field survives).
TEST_CASE("definition values: decoding into a populated value replaces it whole", "[forms][definition-values]") {
    DefinitionValues live{.definition = "old", .version = 9, .fields = {}};
    live.fields.emplace("stale", glz::raw_json{"1"});
    std::string const body = R"({"definition":"ph","fields":{"reading":{"num":7,"den":1,"dp":2}}})";
    REQUIRE_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(live, body));
    CHECK(live.definition == "ph");
    CHECK(live.version == 0U);
    REQUIRE(live.fields.size() == 1U);
    CHECK(live.fields.at("reading").str == R"({"num":7,"den":1,"dp":2})");
    auto const written = glz::write_json(live);
    REQUIRE(written.has_value());
    CHECK(*written == R"({"definition":"ph","version":0,"fields":{"reading":{"num":7,"den":1,"dp":2}}})");
}

// Mutations: treat Object as checkable (the unsupported definition passes); drop the schema-size refusal in
// definitionModel (an oversized schema reads).
TEST_CASE("definition values: a definition the check cannot take refuses every submission",
          "[forms][definition-values]") {
    CHECK(morph::forms::checkValuesAgainst(R"({"type":"object","properties":{"nested":{"type":"object"}}})", {}) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::UnsupportedField, .field = "nested"}});
    CHECK(morph::forms::checkValuesAgainst("not json", {}) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::UnreadableDefinition, .field = {}}});
    std::string const oversized = R"({"type":"object","description":")" +
                                  std::string(morph::forms::kMaxDefinitionSchemaBytes, 'x') + R"(","properties":{}})";
    CHECK(morph::forms::checkValuesAgainst(oversized, {}) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::UnreadableDefinition, .field = {}}});
}

static_assert(morph::forms::detail::topLevelDefinitionValues<definition_values_test::SaveResult>() == 1);
static_assert(morph::forms::BindsDefinitions<definition_values_test::LabModel, definition_values_test::SaveResult>);
static_assert(morph::forms::ProvidesDefinitions<definition_values_test::LabModel>);

// Mutations: compare by decimal value instead of byte for byte in checkOne (every non-canonical row passes); drop the
// int64 bound (the two beyond-int64 rows pass); drop exactNode's key count or `den` sign checks (their rows pass).
TEST_CASE("definition values: a value passes only in the exact spelling the handler will read",
          "[forms][definition-values]") {
    constexpr std::string_view kSchema = R"({"type":"object","properties":{
        "count":{"type":"integer"},
        "ratio":{"type":"number","maximum":14},
        "twoPlaces":{"type":"number","x-displayDecimals":2},
        "reading":{"type":"object","x-decimalPlaces":2},
        "name":{"type":"string"}}})";
    struct Row {
        std::string field;
        std::string value;
        std::optional<ValuesViolationKind> refused;
    };
    // NOLINTBEGIN(modernize-use-designated-initializers): a table of cases, one per line.
    std::vector<Row> const rows{
        {"count", "5", std::nullopt},
        {"count", "-5", std::nullopt},
        {"count", "9223372036854775807", std::nullopt},
        {"count", "5.0", ValuesViolationKind::Malformed},
        {"count", "1e2", ValuesViolationKind::Malformed},
        {"count", "1e300", ValuesViolationKind::Malformed},
        {"count", R"("5")", ValuesViolationKind::Malformed},
        {"count", "9223372036854775808", ValuesViolationKind::OutOfRange},
        {"count", "-9223372036854775809", ValuesViolationKind::OutOfRange},
        {"ratio", "1.5", std::nullopt},
        {"ratio", "1.50", std::nullopt},
        {"ratio", "14", std::nullopt},
        {"ratio", "14.0000000000000001", ValuesViolationKind::AboveMaximum},
        {"ratio", "1e1", ValuesViolationKind::Malformed},
        {"ratio", R"({"num":5,"den":1,"dp":0})", ValuesViolationKind::Malformed},
        {"twoPlaces", "0.10", std::nullopt},
        {"twoPlaces", "0.1000000000000000001", ValuesViolationKind::TooPrecise},
        {"reading", R"({"num":712,"den":100,"dp":2})", std::nullopt},
        {"reading", R"({"num":356,"den":50,"dp":2})", std::nullopt},
        {"reading", R"({"num":712,"den":100,"dp":2,"x":1})", ValuesViolationKind::Malformed},
        {"reading", R"({"num":7,"den":0,"dp":2})", ValuesViolationKind::Malformed},
        {"reading", R"({"num":-7,"den":-1,"dp":2})", ValuesViolationKind::Malformed},
        {"reading", R"({"num":7.0,"den":1,"dp":2})", ValuesViolationKind::Malformed},
        {"reading", R"({"num":7123,"den":1000,"dp":2})", ValuesViolationKind::TooPrecise},
        {"name", R"("ana")", std::nullopt},
        {"name", R"(" ana")", ValuesViolationKind::Malformed},
        {"name", R"("an\u0061")", ValuesViolationKind::Malformed},
    };
    // NOLINTEND(modernize-use-designated-initializers)
    for (Row const& row : rows) {
        INFO(row.field << " = " << row.value);
        morph::forms::DefinitionFieldValues fields;
        fields.emplace(row.field, glz::raw_json{row.value});
        std::vector<ValuesViolation> expected;
        if (row.refused) {
            expected.push_back({.kind = *row.refused, .field = row.field});
        }
        CHECK(morph::forms::checkValuesAgainst(kSchema, fields) == expected);
    }
}

// Mutation: drop the computed/derived/readOnly test from unsupportedDefinitionField (each definition is accepted and
// the value a client sent for the field reaches the handler).
TEST_CASE("definition values: a definition with a calculated or read-only field is refused until something sets it",
          "[forms][definition-values]") {
    morph::forms::DefinitionFieldValues fields;
    fields.emplace("total", glz::raw_json{"5"});
    for (std::string_view const flag :
         {std::string_view{R"("x-readonly":true)"}, std::string_view{R"("x-derived":true)"},
          std::string_view{R"("x-computed":{"inputs":["count"]})"}}) {
        INFO(flag);
        std::string const schema =
            R"({"type":"object","properties":{"count":{"type":"integer"},"total":{"type":"integer",)" +
            std::string{flag} + "}}}";
        CHECK(morph::forms::checkValuesAgainst(schema, fields) ==
              std::vector<ValuesViolation>{{.kind = ValuesViolationKind::UnsupportedField, .field = "total"}});
    }
}

// Mutations: drop the binding comparison in checkDefinitionValues (the laxer version 2 passes for a sample bound to
// 1); treat a target bound to none as unbound (the unbound sample passes).
TEST_CASE("definition values: values naming another version than their target is bound to are refused",
          "[forms][definition-values]") {
    definition_values_test::reset();
    Dispatched const dispatched;
    std::string laxer = bodyOf(R"({"reading":{"num":71,"den":10,"dp":1}})", "ph", 2);
    laxer.replace(laxer.find("ph@2"), 4, "ph@1");
    CHECK(refusalCode(dispatched, laxer) == "morph.forms.values.definitionMismatch");
    std::string unbound = bodyOf(R"({"reading":{"num":712,"den":100,"dp":2}})");
    unbound.replace(unbound.find("ph@1"), 4, "free");
    CHECK(refusalCode(dispatched, unbound) == "morph.forms.values.definitionMismatch");
    CHECK(definition_values_test::labSource().lookups == 0);
    CHECK(definition_values_test::gExecuted == 0);
}

// Mutation: cut the name at 32 bytes without backing off to a code-point boundary (the field ends in half an "e").
TEST_CASE("definition values: a name too long is named by a prefix that ends on a whole character",
          "[forms][definition-values]") {
    DefinitionValues values{.definition = "ph", .version = 1, .fields = {}};
    std::string name(31, 'n');
    for (int index = 0; index < 60; ++index) {
        name += "\xc3\xa9";
    }
    values.fields.emplace(name, glz::raw_json{"1"});
    auto const violations = morph::forms::checkDefinitionLimits(values);
    REQUIRE(violations.size() == 1U);
    CHECK(violations.front().kind == ValuesViolationKind::NameTooLong);
    CHECK(violations.front().field == std::string(31, 'n'));
}

// The registration refusals are observed by compiling: tests/CMakeLists.txt compiles each fixture under
// compile_checks/definition_values_*.cpp at configure time and records its outcome here.
#ifndef MORPH_DEFINITION_VALUES_PROBE_UNGUARDED
#error "MORPH_DEFINITION_VALUES_PROBE_<name> come from the DefinitionValues probe in tests/CMakeLists.txt"
#endif

TEST_CASE("definition values: an action carrying them without a guard, or nesting them, does not compile",
          "[forms][definition-values]") {
    // `refused`: the fixture failed with its own diagnostic. `compiled`: the check is missing.
    std::string_view const unguarded = MORPH_DEFINITION_VALUES_PROBE_UNGUARDED;
    std::string_view const nested = MORPH_DEFINITION_VALUES_PROBE_NESTED;
    CHECK(unguarded == "refused");
    CHECK(nested == "refused");
}

namespace {

// A mass in kg at three places that is also entered in grams at one place, and a time in hours entered in minutes.
constexpr std::string_view kUnits = R"({"type":"object","properties":{
    "mass":{"type":"object","x-decimalPlaces":3,"maximum":2,"ExtUnits":{"unitAscii":"kg"},
            "x-unitAlternatives":[{"id":"g","display":"g","decimals":1,"num":1,"den":1000}]},
    "time":{"type":"object","x-decimalPlaces":2,"ExtUnits":{"unitAscii":"h"},
            "x-unitAlternatives":[{"id":"min","display":"min","decimals":0,"num":1,"den":60}]}}})";

[[nodiscard]] std::vector<ValuesViolation> violationsOf(std::string_view schema, std::string name, std::string value) {
    morph::forms::DefinitionFieldValues fields;
    fields.emplace(std::move(name), glz::raw_json{std::move(value)});
    return morph::forms::checkValuesAgainst(schema, fields);
}

}  // namespace

// Mutation: judge an amount in the canonical unit alone (what a form sends for 1234.5 g is refused as too precise).
TEST_CASE("Definition values: an amount entered in an alternative unit passes as the form sends it",
          "[forms][definition-values]") {
    CHECK(violationsOf(kUnits, "mass", R"({"num":12345,"den":10000,"dp":3})").empty());
    CHECK(violationsOf(kUnits, "time", R"({"num":10,"den":60,"dp":2})").empty());
    // Finer than any unit takes.
    auto const finer = violationsOf(kUnits, "mass", R"({"num":123456,"den":100000,"dp":3})");
    REQUIRE(finer.size() == 1);
    CHECK(finer.front().kind == ValuesViolationKind::TooPrecise);
    // The bounds hold for the exact value.
    auto const above = violationsOf(kUnits, "mass", R"({"num":20005,"den":10000,"dp":3})");
    REQUIRE(above.size() == 1);
    CHECK(above.front().kind == ValuesViolationKind::AboveMaximum);
}

// Mutation: drop the rules from the check (values the form would never send are stored).
TEST_CASE("Definition values: the definition's rules hold for the values together", "[forms][definition-values]") {
    constexpr std::string_view kRules = R"({"type":"object","properties":{
        "phone":{"type":"string"},"email":{"type":"string"},"reason":{"type":"string"},"late":{"type":"boolean"}},
        "x-rules":[{"kind":"atLeastOneOf","fields":["phone","email"]},
                   {"kind":"requiredWhen","fields":["reason"],"when":{"kind":"equals","fields":["late"],"value":true}}]})";
    auto const check = [&](std::string const& json) {
        morph::forms::DefinitionFieldValues fields;
        REQUIRE_FALSE(glz::read_json(fields, json));
        return morph::forms::checkValuesAgainst(kRules, fields);
    };
    CHECK(check(R"({"phone":"1"})").empty());
    auto const broken = check(R"({"late":false})");
    REQUIRE(broken.size() == 1);
    CHECK(broken.front().kind == ValuesViolationKind::RuleBroken);
    CHECK(broken.front().field.empty());
    auto const missing = check(R"({"phone":"1","late":true})");
    REQUIRE(missing.size() == 1);
    CHECK(missing.front().kind == ValuesViolationKind::Required);
    CHECK(missing.front().field == "reason");
    CHECK(check(R"({"phone":"1","late":true,"reason":"rain"})").empty());
}

// Mutation: compare the items through the DOM, or refuse the list that holds none.
TEST_CASE("Definition values: a list of numbers passes with the digits typed", "[forms][definition-values]") {
    constexpr std::string_view kList =
        R"({"type":"object","properties":{"xs":{"type":"array","items":{"type":"number"}}}})";
    CHECK(violationsOf(kList, "xs", "[1.50,2.0]").empty());
    CHECK(violationsOf(kList, "xs", "[0.12345678901234567890]").empty());
    CHECK(violationsOf(kList, "xs", "[]").empty());
    CHECK_FALSE(violationsOf(kList, "xs", "[1, 2]").empty());
    CHECK_FALSE(violationsOf(kList, "xs", R"(["1"])").empty());
}

// Mutation: ask for the schema's own places (a field a form shows at fewer can never be saved).
TEST_CASE("Definition values: an amount of fewer places than the schema's passes", "[forms][definition-values]") {
    CHECK(violationsOf(kUnits, "mass", R"({"num":15,"den":10,"dp":1})").empty());
    CHECK_FALSE(violationsOf(kUnits, "mass", R"({"num":15,"den":10,"dp":4})").empty());
}

// Mutation: accept only whole seconds.
TEST_CASE("Definition values: an instant passes with its fraction", "[forms][definition-values]") {
    constexpr std::string_view kWhen =
        R"({"type":"object","properties":{"at":{"type":"string","format":"date-time"}}})";
    CHECK(violationsOf(kWhen, "at", R"("2026-07-05T14:30:15.250Z")").empty());
    CHECK(violationsOf(kWhen, "at", R"("2026-07-05T14:30:15Z")").empty());
    CHECK_FALSE(violationsOf(kWhen, "at", R"("2026-07-05 14:30")").empty());
}

namespace {

struct HeldInVariant {
    std::variant<std::string, morph::forms::DefinitionValues> values;
};
struct HeldInPointer {
    std::shared_ptr<morph::forms::DefinitionValues> values;
};
struct HeldInPair {
    std::pair<int, morph::forms::DefinitionValues> values;
};
struct HeldInTuple {
    std::tuple<int, std::vector<morph::forms::DefinitionValues>> values;
};

}  // namespace

// Mutation: drop a branch of `holdsDefinitionValues` (the values reach the handler unchecked).
static_assert(morph::forms::detail::nestsDefinitionValues<HeldInVariant>());
static_assert(morph::forms::detail::nestsDefinitionValues<HeldInPointer>());
static_assert(morph::forms::detail::nestsDefinitionValues<HeldInPair>());
static_assert(morph::forms::detail::nestsDefinitionValues<HeldInTuple>());

// Mutation: read the seconds back through the UTC wall clock.
TEST_CASE("Definition values: a second in the last year passes from every display zone",
          "[forms][definition-values]") {
    constexpr std::string_view kEpoch =
        R"({"type":"object","properties":{"until":{"type":"integer","x-widget":"epochSeconds","minimum":0}}})";
    CHECK(violationsOf(kEpoch, "until", "253402318740").empty());
    CHECK(violationsOf(kEpoch, "until", "0").empty());
    CHECK_FALSE(violationsOf(kEpoch, "until", "253402351200").empty());
    CHECK_FALSE(violationsOf(kEpoch, "until", "-1").empty());
    CHECK_FALSE(violationsOf(kEpoch, "until", "1.5").empty());
}
