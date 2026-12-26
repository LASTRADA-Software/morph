// SPDX-License-Identifier: Apache-2.0
//
// `compareSchemas`: the classification of the difference between two schemas of one type, per direction.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/forms/forms.hpp>
#include <morph/forms/layout.hpp>
#include <morph/forms/schema_compare.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// File-scope with external linkage: glaze's reflection needs it.
// NOLINTBEGIN(misc-use-internal-linkage)

enum class SCUnit : std::uint8_t { scalar, kg, g };

template <>
struct morph::units::UnitTraits<SCUnit> {
    static constexpr morph::units::UnitMeta meta(SCUnit unit) noexcept {
        switch (unit) {
            case SCUnit::kg:
                return {.id = "kg", .display = "kg", .defaultDecimals = 3};
            case SCUnit::g:
                return {.id = "g", .display = "g", .defaultDecimals = 1};
            case SCUnit::scalar:
            default:
                return {.id = "scalar", .display = "", .defaultDecimals = 3};
        }
    }

    static constexpr std::array<morph::units::UnitRelation<SCUnit>, 1> relations{
        morph::units::UnitRelation<SCUnit>{
            .from = SCUnit::g,
            .to = SCUnit::kg,
            .fromTo = morph::math::Rational{morph::math::Numerator{1}, morph::math::Denominator{1000},
                                            morph::math::DecimalPlaces{3}},
        },
    };
};

enum class SCStatus : std::uint8_t { draft, final_ };

template <>
struct glz::meta<SCStatus> {
    using enum SCStatus;
    static constexpr auto value = glz::enumerate(draft, final_);
};

struct SCLine {
    std::string text;
    std::optional<std::int64_t> qty;
};

// Records for the real-schema tests: a type used once is inlined by glaze, one used twice moves to `$defs`.
struct SCOnce {
    std::string name;
    SCLine line;
};
struct SCTwice {
    std::string name;
    SCLine line;
    SCLine other;
};
struct SCOnceAgain {
    std::string name;
    SCLine line;
    std::int64_t extra{};
};

struct SCTree {
    std::int64_t value{};
    std::vector<SCTree> children;
};

// Exercises every keyword schemaJson writes, so the keyword table is checked against real output.
struct SCRich {
    std::string name;
    std::optional<std::string> note;
    std::int64_t count{};
    double ratio{};
    SCStatus status{};
    std::optional<SCStatus> maybe;
    morph::units::Quantity<SCUnit::kg> mass;
    std::vector<SCLine> lines;
    SCLine first;
    SCLine second;
    std::vector<std::string> tags;
    std::int64_t big{};
    morph::forms::Blankable<std::string> kept;
    std::string derived;

    static constexpr std::array<std::string_view, 2> kIdentity{"name", "note"};
    static constexpr std::array formLayout{morph::forms::FieldGroup{.title = "Identity", .fields = kIdentity}};
    static constexpr std::array fieldSpans{morph::forms::FieldSpan{.field = "name", .colspan = 2}};
    static constexpr bool explicitSubmit = true;

    static constexpr std::array<morph::forms::FieldMeta, 7> fieldMetadata{
        morph::forms::FieldMeta{
            .field = "name",
            .label = "Name",
            .help = "Who",
            .placeholder = "e.g. Ada",
            .i18nKey = "stem",
            .widget = "text",
            .hidden = true,
        },
        morph::forms::FieldMeta{
            .field = "count",
            .readOnly = true,
            .minimum = morph::math::Rational{morph::math::Numerator{1}, morph::math::Denominator{1},
                                             morph::math::DecimalPlaces{0}},
            .maximum = morph::math::Rational{morph::math::Numerator{10}, morph::math::Denominator{1},
                                             morph::math::DecimalPlaces{0}},
            .multipleOf = morph::math::Rational{morph::math::Numerator{2}, morph::math::Denominator{1},
                                                morph::math::DecimalPlaces{0}},
        },
        morph::forms::FieldMeta{
            .field = "ratio",
            .unit = "kg",
            .decimals = morph::math::DecimalPlaces{2},
        },
        morph::forms::FieldMeta{
            .field = "big",
            .minimum = morph::math::Rational{morph::math::Numerator{9007199254740993LL}, morph::math::Denominator{1},
                                             morph::math::DecimalPlaces{0}},
        },
        morph::forms::FieldMeta{
            .field = "kept",
            .blankAs = morph::forms::BlankAs::Empty,
            .since = "1.2",
        },
        morph::forms::FieldMeta{
            .field = "derived",
            .derived = true,
        },
        morph::forms::FieldMeta{
            .field = "note",
            .optionsAction = "ListNotes",
            .valueField = "id",
            .labelField = "text",
        },
    };

    static constexpr auto formRules =
        morph::forms::ruleList(morph::forms::requiredWhen(&SCRich::kept, morph::forms::engaged(&SCRich::note)));
};

// NOLINTEND(misc-use-internal-linkage)

namespace {

using morph::forms::compareSchemas;
using morph::forms::SchemaChange;
using morph::forms::SchemaChangeKind;
using morph::forms::SchemaDirection;

std::string object(std::string const& properties, std::string const& required = "") {
    return R"({"type":"object","properties":{)" + properties + R"(},"required":[)" + required + "]}";
}

std::string prop(std::string const& name, std::string const& schema) { return "\"" + name + "\":" + schema; }

std::vector<SchemaChange> changes(std::string const& before, std::string const& after, SchemaDirection direction) {
    auto const result = compareSchemas(before, after, direction);
    REQUIRE(result.has_value());
    return *result;
}

// Compares in both directions and checks the one change reported, its kind and whether each direction breaks.
void expectOne(std::string const& before, std::string const& after, SchemaChangeKind kind, bool breaksInput,
               bool breaksOutput, std::string_view pointer = "/a") {
    auto const input = changes(before, after, SchemaDirection::Input);
    auto const output = changes(before, after, SchemaDirection::Output);
    REQUIRE(input.size() == 1);
    REQUIRE(output.size() == 1);
    CHECK(input.front().kind == kind);
    CHECK(output.front().kind == kind);
    CHECK(input.front().pointer == pointer);
    CHECK(input.front().breaking == breaksInput);
    CHECK(output.front().breaking == breaksOutput);
    CHECK_FALSE(input.front().detail.empty());
}

}  // namespace

TEST_CASE("compareSchemas: an optional property added is additive", "[forms][schema-compare]") {
    expectOne(object(""), object(prop("a", R"({"type":"string"})")), SchemaChangeKind::Added, false, false);
}

TEST_CASE("compareSchemas: a required property added breaks callers, not readers", "[forms][schema-compare]") {
    expectOne(object(""), object(prop("a", R"({"type":"string"})"), "\"a\""), SchemaChangeKind::NowRequired, true,
              false);
}

TEST_CASE("compareSchemas: a property that became required breaks callers, not readers", "[forms][schema-compare]") {
    auto const property = prop("a", R"({"type":"string"})");
    expectOne(object(property), object(property, "\"a\""), SchemaChangeKind::NowRequired, true, false);
}

TEST_CASE("compareSchemas: a property that became optional breaks readers, not callers", "[forms][schema-compare]") {
    auto const property = prop("a", R"({"type":"string"})");
    expectOne(object(property, "\"a\""), object(property), SchemaChangeKind::NowOptional, false, true);
}

TEST_CASE("compareSchemas: a property that gained null widens", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":"string"})")), object(prop("a", R"({"type":["string","null"]})")),
              SchemaChangeKind::Widened, false, true);
    expectOne(object(prop("a", R"({"type":"string"})")),
              object(prop("a", R"({"anyOf":[{"type":"string"},{"type":"null"}]})")), SchemaChangeKind::Widened, false,
              true);
}

TEST_CASE("compareSchemas: a property that lost null narrows", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":["string","null"]})")), object(prop("a", R"({"type":"string"})")),
              SchemaChangeKind::Narrowed, true, false);
}

TEST_CASE("compareSchemas: a property removed breaks readers, not callers", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":"string"})")), object(""), SchemaChangeKind::Removed, false, true);
}

TEST_CASE("compareSchemas: a changed type breaks both ways", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":"string"})")), object(prop("a", R"({"type":"integer"})")),
              SchemaChangeKind::Retyped, true, true);
}

TEST_CASE("compareSchemas: a changed item type breaks both ways", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":"array","items":{"type":"string"}})")),
              object(prop("a", R"({"type":"array","items":{"type":"integer"}})")), SchemaChangeKind::Retyped, true,
              true, "/a/items");
}

TEST_CASE("compareSchemas: a changed unit breaks both ways", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":"number","ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"}})")),
              object(prop("a", R"({"type":"number","ExtUnits":{"unitAscii":"g","unitUnicode":"g"}})")),
              SchemaChangeKind::Retyped, true, true);
}

TEST_CASE("compareSchemas: an enum value added widens, one removed narrows", "[forms][schema-compare]") {
    auto const two = object(prop(
        "a", R"({"type":"string","oneOf":[{"title":"draft","const":"draft"},{"title":"final","const":"final"}]})"));
    auto const three = object(prop(
        "a",
        R"({"type":"string","oneOf":[{"title":"draft","const":"draft"},{"title":"final","const":"final"},{"title":"void","const":"void"}]})"));
    expectOne(two, three, SchemaChangeKind::Widened, false, true);
    expectOne(three, two, SchemaChangeKind::Narrowed, true, false);
    auto const removal = changes(three, two, SchemaDirection::Input);
    REQUIRE(removal.size() == 1);
    CHECK(removal.front().detail == "enum value \"void\" removed");
}

TEST_CASE("compareSchemas: a renamed enum title is not a change", "[forms][schema-compare]") {
    CHECK(changes(object(prop("a", R"({"type":"string","oneOf":[{"title":"Draft","const":"draft"}]})")),
                  object(prop("a", R"({"type":"string","oneOf":[{"title":"Entwurf","const":"draft"}]})")),
                  SchemaDirection::Output)
              .empty());
}

TEST_CASE("compareSchemas: raised decimal places widen, lowered ones narrow", "[forms][schema-compare]") {
    auto const two = object(prop("a", R"({"type":"object","x-decimalPlaces":2})"));
    auto const three = object(prop("a", R"({"type":"object","x-decimalPlaces":3})"));
    expectOne(two, three, SchemaChangeKind::Widened, false, true);
    expectOne(three, two, SchemaChangeKind::Narrowed, true, false);
}

TEST_CASE("compareSchemas: a loosened bound widens and a tightened one narrows", "[forms][schema-compare]") {
    struct Bound {
        std::string_view keyword;
        std::string_view loose;
        std::string_view tight;
        std::string_view type;
    };
    for (Bound const& bound : {
             Bound{.keyword = "minimum", .loose = "0", .tight = "5", .type = "integer"},
             Bound{.keyword = "maximum", .loose = "10", .tight = "5", .type = "integer"},
             Bound{.keyword = "minItems", .loose = "0", .tight = "2", .type = "array"},
             Bound{.keyword = "maxItems", .loose = "9", .tight = "3", .type = "array"},
             Bound{.keyword = "minLength", .loose = "0", .tight = "2", .type = "string"},
             Bound{.keyword = "maxLength", .loose = "9", .tight = "3", .type = "string"},
         }) {
        CAPTURE(bound.keyword);
        auto const loose = object(prop("a", R"({"type":")" + std::string{bound.type} + R"(","${k}":${v}})"));
        auto const make = [&](std::string_view value) {
            std::string out = loose;
            out.replace(out.find("${k}"), 4, bound.keyword);
            out.replace(out.find("${v}"), 4, value);
            return out;
        };
        expectOne(make(bound.loose), make(bound.tight), SchemaChangeKind::Narrowed, true, false);
        expectOne(make(bound.tight), make(bound.loose), SchemaChangeKind::Widened, false, true);
    }
}

