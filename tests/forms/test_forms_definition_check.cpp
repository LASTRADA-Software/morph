// SPDX-License-Identifier: Apache-2.0

// The server's check of the values a definition's form sends: one row for each kind of field and shape of value.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/forms/definition_check.hpp>
#include <morph/forms/definition_values.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using morph::forms::DefinitionFieldValues;
using morph::forms::DefinitionValues;
using morph::forms::ValuesViolation;
using morph::forms::ValuesViolationKind;

constexpr std::string_view kEveryKind = R"({"type":"object","properties":{
    "text":{"type":"string","maxLength":5},
    "lines":{"type":"string","x-widget":"textarea"},
    "integer":{"type":"integer","minimum":-10,"maximum":100,"multipleOf":5},
    "number":{"type":"number","minimum":0.5,"maximum":10},
    "decimal":{"type":"object","x-decimalPlaces":2,"minimum":0,"maximum":14},
    "mass":{"type":"object","x-decimalPlaces":3,"maximum":2,"ExtUnits":{"unitAscii":"kg"},"x-unitAlternatives":[
        {"id":"g","display":"g","decimals":1,"num":1,"den":1000},
        {"id":"third","display":"third","decimals":0,"num":1,"den":3}]},
    "flag":{"type":"boolean"},
    "pick":{"enum":["A","B"]},
    "at":{"type":"string","format":"date-time"},
    "day":{"type":"string","format":"date"},
    "epoch":{"type":"integer","x-widget":"epochSeconds","minimum":0},
    "epochDay":{"type":"integer","x-widget":"epochDays"},
    "track":{"type":"integer","x-widget":"slider","x-min":0,"x-max":10},
    "fine":{"type":"number","x-widget":"slider","x-min":0,"x-max":1},
    "names":{"type":"array","items":{"type":"string"}},
    "numbers":{"type":"array","items":{"type":"number"}}}})";

// Values of every shape. A field refuses each as malformed that its row below does not name.
constexpr std::array<std::string_view, 48> kValues{"null",
                                                   " 5 ",
                                                   "5",
                                                   "7",
                                                   "-15",
                                                   "105",
                                                   "0.25",
                                                   "0.5",
                                                   "1.0",
                                                   "1e2",
                                                   "99999999999999999999",
                                                   "18446744073709551615",
                                                   "-9223372036854775809",
                                                   "253402351200",
                                                   "true",
                                                   "false",
                                                   R"("")",
                                                   R"("A")",
                                                   R"("C")",
                                                   R"("abcdefg")",
                                                   R"("a\nb")",
                                                   R"("2026-07-05")",
                                                   R"("2026-13-05")",
                                                   R"("2026-07-05T14:30:00Z")",
                                                   R"("2026-07-05T14:30:00.5Z")",
                                                   "[]",
                                                   "[ ]",
                                                   R"(["a","b"])",
                                                   R"(["a,b"])",
                                                   R"([" a"])",
                                                   R"([1,"a"])",
                                                   "[1,2]",
                                                   "[1, 2]",
                                                   "[1.50]",
                                                   "[1,2",
                                                   "",
                                                   "{}",
                                                   "[{}]",
                                                   R"({"num":1,"den":2,"dp":1})",
                                                   R"({"num":1,"den":3,"dp":2})",
                                                   R"({"num":1,"den":3,"dp":3})",
                                                   R"({"num":1,"den":2,"dp":-1})",
                                                   R"({"num":-1,"den":2,"dp":1})",
                                                   R"({"num":9223372036854775807,"den":1,"dp":0})",
                                                   R"({"num":1,"den":9223372036854775807,"dp":0})",
                                                   R"({"num":1,"den":10000,"dp":3})",
                                                   R"({"num":1,"den":100000,"dp":3})",
                                                   R"({"num":1,"den":2,"places":1})"};

