// SPDX-License-Identifier: Apache-2.0
//
// `morph::forms::Blankable<T>` -- a member that is absent, cleared or holds a value -- and the `"x-blankAs": "empty"`
// key its schema carries. On the wire an absent member is left out, a cleared one is `null` and a value is the
// value; only a value is engaged, under every rule kind.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <glaze/glaze.hpp>
#include <morph/core/payload_schema.hpp>
#include <morph/forms/blank_as.hpp>
#include <morph/forms/field_errors.hpp>
#include <morph/forms/forms.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// File-scope (not anonymous-namespaced): glaze's reflection needs a type with
// linkage. Same suppression, for the same reason, as
// tests/test_forms_display_unit.cpp.
// NOLINTBEGIN(misc-use-internal-linkage)

struct FBANote {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> city;
};

struct FBARemarkAction {
    morph::forms::Blankable<std::string> remark;
    std::string label;
    std::optional<std::string> untouched;
    double weight = 0.0;
    std::optional<FBANote> addr;
    std::vector<FBANote> rows;

    // `Empty` on a Blankable member is accepted, and changes nothing: the member is marked without it.
    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "remark", .blankAs = morph::forms::BlankAs::Empty},
    };
};

struct FBAPlainOptional {
    std::optional<std::string> remark;
    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "remark"}.withBlankAs(morph::forms::BlankAs::Empty),
    };
};

struct FBAPlainString {
    std::string remark;
    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "remark", .blankAs = morph::forms::BlankAs::Empty},
    };
};

struct FBANoMember {
    morph::forms::Blankable<std::string> remark;
    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "gone", .blankAs = morph::forms::BlankAs::Empty},
    };
};

struct FBAOmitOnPlain {
    std::optional<std::string> remark;
    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "remark", .blankAs = morph::forms::BlankAs::Omit},
    };
};

// A `static const` list, which no constant expression can read: refused when the schema is written instead.
struct FBAConstPlain {
    std::optional<std::string> remark;
    static const std::array<morph::forms::FieldMeta, 1> fieldMetadata;
};
inline const std::array<morph::forms::FieldMeta, 1> FBAConstPlain::fieldMetadata{
    morph::forms::FieldMeta{.field = "remark", .blankAs = morph::forms::BlankAs::Empty}};

struct FBAConstBlankable {
    morph::forms::Blankable<std::string> remark;
    static const std::array<morph::forms::FieldMeta, 1> fieldMetadata;
};
inline const std::array<morph::forms::FieldMeta, 1> FBAConstBlankable::fieldMetadata{
    morph::forms::FieldMeta{.field = "remark", .blankAs = morph::forms::BlankAs::Empty}};

// One per rule kind that asks whether a field is engaged, each over a Blankable `remark` and a plain `code`.
struct FBAExclusive {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules =
        morph::forms::ruleList(morph::forms::mutuallyExclusive(&FBAExclusive::remark, &FBAExclusive::code));
};

struct FBAExactlyOne {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules =
        morph::forms::ruleList(morph::forms::exactlyOneOf(&FBAExactlyOne::remark, &FBAExactlyOne::code));
};

struct FBAAtLeastOne {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules =
        morph::forms::ruleList(morph::forms::atLeastOneOf(&FBAAtLeastOne::remark, &FBAAtLeastOne::code));
};

struct FBARequiredWhenEngaged {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(morph::forms::requiredWhen(
        &FBARequiredWhenEngaged::code, morph::forms::engaged(&FBARequiredWhenEngaged::remark)));
};

struct FBARequiredWhenNotEngaged {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(morph::forms::requiredWhen(
        &FBARequiredWhenNotEngaged::code, morph::forms::notEngaged(&FBARequiredWhenNotEngaged::remark)));
};

struct FBARequiredRemark {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::requiredWhen(&FBARequiredRemark::remark, morph::forms::engaged(&FBARequiredRemark::code)));
};

struct FBAEqualsEmpty {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::requiredWhen(&FBAEqualsEmpty::code, morph::forms::equals(&FBAEqualsEmpty::remark, "")));
};