TEST_CASE("compareSchemas: a bound beside a null alternative and one beside a reference are compared",
          "[forms][schema-compare]") {
    // An optional member's bounds sit beside its `anyOf`, and a member's own bounds beside its `$ref`.
    auto const optional = [](std::string_view minimum) {
        return object(
            prop("a", R"({"anyOf":[{"type":"integer"},{"type":"null"}],"minimum":)" + std::string{minimum} + "}"));
    };
    expectOne(optional("1"), optional("5"), SchemaChangeKind::Narrowed, true, false);
    auto const referenced = [](std::string_view minimum) {
        return R"({"type":"object","properties":{"a":{"$ref":"#/$defs/N","minimum":)" + std::string{minimum} +
               R"(}},"required":[],"$defs":{"N":{"type":"integer","minimum":-100}}})";
    };
    expectOne(referenced("1"), referenced("5"), SchemaChangeKind::Narrowed, true, false);
}

TEST_CASE("compareSchemas: a bound added narrows and a bound removed widens", "[forms][schema-compare]") {
    auto const free = object(prop("a", R"({"type":"integer"})"));
    auto const bounded = object(prop("a", R"({"type":"integer","maximum":5})"));
    expectOne(free, bounded, SchemaChangeKind::Narrowed, true, false);
    expectOne(bounded, free, SchemaChangeKind::Widened, false, true);
}

TEST_CASE("compareSchemas: an exact bound past a double's precision is compared exactly", "[forms][schema-compare]") {
    auto const make = [](std::string const& exact) {
        return object(
            prop("a", R"({"type":"integer","minimum":9007199254740992,"x-exactMinimum":")" + exact + R"("})"));
    };
    expectOne(make("9007199254740993"), make("9007199254740995"), SchemaChangeKind::Narrowed, true, false);
    expectOne(make("-9007199254740995"), make("-9007199254740993"), SchemaChangeKind::Narrowed, true, false);
    CHECK(changes(make("9007199254740993"), make("9007199254740993"), SchemaDirection::Input).empty());
}

TEST_CASE("compareSchemas: an exact bound is compared with the other side's number exactly",
          "[forms][schema-compare]") {
    // 2^53 is what a double holds of 2^53 + 1, so the schema writes the exact text beside it only for the larger one.
    auto const plain = object(prop("a", R"({"type":"integer","minimum":9007199254740992})"));
    auto const exact =
        object(prop("a", R"({"type":"integer","minimum":9007199254740992,"x-exactMinimum":"9007199254740993"})"));
    expectOne(plain, exact, SchemaChangeKind::Narrowed, true, false);
    expectOne(exact, plain, SchemaChangeKind::Widened, false, true);
    auto const upper = [](std::string_view exactText) {
        std::string const companion =
            exactText.empty() ? "" : R"(,"x-exactMaximum":")" + std::string{exactText} + R"(")";
        return object(prop("a", R"({"type":"integer","maximum":9007199254740992)" + companion + "}"));
    };
    expectOne(upper(""), upper("9007199254740993"), SchemaChangeKind::Widened, false, true);
    CHECK(changes(upper("9007199254740993"), upper("9007199254740993"), SchemaDirection::Input).empty());
}

TEST_CASE("compareSchemas: multipleOf removed widens and added narrows", "[forms][schema-compare]") {
    auto const free = object(prop("a", R"({"type":"integer"})"));
    auto const stepped = object(prop("a", R"({"type":"integer","multipleOf":2})"));
    expectOne(stepped, free, SchemaChangeKind::Widened, false, true);
    expectOne(free, stepped, SchemaChangeKind::Narrowed, true, false);
}

TEST_CASE("compareSchemas: a changed format breaks both ways", "[forms][schema-compare]") {
    expectOne(object(prop("a", R"({"type":"string","format":"date"})")),
              object(prop("a", R"({"type":"string","format":"date-time"})")), SchemaChangeKind::Narrowed, true, true);
}

TEST_CASE("compareSchemas: a unit alternative lost breaks both ways", "[forms][schema-compare]") {
    auto const both = object(prop(
        "a",
        R"({"type":"object","x-unitAlternatives":[{"id":"g","num":1,"den":1000},{"id":"mg","num":1,"den":1000000}]})"));
    auto const one = object(prop("a", R"({"type":"object","x-unitAlternatives":[{"id":"g","num":1,"den":1000}]})"));
    expectOne(both, one, SchemaChangeKind::Narrowed, true, true);
    expectOne(one, both, SchemaChangeKind::Widened, false, true);
}

TEST_CASE("compareSchemas: a keyword in no table is unclassified and breaks both ways", "[forms][schema-compare]") {
    auto const before = object(prop("a", R"({"type":"string"})"));
    auto const after = object(prop("a", R"({"type":"string","pattern":"^a"})"));
    expectOne(before, after, SchemaChangeKind::Unclassified, true, true);
    auto const found = changes(before, after, SchemaDirection::Output);
    CHECK(found.front().detail.contains("pattern"));
}

TEST_CASE("compareSchemas: presentation and behaviour keywords report nothing", "[forms][schema-compare]") {
    auto const before = object(prop("a", R"({"type":"string","title":"A","x-order":0})"));
    auto const after = object(prop(
        "a",
        R"({"type":"string","title":"B","description":"d","x-order":3,"x-placeholder":"p","x-widget":"w","x-hidden":true,"x-readonly":true,"x-i18nKey":"k","x-since":"1.0","x-key":"id","x-ref":"R","x-blankAs":"empty"})"));
    CHECK(changes(before, after, SchemaDirection::Input).empty());
    CHECK(changes(before, after, SchemaDirection::Output).empty());
}

TEST_CASE("compareSchemas: a nested object reports the path of property names", "[forms][schema-compare]") {
    auto const inner = [](std::string const& type) {
        return object(prop(
            "results", R"({"type":"array","items":)" + object(prop("value", R"({"type":")" + type + R"("})")) + "}"));
    };
    auto const found = changes(inner("string"), inner("integer"), SchemaDirection::Output);
    REQUIRE(found.size() == 1);
    CHECK(found.front().pointer == "/results/items/value");
    CHECK(found.front().kind == SchemaChangeKind::Retyped);
}

TEST_CASE("compareSchemas: a type moved between inline and defs reports nothing", "[forms][schema-compare]") {
    // glaze inlines a type used once and moves it to `$defs` when it is used twice.
    auto const& once = morph::forms::schemaJson<SCOnce>();
    auto const& twice = morph::forms::schemaJson<SCTwice>();
    REQUIRE_FALSE(once.contains("\"#/$defs/SCLine\""));
    REQUIRE(twice.contains("\"#/$defs/SCLine\""));
    auto const found = changes(once, twice, SchemaDirection::Output);
    REQUIRE(found.size() == 1);
    // Only the new required member differs: `line` moved from inline to `$defs` and says nothing.
    CHECK(found.front().kind == SchemaChangeKind::NowRequired);
    CHECK(found.front().pointer == "/other");
    CHECK(changes(once, once, SchemaDirection::Input).empty());
    CHECK(changes(twice, twice, SchemaDirection::Output).empty());

    auto const hand = [](bool viaDefs) {
        std::string const line = R"({"type":"object","properties":{"x":{"type":"string"}},"required":["x"]})";
        return viaDefs
                   ? R"({"type":"object","properties":{"a":{"$ref":"#/$defs/L","title":"A"}},"required":["a"],"$defs":{"L":)" +
                         line + "}}"
                   : R"({"type":"object","properties":{"a":)" + line + R"(},"required":["a"]})";
    };
    CHECK(changes(hand(true), hand(false), SchemaDirection::Input).empty());
    CHECK(changes(hand(false), hand(true), SchemaDirection::Output).empty());
}

TEST_CASE("compareSchemas: a change inside a referenced definition is found through the reference",
          "[forms][schema-compare]") {
    auto const make = [](std::string const& type) {
        return R"({"type":"object","properties":{"a":{"$ref":"#/$defs/L"},"b":{"$ref":"#/$defs/L"}},"required":[],"$defs":{"L":{"type":"object","properties":{"x":{"type":")" +
               type + R"("}},"required":[]}}})";
    };
    // A definition reached by two paths is compared once, and its changes are reported under the first.
    auto const found = changes(make("string"), make("integer"), SchemaDirection::Input);
    REQUIRE(found.size() == 1);
    CHECK(found.at(0).pointer == "/a/x");
}

TEST_CASE("compareSchemas: sharing a definition drops no change that differs", "[forms][schema-compare]") {
    auto const make = [](std::string const& first, std::string const& second) {
        return R"({"type":"object","properties":{"a":{"$ref":"#/$defs/P"},"b":{"$ref":"#/$defs/Q"},"c":{"$ref":"#/$defs/P"}},"required":[],"$defs":{"P":{"type":")" +
               first + R"("},"Q":{"type":")" + second + R"("}}})";
    };
    // P and Q both change: both are reported, P once although two properties reach it.
    auto const both = changes(make("string", "string"), make("integer", "number"), SchemaDirection::Input);
    REQUIRE(both.size() == 2);
    CHECK(both.at(0).pointer == "/a");
    CHECK(both.at(1).pointer == "/b");
    // Only Q changes.
    auto const second = changes(make("string", "string"), make("string", "number"), SchemaDirection::Input);
    REQUIRE(second.size() == 1);
    CHECK(second.at(0).pointer == "/b");
    // Inline duplicates are not shared definitions: each path reports its own.
    auto const inlined = [](std::string const& type) {
        return object(prop("a", R"({"type":")" + type + R"("})") + "," + prop("b", R"({"type":")" + type + R"("})"));
    };
    CHECK(changes(inlined("string"), inlined("integer"), SchemaDirection::Input).size() == 2);
}

TEST_CASE("compareSchemas: a chain of definitions that each use the next twice is linear", "[forms][schema-compare]") {
    constexpr int kDepth = 22;
    auto const chain = [](std::string const& leaf) {
        std::string defs;
        for (int level = 0; level < kDepth; ++level) {
            std::string const next = R"({"$ref":"#/$defs/D)" + std::to_string(level + 1) + R"("})";
            defs += R"("D)" + std::to_string(level);
            defs += R"(":{"type":"object","properties":{"a":)";
            defs += next;
            defs += R"(,"b":)";
            defs += next;
            defs += R"(},"required":[]},)";
        }
        defs += R"("D)" + std::to_string(kDepth) + R"(":{"type":")" + leaf + R"("})";
        return R"({"type":"object","properties":{"a":{"$ref":"#/$defs/D0"},"b":{"$ref":"#/$defs/D0"}},"required":[],"$defs":{)" +
               defs + "}}";
    };
    auto const started = std::chrono::steady_clock::now();
    auto const found = changes(chain("string"), chain("integer"), SchemaDirection::Output);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    REQUIRE(found.size() == 1);
    CHECK(found.front().kind == SchemaChangeKind::Retyped);
    CHECK(elapsed < std::chrono::seconds{1});
    CHECK(changes(chain("string"), chain("string"), SchemaDirection::Input).empty());
}

