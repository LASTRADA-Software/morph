// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <morph/ui/expression.hpp>
#include <string>
#include <string_view>

#include "ui_corpus.hpp"

using morph::ui::checkExpression;
using morph::ui::evaluate;
using morph::ui::ExprPtr;
using morph::ui::Json;
using morph::ui::parseExpression;
using morph::ui::parseJson;
using morph::ui::PermissiveResolver;
using morph::ui::StaticEnvironment;
using morph::ui::UnitInfo;
using morph::ui::Value;
using morph::ui::ValueRecord;
using morph::ui::testing::member;
using morph::ui::testing::optionalMember;

namespace {

Json const& expressionsCorpus() {
    static Json const corpus = morph::ui::testing::loadCorpus(MORPH_UI_EXPRESSIONS_CORPUS);
    return corpus;
}

Value valueOf(Json const& json) {
    auto value = morph::ui::valueFromJson(json);
    REQUIRE(value.has_value());
    return *value;
}

ValueRecord recordOf(Json const& json) {
    Value const value = valueOf(json);
    REQUIRE(value.asRecord() != nullptr);
    return *value.asRecord();
}

void addUnits(morph::ui::UnitTable& units, Json const& json) {
    for (auto const& [id, entry] : std::get<Json::object_t>(json.data)) {
        auto const num = std::get<std::uint64_t>(member(entry, "num").data);
        auto const den = std::get<std::uint64_t>(member(entry, "den").data);
        UnitInfo info;
        info.canonical = std::get<std::string>(member(entry, "canonical").data);
        info.toCanonical = morph::math::Rational{morph::math::Numerator{static_cast<std::int64_t>(num)},
                                                 morph::math::Denominator{static_cast<std::int64_t>(den)},
                                                 morph::math::DecimalPlaces{0}};
        if (Json const* const display = optionalMember(entry, "display")) {
            info.display = std::get<std::string>(display->data);
        }
        units.insert_or_assign(id, info);
    }
}

std::set<std::string, std::less<>> namesOf(Json const& json) {
    std::set<std::string, std::less<>> names;
    for (Json const& name : std::get<Json::array_t>(json.data)) {
        names.insert(std::get<std::string>(name.data));
    }
    return names;
}

/// Builds the environment a corpus case describes.
void fill(StaticEnvironment& env, Json const* spec, ValueRecord& translations) {
    addUnits(env.format.units, member(expressionsCorpus(), "units"));
    if (spec == nullptr) {
        return;
    }
    auto record = [&](std::string_view key, ValueRecord& into) {
        if (Json const* const found = optionalMember(*spec, key)) {
            into = recordOf(*found);
        }
    };
    record("names", env.names);
    record("queries", env.queries);
    record("results", env.results);
    record("errors", env.errors);
    record("errorKinds", env.errorKinds);
    record("prefs", env.prefs);
    record("environment", env.environment);
    record("session", env.session);
    record("host", env.host);
    record("translations", translations);
    if (Json const* const row = optionalMember(*spec, "row")) {
        env.rowValue = valueOf(*row);
    }
    if (Json const* const pending = optionalMember(*spec, "pending")) {
        env.pendingNames = namesOf(*pending);
    }
    if (Json const* const permitted = optionalMember(*spec, "permitted")) {
        env.permitted = namesOf(*permitted);
    }
    if (Json const* const locale = optionalMember(*spec, "locale")) {
        env.format.locale = std::get<std::string>(locale->data);
    }
    if (Json const* const offset = optionalMember(*spec, "offset")) {
        auto const minutes = morph::ui::detail::jsonInt(*offset);
        REQUIRE(minutes.has_value());
        env.format.utcOffsetMinutes = static_cast<std::int32_t>(*minutes);
    }
    if (Json const* const units = optionalMember(*spec, "units")) {
        addUnits(env.format.units, *units);
    }
    if (Json const* const stamps = optionalMember(*spec, "timestamps")) {
        for (auto const& [name, text] : std::get<Json::object_t>(stamps->data)) {
            auto const instant = morph::time::DateTime::fromIso8601(std::get<std::string>(text.data));
            REQUIRE(instant.has_value());
            env.names.insert_or_assign(name, Value{*instant});
        }
    }
    if (!translations.empty()) {
        env.format.translations = [&translations](std::string_view key,
                                                  std::string_view locale) -> std::optional<std::string> {
            static_cast<void>(locale);
            auto const found = translations.find(key);
            if (found == translations.end()) {
                return std::nullopt;
            }
            return *found->second.asString();
        };
    }
}

}  // namespace