struct Verdict {
    std::string_view field;
    std::string_view value;
    std::optional<ValuesViolationKind> refused;
};

}  // namespace

// Mutation: in `checkInAlternative`, start at the unit after the first alternative (0.0001 kg, entered as 0.1 g, is
// refused).
TEST_CASE("definition check: each kind of field takes the values its form sends and refuses every other shape",
          "[forms][definition-values]") {
    constexpr auto kPasses = std::optional<ValuesViolationKind>{};
    // NOLINTBEGIN(modernize-use-designated-initializers): a table of cases, one per line.
    std::vector<Verdict> const verdicts{
        {"text", R"("A")", kPasses},
        {"text", R"("C")", kPasses},
        {"text", R"("abcdefg")", kPasses},
        {"text", R"("a\nb")", kPasses},
        {"text", R"("2026-07-05")", kPasses},
        {"text", R"("2026-13-05")", kPasses},
        {"text", R"("2026-07-05T14:30:00Z")", kPasses},
        {"text", R"("2026-07-05T14:30:00.5Z")", kPasses},
        {"lines", R"("A")", kPasses},
        {"lines", R"("C")", kPasses},
        {"lines", R"("abcdefg")", kPasses},
        {"lines", R"("a\nb")", kPasses},
        {"lines", R"("2026-07-05")", kPasses},
        {"lines", R"("2026-13-05")", kPasses},
        {"lines", R"("2026-07-05T14:30:00Z")", kPasses},
        {"lines", R"("2026-07-05T14:30:00.5Z")", kPasses},
        {"integer", " 5 ", kPasses},
        {"integer", "5", kPasses},
        {"integer", "7", ValuesViolationKind::NotAMultiple},
        {"integer", "-15", ValuesViolationKind::BelowMinimum},
        {"integer", "105", ValuesViolationKind::AboveMaximum},
        {"integer", "99999999999999999999", ValuesViolationKind::AboveMaximum},
        {"integer", "18446744073709551615", ValuesViolationKind::AboveMaximum},
        {"integer", "-9223372036854775809", ValuesViolationKind::BelowMinimum},
        {"integer", "253402351200", ValuesViolationKind::AboveMaximum},
        {"number", " 5 ", kPasses},
        {"number", "5", kPasses},
        {"number", "7", kPasses},
        {"number", "-15", ValuesViolationKind::BelowMinimum},
        {"number", "105", ValuesViolationKind::AboveMaximum},
        {"number", "0.25", ValuesViolationKind::BelowMinimum},
        {"number", "0.5", kPasses},
        {"number", "1.0", kPasses},
        {"number", "99999999999999999999", ValuesViolationKind::AboveMaximum},
        {"number", "18446744073709551615", ValuesViolationKind::AboveMaximum},
        {"number", "-9223372036854775809", ValuesViolationKind::BelowMinimum},
        {"number", "253402351200", ValuesViolationKind::AboveMaximum},
        {"decimal", R"({"num":1,"den":2,"dp":1})", kPasses},
        {"decimal", R"({"num":1,"den":3,"dp":2})", ValuesViolationKind::TooPrecise},
        {"decimal", R"({"num":1,"den":3,"dp":3})", ValuesViolationKind::TooPrecise},
        {"decimal", R"({"num":-1,"den":2,"dp":1})", ValuesViolationKind::BelowMinimum},
        {"decimal", R"({"num":9223372036854775807,"den":1,"dp":0})", ValuesViolationKind::OutOfRange},
        {"decimal", R"({"num":1,"den":9223372036854775807,"dp":0})", ValuesViolationKind::TooPrecise},
        {"decimal", R"({"num":1,"den":10000,"dp":3})", ValuesViolationKind::TooPrecise},
        {"decimal", R"({"num":1,"den":100000,"dp":3})", ValuesViolationKind::TooPrecise},
        {"mass", R"({"num":1,"den":2,"dp":1})", kPasses},
        {"mass", R"({"num":1,"den":3,"dp":2})", kPasses},
        {"mass", R"({"num":1,"den":3,"dp":3})", kPasses},
        {"mass", R"({"num":-1,"den":2,"dp":1})", kPasses},
        {"mass", R"({"num":9223372036854775807,"den":1,"dp":0})", ValuesViolationKind::OutOfRange},
        {"mass", R"({"num":1,"den":9223372036854775807,"dp":0})", ValuesViolationKind::TooPrecise},
        {"mass", R"({"num":1,"den":10000,"dp":3})", kPasses},
        {"mass", R"({"num":1,"den":100000,"dp":3})", ValuesViolationKind::TooPrecise},
        {"flag", "true", kPasses},
        {"flag", "false", kPasses},
        {"pick", R"("A")", kPasses},
        {"at", R"("2026-07-05T14:30:00Z")", kPasses},
        {"day", R"("2026-07-05")", kPasses},
        {"epoch", " 5 ", kPasses},
        {"epoch", "5", kPasses},
        {"epoch", "7", kPasses},
        {"epoch", "-15", ValuesViolationKind::BelowMinimum},
        {"epoch", "105", kPasses},
        {"epochDay", " 5 ", kPasses},
        {"epochDay", "5", kPasses},
        {"epochDay", "7", kPasses},
        {"epochDay", "-15", kPasses},
        {"epochDay", "105", kPasses},
        {"track", " 5 ", kPasses},
        {"track", "5", kPasses},
        {"track", "7", kPasses},
        {"track", "-15", kPasses},
        {"track", "105", kPasses},
        {"track", "99999999999999999999", ValuesViolationKind::OutOfRange},
        {"track", "18446744073709551615", ValuesViolationKind::OutOfRange},
        {"track", "-9223372036854775809", ValuesViolationKind::OutOfRange},
        {"track", "253402351200", kPasses},
        {"fine", " 5 ", kPasses},
        {"fine", "5", kPasses},
        {"fine", "7", kPasses},
        {"fine", "-15", kPasses},
        {"fine", "105", kPasses},
        {"fine", "0.25", kPasses},
        {"fine", "0.5", kPasses},
        {"fine", "1.0", kPasses},
        {"fine", "99999999999999999999", kPasses},
        {"fine", "18446744073709551615", kPasses},
        {"fine", "-9223372036854775809", kPasses},
        {"fine", "253402351200", kPasses},
        {"names", "[]", kPasses},
        {"names", R"(["a","b"])", kPasses},
        {"names", R"(["a,b"])", kPasses},
        {"names", R"([" a"])", kPasses},
        {"numbers", "[]", kPasses},
        {"numbers", "[1,2]", kPasses},
        {"numbers", "[1.50]", kPasses},
    };
    // NOLINTEND(modernize-use-designated-initializers)
    auto const model = morph::forms::definitionModel({}, kEveryKind);
    REQUIRE(model.has_value());
    std::size_t used = 0;
    for (morph::forms::FieldSpec const& spec : model->fields()) {
        for (std::string_view const value : kValues) {
            auto const found = std::ranges::find_if(verdicts, [&](Verdict const& verdict) {
                return verdict.field == spec.name && verdict.value == value;
            });
            std::optional<ValuesViolationKind> expected =
                spec.kind == morph::forms::FieldKind::Enum && !value.empty() && value != "[1,2"
                    ? ValuesViolationKind::NotAnOption
                    : ValuesViolationKind::Malformed;
            if (found != verdicts.end()) {
                expected = found->refused;
                ++used;
            } else if (value == "null") {
                expected.reset();  // no value, whatever the field
            }
            DefinitionFieldValues fields;
            fields.emplace(spec.name, glz::raw_json{std::string{value}});
            std::vector<ValuesViolation> const violations = morph::forms::checkValuesAgainst(kEveryKind, fields);
            std::optional<ValuesViolationKind> told;
            if (!violations.empty()) {
                CHECK(violations.size() == 1);
                CHECK(violations.front().field == spec.name);
                told = violations.front().kind;
            }
            INFO(spec.name << " = " << value);
            CHECK(told == expected);
        }
    }
    CHECK(used == verdicts.size());
}