// NOLINTEND(misc-use-internal-linkage)

namespace {

using morph::forms::Absent;
using morph::forms::Blankable;
using morph::forms::Cleared;

glz::generic_u64 schemaDom(std::string const& schema) {
    glz::generic_u64 dom{};
    REQUIRE_FALSE(schema.empty());
    REQUIRE_FALSE(glz::read_json(dom, schema));
    return dom;
}

[[nodiscard]] std::string written(auto const& value) {
    std::string json{};
    REQUIRE_FALSE(glz::write_json(value, json));
    return json;
}

}  // namespace

TEST_CASE("Blankable: the three states and their accessors", "[forms][blank_as]") {
    Blankable<std::string> const absent{};
    Blankable<std::string> const cleared{Cleared{}};
    Blankable<std::string> const value{"x"};
    CHECK(absent.absent());
    CHECK_FALSE(absent.cleared());
    CHECK_FALSE(absent.hasValue());
    CHECK_FALSE(static_cast<bool>(absent));
    CHECK(cleared.cleared());
    CHECK_FALSE(cleared.hasValue());
    CHECK(static_cast<bool>(cleared));  // present on the wire
    CHECK(value.hasValue());
    CHECK(static_cast<bool>(value));
    CHECK(*value == "x");
    CHECK(value.valueOr("fallback") == "x");
    CHECK(cleared.valueOr("fallback") == "fallback");
    CHECK(Blankable<std::string>{Absent{}} == absent);
    CHECK(absent != cleared);
    CHECK(cleared != Blankable<std::string>{""});  // a value that is the empty string is not cleared
    STATIC_CHECK(morph::forms::isBlankable<Blankable<std::string> const&>);
    STATIC_CHECK_FALSE(morph::forms::isBlankable<std::optional<std::string>>);
    STATIC_CHECK(morph::forms::EmptyCapableField<Blankable<std::string>>);
}

TEST_CASE("Blankable: absent is left out, cleared is null, a value is the value", "[forms][blank_as]") {
    FBANote note{};
    CHECK(written(note) == "{}");
    note.remark = Cleared{};
    CHECK(written(note) == R"({"remark":null})");
    note.remark = std::string{"r"};
    CHECK(written(note) == R"({"remark":"r"})");
    note.remark = std::string{};
    CHECK(written(note) == R"({"remark":""})");
    // Where nothing can be left out, absent is written as null (and reads back as cleared).
    CHECK(written(Blankable<std::string>{}) == "null");
    CHECK(written(std::vector<Blankable<std::string>>{Blankable<std::string>{}, Cleared{}, "v"}) ==
          R"([null,null,"v"])");
}

TEST_CASE("Blankable: null reads as cleared, a value as the value, whitespace and all", "[forms][blank_as]") {
    FBANote note{};
    REQUIRE_FALSE(glz::read_json(note, R"({"remark":null})"));
    CHECK(note.remark.cleared());
    REQUIRE_FALSE(glz::read_json(note, R"({ "remark" :  "kept" })"));
    REQUIRE(note.remark.hasValue());
    CHECK(*note.remark == "kept");
    REQUIRE_FALSE(glz::read_json(note, "{ \"remark\" :\n null }"));
    CHECK(note.remark.cleared());
    REQUIRE_FALSE(glz::read_json(note, R"({"remark":""})"));
    REQUIRE(note.remark.hasValue());
    CHECK((*note.remark).empty());
}