// Mutation: let `and` return null when any operand is null (no Kleene dominance) -> "and false null" fails.
// Mutation: drop the overflow check in `add` (checkedAdd -> operator+) -> "add overflows" fails.
TEST_CASE("ui expressions: the evaluation corpus", "[ui][expr]") {
    std::size_t cases = 0;
    for (Json const& entry : std::get<Json::array_t>(member(expressionsCorpus(), "evaluate").data)) {
        std::string const name = std::get<std::string>(member(entry, "name").data);
        CAPTURE(name);
        auto parsed = parseExpression(member(entry, "expr"));
        if (!parsed) {
            FAIL("refused: " << parsed.error().message());
        }
        StaticEnvironment env;
        ValueRecord translations;
        fill(env, optionalMember(entry, "env"), translations);
        Value const result = evaluate(**parsed, env);
        Value const expected = valueOf(member(entry, "expect"));
        CAPTURE(glz::write_json(morph::ui::valueToJson(result)).value_or("?"));
        CHECK(result == expected);
        std::size_t reports = 0;
        if (Json const* const count = optionalMember(entry, "reports")) {
            reports = static_cast<std::size_t>(std::get<std::uint64_t>(count->data));
        }
        for (auto const& diagnostic : env.diagnostics) {
            UNSCOPED_INFO(diagnostic.message());
        }
        CHECK(env.diagnostics.size() == reports);
        ++cases;
    }
    CHECK(cases > 200);
}

// Mutation: skip the companion-key check in the parser -> "a stray key" fails.
TEST_CASE("ui expressions: the refusal corpus", "[ui][expr]") {
    for (Json const& entry : std::get<Json::array_t>(member(expressionsCorpus(), "refused").data)) {
        std::string const name = std::get<std::string>(member(entry, "name").data);
        CAPTURE(name);
        auto parsed = parseExpression(member(entry, "expr"));
        REQUIRE_FALSE(parsed.has_value());
        CAPTURE(parsed.error().message());
        CHECK(parsed.error().reason.contains(std::get<std::string>(member(entry, "reason").data)));
        CHECK(parsed.error().path == std::get<std::string>(member(entry, "at").data));
    }
}

// The one-form rule names no key as exempt: the empty key is a stray key beside every form, whatever number of
// companions the form takes, and so is a non-empty one.
// Mutation: let a form accept a key found among its unused companion slots -> every form but `sort` accepts "".
TEST_CASE("ui expressions: an empty key beside any form is refused as a stray key", "[ui][expr]") {
    for (std::string_view const form :
         {"lit",     "ref",    "row",  "query", "pending", "error",   "result", "errorKind",
          "refusal", "can",    "pref", "fn",    "t",       "if",      "obj",    "list",
          "map",     "filter", "sort", "runs",  "env",     "session", "host",   "get"}) {
        for (std::string_view const stray : {"", "zzz"}) {
            auto const json = parseJson(std::format(R"({{"{}": null, "{}": 0}})", form, stray));
            REQUIRE(json.has_value());
            auto const parsed = parseExpression(*json);
            CAPTURE(form, stray);
            REQUIRE_FALSE(parsed.has_value());
            CHECK(parsed.error().reason.contains("does not belong"));
            CHECK(parsed.error().path == "/" + std::string{stray});
        }
    }
}

