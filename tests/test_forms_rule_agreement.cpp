// SPDX-License-Identifier: Apache-2.0
//
// The compiled half of the x-rules agreement check.
//
// `x-rules` is evaluated on the server by `morph::forms::allRulesSatisfied` and
// on the client by the forms engine. Two rule/literal combinations the spec
// sanctions are where a client-side evaluator most easily disagrees:
//
//   (a) `equals` against a `bool` literal — comparing the field as text makes
//       `"true" == true` false, so the rule never fires on the client while
//       firing here, and the client submits a body the server rejects.
//   (b) `equals` against an `int64` literal beyond 2^53 — parsing the literal
//       as a double collapses values this evaluator keeps distinct, so the
//       client blocks a submission the server would accept.
//
// This file pins the compiled verdicts for one action and four field states.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/core/bridge.hpp>
#include <morph/core/registry.hpp>
#include <morph/forms/forms.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "forms_engine_support.hpp"

// File-scope, not anonymous-namespaced: glaze's reflection needs linkage.
// NOLINTBEGIN(misc-use-internal-linkage)
// NOLINTBEGIN(cert-err58-cpp,bugprone-throwing-static-initialization,misc-const-correctness,bugprone-exception-escape)
struct RuleAgreementAction {
    std::optional<bool> flag;
    std::optional<std::int64_t> id;
    std::optional<std::string> reason;

    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::requiredWhen(&RuleAgreementAction::reason,
                                   morph::forms::equals(&RuleAgreementAction::flag, true)),
        morph::forms::requiredWhen(&RuleAgreementAction::reason,
                                   morph::forms::equals(&RuleAgreementAction::id, std::int64_t{9007199254740993})));

    [[nodiscard]] bool validate() const { return morph::forms::allRulesSatisfied(*this); }
};

struct RuleAgreementModel {
    int seen = 0;

    bool execute(const RuleAgreementAction& action) {
        seen += action.flag.has_value() ? 1 : 0;
        return true;
    }
};

// An `equals` against a `Rational` literal: the emitter writes `{num, den}`, which the forms engine must read as the
// exact value the compiled evaluator compares.
struct RuleAgreementRationalAction {
    std::optional<morph::math::Rational> promo;
    std::optional<std::string> reason;

    static constexpr std::array<morph::forms::FieldMeta, 1> fieldMetadata{
        morph::forms::FieldMeta{.field = "promo", .decimals = morph::math::DecimalPlaces{2}},
    };

    static constexpr auto formRules = morph::forms::ruleList(morph::forms::requiredWhen(
        &RuleAgreementRationalAction::reason,
        morph::forms::equals(&RuleAgreementRationalAction::promo,
                             morph::math::Rational{morph::math::Numerator{5}, morph::math::Denominator{1},
                                                   morph::math::DecimalPlaces{2}})));

    [[nodiscard]] bool validate() const { return morph::forms::allRulesSatisfied(*this); }
};

// An `equals` over a plain member that may be left out: the server then holds its default, and judges that.
struct RuleAgreementDefaulted {
    bool urgent = false;
    std::optional<std::string> reason;

    static constexpr std::array optionalFields{std::string_view{"urgent"}};
    static constexpr auto formRules = morph::forms::ruleList(morph::forms::requiredWhen(
        &RuleAgreementDefaulted::reason, morph::forms::equals(&RuleAgreementDefaulted::urgent, false)));
};

// A cleared `Blankable` member (`x-blankAs: "empty"`) beside a plain optional one, under each rule kind that asks
// whether a field is engaged. The engine and the compiled rules must give a cleared member the same verdict.
struct RuleAgreementClearedExclusive {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::mutuallyExclusive(&RuleAgreementClearedExclusive::remark, &RuleAgreementClearedExclusive::code));
};

struct RuleAgreementClearedExactlyOne {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(
        morph::forms::exactlyOneOf(&RuleAgreementClearedExactlyOne::remark, &RuleAgreementClearedExactlyOne::code));
};

struct RuleAgreementClearedRequiredWhen {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> code;
    static constexpr auto formRules = morph::forms::ruleList(morph::forms::requiredWhen(
        &RuleAgreementClearedRequiredWhen::code, morph::forms::engaged(&RuleAgreementClearedRequiredWhen::remark)));
};

// The cleared state inside an object member and inside a collection row.
struct RuleAgreementClearedAddress {
    morph::forms::Blankable<std::string> remark;
    std::optional<std::string> city;
};

struct RuleAgreementClearedNested {
    std::int64_t id = 0;
    std::optional<RuleAgreementClearedAddress> addr;
    std::optional<std::vector<RuleAgreementClearedAddress>> rows;
};

BRIDGE_REGISTER_MODEL(RuleAgreementModel, "Test_RuleAgreement_Model")
BRIDGE_REGISTER_ACTION(RuleAgreementModel, RuleAgreementAction, "Test_RuleAgreement")
// NOLINTEND(cert-err58-cpp,bugprone-throwing-static-initialization,misc-const-correctness,bugprone-exception-escape)
// NOLINTEND(misc-use-internal-linkage)