TEST_CASE("Blankable: decoding into a populated object keeps an omitted member and refuses a bad one",
          "[forms][blank_as]") {
    // An omitted member is never read, so it keeps the state it had.
    FBANote note{.remark = "stored", .city = "Graz"};
    REQUIRE_FALSE(glz::read_json(note, R"({"city":"Linz"})"));
    REQUIRE(note.remark.hasValue());
    CHECK(*note.remark == "stored");
    note.remark = Cleared{};
    REQUIRE_FALSE(glz::read_json(note, R"({"city":"Wels"})"));
    CHECK(note.remark.cleared());
    // A present member replaces whatever was there: null over a value, a value over cleared.
    note.remark = std::string{"stored"};
    REQUIRE_FALSE(glz::read_json(note, R"({"remark":null})"));
    CHECK(note.remark.cleared());
    REQUIRE_FALSE(glz::read_json(note, R"({"remark":"again"})"));
    CHECK(*note.remark == "again");
    // A value that does not parse is an error, and the state it would have replaced is left alone.
    CHECK(glz::read_json(note, R"({"remark":5})"));
    REQUIRE(note.remark.hasValue());
    CHECK(*note.remark == "again");
    CHECK(glz::read_json(note, R"({"remark":nul})"));
    CHECK(note.remark.hasValue());
}

TEST_CASE("Blankable: load-then-save returns the input, at the top level, in an object and in a row",
          "[forms][blank_as]") {
    for (
        std::string const input : {
            R"({"label":"L","weight":0,"rows":[]})",
            R"({"remark":null,"label":"L","weight":0,"rows":[]})",
            R"({"remark":"","label":"L","weight":0,"rows":[]})",
            R"({"remark":"r","label":"L","weight":0,"addr":{"remark":null},"rows":[{"remark":null},{},{"remark":"x","city":"c"}]})",
            R"({"label":"L","weight":0,"addr":{"remark":null,"city":"c"},"rows":[{"remark":null}]})",
        }) {
        CAPTURE(input);
        FBARemarkAction loaded{};
        REQUIRE_FALSE(glz::read_json(loaded, input));
        CHECK(written(loaded) == input);
    }
    // The object holding only a cleared member is sent, and it decodes to that member cleared.
    FBARemarkAction loaded{};
    REQUIRE_FALSE(glz::read_json(loaded, R"({"label":"L","addr":{"remark":null},"rows":[{"remark":null}]})"));
    REQUIRE(loaded.addr.has_value());
    CHECK(loaded.addr->remark.cleared());
    REQUIRE(loaded.rows.size() == 1);
    CHECK(loaded.rows.front().remark.cleared());
    CHECK(loaded.remark.absent());
}

TEST_CASE("Blankable: the schema marks the member x-blankAs, nullable and never required", "[forms][blank_as]") {
    auto const dom = schemaDom(morph::forms::schemaJson<FBARemarkAction>());
    auto const& remark = dom["properties"]["remark"];
    REQUIRE(remark.contains("x-blankAs"));
    CHECK(remark["x-blankAs"].get<std::string>() == "empty");
    REQUIRE(remark.contains("type"));
    CHECK(glz::write_json(remark["type"]).value_or("") == R"(["string","null"])");
    CHECK_FALSE(dom["properties"]["untouched"].contains("x-blankAs"));
    CHECK_FALSE(dom["properties"]["label"].contains("x-blankAs"));
    CHECK_FALSE(dom["properties"]["weight"].contains("x-blankAs"));
    auto const required = glz::write_json(dom["required"]).value_or("");
    CHECK_FALSE(required.contains(R"("remark")"));
    CHECK(required.contains(R"("label")"));
    // The nested type's own Blankable member is marked as well: once at the top level, once in the shared definition.
    auto const& schema = morph::forms::schemaJson<FBARemarkAction>();
    std::size_t marks = 0;
    for (auto at = schema.find(R"("x-blankAs":"empty")"); at != std::string::npos;
         at = schema.find(R"("x-blankAs":"empty")", at + 1)) {
        ++marks;
    }
    CHECK(marks == 2);
    // A Blankable member does not have to hold a value for the form to be complete.
    CHECK(morph::forms::allRequiredEngaged(FBARemarkAction{}));
    CHECK(morph::forms::fieldErrors(FBARemarkAction{}).empty());
}

TEST_CASE("Blankable: a payload's shape names the type and its value", "[forms][blank_as]") {
    CHECK(morph::model::detail::payloadShape<Blankable<std::string>>(0) == "x{blankable:s}");
    CHECK(morph::model::detail::payloadShape<FBANote>(0).contains("remark:x{blankable:s}"));
}