namespace {

// A property `a` that is a union of the two definitions, each `{title, type: object, properties: {x: <type>}}`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the keyword, then the two alternatives' types.
std::string variants(std::string_view key, std::string_view firstType, std::string_view secondType,
                     bool inlineSecond = false, bool withTitles = true) {
    auto const definition = [&](std::string_view title, std::string_view type) {
        return std::string{R"({"type":"object",)"} +
               (withTitles ? R"("title":")" + std::string{title} + R"(",)" : "") + R"("properties":{"x":{"type":")" +
               std::string{type} + R"("}},"required":[]})";
    };
    std::string const second = inlineSecond ? definition("B", secondType) : R"({"$ref":"#/$defs/B"})";
    std::string out = R"({"type":"object","properties":{"a":{")" + std::string{key} + R"(":[{"$ref":"#/$defs/A"},)" +
                      second + R"(]}},"required":[],"$defs":{"A":)" + definition("A", firstType);
    if (!inlineSecond) {
        out += R"(,"B":)" + definition("B", secondType);
    }
    return out + "}}";
}

}  // namespace

TEST_CASE("compareSchemas: a change inside a union alternative that only lives in defs is found",
          "[forms][schema-compare]") {
    for (std::string_view const key : {"oneOf", "anyOf"}) {
        CAPTURE(key);
        for (bool const titled : {true, false}) {
            CAPTURE(titled);
            auto const before = variants(key, "string", "string", false, titled);
            auto const after = variants(key, "string", "integer", false, titled);
            auto const input = changes(before, after, SchemaDirection::Input);
            auto const output = changes(before, after, SchemaDirection::Output);
            REQUIRE(input.size() == 1);
            REQUIRE(output.size() == 1);
            CHECK(input.front().kind == SchemaChangeKind::Retyped);
            CHECK(input.front().breaking);
            CHECK(output.front().breaking);
            CHECK(input.front().pointer.starts_with("/a/" + std::string{key} + "/"));
            CHECK(input.front().pointer.ends_with("/x"));
        }
    }
}

TEST_CASE("compareSchemas: an alternative moved between inline and defs reports nothing", "[forms][schema-compare]") {
    for (std::string_view const key : {"oneOf", "anyOf"}) {
        CAPTURE(key);
        for (bool const titled : {true, false}) {
            auto const referenced = variants(key, "string", "integer", false, titled);
            auto const inlined = variants(key, "string", "integer", true, titled);
            CHECK(changes(referenced, inlined, SchemaDirection::Input).empty());
            CHECK(changes(inlined, referenced, SchemaDirection::Output).empty());
        }
    }
}

TEST_CASE("compareSchemas: an alternative removed narrows and one added widens", "[forms][schema-compare]") {
    std::string const two =
        R"({"type":"object","properties":{"a":{"oneOf":[{"type":"string","title":"S"},{"type":"integer","title":"I"}]}},"required":[]})";
    std::string const one =
        R"({"type":"object","properties":{"a":{"oneOf":[{"type":"string","title":"S"}]}},"required":[]})";
    expectOne(two, one, SchemaChangeKind::Narrowed, true, false);
    expectOne(one, two, SchemaChangeKind::Widened, false, true);
    auto const removed = changes(two, one, SchemaDirection::Input);
    CHECK(removed.front().detail == "oneOf alternative \"I\" removed");
    // Without titles the alternatives match by position, and the last one is the one that goes.
    std::string const plainTwo =
        R"({"type":"object","properties":{"a":{"anyOf":[{"type":"string"},{"type":"integer"}]}},"required":[]})";
    std::string const plainOne = R"({"type":"object","properties":{"a":{"anyOf":[{"type":"string"}]}},"required":[]})";
    expectOne(plainTwo, plainOne, SchemaChangeKind::Narrowed, true, false);
    CHECK(changes(plainTwo, plainOne, SchemaDirection::Input).front().detail == "anyOf alternative \"1\" removed");
}

TEST_CASE("compareSchemas: titled alternatives match by title, not by position", "[forms][schema-compare]") {
    auto const make = [](bool reversed, std::string_view secondType) {
        std::string const first = R"({"type":"string","title":"S"})";
        std::string const second = R"({"type":")" + std::string{secondType} + R"(","title":"I"})";
        return R"({"type":"object","properties":{"a":{"oneOf":[)" +
               (reversed ? second + "," + first : first + "," + second) + R"(]}},"required":[]})";
    };
    CHECK(changes(make(false, "integer"), make(true, "integer"), SchemaDirection::Input).empty());
    auto const found = changes(make(false, "integer"), make(true, "number"), SchemaDirection::Input);
    REQUIRE(found.size() == 1);
    CHECK(found.front().kind == SchemaChangeKind::Retyped);
    CHECK(found.front().pointer == "/a/oneOf/I");
}

TEST_CASE("compareSchemas: an unknown keyword is compared with its references followed", "[forms][schema-compare]") {
    auto const make = [](bool viaDefs, std::string_view type) {
        std::string const body = R"({"type":")" + std::string{type} + R"("})";
        return viaDefs
                   ? R"({"type":"object","properties":{"a":{"type":"string","contentSchema":{"$ref":"#/$defs/C"}}},"required":[],"$defs":{"C":)" +
                         body + "}}"
                   : R"({"type":"object","properties":{"a":{"type":"string","contentSchema":)" + body +
                         "}},\"required\":[]}";
    };
    CHECK(changes(make(true, "integer"), make(false, "integer"), SchemaDirection::Input).empty());
    auto const found = changes(make(true, "integer"), make(false, "number"), SchemaDirection::Input);
    REQUIRE(found.size() == 1);
    CHECK(found.front().kind == SchemaChangeKind::Unclassified);
    CHECK(found.front().detail.contains("contentSchema"));
}

TEST_CASE("compareSchemas: a rule added narrows an input and a rule removed widens it", "[forms][schema-compare]") {
    std::string const rule = R"({"kind":"requiredWhen","field":"a"})";
    std::string const other = R"({"kind":"mutuallyExclusive","fields":["a","b"]})";
    auto const make = [](std::string_view rules) {
        return R"({"type":"object","properties":{"a":{"type":"string"}},"required":[],"x-rules":[)" +
               std::string{rules} + "]}";
    };
    auto const none = make("");
    auto const one = make(rule);
    auto const added = changes(none, one, SchemaDirection::Input);
    REQUIRE(added.size() == 1);
    CHECK(added.front().kind == SchemaChangeKind::Narrowed);
    CHECK(added.front().breaking);
    auto const removed = changes(one, none, SchemaDirection::Input);
    REQUIRE(removed.size() == 1);
    CHECK(removed.front().kind == SchemaChangeKind::Widened);
    CHECK_FALSE(removed.front().breaking);
    // A changed rule is the old one removed and the new one added.
    auto const swapped = changes(one, make(other), SchemaDirection::Input);
    REQUIRE(swapped.size() == 2);
    CHECK(swapped.at(0).kind == SchemaChangeKind::Widened);
    CHECK(swapped.at(1).kind == SchemaChangeKind::Narrowed);
    // The same rule is no change, and an output schema ignores rules.
    CHECK(changes(one, make(rule), SchemaDirection::Input).empty());
    CHECK(changes(none, one, SchemaDirection::Output).empty());
    CHECK(changes(one, make(other), SchemaDirection::Output).empty());
}

TEST_CASE("compareSchemas: a member that became derived narrows an input", "[forms][schema-compare]") {
    auto const plain = object(prop("a", R"({"type":"string"})"));
    auto const derived = object(prop("a", R"({"type":"string","x-derived":true,"x-readonly":true})"));
    auto const became = changes(plain, derived, SchemaDirection::Input);
    REQUIRE(became.size() == 1);
    CHECK(became.front().kind == SchemaChangeKind::Narrowed);
    CHECK(became.front().breaking);
    CHECK(became.front().pointer == "/a");
    auto const stopped = changes(derived, plain, SchemaDirection::Input);
    REQUIRE(stopped.size() == 1);
    CHECK(stopped.front().kind == SchemaChangeKind::Widened);
    CHECK_FALSE(stopped.front().breaking);
    CHECK(changes(plain, derived, SchemaDirection::Output).empty());
    CHECK(changes(derived, plain, SchemaDirection::Output).empty());
}

TEST_CASE("compareSchemas: display-only declared bounds report nothing", "[forms][schema-compare]") {
    CHECK(changes(object(prop("a", R"({"type":"number","x-min":0,"x-max":10})")),
                  object(prop("a", R"({"type":"number","x-min":5,"x-max":6})")), SchemaDirection::Input)
              .empty());
}

TEST_CASE("compareSchemas: a recursive type terminates", "[forms][schema-compare]") {
    auto const& tree = morph::forms::schemaJson<SCTree>();
    CHECK(changes(tree, tree, SchemaDirection::Input).empty());

    auto const make = [](std::string const& type) {
        return R"({"type":"object","properties":{"value":{"type":")" + type +
               R"("},"children":{"$ref":"#/$defs/N"}},"required":[],"$defs":{"N":{"type":"array","items":{"type":"object","properties":{"value":{"type":")" +
               type + R"("},"children":{"$ref":"#/$defs/N"}},"required":[]}}}})";
    };
    auto const found = changes(make("integer"), make("string"), SchemaDirection::Output);
    CHECK_FALSE(found.empty());
    CHECK(found.size() <= 3);
}

TEST_CASE("compareSchemas: types of real actions classify as evolution", "[forms][schema-compare]") {
    auto const found =
        changes(morph::forms::schemaJson<SCOnce>(), morph::forms::schemaJson<SCOnceAgain>(), SchemaDirection::Input);
    REQUIRE(found.size() == 1);
    CHECK(found.front().kind == SchemaChangeKind::NowRequired);
    CHECK(found.front().pointer == "/extra");
    CHECK(found.front().breaking);
    auto const output =
        changes(morph::forms::schemaJson<SCOnce>(), morph::forms::schemaJson<SCOnceAgain>(), SchemaDirection::Output);
    REQUIRE(output.size() == 1);
    CHECK_FALSE(output.front().breaking);
}

TEST_CASE("compareSchemas: input that is not an object schema is an error", "[forms][schema-compare]") {
    auto const good = object(prop("a", R"({"type":"string"})"));
    for (std::string_view const bad : {"not json", "[1]", R"("x")", "{}", "42", R"({"type":"string"})"}) {
        CAPTURE(bad);
        auto const before = compareSchemas(bad, good, SchemaDirection::Input);
        REQUIRE_FALSE(before.has_value());
        CHECK(before.error().contains("old"));
        auto const after = compareSchemas(good, bad, SchemaDirection::Input);
        REQUIRE_FALSE(after.has_value());
        CHECK(after.error().contains("new"));
    }
}