TEST_CASE("equals against a bool literal fires requiredWhen", "[forms][rules][agreement]") {
    RuleAgreementAction action{};
    action.flag = true;
    // Condition holds and `reason` is unset, so the rule is unsatisfied. The
    // QML case of the same name asserts the renderer reports ready == false.
    CHECK_FALSE(morph::forms::allRulesSatisfied(action));

    action.reason = "because";
    CHECK(morph::forms::allRulesSatisfied(action));
}

TEST_CASE("equals against a bool literal does not fire when false", "[forms][rules][agreement]") {
    RuleAgreementAction action{};
    action.flag = false;
    CHECK(morph::forms::allRulesSatisfied(action));
}

TEST_CASE("equals against an int64 literal does not fire one below it", "[forms][rules][agreement]") {
    RuleAgreementAction action{};
    // One below the literal. These differ by 1 and both round to the same
    // double, which is exactly what made the renderer disagree here.
    action.id = 9007199254740992;
    CHECK(morph::forms::allRulesSatisfied(action));
}

TEST_CASE("equals against an int64 literal fires on the exact literal", "[forms][rules][agreement]") {
    RuleAgreementAction action{};
    action.id = 9007199254740993;
    CHECK_FALSE(morph::forms::allRulesSatisfied(action));

    action.reason = "because";
    CHECK(morph::forms::allRulesSatisfied(action));
}

TEST_CASE("the emitted schema carries what the renderer needs to agree", "[forms][rules][agreement]") {
    auto const schema = morph::forms::schemaJson<RuleAgreementAction>();
    // The bool literal is emitted as a JSON boolean, not a string — the
    // renderer must compare it as one.
    CHECK(schema.contains(R"("value":true)"));
    // The int64 literal beyond 2^53 carries exact digits alongside the number,
    // because the number itself does not survive JSON.parse.
    CHECK(schema.contains(R"("valueText":"9007199254740993")"));
}

// The forms engine reads the same emitted schema and must reach the compiled verdicts: a bool literal compares as
// a bool, and an id past 2^53 compares on its digits.
TEST_CASE("the forms engine reaches the compiled verdicts on the emitted schema",
          "[forms][rules][agreement][forms-engine]") {
    using morph::test::formsengine::Harness;
    auto const& schema = morph::forms::schemaJson<RuleAgreementAction>();
    {
        Harness harness;
        auto const form = harness.session("Test_RuleAgreement", schema);
        harness.type(*form, "flag", "true");
        CHECK_FALSE(form->ready());
        CHECK(form->field("reason").required().get());
        harness.type(*form, "reason", "because");
        CHECK(form->ready());
    }
    {
        Harness harness;
        auto const form = harness.session("Test_RuleAgreement", schema);
        harness.type(*form, "flag", "false");
        CHECK(form->ready());
    }
    {
        Harness harness;
        auto const form = harness.session("Test_RuleAgreement", schema);
        harness.type(*form, "id", "9007199254740992");
        CHECK(form->ready());
        harness.type(*form, "id", "9007199254740993");
        CHECK_FALSE(form->ready());
        harness.type(*form, "reason", "because");
        CHECK(form->ready());
    }
}

// One emitted schema through both evaluators: the compiled one and the forms engine reach the same verdict for a
// Rational literal, on the literal, beside it and with the field blank.
TEST_CASE("the forms engine reaches the compiled verdict for an equals against a Rational literal",
          "[forms][rules][agreement][forms-engine]") {
    using morph::math::DecimalPlaces;
    using morph::math::Denominator;
    using morph::math::Numerator;
    using morph::math::Rational;
    using morph::test::formsengine::Harness;
    auto const& schema = morph::forms::schemaJson<RuleAgreementRationalAction>();
    struct Case {
        Case(std::string_view text, std::optional<Rational> value) : typed{text}, held{value} {}
        std::string_view typed;
        std::optional<Rational> held;
    };
    for (Case const& entry :
         {Case{"5.00", Rational{Numerator{500}, Denominator{100}, DecimalPlaces{2}}},
          Case{"5", Rational{Numerator{5}, Denominator{1}, DecimalPlaces{2}}},
          Case{"6.00", Rational{Numerator{600}, Denominator{100}, DecimalPlaces{2}}}, Case{"", std::nullopt}}) {
        CAPTURE(entry.typed);
        RuleAgreementRationalAction action{};
        action.promo = entry.held;
        bool const compiled = morph::forms::allRulesSatisfied(action);
        Harness harness;
        auto const form = harness.session("Test_RuleAgreementRational", schema);
        harness.type(*form, "promo", entry.typed);
        CHECK(form->ready() == compiled);
        CHECK(form->field("reason").required().get() == !compiled);
    }
}