TEST_CASE("Blankable: BlankAs::Empty is refused on any member that is not a Blankable", "[forms][blank_as]") {
    STATIC_CHECK(morph::forms::detail::blankAsDeclaredOnBlankableOnly<FBARemarkAction>());
    STATIC_CHECK(morph::forms::detail::blankAsDeclaredOnBlankableOnly<FBAOmitOnPlain>());
    STATIC_CHECK(morph::forms::detail::blankAsDeclaredOnBlankableOnly<FBANote>());
    STATIC_CHECK_FALSE(morph::forms::detail::blankAsDeclaredOnBlankableOnly<FBAPlainOptional>());
    STATIC_CHECK_FALSE(morph::forms::detail::blankAsDeclaredOnBlankableOnly<FBAPlainString>());
    STATIC_CHECK_FALSE(morph::forms::detail::blankAsDeclaredOnBlankableOnly<FBANoMember>());
    STATIC_CHECK(morph::forms::detail::ConstantFieldMetadata<FBAPlainOptional>);
    STATIC_CHECK_FALSE(morph::forms::detail::ConstantFieldMetadata<FBAConstPlain>);
    CHECK_THROWS_AS(morph::forms::schemaJson<FBAConstPlain>(), std::logic_error);
    CHECK(morph::forms::schemaJson<FBAConstBlankable>().contains(R"("x-blankAs":"empty")"));
    constexpr morph::forms::FieldMeta kPlain{.field = "remark"};
    STATIC_CHECK(kPlain.blankAs == morph::forms::BlankAs::Omit);
}

TEST_CASE("Blankable: cleared is not engaged under any rule kind; absent agrees, a value differs",
          "[forms][blank_as][rules]") {
    using morph::forms::allRulesSatisfied;
    std::optional<std::string> const code{"C"};
    for (Blankable<std::string> const& unengaged : {Blankable<std::string>{}, Blankable<std::string>{Cleared{}}}) {
        CAPTURE(unengaged.cleared());
        CHECK(allRulesSatisfied(FBAExclusive{.remark = unengaged, .code = code}));
        CHECK(allRulesSatisfied(FBAExactlyOne{.remark = unengaged, .code = code}));
        CHECK_FALSE(allRulesSatisfied(FBAExactlyOne{.remark = unengaged, .code = std::nullopt}));
        CHECK_FALSE(allRulesSatisfied(FBAAtLeastOne{.remark = unengaged, .code = std::nullopt}));
        CHECK(allRulesSatisfied(FBARequiredWhenEngaged{.remark = unengaged, .code = std::nullopt}));
        CHECK_FALSE(allRulesSatisfied(FBARequiredWhenNotEngaged{.remark = unengaged, .code = std::nullopt}));
        CHECK_FALSE(allRulesSatisfied(FBARequiredRemark{.remark = unengaged, .code = code}));
        CHECK(allRulesSatisfied(FBAEqualsEmpty{.remark = unengaged, .code = std::nullopt}));
    }
    Blankable<std::string> const value{"v"};
    CHECK_FALSE(allRulesSatisfied(FBAExclusive{.remark = value, .code = code}));
    CHECK_FALSE(allRulesSatisfied(FBAExactlyOne{.remark = value, .code = code}));
    CHECK(allRulesSatisfied(FBAAtLeastOne{.remark = value, .code = std::nullopt}));
    CHECK_FALSE(allRulesSatisfied(FBARequiredWhenEngaged{.remark = value, .code = std::nullopt}));
    CHECK(allRulesSatisfied(FBARequiredWhenNotEngaged{.remark = value, .code = std::nullopt}));
    CHECK(allRulesSatisfied(FBARequiredRemark{.remark = value, .code = code}));
    // A value that is the empty string is a value: it equals "" where cleared never does.
    CHECK_FALSE(allRulesSatisfied(FBAEqualsEmpty{.remark = Blankable<std::string>{""}, .code = std::nullopt}));
}