// Mutation: in `lookupOf`, read an amount's numerator alone (a quarter is not less than a half).
TEST_CASE("definition check: a rule reads the value sent of every kind it can compare", "[forms][definition-values]") {
    struct Case {
        std::string_view properties;
        std::string_view low;
        std::string_view high;
    };
    // NOLINTBEGIN(modernize-use-designated-initializers): a table of cases, one per line.
    std::vector<Case> const cases{
        {R"({"type":"object","x-decimalPlaces":2})", R"({"num":1,"den":4,"dp":2})", R"({"num":1,"den":2,"dp":1})"},
        {R"({"type":"integer"})", "-3", "12"},
        {R"({"type":"number"})", "0.25", "3"},
        {R"({"type":"string","format":"date"})", R"("2026-07-05")", R"("2026-11-01")"},
        {R"({"type":"string","format":"date-time"})", R"("2026-07-05T14:30:00Z")", R"("2026-07-05T14:30:01Z")"},
        {R"({"type":"integer","x-widget":"epochSeconds"})", "60", "120"},
        {R"({"type":"integer","x-widget":"epochDays"})", "60", "120"}};
    for (Case const& each : cases) {
        INFO(each.properties);
        std::string const schema = R"({"type":"object","properties":{"from":)" + std::string{each.properties} +
                                   R"(,"to":)" + std::string{each.properties} +
                                   R"(},"x-rules":[{"kind":"less","fields":["from","to"]}]})";
        auto const verdict = [&](std::string_view from, std::string_view to) {
            DefinitionFieldValues fields;
            fields.emplace("from", glz::raw_json{std::string{from}});
            if (!to.empty()) {
                fields.emplace("to", glz::raw_json{std::string{to}});
            }
            return morph::forms::checkValuesAgainst(schema, fields);
        };
        std::vector<ValuesViolation> const broken{{.kind = ValuesViolationKind::RuleBroken, .field = {}}};
        CHECK(verdict(each.low, each.high).empty());
        CHECK(verdict(each.high, each.low) == broken);
        CHECK(verdict(each.low, each.low) == broken);
        // A value left out, or sent as none, leaves the rule undecided.
        CHECK(verdict(each.low, "").empty());
        CHECK(verdict(each.high, "null").empty());
        // A value refused by itself is told alone.
        std::vector<ValuesViolation> const malformed{{.kind = ValuesViolationKind::Malformed, .field = "to"}};
        CHECK(verdict(each.high, "[true]") == malformed);
    }
}