// Mutation: `as` read as no companion of `lit`, or the constant kept as its JSON reads it (a text, not an instant).
TEST_CASE("ui expressions: a constant with a type is read as a value of it", "[ui][expr]") {
    auto const literalOf = [](std::string_view json) {
        auto parsed = parseExpression(*parseJson(json));
        REQUIRE(parsed.has_value());
        REQUIRE((*parsed)->kind == morph::ui::ExprKind::Literal);
        return (*parsed)->literal;
    };
    auto const instant = morph::time::DateTime::fromIso8601("2026-01-02T03:04:05Z");
    REQUIRE(instant.has_value());
    CHECK(literalOf(R"({"lit":"2026-01-02T03:04:05Z","as":"timestamp"})") == Value{*instant});
    Value const list = literalOf(R"({"lit":["2026-01-02T03:04:05Z"],"as":"list<timestamp>"})");
    REQUIRE(list.asList() != nullptr);
    CHECK(list.asList()->at(0) == Value{*instant});
    CHECK(literalOf(R"({"lit":2,"as":"decimal"})").asDecimal() != nullptr);
    for (auto const& [json, path] :
         {std::pair{R"({"lit":"soon","as":"timestamp"})", "/lit"}, std::pair{R"({"lit":5,"as":"string"})", "/lit"},
          std::pair{R"({"lit":null,"as":"timestamp"})", "/lit"}, std::pair{R"({"lit":5,"as":"instant"})", "/as"},
          std::pair{R"({"lit":5,"as":5})", "/as"}}) {
        CAPTURE(json);
        auto const refused = parseExpression(*parseJson(json));
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().path == path);
    }
}

namespace {

// The profile a corpus entry checks under: `full` when it names none.
morph::ui::ExpressionProfile profileOf(Json const& entry) {
    Json const* const named = optionalMember(entry, "profile");
    if (named == nullptr) {
        return morph::ui::ExpressionProfile::full();
    }
    auto const& name = std::get<std::string>(named->data);
    if (name == "sessionFree") {
        return morph::ui::ExpressionProfile::sessionFree();
    }
    REQUIRE(name == "full");
    return morph::ui::ExpressionProfile::full();
}

}  // namespace

// Mutation: accept any kind for every function argument -> "an argument of the wrong kind" fails.
TEST_CASE("ui expressions: the static check corpus", "[ui][expr]") {
    PermissiveResolver const resolver;
    for (Json const& entry : std::get<Json::array_t>(member(expressionsCorpus(), "check").data)) {
        std::string const name = std::get<std::string>(member(entry, "name").data);
        CAPTURE(name);
        auto parsed = parseExpression(member(entry, "expr"));
        REQUIRE(parsed.has_value());
        auto const profile = profileOf(entry);
        auto checked = checkExpression(**parsed, resolver, profile);
        if (Json const* const reason = optionalMember(entry, "reason")) {
            REQUIRE_FALSE(checked.has_value());
            CAPTURE(checked.error().message());
            CHECK(checked.error().reason.contains(std::get<std::string>(reason->data)));
            CHECK(checked.error().path == std::get<std::string>(member(entry, "at").data));
            continue;
        }
        if (!checked) {
            FAIL("refused: " << checked.error().message());
        }
        CHECK(checked->name() == std::get<std::string>(member(entry, "type").data));
    }
}

// Mutation: count only the outermost node against the bound -> the 257-node list is accepted.
TEST_CASE("ui expressions: the size bound is 256 nodes", "[ui][expr]") {
    auto listOf = [](std::size_t items) {
        std::string text = R"({"list": [)";
        for (std::size_t index = 0; index < items; ++index) {
            text += index == 0 ? "1" : ",1";
        }
        return text + "]}";
    };
    CHECK(parseExpression(*parseJson(listOf(255)), "/x").has_value());
    auto refused = parseExpression(*parseJson(listOf(256)), "/x");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().reason.contains("more than 256 nodes"));

    std::string deep = "1";
    for (int level = 0; level < 300; ++level) {
        deep = std::format(R"({{"fn": "neg", "args": [{}]}})", deep);
    }
    CHECK_FALSE(parseJson(deep).has_value());
}