// A body the engine calls ready must satisfy the compiled rules once decoded. The user types into a cleared-able
// `remark`, clears it, and (except under requiredWhen) fills `code`: the engine sees `remark` as not engaged, so the
// body it sends has to tell the server the same thing.
namespace {
template <typename Action>
void checkClearedAgreement(std::string_view fill) {
    using morph::test::formsengine::Harness;
    Harness harness;
    auto const form = harness.session("Test_RuleAgreementCleared", morph::forms::schemaJson<Action>());
    harness.type(*form, "remark", "x");
    harness.type(*form, "remark", "");
    if (!fill.empty()) {
        harness.type(*form, "code", fill);
    }
    REQUIRE(form->body().has_value());
    CAPTURE(*form->body());
    Action decoded{};
    REQUIRE_FALSE(glz::read_json(decoded, *form->body()));
    CHECK(morph::forms::allRulesSatisfied(decoded));
    CHECK(decoded.remark.cleared());
}
}  // namespace

TEST_CASE("a cleared blankAs-empty field gets one engaged verdict from the engine and the compiled rules",
          "[forms][rules][agreement][forms-engine][blank-as]") {
    SECTION("mutuallyExclusive") { checkClearedAgreement<RuleAgreementClearedExclusive>("C"); }
    SECTION("exactlyOneOf") { checkClearedAgreement<RuleAgreementClearedExactlyOne>("C"); }
    SECTION("requiredWhen engaged") { checkClearedAgreement<RuleAgreementClearedRequiredWhen>(""); }
}
// The engine's body for a cleared member of an object and of a row decodes to `Cleared` there, and writing the decoded
// struct back gives the body the engine sent: load-then-save through both evaluators. An object holding only a cleared
// member is sent, not left out as blank.
TEST_CASE("a cleared member of an object and of a collection row is sent as null and decodes as cleared",
          "[forms][agreement][forms-engine][blank-as]") {
    using morph::test::formsengine::Harness;
    auto const& schema = morph::forms::schemaJson<RuleAgreementClearedNested>();
    auto const decode = [](std::string const& body) {
        RuleAgreementClearedNested decoded{};
        REQUIRE_FALSE(glz::read_json(decoded, body));
        CHECK(glz::write_json(decoded).value_or("") == body);
        return decoded;
    };
    SECTION("a stored object holding only a cleared member round-trips") {
        Harness harness;
        auto const form = harness.session("Test_RuleAgreementNested", schema);
        form->prefill(R"({"id":7,"addr":{"remark":null}})");
        harness.settle();
        REQUIRE(form->body().has_value());
        CHECK(*form->body() == R"({"id":7,"addr":{"remark":null}})");
        auto const decoded = decode(*form->body());
        REQUIRE(decoded.addr.has_value());
        CHECK(decoded.addr->remark.cleared());
    }
    SECTION("clearing a stored member of an object and of a row sends null for each") {
        Harness harness;
        auto const form = harness.session("Test_RuleAgreementNested", schema);
        form->prefill(R"({"id":7,"addr":{"remark":"r","city":"c"},"rows":[{"remark":"x"},{"city":"d"}]})");
        harness.settle();
        harness.type(*form, "addr.remark", "");
        harness.type(*form, "rows[0].remark", "");
        REQUIRE(form->body().has_value());
        CHECK(*form->body() == R"({"id":7,"addr":{"remark":null,"city":"c"},"rows":[{"remark":null},{"city":"d"}]})");
        auto const decoded = decode(*form->body());
        REQUIRE(decoded.addr.has_value());
        CHECK(decoded.addr->remark.cleared());
        REQUIRE(decoded.rows.has_value());
        REQUIRE(decoded.rows->size() == 2);
        CHECK((*decoded.rows)[0].remark.cleared());
        CHECK((*decoded.rows)[1].remark.absent());
    }
    SECTION("a member never filled stays out of the body") {
        Harness harness;
        auto const form = harness.session("Test_RuleAgreementNested", schema);
        form->prefill(R"({"id":7,"addr":{"city":"c"}})");
        harness.settle();
        REQUIRE(form->body().has_value());
        CHECK(*form->body() == R"({"id":7,"addr":{"city":"c"}})");
        CHECK(decode(*form->body()).addr->remark.absent());
    }
}

// Mutation: leave `blankEquals` out of the schema, or read it as false (the untouched form is ready and the server
// refuses the body it sends).
TEST_CASE("an equals over a plain optional member judges the default a blank field stands for",
          "[forms][rules][agreement][forms-engine]") {
    morph::test::formsengine::Harness harness;
    auto const form =
        harness.session("Test_RuleAgreementDefaulted", morph::forms::schemaJson<RuleAgreementDefaulted>());
    harness.settle();
    CHECK_FALSE(morph::forms::allRulesSatisfied(RuleAgreementDefaulted{}));
    CHECK_FALSE(form->ready());
    CHECK(form->field("reason").required().get());
    harness.type(*form, "urgent", "true");
    CHECK(form->ready());
    harness.type(*form, "urgent", "false");
    CHECK_FALSE(form->ready());
    harness.type(*form, "reason", "because");
    CHECK(form->ready());
}