TEST_CASE("compareSchemas: every keyword schemaJson writes is classified", "[forms][schema-compare]") {
    std::set<std::string> keywords;
    // Reads the keywords of schema nodes: it descends where a keyword holds schemas (`properties` and `$defs` hold
    // them by name), and not into the data of `x-*` keywords or `ExtUnits`.
    // NOLINTNEXTLINE(misc-no-recursion): a schema is a tree.
    auto const collect = [&](auto&& self, glz::generic_u64 const& node) -> void {
        if (auto const* const members = node.get_if<glz::generic_u64::object_t>()) {
            for (auto const& entry : *members) {
                keywords.insert(entry.first);
                if (entry.first == "properties" || entry.first == "$defs") {
                    if (auto const* const named = entry.second.get_if<glz::generic_u64::object_t>()) {
                        for (auto const& child : *named) {
                            self(self, child.second);
                        }
                    }
                } else if (entry.first == "items") {
                    self(self, entry.second);
                } else if (entry.first == "anyOf" || entry.first == "oneOf") {
                    if (auto const* const list = entry.second.get_if<glz::generic_u64::array_t>()) {
                        for (auto const& alternative : *list) {
                            self(self, alternative);
                        }
                    }
                }
            }
        }
    };
    glz::generic_u64 dom{};
    REQUIRE_FALSE(glz::read_json(dom, morph::forms::schemaJson<SCRich>()));
    collect(collect, dom);
    REQUIRE(keywords.contains("x-order"));
    REQUIRE(keywords.contains("x-exactMinimum"));
    REQUIRE(keywords.contains("x-unitAlternatives"));
    REQUIRE(keywords.contains("x-layout"));
    REQUIRE(keywords.contains("x-rules"));
    REQUIRE(keywords.contains("x-submitMode"));
    REQUIRE(keywords.contains("oneOf"));
    for (std::string const& keyword : keywords) {
        CAPTURE(keyword);
        CHECK(morph::forms::isClassifiedSchemaKeyword(keyword));
    }
    CHECK_FALSE(morph::forms::isClassifiedSchemaKeyword("pattern"));
    CHECK(morph::forms::isClassifiedSchemaKeyword("x-i18nKey"));
    CHECK(morph::forms::isClassifiedSchemaKeyword("x-i18nAnything"));
}

namespace {

// Sets every `keyword` member of the schema, at any depth, to another value; true when there was one.
// NOLINTNEXTLINE(misc-no-recursion): a schema is a tree.
bool alter(glz::generic_u64& node, std::string_view keyword) {
    bool found = false;
    if (auto* const members = node.get_if<glz::generic_u64::object_t>()) {
        for (auto& entry : *members) {
            if (entry.first == keyword) {
                entry.second = std::string{"changed"};
                found = true;
            } else {
                found = alter(entry.second, keyword) || found;
            }
        }
    } else if (auto* const list = node.get_if<glz::generic_u64::array_t>()) {
        for (auto& entry : *list) {
            found = alter(entry, keyword) || found;
        }
    }
    return found;
}

}  // namespace

TEST_CASE("compareSchemas: changing any presentation keyword of a real schema reports nothing",
          "[forms][schema-compare]") {
    auto const& schema = morph::forms::schemaJson<SCRich>();
    for (std::string_view const keyword : {
             "title",         "description", "x-order",   "x-placeholder", "x-widget",          "x-hidden",
             "x-readonly",    "x-i18nKey",   "x-since",   "x-blankAs",     "x-displayDecimals", "x-layout",
             "x-group",       "x-section",   "x-colspan", "x-submitMode",  "x-optionsAction",   "x-optionValue",
             "x-optionLabel",
         }) {
        CAPTURE(keyword);
        glz::generic_u64 dom{};
        REQUIRE_FALSE(glz::read_json(dom, schema));
        // The schema must carry the keyword, or the comparison below proves nothing.
        REQUIRE(alter(dom, keyword));
        auto const altered = glz::write_json(dom);
        REQUIRE(altered.has_value());
        CHECK(changes(schema, *altered, SchemaDirection::Input).empty());
        CHECK(changes(schema, *altered, SchemaDirection::Output).empty());
    }
}