// Mutation: drop the once-per-path check in StaticEnvironment::report -> the second evaluation adds a report.
TEST_CASE("ui expressions: a runtime error is reported once per path", "[ui][expr]") {
    auto parsed = parseExpression(*parseJson(R"({"fn": "div", "args": [1, 0]})"), "/view/text");
    REQUIRE(parsed.has_value());
    StaticEnvironment env;
    CHECK(evaluate(**parsed, env).isNull());
    CHECK(evaluate(**parsed, env).isNull());
    REQUIRE(env.diagnostics.size() == 1);
    CHECK(env.diagnostics.front().path == "/view/text");
    CHECK(env.diagnostics.front().reason == "division by zero");
}

// Mutation: ignore FormatContext::dates -> the custom formatter's text is not returned.
TEST_CASE("ui expressions: the display functions use the client's formatting", "[ui][expr]") {
    StaticEnvironment env;
    env.format.numeric = morph::render::NumericLocale{.decimalSeparator = ",", .groupSeparator = "."};
    env.format.dates = [](morph::time::DateTime local, std::string_view style, bool withTime) {
        return std::string{style} + (withTime ? "+time " : " ") + local.toIso8601().substr(0, 4);
    };
    env.names.insert_or_assign("when", Value{*morph::time::DateTime::fromIso8601("2026-10-11T08:30:00Z")});
    auto run = [&env](std::string_view text) {
        auto parsed = parseExpression(*parseJson(text));
        REQUIRE(parsed.has_value());
        return evaluate(**parsed, env);
    };
    CHECK(run(R"({"fn": "number", "args": [1234567]})") == Value{"1.234.567"});
    CHECK(run(R"({"fn": "decimal", "args": [{"lit": {"num": 3, "den": 2, "dp": 1}}, 2]})") == Value{"1,50"});
    CHECK(run(R"({"fn": "date", "args": [{"ref": "when"}, "long"]})") == Value{"long 2026"});
    CHECK(run(R"({"fn": "dateTime", "args": [{"ref": "when"}]})") == Value{"medium+time 2026"});
    CHECK(morph::ui::functionNames().size() == 50);
    CHECK(morph::ui::isName("a_1"));
    CHECK_FALSE(morph::ui::isName("1a"));
    CHECK_FALSE(morph::ui::isName(""));
    CHECK_FALSE(morph::ui::isName("a-b"));
    CHECK_FALSE(morph::ui::isName("a~"));
}

// Mutation: parse with a default NumericLocale -> "12,5" does not parse and the first check fails.
TEST_CASE("ui expressions: parseDecimal reads typed text as an exact decimal in the client's locale", "[ui][expr]") {
    StaticEnvironment env;
    env.format.numeric = morph::render::NumericLocale{.decimalSeparator = ",", .groupSeparator = "."};
    auto const run = [&env](std::string_view text) {
        auto parsed = parseExpression(*parseJson(text));
        REQUIRE(parsed.has_value());
        return evaluate(**parsed, env);
    };
    auto const decimal = [](std::int64_t num, std::int64_t den, std::uint32_t places) {
        return Value{morph::ui::Decimal{morph::math::Rational{
            morph::math::Numerator{num}, morph::math::Denominator{den}, morph::math::DecimalPlaces{places}}}};
    };
    CHECK(run(R"({"fn": "parseDecimal", "args": ["12,5"]})") == decimal(25, 2, 1));
    CHECK(run(R"({"fn": "parseDecimal", "args": ["1.234,5", 3]})") == decimal(2469, 2, 3));
    // Text that is not a number yet, or finer than the places allow, is null and not an error.
    CHECK(run(R"({"fn": "parseDecimal", "args": [""]})").isNull());
    CHECK(run(R"({"fn": "parseDecimal", "args": ["12,"]})").isNull());
    CHECK(run(R"({"fn": "parseDecimal", "args": ["1,25", 1]})").isNull());
    CHECK(run(R"({"fn": "parseDecimal", "args": [null]})").isNull());
    CHECK(env.diagnostics.empty());
    // A wrong kind is a mismatch, reported.
    CHECK(run(R"({"fn": "parseDecimal", "args": ["1", 19]})").isNull());
    CHECK(env.diagnostics.size() == 1);
    StaticEnvironment fresh;
    auto parsed = parseExpression(*parseJson(R"({"fn": "parseDecimal", "args": [{"lit": 5}, 2]})"));
    REQUIRE(parsed.has_value());
    CHECK(evaluate(**parsed, fresh).isNull());
    CHECK(fresh.diagnostics.size() == 1);
}