// Mutation: have `checkable` take every kind.
TEST_CASE("definition check: a field the check does not take refuses the definition by its name",
          "[forms][definition-values]") {
    for (std::string_view const property :
         {R"({"type":"object","properties":{"a":{"type":"string"}}})",
          R"({"type":"array","items":{"type":"object","properties":{"a":{"type":"string"}}}})",
          R"({"type":"integer","x-optionsAction":"List","x-optionValue":"id","x-optionLabel":"name"})",
          R"({"type":"string","x-readonly":true})"}) {
        INFO(property);
        std::string const schema =
            R"({"type":"object","properties":{"plain":{"type":"string"},"other":)" + std::string{property} + "}}";
        std::vector<ValuesViolation> const expected{{.kind = ValuesViolationKind::UnsupportedField, .field = "other"}};
        CHECK(morph::forms::checkValuesAgainst(schema, {}) == expected);
    }
    std::vector<ValuesViolation> const unreadable{{.kind = ValuesViolationKind::UnreadableDefinition, .field = {}}};
    CHECK(morph::forms::checkValuesAgainst(R"({"type":"object","properties":{"plain":{"type":"string"})", {}) ==
          unreadable);
    std::string many = R"({"type":"object","properties":{)";
    for (std::size_t at = 0; at <= morph::forms::kMaxDefinitionFields; ++at) {
        many += (at == 0 ? "\"f" : ",\"f") + std::to_string(at) + R"(":{"type":"string"})";
    }
    CHECK(morph::forms::checkValuesAgainst(many + "}}", {}) == unreadable);
    CHECK(morph::forms::checkValuesAgainst(std::string(morph::forms::kMaxDefinitionSchemaBytes + 1, ' '), {}) ==
          unreadable);
}