TEST_CASE("compareSchemas: changing a shape keyword of a real schema is reported", "[forms][schema-compare]") {
    auto const& schema = morph::forms::schemaJson<SCRich>();
    for (std::string_view const keyword :
         {"type", "minimum", "maximum", "multipleOf", "x-decimalPlaces", "required"}) {
        CAPTURE(keyword);
        glz::generic_u64 dom{};
        REQUIRE_FALSE(glz::read_json(dom, schema));
        REQUIRE(alter(dom, keyword));
        auto const altered = glz::write_json(dom);
        REQUIRE(altered.has_value());
        auto const found = compareSchemas(schema, *altered, SchemaDirection::Output);
        REQUIRE(found.has_value());
        CHECK_FALSE(found->empty());
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Branch-level behaviour of each comparison step.
// ---------------------------------------------------------------------------------------------------------------

namespace {

using Kind = SchemaChangeKind;
using Direction = SchemaDirection;

// A constructor rather than an aggregate, so the long expectation lists stay one change to a line.
struct Expected {
    Expected(Kind k, std::string p, std::string d, bool b)
        : kind{k}, pointer{std::move(p)}, detail{std::move(d)}, breaking{b} {}
    Kind kind;
    std::string pointer;
    std::string detail;
    bool breaking;
};

// Compares the whole list of reported changes, in order: kind, pointer, detail and whether it breaks.
void expectChanges(std::string const& before, std::string const& after, Direction direction,
                   std::vector<Expected> const& expected) {
    auto const found = changes(before, after, direction);
    for (SchemaChange const& change : found) {
        UNSCOPED_INFO(change.pointer << ": " << change.detail);
    }
    CAPTURE(before, after);
    REQUIRE(found.size() == expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        CAPTURE(index, found.at(index).detail);
        CHECK(found.at(index).kind == expected.at(index).kind);
        CHECK(found.at(index).pointer == expected.at(index).pointer);
        CHECK(found.at(index).detail == expected.at(index).detail);
        CHECK(found.at(index).breaking == expected.at(index).breaking);
    }
}

void expectNone(std::string const& before, std::string const& after, Direction direction = Direction::Input) {
    CHECK(changes(before, after, direction).empty());
}

// An object schema holding the single property `a`.
std::string leaf(std::string const& schema) { return object(prop("a", schema)); }

// An object schema holding the single property `a`, with a `$defs` section.
std::string leafWithDefs(std::string const& schema, std::string const& defs) {
    return R"({"type":"object","properties":{"a":)" + schema + R"(},"required":[],"$defs":{)" + defs + "}}";
}

}  // namespace

TEST_CASE("compareSchemas: unknown keywords are compared structurally", "[forms][schema-compare]") {
    struct Pair {
        std::string_view before;
        std::string_view after;
        bool differs;
    };
    for (Pair const& pair : {
             Pair{.before = R"({"a":1})", .after = R"({"a":1,"b":2})", .differs = true},
             Pair{.before = R"({"a":1})", .after = R"({"b":1})", .differs = true},
             Pair{.before = R"({"a":{"b":1}})", .after = R"({"a":{"b":2}})", .differs = true},
             Pair{.before = R"({"a":1,"b":2})", .after = R"({"b":2,"a":1})", .differs = false},
             Pair{.before = "[1,2]", .after = "[1,2]", .differs = false},
             Pair{.before = "[1,2]", .after = "[1,3]", .differs = true},
             Pair{.before = "[1]", .after = "[1,2]", .differs = true},
             Pair{.before = "[1]", .after = R"({"a":1})", .differs = true},
             Pair{.before = R"({"a":1})", .after = "[1]", .differs = true},
             Pair{.before = "[]", .after = "{}", .differs = true},
             Pair{.before = "1", .after = "[1]", .differs = true},
             Pair{.before = R"({"a":1})", .after = "1", .differs = true},
             Pair{.before = R"("x")", .after = R"("x")", .differs = false},
             Pair{.before = R"("x")", .after = R"("y")", .differs = true},
         }) {
        CAPTURE(pair.before, pair.after);
        auto const before = leaf(R"({"type":"string","foo":)" + std::string{pair.before} + "}");
        auto const after = leaf(R"({"type":"string","foo":)" + std::string{pair.after} + "}");
        if (pair.differs) {
            expectChanges(before, after, Direction::Input,
                          {{Kind::Unclassified, "/a", R"(keyword "foo" changed)", true}});
        } else {
            expectNone(before, after);
        }
    }
}

TEST_CASE("compareSchemas: an unknown keyword added or removed says which", "[forms][schema-compare]") {
    auto const with = leaf(R"({"type":"string","foo":1})");
    auto const without = leaf(R"({"type":"string"})");
    expectChanges(without, with, Direction::Output, {{Kind::Unclassified, "/a", R"(keyword "foo" added)", true}});
    expectChanges(with, without, Direction::Output, {{Kind::Unclassified, "/a", R"(keyword "foo" removed)", true}});
}

TEST_CASE("compareSchemas: a keyword with its references expanded is compared by what it says",
          "[forms][schema-compare]") {
    // The same array written through a definition and inline is one value, whatever the definition is called.
    auto const viaRef = leafWithDefs(R"({"type":"string","foo":[{"$ref":"#/$defs/N"}]})", R"("N":{"type":"integer"})");
    auto const inlined = leaf(R"({"type":"string","foo":[{"type":"integer"}]})");
    expectNone(viaRef, inlined);
    expectNone(inlined, viaRef);
    auto const other = leafWithDefs(R"({"type":"string","foo":[{"$ref":"#/$defs/N"}]})", R"("N":{"type":"number"})");
    expectChanges(viaRef, other, Direction::Input, {{Kind::Unclassified, "/a", R"(keyword "foo" changed)", true}});
    // A reference to a definition that is missing stays as written.
    auto const dangling = leaf(R"({"type":"string","foo":{"$ref":"#/$defs/Missing"}})");
    auto const danglingOther = leaf(R"({"type":"string","foo":{"$ref":"#/$defs/Gone"}})");
    expectNone(dangling, dangling);
    expectChanges(dangling, danglingOther, Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "foo" changed)", true}});
}

TEST_CASE("compareSchemas: a recursive definition inside an unknown keyword is compared by shape",
          "[forms][schema-compare]") {
    auto const make = [](std::string_view leafType) {
        return leafWithDefs(R"({"type":"string","foo":{"$ref":"#/$defs/T"}})",
                            R"("T":{"x":{"$ref":"#/$defs/T"},"y":")" + std::string{leafType} + R"("})");
    };
    expectNone(make("p"), make("p"));
    expectChanges(make("p"), make("q"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "foo" changed)", true}});
}

TEST_CASE("compareSchemas: an unresolvable or non-local reference is compared as written", "[forms][schema-compare]") {
    for (std::string_view const ref : {"#/$defs/Missing", "http://example.test/s", "#/definitions/N"}) {
        CAPTURE(ref);
        auto const make = [](std::string_view text) { return leaf(R"({"$ref":")" + std::string{text} + R"("})"); };
        expectNone(make(ref), make(ref));
        expectChanges(make(ref), make("#/$defs/Other"), Direction::Input,
                      {{Kind::Unclassified, "/a", R"(keyword "$ref" changed)", true}});
    }
    // A `$ref` that is not text is left alone.
    expectNone(leaf(R"({"$ref":5})"), leaf(R"({"$ref":5})"));
}

TEST_CASE("compareSchemas: a chain of references is followed, to a bounded depth", "[forms][schema-compare]") {
    // Each definition refers to the next: a chain of three ends at an integer.
    auto const chain = [](std::string_view type) {
        return leafWithDefs(
            R"({"$ref":"#/$defs/A"})",
            R"("A":{"$ref":"#/$defs/B"},"B":{"$ref":"#/$defs/C"},"C":{"type":")" + std::string{type} + R"("})");
    };
    expectNone(chain("integer"), chain("integer"));
    expectChanges(chain("integer"), chain("string"), Direction::Input,
                  {{Kind::Retyped, "/a", "type integer -> string", true}});
    // A chain longer than the unwrap bound is cut off rather than followed to its end.
    auto const longChain = [](std::string_view type) {
        std::string defs;
        for (int index = 0; index < 70; ++index) {
            defs += R"("D)" + std::to_string(index) + R"(":{"$ref":"#/$defs/D)" + std::to_string(index + 1) + R"("},)";
        }
        defs += R"("D70":{"type":")" + std::string{type} + R"("})";
        return leafWithDefs(R"({"$ref":"#/$defs/D0"})", defs);
    };
    CHECK(changes(longChain("integer"), longChain("integer"), Direction::Input).empty());
    auto const unwrapped = leafWithDefs(R"({"type":"string","foo":{"$ref":"#/$defs/D0"}})", [] {
        std::string defs;
        for (int index = 0; index < 70; ++index) {
            defs += R"("D)" + std::to_string(index) + R"(":{"$ref":"#/$defs/D)" + std::to_string(index + 1) + R"("},)";
        }
        return defs + R"("D70":{"type":"integer"})";
    }());
    expectNone(unwrapped, unwrapped);
}

TEST_CASE("compareSchemas: a reference's siblings are laid over its target", "[forms][schema-compare]") {
    auto const make = [](std::string_view maximum) {
        return leafWithDefs(R"({"$ref":"#/$defs/N","maximum":)" + std::string{maximum} + "}",
                            R"("N":{"type":"integer","maximum":100,"title":"n"})");
    };
    expectChanges(make("10"), make("20"), Direction::Output, {{Kind::Widened, "/a", "maximum 10 -> 20", true}});
}

TEST_CASE("compareSchemas: a null alternative may come first, and only a bare null schema counts",
          "[forms][schema-compare]") {
    auto const plain = leaf(R"({"type":"string"})");
    expectChanges(leaf(R"({"anyOf":[{"type":"null"},{"type":"string"}]})"), plain, Direction::Input,
                  {{Kind::Narrowed, "/a", "no longer accepts null", true}});
    expectChanges(plain, leaf(R"({"anyOf":[{"type":"null"},{"type":"string"}]})"), Direction::Input,
                  {{Kind::Widened, "/a", "now accepts null", false}});
    // Both sides nullable: nothing changes about null.
    expectNone(leaf(R"({"anyOf":[{"type":"null"},{"type":"string"}]})"),
               leaf(R"({"anyOf":[{"type":"string"},{"type":"null"}]})"));
    // A null schema that says more than its type is an ordinary alternative, matched by position.
    auto const titledNull = [](std::string_view second) {
        return leaf(R"({"anyOf":[{"type":"null","title":"n"},{"type":")" + std::string{second} + R"("}]})");
    };
    expectNone(titledNull("string"), titledNull("string"));
    expectChanges(titledNull("string"), titledNull("integer"), Direction::Input,
                  {{Kind::Retyped, "/a/anyOf/1", "type string -> integer", true}});
    // A type of a kind that is not text is not a null schema either.
    auto const oddNull = [](std::string_view second) {
        return leaf(R"({"anyOf":[{"type":5},{"type":")" + std::string{second} + R"("}]})");
    };
    expectChanges(oddNull("string"), oddNull("integer"), Direction::Input,
                  {{Kind::Retyped, "/a/anyOf/1", "type string -> integer", true}});
    // Two alternatives that are neither null, and three that include null, are all ordinary unions.
    auto const three = [](std::string_view middle) {
        return leaf(R"({"anyOf":[{"type":"string"},{"type":")" + std::string{middle} + R"("},{"type":"null"}]})");
    };
    expectChanges(three("integer"), three("boolean"), Direction::Input,
                  {{Kind::Retyped, "/a/anyOf/1", "type integer -> boolean", true}});
}

TEST_CASE("compareSchemas: a type list loses its null and keeps the other names", "[forms][schema-compare]") {
    expectChanges(leaf(R"({"type":["string","integer","null"]})"), leaf(R"({"type":["string","integer"]})"),
                  Direction::Input, {{Kind::Narrowed, "/a", "no longer accepts null", true}});
    expectChanges(leaf(R"({"type":["string","integer"]})"), leaf(R"({"type":["integer","string","null"]})"),
                  Direction::Output, {{Kind::Widened, "/a", "now accepts null", true}});
    // A list of one name is the name.
    expectNone(leaf(R"({"type":["string"]})"), leaf(R"({"type":"string"})"));
    expectNone(leaf(R"({"type":["null"]})"), leaf(R"({"type":["null"]})"));
    expectChanges(leaf(R"({"type":["null"]})"), leaf(R"({"type":["string","null"]})"), Direction::Input,
                  {{Kind::Retyped, "/a", "type none -> string", true}});
    // A name that is not text is skipped when the types are named.
    expectNone(leaf(R"({"type":["string",5]})"), leaf(R"({"type":"string"})"));
}

TEST_CASE("compareSchemas: a retyped schema names both sides' types", "[forms][schema-compare]") {
    expectChanges(leaf(R"({"type":"string"})"), leaf("{}"), Direction::Input,
                  {{Kind::Retyped, "/a", "type string -> none", true}});
    expectChanges(leaf("{}"), leaf(R"({"type":"string"})"), Direction::Input,
                  {{Kind::Retyped, "/a", "type none -> string", true}});
    expectChanges(leaf(R"({"type":["string","integer"]})"), leaf(R"({"type":"string"})"), Direction::Input,
                  {{Kind::Retyped, "/a", "type integer|string -> string", true}});
    expectChanges(leaf(R"({"type":5})"), leaf(R"({"type":"string"})"), Direction::Input,
                  {{Kind::Retyped, "/a", "type none -> string", true}});
    // A change of type ends the comparison of that node: nothing else is reported under it.
    expectChanges(leaf(R"({"type":"string","maxLength":3})"), leaf(R"({"type":"integer","maximum":3})"),
                  Direction::Input, {{Kind::Retyped, "/a", "type string -> integer", true}});
}

TEST_CASE("compareSchemas: schemas that are not objects are compared as written", "[forms][schema-compare]") {
    auto const items = [](std::string_view schema) {
        return leaf(R"({"type":"array","items":)" + std::string{schema} + "}");
    };
    expectNone(items("true"), items("true"));
    expectChanges(items("true"), items("false"), Direction::Input,
                  {{Kind::Unclassified, "/a/items", "schema changed: true -> false", true}});
    expectChanges(items(R"({"type":"string"})"), items("true"), Direction::Output,
                  {{Kind::Unclassified, "/a/items", R"(schema changed: {"type":"string"} -> true)", true}});
    expectChanges(items("true"), items(R"({"type":"string"})"), Direction::Output,
                  {{Kind::Unclassified, "/a/items", R"(schema changed: true -> {"type":"string"})", true}});
}

TEST_CASE("compareSchemas: items added or removed retype the node", "[forms][schema-compare]") {
    auto const with = leaf(R"({"type":"array","items":{"type":"string"}})");
    auto const without = leaf(R"({"type":"array"})");
    expectChanges(with, without, Direction::Input, {{Kind::Retyped, "/a", "items removed", true}});
    expectChanges(without, with, Direction::Input, {{Kind::Retyped, "/a", "items added", true}});
    expectNone(without, without);
}

TEST_CASE("compareSchemas: properties may appear on a node that had none", "[forms][schema-compare]") {
    auto const bare = leaf(R"({"type":"object"})");
    auto const filled = leaf(R"({"type":"object","properties":{"x":{"type":"string"}}})");
    expectChanges(bare, filled, Direction::Input, {{Kind::Added, "/a/x", "property added", false}});
    expectChanges(filled, bare, Direction::Input, {{Kind::Removed, "/a/x", "property removed", false}});
    expectChanges(filled, bare, Direction::Output, {{Kind::Removed, "/a/x", "property removed", true}});
    expectNone(bare, bare);
    // A `properties` that is not an object holds no properties.
    expectNone(leaf(R"({"type":"object","properties":5})"), bare);
}

TEST_CASE("compareSchemas: the required list is read for its names only", "[forms][schema-compare]") {
    auto const make = [](std::string_view required) {
        return leaf(R"({"type":"object","properties":{"x":{"type":"string"}},"required":)" + std::string{required} +
                    "}");
    };
    expectNone(make("5"), make("[]"));
    expectChanges(make("[]"), make(R"([5,"x"])"), Direction::Input,
                  {{Kind::NowRequired, "/a/x", "property is now required", true}});
    expectChanges(make(R"(["x"])"), make("[]"), Direction::Output,
                  {{Kind::NowOptional, "/a/x", "property is now optional", true}});
    expectNone(make(R"(["x"])"), make(R"(["x"])"));
    // A required property added is reported as such, an optional one as additive.
    auto const none = leaf(R"({"type":"object"})");
    auto const added = leaf(R"({"type":"object","properties":{"x":{"type":"string"}},"required":["x"]})");
    expectChanges(none, added, Direction::Input, {{Kind::NowRequired, "/a/x", "required property added", true}});
    expectChanges(none, added, Direction::Output, {{Kind::NowRequired, "/a/x", "required property added", false}});
}

TEST_CASE("compareSchemas: a closed set is found in oneOf, enum or const", "[forms][schema-compare]") {
    auto const sets = [](std::string_view before, std::string_view after, std::vector<Expected> const& expected) {
        expectChanges(leaf(R"({"type":"string",)" + std::string{before} + "}"),
                      leaf(R"({"type":"string",)" + std::string{after} + "}"), Direction::Input, expected);
    };
    sets(R"("enum":["a","b"])", R"("enum":["a","c"])",
         {{Kind::Narrowed, "/a", R"(enum value "b" removed)", true},
          {Kind::Widened, "/a", R"(enum value "c" added)", false}});
    sets(R"("const":"a")", R"("const":"b")",
         {{Kind::Narrowed, "/a", R"(enum value "a" removed)", true},
          {Kind::Widened, "/a", R"(enum value "b" added)", false}});
    sets(R"("enum":["a"])", R"("enum":["a"])", {});
    sets(R"("oneOf":[{"const":"a"},{"const":"b"}])", R"("enum":["a","b"])", {});
    sets(R"("oneOf":[{"const":"a"}])", R"("oneOf":[{"const":"a"},{"const":"z"}])",
         {{Kind::Widened, "/a", R"(enum value "z" added)", false}});
    // An `enum` that is not a list falls through to the `const` beside it.
    sets(R"("enum":5,"const":1)", R"("enum":5,"const":2)",
         {{Kind::Narrowed, "/a", "enum value 1 removed", true}, {Kind::Widened, "/a", "enum value 2 added", false}});
    // Without a closed set an `enum` that is not a list is an unknown keyword.
    sets(R"("enum":5)", R"("enum":6)", {{Kind::Unclassified, "/a", R"(keyword "enum" changed)", true}});
    // A set that appears or disappears.
    sets(R"("minLength":1)", R"("enum":["a"],"minLength":1)",
         {{Kind::Narrowed, "/a", "now a closed set of values", true}});
    sets(R"("enum":["a"],"minLength":1)", R"("minLength":1)",
         {{Kind::Widened, "/a", "no longer a closed set of values", false}});
    sets(R"("minLength":1)", R"("const":"a","minLength":1)",
         {{Kind::Narrowed, "/a", "now a closed set of values", true}});
}

TEST_CASE("compareSchemas: a oneOf that is not a closed set is compared as a union", "[forms][schema-compare]") {
    auto const make = [](std::string_view second) {
        return leaf(R"({"oneOf":[{"type":"string"},{"type":")" + std::string{second} + R"("}]})");
    };
    expectNone(make("integer"), make("integer"));
    expectChanges(make("integer"), make("boolean"), Direction::Input,
                  {{Kind::Retyped, "/a/oneOf/1", "type integer -> boolean", true}});
    // A constant in only some alternatives, an empty list, and a list that is not a list are not closed sets.
    expectNone(leaf(R"({"oneOf":[{"const":1},{"type":"string"}]})"),
               leaf(R"({"oneOf":[{"const":1},{"type":"string"}]})"));
    expectNone(leaf(R"({"oneOf":[]})"), leaf(R"({"oneOf":[]})"));
    expectNone(leaf(R"({"type":"string","oneOf":5})"), leaf(R"({"type":"string"})"));
    // A closed set on one side only is a change of the set, and the alternatives are not compared as a union.
    expectChanges(leaf(R"({"oneOf":[{"const":"a"}]})"), leaf(R"({"oneOf":[{"type":"string"},{"type":"integer"}]})"),
                  Direction::Input, {{Kind::Widened, "/a", "no longer a closed set of values", false}});
    expectChanges(leaf(R"({"oneOf":[{"type":"string"},{"type":"integer"}]})"), leaf(R"({"oneOf":[{"const":"a"}]})"),
                  Direction::Input, {{Kind::Narrowed, "/a", "now a closed set of values", true}});
}

TEST_CASE("compareSchemas: union alternatives are matched by title or by position", "[forms][schema-compare]") {
    auto const alternative = [](std::string_view title, std::string_view type) {
        return R"({"title":")" + std::string{title} + R"(","type":")" + std::string{type} + R"("})";
    };
    auto const anyOf = [](std::string const& first, std::string const& second) {
        return leaf(R"({"anyOf":[)" + first + "," + second + "]}");
    };
    // Titled: order does not matter.
    expectNone(anyOf(alternative("A", "string"), alternative("B", "integer")),
               anyOf(alternative("B", "integer"), alternative("A", "string")));
    // A titled alternative that changed is reported under its title.
    expectChanges(anyOf(alternative("A", "string"), alternative("B", "integer")),
                  anyOf(alternative("B", "boolean"), alternative("A", "string")), Direction::Input,
                  {{Kind::Retyped, "/a/anyOf/B", "type integer -> boolean", true}});
    // One gone, one new.
    expectChanges(anyOf(alternative("A", "string"), alternative("B", "integer")),
                  anyOf(alternative("B", "integer"), alternative("C", "string")), Direction::Input,
                  {{Kind::Narrowed, "/a", R"(anyOf alternative "A" removed)", true},
                   {Kind::Widened, "/a", R"(anyOf alternative "C" added)", false}});
    // Only some titled: by position.
    expectChanges(anyOf(alternative("A", "string"), R"({"type":"integer"})"),
                  anyOf(alternative("A", "string"), R"({"type":"boolean"})"), Direction::Input,
                  {{Kind::Retyped, "/a/anyOf/1", "type integer -> boolean", true}});
}

TEST_CASE("compareSchemas: a union that gains or loses alternatives by position", "[forms][schema-compare]") {
    auto const make = [](std::string_view alternatives) {
        return leaf(R"({"anyOf":[)" + std::string{alternatives} + "]}");
    };
    auto const two = make(R"({"type":"string"},{"type":"integer"})");
    auto const three = make(R"({"type":"string"},{"type":"integer"},{"type":"boolean"})");
    expectChanges(three, two, Direction::Input, {{Kind::Narrowed, "/a", R"(anyOf alternative "2" removed)", true}});
    expectChanges(two, three, Direction::Input, {{Kind::Widened, "/a", R"(anyOf alternative "2" added)", false}});
    expectChanges(three, two, Direction::Output, {{Kind::Narrowed, "/a", R"(anyOf alternative "2" removed)", false}});
}

TEST_CASE("compareSchemas: a union that appears or disappears retypes the node", "[forms][schema-compare]") {
    auto const anyOf = leaf(R"({"anyOf":[{"type":"string"},{"type":"integer"}]})");
    expectChanges(anyOf, leaf("{}"), Direction::Input, {{Kind::Retyped, "/a", "anyOf removed", true}});
    expectChanges(leaf("{}"), anyOf, Direction::Input, {{Kind::Retyped, "/a", "anyOf added", true}});
    // An `anyOf` that is not a list is no union.
    expectChanges(leaf(R"({"anyOf":5})"), anyOf, Direction::Input, {{Kind::Retyped, "/a", "anyOf added", true}});
    expectNone(leaf(R"({"anyOf":5})"), leaf("{}"));
}

TEST_CASE("compareSchemas: a union alternative is titled through its reference", "[forms][schema-compare]") {
    auto const make = [](std::string_view type) {
        return leafWithDefs(R"({"anyOf":[{"$ref":"#/$defs/A"},{"title":"B","type":"integer"}]})",
                            R"("A":{"title":"A","type":")" + std::string{type} + R"("})");
    };
    expectNone(make("string"), make("string"));
    expectChanges(make("string"), make("boolean"), Direction::Input,
                  {{Kind::Retyped, "/a/anyOf/A", "type string -> boolean", true}});
}

TEST_CASE("compareSchemas: bounds that are not plain numbers", "[forms][schema-compare]") {
    auto const bound = [](std::string_view value) {
        return leaf(R"({"type":"integer","minimum":)" + std::string{value} + "}");
    };
    expectNone(bound(R"("a")"), bound(R"("a")"));
    expectChanges(bound(R"("a")"), bound(R"("b")"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "minimum" changed)", true}});
    expectChanges(bound("1"), bound(R"("b")"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "minimum" changed)", true}});
    expectChanges(bound(R"("a")"), bound("1"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "minimum" changed)", true}});
}

TEST_CASE("compareSchemas: bounds compare across integers and reals of either sign", "[forms][schema-compare]") {
    auto const bound = [](std::string_view value) {
        return leaf(R"({"type":"number","minimum":)" + std::string{value} + "}");
    };
    expectChanges(bound("1.5"), bound("2.5"), Direction::Input, {{Kind::Narrowed, "/a", "minimum 1.5 -> 2.5", true}});
    expectChanges(bound("1.5"), bound("2"), Direction::Input, {{Kind::Narrowed, "/a", "minimum 1.5 -> 2", true}});
    expectChanges(bound("2"), bound("1.5"), Direction::Input, {{Kind::Widened, "/a", "minimum 2 -> 1.5", false}});
    expectNone(bound("1"), bound("1.0"));
    expectNone(bound("-3"), bound("-3"));
    expectChanges(bound("-5"), bound("3"), Direction::Input, {{Kind::Narrowed, "/a", "minimum -5 -> 3", true}});
    expectChanges(bound("3"), bound("-5"), Direction::Input, {{Kind::Widened, "/a", "minimum 3 -> -5", false}});
    expectChanges(bound("-5"), bound("-3"), Direction::Input, {{Kind::Narrowed, "/a", "minimum -5 -> -3", true}});
    expectChanges(bound("-3"), bound("-5"), Direction::Input, {{Kind::Widened, "/a", "minimum -3 -> -5", false}});
    expectChanges(bound("-9223372036854775808"), bound("0"), Direction::Input,
                  {{Kind::Narrowed, "/a", "minimum -9223372036854775808 -> 0", true}});
    expectChanges(bound("18446744073709551615"), bound("18446744073709551614"), Direction::Input,
                  {{Kind::Widened, "/a", "minimum 18446744073709551615 -> 18446744073709551614", false}});
}

TEST_CASE("compareSchemas: exclusive bounds narrow as inclusive ones do", "[forms][schema-compare]") {
    auto const make = [](std::string_view keyword, std::string_view value) {
        return leaf(R"({"type":"integer",")" + std::string{keyword} + R"(":)" + std::string{value} + "}");
    };
    expectChanges(make("exclusiveMinimum", "1"), make("exclusiveMinimum", "2"), Direction::Input,
                  {{Kind::Narrowed, "/a", "exclusiveMinimum 1 -> 2", true}});
    expectChanges(make("exclusiveMaximum", "9"), make("exclusiveMaximum", "5"), Direction::Input,
                  {{Kind::Narrowed, "/a", "exclusiveMaximum 9 -> 5", true}});
    expectChanges(make("exclusiveMaximum", "5"), make("exclusiveMaximum", "9"), Direction::Output,
                  {{Kind::Widened, "/a", "exclusiveMaximum 5 -> 9", true}});
}

TEST_CASE("compareSchemas: an exact companion that cannot be read leaves the bound unclassified",
          "[forms][schema-compare]") {
    auto const make = [](std::string_view minimum, std::string_view exact) {
        return leaf(R"({"type":"integer","minimum":)" + std::string{minimum} + R"(,"x-exactMinimum":)" +
                    std::string{exact} + "}");
    };
    for (std::string_view const bad : {R"("")", R"("abc")", R"("-")", R"("123456789012345678901")",
                                       R"("99999999999999999999")", R"("18446744073709551616")", "5", "true"}) {
        CAPTURE(bad);
        expectChanges(make("1", R"("1")"), make("2", bad), Direction::Input,
                      {{Kind::Unclassified, "/a", R"(keyword "minimum" changed)", true}});
        // An unreadable companion beside an unchanged bound reports nothing.
        expectNone(make("2", bad), make("2", bad));
    }
}

TEST_CASE("compareSchemas: an exact companion is the bound it spells", "[forms][schema-compare]") {
    auto const make = [](std::string_view minimum, std::string_view exact) {
        return leaf(R"({"type":"integer","minimum":)" + std::string{minimum} + R"(,"x-exactMinimum":)" +
                    std::string{exact} + "}");
    };
    expectChanges(make("1", R"("1")"), make("1", R"("18446744073709551615")"), Direction::Input,
                  {{Kind::Narrowed, "/a", "minimum 1 -> 18446744073709551615", true}});
    expectChanges(make("1", R"("-18446744073709551615")"), make("1", R"("18446744073709551615")"), Direction::Input,
                  {{Kind::Narrowed, "/a", "minimum -18446744073709551615 -> 18446744073709551615", true}});
    // "-0" is zero.
    expectNone(make("0", R"("0")"), make("0", R"("-0")"));
    expectChanges(make("-1", R"("-1")"), make("-1", R"("-0")"), Direction::Input,
                  {{Kind::Narrowed, "/a", "minimum -1 -> -0", true}});
    // The exact text on the old side only, and on the new side only.
    auto const plain = leaf(R"({"type":"integer","minimum":9007199254740994})");
    auto const exact = leaf(R"({"type":"integer","minimum":9007199254740992,"x-exactMinimum":"9007199254740993"})");
    expectChanges(exact, plain, Direction::Input,
                  {{Kind::Narrowed, "/a", "minimum 9007199254740993 -> 9007199254740994", true}});
    expectChanges(plain, exact, Direction::Input,
                  {{Kind::Widened, "/a", "minimum 9007199254740994 -> 9007199254740993", false}});
    // A maximum has its own companion.
    auto const maximum = [](std::string_view exactText) {
        return leaf(R"({"type":"integer","maximum":9007199254740992,"x-exactMaximum":")" + std::string{exactText} +
                    R"("})");
    };
    expectChanges(maximum("9007199254740995"), maximum("9007199254740993"), Direction::Input,
                  {{Kind::Narrowed, "/a", "maximum 9007199254740995 -> 9007199254740993", true}});
}

TEST_CASE("compareSchemas: format changes break both ways", "[forms][schema-compare]") {
    auto const make = [](std::string_view format) {
        return leaf(format.empty() ? std::string{R"({"type":"string"})"}
                                   : R"({"type":"string","format":")" + std::string{format} + R"("})");
    };
    expectNone(make("date"), make("date"));
    expectNone(make(""), make(""));
    expectChanges(make(""), make("date"), Direction::Input, {{Kind::Narrowed, "/a", "format none -> \"date\"", true}});
    expectChanges(make(""), make("date"), Direction::Output,
                  {{Kind::Narrowed, "/a", "format none -> \"date\"", true}});
    expectChanges(make("date"), make(""), Direction::Input,
                  {{Kind::Narrowed, "/a", R"(format "date" -> none)", true}});
    expectChanges(make("date"), make("uuid"), Direction::Output,
                  {{Kind::Narrowed, "/a", R"(format "date" -> "uuid")", true}});
}

TEST_CASE("compareSchemas: multipleOf added, removed and changed", "[forms][schema-compare]") {
    auto const make = [](std::string_view multiple) {
        return leaf(multiple.empty() ? std::string{R"({"type":"integer"})"}
                                     : R"({"type":"integer","multipleOf":)" + std::string{multiple} + "}");
    };
    expectNone(make(""), make(""));
    expectNone(make("2"), make("2"));
    expectChanges(make("2"), make(""), Direction::Input, {{Kind::Widened, "/a", "multipleOf 2 removed", false}});
    expectChanges(make(""), make("2"), Direction::Input, {{Kind::Narrowed, "/a", "multipleOf 2 added", true}});
    expectChanges(make("2"), make("3"), Direction::Output,
                  {{Kind::Unclassified, "/a", R"(keyword "multipleOf" changed: 2 -> 3)", true}});
}

TEST_CASE("compareSchemas: decimal places added, removed, equal and not numbers", "[forms][schema-compare]") {
    auto const make = [](std::string_view places) {
        return leaf(places.empty() ? std::string{R"({"type":"object"})"}
                                   : R"({"type":"object","x-decimalPlaces":)" + std::string{places} + "}");
    };
    expectNone(make(""), make(""));
    expectNone(make("2"), make("2"));
    expectChanges(make("2"), make(""), Direction::Input, {{Kind::Widened, "/a", "x-decimalPlaces 2 removed", false}});
    expectChanges(make(""), make("2"), Direction::Input, {{Kind::Narrowed, "/a", "x-decimalPlaces 2 added", true}});
    expectChanges(make("2"), make("3"), Direction::Input, {{Kind::Widened, "/a", "x-decimalPlaces 2 -> 3", false}});
    expectChanges(make("3"), make("2"), Direction::Input, {{Kind::Narrowed, "/a", "x-decimalPlaces 3 -> 2", true}});
    expectNone(make(R"("x")"), make(R"("x")"));
    expectChanges(make(R"("x")"), make(R"("y")"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "x-decimalPlaces" changed)", true}});
    expectChanges(make("2"), make(R"("y")"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "x-decimalPlaces" changed)", true}});
}

TEST_CASE("compareSchemas: a unit appearing, vanishing or staying", "[forms][schema-compare]") {
    auto const make = [](std::string_view units) {
        return leaf(units.empty() ? std::string{R"({"type":"number"})"}
                                  : R"({"type":"number","ExtUnits":)" + std::string{units} + "}");
    };
    auto const kg = make(R"({"unitAscii":"kg"})");
    expectNone(make(""), make(""));
    expectNone(kg, kg);
    expectChanges(make(""), kg, Direction::Input, {{Kind::Retyped, "/a", R"(unit none -> "kg")", true}});
    expectChanges(kg, make(""), Direction::Output, {{Kind::Retyped, "/a", R"(unit "kg" -> none)", true}});
    expectChanges(kg, make(R"({"unitAscii":"g"})"), Direction::Input,
                  {{Kind::Retyped, "/a", R"(unit "kg" -> "g")", true}});
    // An `ExtUnits` with no readable unit names none.
    expectNone(make(R"({"other":1})"), make("5"));
    expectChanges(make(R"({"other":1})"), kg, Direction::Input, {{Kind::Retyped, "/a", R"(unit none -> "kg")", true}});
}

TEST_CASE("compareSchemas: unit alternatives added, removed and converting differently", "[forms][schema-compare]") {
    auto const make = [](std::string_view alternatives) {
        return leaf(R"({"type":"number","x-unitAlternatives":)" + std::string{alternatives} + "}");
    };
    auto const g = make(R"([{"id":"g","num":1,"den":1000}])");
    expectNone(g, g);
    expectChanges(make("[]"), g, Direction::Input, {{Kind::Widened, "/a", R"(unit alternative "g" added)", false}});
    expectChanges(g, make("[]"), Direction::Output, {{Kind::Narrowed, "/a", R"(unit alternative "g" removed)", true}});
    expectChanges(g, make(R"([{"id":"g","num":2,"den":1000}])"), Direction::Input,
                  {{Kind::Retyped, "/a", R"(unit alternative "g" converts differently)", true}});
    expectChanges(g, make(R"([{"id":"g","num":1,"den":500}])"), Direction::Input,
                  {{Kind::Retyped, "/a", R"(unit alternative "g" converts differently)", true}});
    // A side that lacks a factor leaves nothing to compare.
    expectNone(g, make(R"([{"id":"g"}])"));
    expectNone(make(R"([{"id":"g","num":1}])"), make(R"([{"id":"g","den":7}])"));
    // Entries without an id, and a value that is not a list, name no alternative.
    expectNone(make(R"([{"num":1}])"), make("[]"));
    expectNone(make("5"), make("[]"));
}

TEST_CASE("compareSchemas: additionalProperties opening, closing and holding a schema", "[forms][schema-compare]") {
    auto const make = [](std::string_view value) {
        return leaf(value.empty() ? std::string{R"({"type":"object"})"}
                                  : R"({"type":"object","additionalProperties":)" + std::string{value} + "}");
    };
    expectNone(make(""), make(""));
    expectNone(make("true"), make("true"));
    expectNone(make(""), make("true"));
    expectNone(make("true"), make(""));
    expectChanges(make(""), make("false"), Direction::Input,
                  {{Kind::Narrowed, "/a", "additional properties no longer allowed", true}});
    expectChanges(make("false"), make(""), Direction::Input,
                  {{Kind::Widened, "/a", "additional properties now allowed", false}});
    expectChanges(make("false"), make("true"), Direction::Output,
                  {{Kind::Widened, "/a", "additional properties now allowed", true}});
    // A schema in place of a flag cannot be classified; two schemas are walked as `items` are.
    auto const schema = make(R"({"type":"string"})");
    expectNone(schema, schema);
    expectChanges(schema, make(R"({"type":"integer"})"), Direction::Input,
                  {{Kind::Retyped, "/a/additionalProperties", "type string -> integer", true}});
    expectChanges(make(""), schema, Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "additionalProperties" changed)", true}});
    expectChanges(schema, make(""), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "additionalProperties" changed)", true}});
    expectChanges(schema, make("false"), Direction::Input,
                  {{Kind::Unclassified, "/a", R"(keyword "additionalProperties" changed)", true}});
}

TEST_CASE("compareSchemas: derived members and rules narrow or widen an input only", "[forms][schema-compare]") {
    auto const make = [](std::string_view extra) { return leaf(R"({"type":"string")" + std::string{extra} + "}"); };
    auto const derived = make(R"(,"x-derived":true)");
    expectChanges(make(""), derived, Direction::Input,
                  {{Kind::Narrowed, "/a", "member is now derived: the model sets it", true}});
    expectChanges(derived, make(""), Direction::Input, {{Kind::Widened, "/a", "member is no longer derived", false}});
    expectNone(derived, derived);
    expectNone(make(R"(,"x-derived":false)"), make(R"(,"x-derived":"yes")"));
    expectChanges(make(R"(,"x-derived":false)"), derived, Direction::Input,
                  {{Kind::Narrowed, "/a", "member is now derived: the model sets it", true}});
    // A reader of an output is not affected by either.
    expectNone(make(""), derived, Direction::Output);
    expectNone(make(""), make(R"(,"x-rules":[{"k":1}])"), Direction::Output);
    // Rules: one added, one removed, one relaxed, and the same rule written through a definition.
    auto const rules = [](std::string_view list) {
        return leaf(R"({"type":"string","x-rules":)" + std::string{list} + "}");
    };
    expectNone(rules(R"([{"k":1}])"), rules(R"([{"k":1}])"));
    expectNone(rules("5"), rules("[]"));
    expectChanges(rules("[]"), rules(R"([{"k":1}])"), Direction::Input,
                  {{Kind::Narrowed, "/a", R"(rule added or strengthened: {"k":1})", true}});
    expectChanges(rules(R"([{"k":1}])"), rules("[]"), Direction::Input,
                  {{Kind::Widened, "/a", R"(rule removed or relaxed: {"k":1})", false}});
    expectChanges(rules(R"([{"k":1}])"), rules(R"([{"k":2}])"), Direction::Input,
                  {{Kind::Widened, "/a", R"(rule removed or relaxed: {"k":1})", false},
                   {Kind::Narrowed, "/a", R"(rule added or strengthened: {"k":2})", true}});
    auto const viaRef = leafWithDefs(R"({"type":"string","x-rules":[{"$ref":"#/$defs/R"}]})", R"("R":{"k":1})");
    expectNone(viaRef, rules(R"([{"k":1}])"));
    auto const changedRef = leafWithDefs(R"({"type":"string","x-rules":[{"$ref":"#/$defs/R"}]})", R"("R":{"k":2})");
    expectChanges(viaRef, changedRef, Direction::Input,
                  {{Kind::Widened, "/a", R"(rule removed or relaxed: {"k":1})", false},
                   {Kind::Narrowed, "/a", R"(rule added or strengthened: {"k":2})", true}});
}

TEST_CASE("compareSchemas: a reference to a recursive definition stops at the repeat", "[forms][schema-compare]") {
    // Rules that refer to themselves expand to a marker on the second visit.
    auto const make = [](std::string_view value) {
        return leafWithDefs(R"({"type":"string","x-rules":[{"$ref":"#/$defs/R"}]})",
                            R"("R":{"next":{"$ref":"#/$defs/R"},"k":)" + std::string{value} + "}");
    };
    expectNone(make("1"), make("1"));
    CHECK(changes(make("1"), make("2"), Direction::Input).size() == 2);
}

TEST_CASE("compareSchemas: a recursive property is walked once per side", "[forms][schema-compare]") {
    // `T` has a property that is `T` again; the other side unrolls it one level before it reaches the cycle.
    auto const recursive =
        leafWithDefs(R"({"$ref":"#/$defs/T"})",
                     R"("T":{"type":"object","properties":{"next":{"$ref":"#/$defs/T"},"v":{"type":"integer"}}})");
    auto const unrolled = leafWithDefs(
        R"({"$ref":"#/$defs/T"})",
        R"("T":{"type":"object","properties":{"next":{"type":"object","properties":{"next":{"$ref":"#/$defs/T"},"v":{"type":"integer"}}},"v":{"type":"integer"}}})");
    CHECK(changes(recursive, recursive, Direction::Input).empty());
    CHECK(changes(recursive, unrolled, Direction::Input).empty());
    CHECK(changes(unrolled, recursive, Direction::Input).empty());
}

TEST_CASE("compareSchemas: malformed input names which side is at fault", "[forms][schema-compare]") {
    auto const good = object(prop("a", R"({"type":"string"})"));
    auto const oldBroken = compareSchemas("{", good, Direction::Input);
    REQUIRE_FALSE(oldBroken.has_value());
    CHECK(oldBroken.error().starts_with("the old schema is not JSON: "));
    auto const newBroken = compareSchemas(good, "{", Direction::Input);
    REQUIRE_FALSE(newBroken.has_value());
    CHECK(newBroken.error().starts_with("the new schema is not JSON: "));
    for (std::string_view const bad : {"[1]", "5", "{}", R"({"type":"string"})", R"({"type":["array"]})"}) {
        CAPTURE(bad);
        auto const oldResult = compareSchemas(bad, good, Direction::Input);
        REQUIRE_FALSE(oldResult.has_value());
        CHECK(oldResult.error() == "the old schema is not an object schema");
        auto const newResult = compareSchemas(good, bad, Direction::Input);
        REQUIRE_FALSE(newResult.has_value());
        CHECK(newResult.error() == "the new schema is not an object schema");
    }
}

// Mutation: drop the check of the text's open brackets (the schema is compared without what was cut off).
TEST_CASE("compareSchemas: a schema cut short is refused", "[forms][schema-compare]") {
    auto const good = object(prop("a", R"({"type":"string"})"));
    auto const refused = compareSchemas(good.substr(0, good.size() - 1), good, Direction::Input);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == "the old schema is not JSON: the text ends inside an object or array");
}

TEST_CASE("compareSchemas: a root is an object schema by its properties, its type or its reference",
          "[forms][schema-compare]") {
    auto const* const properties = R"({"properties":{"a":{"type":"string"}}})";
    auto const* const typed = R"({"type":"object"})";
    auto const* const referenced = R"({"$ref":"#/$defs/R","$defs":{"R":{"type":"object"}}})";
    for (auto const* const schema : {properties, typed, referenced}) {
        CAPTURE(schema);
        auto const result = compareSchemas(schema, schema, Direction::Input);
        REQUIRE(result.has_value());
        CHECK(result->empty());
    }
    auto const added = compareSchemas(typed, properties, Direction::Input);
    REQUIRE(added.has_value());
    REQUIRE(added->size() == 1);
    // The root loses its type.
    CHECK(added->front().pointer.empty());
    CHECK(added->front().kind == Kind::Retyped);
    CHECK(added->front().detail == "type object -> none");
}

TEST_CASE("compareSchemas: a change is reported under the first path that reached a shared definition",
          "[forms][schema-compare]") {
    auto const make = [](std::string_view type) {
        return R"({"type":"object","properties":{"p":{"$ref":"#/$defs/N"},"q":{"$ref":"#/$defs/N"}},"required":[],"$defs":{"N":{"type":"object","properties":{"v":{"type":")" +
               std::string{type} + R"("}}}}})";
    };
    expectChanges(make("integer"), make("string"), Direction::Input,
                  {{Kind::Retyped, "/p/v", "type integer -> string", true}});
    // Both sides inline: each path reports its own.
    auto const inlined = [](std::string_view type) {
        auto const node = R"({"type":"object","properties":{"v":{"type":")" + std::string{type} + R"("}}})";
        return R"({"type":"object","properties":{"p":)" + node + R"(,"q":)" + node + R"(},"required":[]})";
    };
    CHECK(changes(inlined("integer"), inlined("string"), Direction::Input).size() == 2);
}

TEST_CASE("compareSchemas: the keyword classifier answers for ignored, compared and form keywords",
          "[forms][schema-compare]") {
    for (std::string_view const keyword : {"title", "x-i18nKey", "x-i18n", "x-order", "$defs", "type", "minimum",
                                           "x-derived", "anyOf", "oneOf", "enum", "const", "$ref"}) {
        CAPTURE(keyword);
        CHECK(morph::forms::isClassifiedSchemaKeyword(keyword));
    }
    for (std::string_view const keyword : {"mystery", "x-i1", "x-", "", "Title", "pattern"}) {
        CAPTURE(keyword);
        CHECK_FALSE(morph::forms::isClassifiedSchemaKeyword(keyword));
    }
}

TEST_CASE("compareSchemas: ignored keywords beside the compared ones report nothing", "[forms][schema-compare]") {
    auto const make = [](std::string_view title, std::string_view order) {
        return leaf(R"({"type":"string","title":")" + std::string{title} + R"(","x-i18nKey":")" + std::string{title} +
                    R"(","x-order":)" + std::string{order} + R"(,"default":")" + std::string{title} + R"("})");
    };
    expectNone(make("one", "1"), make("two", "2"), Direction::Input);
    expectNone(make("one", "1"), make("two", "2"), Direction::Output);
}

// Each side of a property is plain or reaches a reference already being followed; every pairing is compared. Where one
// side is recursive and the other is not, the recursive side is read through its definition once more, so a plain type
// becoming (or ceasing to be) a recursive object is a retype in either direction.
TEST_CASE("compareSchemas: a property that becomes or stops being a recursive reference is compared by shape",
          "[forms][schema-compare]") {
    auto const node = [](std::string_view next) {
        return leafWithDefs(R"({"$ref":"#/$defs/Node"})",
                            R"("Node":{"type":"object","properties":{"next":)" + std::string{next} + "}}");
    };
    std::string const plain = node(R"({"type":"string"})");
    std::string const recursive = node(R"({"$ref":"#/$defs/Node"})");
    std::string const flat = node(R"({"type":"object","properties":{"v":{"type":"integer"}}})");
    std::string const unrolled = node(R"({"type":"object","properties":{"next":{"$ref":"#/$defs/Node"}}})");
    std::string const unrolledOther =
        node(R"({"type":"object","properties":{"next":{"$ref":"#/$defs/Node"},"w":{"type":"integer"}}})");
    for (Direction const direction : {Direction::Input, Direction::Output}) {
        CAPTURE(direction == Direction::Input);
        // Plain on both sides: the control.
        expectChanges(plain, flat, direction, {{Kind::Retyped, "/a/next", "type string -> object", true}});
        // Plain on one side, recursive on the other, both ways round.
        expectChanges(plain, recursive, direction, {{Kind::Retyped, "/a/next", "type string -> object", true}});
        expectChanges(recursive, plain, direction, {{Kind::Retyped, "/a/next", "type object -> string", true}});
        // Recursive on both sides, and recursive against the same shape written out one level: no change.
        expectNone(recursive, recursive, direction);
        expectNone(recursive, unrolled, direction);
        expectNone(unrolled, recursive, direction);
        // Recursive against a shape written out one level with a member more: that member is reported.
        auto const added = changes(recursive, unrolledOther, direction);
        REQUIRE(added.size() == 1);
        CHECK(added.front().kind == Kind::Added);
        CHECK(added.front().pointer == "/a/next/w");
        auto const removed = changes(unrolledOther, recursive, direction);
        REQUIRE(removed.size() == 1);
        CHECK(removed.front().kind == Kind::Removed);
        CHECK(removed.front().pointer == "/a/next/w");
    }
}

// Two recursive types that repeat at alternating depths: each side unrolls where the other is plain, and a pair
// already compared ends the walk, so the comparison terminates and finds the same shape.
TEST_CASE("compareSchemas: two sides recursive at alternating depths terminate", "[forms][schema-compare]") {
    std::string const everySecond = leafWithDefs(
        R"({"$ref":"#/$defs/A"})",
        R"("A":{"type":"object","properties":{"n":{"type":"object","properties":{"n":{"$ref":"#/$defs/A"}}}}})");
    std::string const offByOne = leafWithDefs(
        R"({"$ref":"#/$defs/B"})",
        R"("B":{"type":"object","properties":{"n":{"$ref":"#/$defs/C"}}},)"
        R"("C":{"type":"object","properties":{"n":{"type":"object","properties":{"n":{"$ref":"#/$defs/C"}}}}})");
    expectNone(everySecond, offByOne);
    expectNone(offByOne, everySecond);
}

TEST_CASE("compareSchemas: a property's own bound over a definition's exact bound is compared, not the definition's",
          "[forms][schema-compare]") {
    // A 64-bit member: its definition carries the exact range, the property its own bound.
    std::string const defs =
        R"("$defs":{"int64_t":{"type":"integer","minimum":-9223372036854775808,"x-exactMinimum":"-9223372036854775808",)"
        R"("maximum":9223372036854775807,"x-exactMaximum":"9223372036854775807"}})";
    auto const make = [&defs](std::string const& own) {
        return R"({"type":"object","properties":{"a":{"$ref":"#/$defs/int64_t")" + own + R"(}},"required":[],)" +
               defs + "}";
    };
    expectOne(make(R"(,"minimum":0)"), make(R"(,"minimum":10)"), SchemaChangeKind::Narrowed, true, false);
    expectOne(make(R"(,"maximum":10)"), make(R"(,"maximum":20)"), SchemaChangeKind::Widened, false, true);
    expectOne(make(""), make(R"(,"minimum":0)"), SchemaChangeKind::Narrowed, true, false);
    CHECK(changes(make(R"(,"minimum":0)"), make(R"(,"minimum":0)"), SchemaDirection::Input).empty());
}

TEST_CASE("compareSchemas: a map's value schema behind a reference is walked, not compared as text",
          "[forms][schema-compare]") {
    auto const make = [](std::string_view type) {
        return R"({"type":"object","properties":{"a":{"type":"object","additionalProperties":{"$ref":"#/$defs/Row"}}},)"
               R"("required":[],"$defs":{"Row":{"type":"object","properties":{"m":{"type":")" +
               std::string{type} + R"("}},"required":[]}}})";
    };
    auto const input = changes(make("integer"), make("string"), SchemaDirection::Input);
    REQUIRE(input.size() == 1);
    CHECK(input.front().kind == SchemaChangeKind::Retyped);
    CHECK(input.front().pointer == "/a/additionalProperties/m");
    CHECK(input.front().breaking);
    CHECK(changes(make("integer"), make("integer"), SchemaDirection::Input).empty());
}

// Mutation: compare the parent's `type` list of two unions (each change of an alternative is `Retyped`, breaking both
// ways, and nothing inside the union is reported).
TEST_CASE("compareSchemas: a std::variant that gains an alternative of another JSON type is widened",
          "[forms][schema-compare]") {
    auto const two = glz::write_json_schema<std::variant<std::int64_t, std::string>>();
    auto const three = glz::write_json_schema<std::variant<std::int64_t, std::string, bool>>();
    REQUIRE(two.has_value());
    REQUIRE(three.has_value());
    for (auto const direction : {SchemaDirection::Input, SchemaDirection::Output}) {
        bool const output = direction == SchemaDirection::Output;
        auto const gained = changes(object(prop("a", *two)), object(prop("a", *three)), direction);
        REQUIRE(gained.size() == 1);
        CHECK(gained.front().kind == SchemaChangeKind::Widened);
        CHECK(gained.front().breaking == output);
        auto const lost = changes(object(prop("a", *three)), object(prop("a", *two)), direction);
        REQUIRE(lost.size() == 1);
        CHECK(lost.front().kind == SchemaChangeKind::Narrowed);
        CHECK(lost.front().breaking == !output);
    }
}