// Mutation: make PermissiveResolver refuse refs -> the comprehension check of a plain ref fails.
TEST_CASE("ui expressions: a resolver decides what names mean", "[ui][expr]") {
    struct Refusing final : morph::ui::NameResolver {
        [[nodiscard]] std::expected<morph::ui::Type, std::string> ref(
            std::string_view head, std::span<std::string const> path) const override {
            static_cast<void>(path);
            return std::unexpected("no `" + std::string{head} + "`");
        }
        [[nodiscard]] std::expected<morph::ui::Type, std::string> row(
            std::span<std::string const> path) const override {
            static_cast<void>(path);
            return std::unexpected(std::string{"no row"});
        }
        [[nodiscard]] std::expected<morph::ui::Type, std::string> control(morph::ui::ExprKind form,
                                                                          std::string_view name) const override {
            static_cast<void>(form);
            return std::unexpected("no `" + std::string{name} + "`");
        }
        [[nodiscard]] std::expected<morph::ui::Type, std::string> pref(
            std::string_view point, std::span<std::string const> path) const override {
            static_cast<void>(path);
            return std::unexpected("no point `" + std::string{point} + "`");
        }
    };
    Refusing const resolver;
    auto refusal = [&resolver](std::string_view text) {
        auto parsed = parseExpression(*parseJson(text), "/e");
        REQUIRE(parsed.has_value());
        auto checked = checkExpression(**parsed, resolver);
        REQUIRE_FALSE(checked.has_value());
        return checked.error();
    };
    CHECK(refusal(R"({"ref": "x"})").reason == "no `x`");
    CHECK(refusal(R"({"row": "x"})").reason == "no row");
    CHECK(refusal(R"({"pending": "q"})").reason == "no `q`");
    CHECK(refusal(R"({"pref": "p"})").reason == "no point `p`");
    // A comprehension variable resolves before the resolver is asked.
    auto local = parseExpression(*parseJson(R"({"map": {"lit": [1]}, "as": "x", "to": {"ref": "x"}})"));
    REQUIRE(local.has_value());
    CHECK(checkExpression(**local, resolver).has_value());
    CHECK(checkExpression(**local, PermissiveResolver{}).has_value());
}

// Mutation: apply the pattern to `medium` only (the `long` case then writes ISO with seconds).
TEST_CASE("ui expressions: a date pattern writes every style, and a host's formatter still wins", "[ui][expr]") {
    StaticEnvironment env;
    env.format.utcOffsetMinutes = 120;
    env.format.datePattern = "dd-MMM-yyyy";
    env.format.dateTimePattern = "dd-MMM-yyyy HH:mm";
    env.names.insert_or_assign("when", Value{*morph::time::DateTime::fromIso8601("2026-10-24T07:41:00Z")});
    auto run = [&env](std::string_view text) {
        auto parsed = parseExpression(*parseJson(text));
        REQUIRE(parsed.has_value());
        return evaluate(**parsed, env);
    };
    CHECK(run(R"({"fn": "dateTime", "args": [{"ref": "when"}]})") == Value{"24-Oct-2026 09:41"});
    CHECK(run(R"({"fn": "dateTime", "args": [{"ref": "when"}, "short"]})") == Value{"24-Oct-2026 09:41"});
    CHECK(run(R"({"fn": "dateTime", "args": [{"ref": "when"}, "long"]})") == Value{"24-Oct-2026 09:41"});
    CHECK(run(R"({"fn": "date", "args": [{"ref": "when"}, "long"]})") == Value{"24-Oct-2026"});
    env.format.dates = [](morph::time::DateTime, std::string_view style, bool) { return std::string{style}; };
    CHECK(run(R"({"fn": "dateTime", "args": [{"ref": "when"}, "long"]})") == Value{"long"});
}