// Mutation: in `checkDefinitionValues`, compare the definition's id alone (values made for an earlier version are
// taken).
TEST_CASE("definition check: values pass only for the definition and version their target is bound to",
          "[forms][definition-values]") {
    struct Source final : morph::forms::IDefinitionSource {
        [[nodiscard]] std::optional<std::string> schema(std::string_view definition,
                                                        std::uint32_t version) const override {
            if (definition != "ph" || version > 2) {
                return std::nullopt;
            }
            return R"({"type":"object","properties":{"a":{"type":"integer"}}})";
        }
    };
    // NOLINTEND(modernize-use-designated-initializers)
    Source const source;
    auto const verdict = [&](std::optional<morph::forms::DefinitionKey> const& bound, std::string const& definition,
                             std::uint32_t version) {
        DefinitionValues values;
        values.definition = definition;
        values.version = version;
        values.fields.emplace("a", glz::raw_json{"1"});
        auto const violations = morph::forms::checkDefinitionValues(source, bound, values);
        return violations.empty() ? std::string{} : std::string{valuesViolationName(violations.front().kind)};
    };
    using Key = morph::forms::DefinitionKey;
    CHECK(verdict(Key{.definition = "ph", .version = 1}, "ph", 1).empty());
    CHECK(verdict(Key{.definition = "ph", .version = 2}, "ph", 1) == "definitionMismatch");
    CHECK(verdict(Key{.definition = "other", .version = 1}, "ph", 1) == "definitionMismatch");
    CHECK(verdict(std::nullopt, "ph", 1) == "definitionMismatch");
    CHECK(verdict(Key{.definition = "ph", .version = 3}, "ph", 3) == "unknownDefinition");
}

// Mutation: count a bracket inside a string in `depthOf` (a text of brackets is refused as nested too deep).
TEST_CASE("definition check: the limits count nesting outside strings and name each value past one",
          "[forms][definition-values]") {
    std::string const deep(morph::forms::kMaxDefinitionValueDepth + 1, '[');
    std::string const closed = deep + std::string(deep.size(), ']');
    auto const verdict = [](std::string const& name, std::string const& value) {
        DefinitionValues values;
        values.definition = "ph";
        values.version = 1;
        values.fields.emplace(name, glz::raw_json{value});
        return morph::forms::checkDefinitionLimits(values);
    };
    CHECK(verdict("a", "\"" + deep + "\"").empty());
    CHECK(verdict("a", R"("\")" + deep + "\"").empty());
    CHECK(verdict("a", closed.substr(1, closed.size() - 2)).empty());
    CHECK(verdict("a", "]]" + closed.substr(1, closed.size() - 2)).empty());
    CHECK(verdict("a", closed) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::NestedTooDeep, .field = "a"}});
    CHECK(verdict("a", std::string(morph::forms::kMaxDefinitionValueBytes + 1, '1')) ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::ValueTooLarge, .field = "a"}});
    CHECK(verdict(std::string(morph::forms::kMaxDefinitionFieldNameBytes + 1, 'n'), "1") ==
          std::vector<ValuesViolation>{{.kind = ValuesViolationKind::NameTooLong, .field = std::string(32, 'n')}});
}