// Mutation: drop a name from kExprKindNames -> the round trip fails for that form.
TEST_CASE("ui expressions: every form has a document key that names it back", "[ui][expr][profile]") {
    for (std::size_t index = 0; index < morph::ui::kExprKindCount; ++index) {
        auto const kind = static_cast<morph::ui::ExprKind>(index);
        std::string_view const name = morph::ui::exprKindName(kind);
        CAPTURE(index, name);
        REQUIRE_FALSE(name.empty());
        auto const back = morph::ui::exprKindFromName(name);
        REQUIRE(back.has_value());
        CHECK(*back == kind);
    }
    CHECK_FALSE(morph::ui::exprKindFromName("nonsense").has_value());
    CHECK_FALSE(morph::ui::exprKindFromName("").has_value());
    CHECK(morph::ui::exprKindName(morph::ui::ExprKind::Call) == "fn");
    CHECK(morph::ui::exprKindName(morph::ui::ExprKind::Literal) == "lit");
}

// Mutation: swap two names in functionIdName -> the library table no longer compiles; drop one -> its row is missed.
TEST_CASE("ui expressions: every function has a name that the library lists in order", "[ui][expr][profile]") {
    auto const names = morph::ui::functionNames();
    REQUIRE(names.size() == morph::ui::kFunctionIdCount);
    for (std::size_t index = 0; index < names.size(); ++index) {
        CHECK(names.at(index) == morph::ui::functionIdName(static_cast<morph::ui::FunctionId>(index)));
    }
}

// Mutation: reset one more function in sessionFree -> the "keeps" case and this exact set fail.
TEST_CASE("ui expressions: sessionFree removes exactly the session-bound forms and functions", "[ui][expr][profile]") {
    auto const full = morph::ui::ExpressionProfile::full();
    auto const bare = morph::ui::ExpressionProfile::sessionFree();
    CHECK(full.forms.all());
    CHECK(full.functions.all());
    CHECK(bare.forms.count() == morph::ui::kExprKindCount - 11);
    CHECK(bare.functions.count() == morph::ui::kFunctionIdCount - 2);
    using morph::ui::ExprKind;
    for (ExprKind const kind : {
             ExprKind::Literal,
             ExprKind::Ref,
             ExprKind::Row,
             ExprKind::Call,
             ExprKind::If,
             ExprKind::Object,
             ExprKind::List,
             ExprKind::Map,
             ExprKind::Filter,
             ExprKind::Sort,
             ExprKind::Runs,
             ExprKind::Get,
         }) {
        CHECK(bare.forms.test(static_cast<std::size_t>(kind)));
    }
    auto const names = morph::ui::functionNames();
    for (std::size_t index = 0; index < names.size(); ++index) {
        bool const removed = names[index] == "t" || names[index] == "refusalText";
        CHECK(bare.functions.test(index) == !removed);
    }
}

// Mutation: ignore the profile in `checkExpression` -> every refusal in the corpus fails.
TEST_CASE("ui expressions: the two-argument check is the full profile", "[ui][expr][profile]") {
    PermissiveResolver const resolver;
    auto parsed = parseExpression(*parseJson(R"({"fn": "concat", "args": ["a", {"t": "k", "fallback": "b"}]})"));
    REQUIRE(parsed.has_value());
    CHECK(checkExpression(**parsed, resolver).has_value());
    CHECK(checkExpression(**parsed, resolver, morph::ui::ExpressionProfile::full()).has_value());
    auto refused = checkExpression(**parsed, resolver, morph::ui::ExpressionProfile::sessionFree());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().path == "/args/1");
}
