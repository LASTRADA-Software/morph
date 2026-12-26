// SPDX-License-Identifier: Apache-2.0
//
// A `form` whose schema comes from data: a definition record a query or a state holds, its fields sent as the
// `DefinitionValues` member `into` names.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/forms/definition_check.hpp>
#include <morph/forms/definition_values.hpp>
#include <morph/ui/interpreter.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "ui_interpreter_support.hpp"

// NOLINTBEGIN(modernize-use-designated-initializers): tables of cases, one per line.

namespace {

using morph::ui::testing::Harness;

// The compiled action: a sample id and the carrier.
constexpr std::string_view kSaveResultSchema = R"({"type":"object","title":"Result","properties":{
  "sampleId":{"type":"integer","title":"Sample","x-order":0},
  "values":{"type":"object","title":"Values","x-order":1,"properties":{
    "definition":{"type":"string"},"version":{"type":"integer"},"fields":{"type":"object"}}}}})";

// Version 1 of `ph`: a required reading at two places and an analyst. Version 2 has the reading at one place and no
// analyst.
constexpr std::string_view kPhV1 = R"({"type":"object","title":"pH","required":["reading"],"properties":{
  "reading":{"type":"object","title":"Reading","x-decimalPlaces":2,"minimum":0,"maximum":14,"x-order":0},
  "analyst":{"type":"string","title":"Analyst","x-order":1}}})";
constexpr std::string_view kPhV2 = R"({"type":"object","title":"pH","required":["reading"],"properties":{
  "reading":{"type":"object","title":"Reading","x-decimalPlaces":1,"minimum":0,"maximum":14,"x-order":0}}})";

morph::ui::Catalog definitionCatalog() {
    morph::ui::Catalog catalog = morph::ui::testing::corpusCatalog();
    catalog.schema = [inner = catalog.schema](std::string_view action) -> std::optional<std::string> {
        if (action == "Lims_SaveResult") {
            return std::string{kSaveResultSchema};
        }
        return inner(action);
    };
    return catalog;
}

/// The state `definition` at first: version 1 of `ph`.
std::string phV1Record() {
    return R"({ "lit": { "definition": "ph", "version": 1, "schema": )" + std::string{kPhV1} + " } }";
}

/// A screen whose form builds from the state `definition`, @p init at first; `v2` sets version 2.
std::string resultScreen(std::string_view formExtras = {}, std::string const& init = phV1Record()) {
    return R"({
  "vocab": "ui/1", "id": "result",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "definition": { "init": )" +
           init + R"( } },
  "view": { "kind": "column", "children": [
    { "kind": "form", "id": "res", "model": "sample", "action": "Lims_SaveResult",
      "schema": { "ref": "definition" }, "into": "values", "with": { "obj": { "sampleId": 7 } })" +
           std::string{formExtras} + R"( },
    { "kind": "button", "testId": "v2", "label": "v2",
      "onClick": { "set": "definition", "value": { "lit": { "definition": "ph", "version": 2, "schema": )" +
           std::string{kPhV2} + R"( } } } },
    { "kind": "text", "testId": "analyst", "text": { "ref": "res.analyst.draft" } },
    { "kind": "text", "testId": "version", "text": { "fn": "format", "args": [ "{0}", { "ref": "definition.version" } ] } } ] }
})";
}

/// The body of the call the form sent last.
std::string lastBody(Harness const& h) {
    REQUIRE(h.dispatcher.count("Lims_SaveResult") >= 1);
    return h.dispatcher.calls.at(h.dispatcher.last("Lims_SaveResult")).body;
}

}  // namespace

// The body a definition form sends, read back. File scope: glaze names a reflected type from outside this unit.
struct DefinitionFormSentBody {
    std::int64_t sampleId = 0;
    morph::forms::DefinitionValues values;
};

// Mutations: submit the session's body unwrapped in wireForm (the body has no `values`); read the catalog's schema for
// a form with a `schema` (the form draws `sampleId` and `values`, not `reading`).
TEST_CASE("definition form: fields drawn from a data record submit as the action's DefinitionValues",
          "[ui][interpreter][forms][definition-values]") {
    Harness h{definitionCatalog()};
    auto const screen = h.mount(resultScreen());
    INFO((h.diagnostics.empty() ? std::string{} : h.diagnostics.front().message()));
    CHECK(h.diagnostics.empty());
    CHECK(h.backend.find("TextInput", "testId", "field_reading").has_value());
    CHECK(h.backend.find("TextInput", "testId", "field_analyst").has_value());
    CHECK_FALSE(h.backend.find("TextInput", "testId", "field_sampleId").has_value());
    h.backend.edit(h.byTestId("TextInput", "field_analyst"), "ana");
    h.backend.edit(h.byTestId("TextInput", "field_reading"), "7.12");
    h.settle();
    std::string const body = lastBody(h);
    CHECK(body == R"({"sampleId":7,"values":{"definition":"ph","version":1,"fields":)"
                  R"({"reading":{"num":712,"den":100,"dp":2},"analyst":"ana"}}})");

    // The server's check of the same schema accepts what the form sent: one implementation, both sides.
    DefinitionFormSentBody sent;
    REQUIRE_FALSE(glz::read<glz::opts{.error_on_unknown_keys = false}>(sent, body));
    CHECK(morph::forms::checkValuesAgainst(kPhV1, sent.values.fields).empty());
}

// Mutation: rebuild the form in an effect on the `schema` expression (the analyst field and its draft are gone, and
// the body names version 2).
TEST_CASE("definition form: a record that changes while the form is mounted leaves the form on its version",
          "[ui][interpreter][forms][definition-values]") {
    Harness h{definitionCatalog()};
    auto const screen = h.mount(resultScreen());
    int const analyst = h.byTestId("TextInput", "field_analyst");
    h.backend.edit(analyst, "ana");
    h.settle();
    CHECK(h.text("version") == "1");
    h.backend.click(h.byTestId("Button", "v2"));
    h.settle();
    CHECK(h.text("version") == "2");  // the record did change
    CHECK(h.diagnostics.empty());
    CHECK(h.byTestId("TextInput", "field_analyst") == analyst);
    CHECK(h.text("analyst") == "ana");
    h.backend.edit(h.byTestId("TextInput", "field_reading"), "7.12");
    h.settle();
    CHECK(lastBody(h) == R"({"sampleId":7,"values":{"definition":"ph","version":1,"fields":)"
                         R"({"reading":{"num":712,"den":100,"dp":2},"analyst":"ana"}}})");
}

// Mutation: accept a null record by skipping the form silently (no diagnostic).
TEST_CASE("definition form: a record absent when the form is declared is reported, and no form is built",
          "[ui][interpreter][forms][definition-values]") {
    Harness h{definitionCatalog()};
    auto const mounted = h.mount(resultScreen({}, "null"));
    REQUIRE_FALSE(h.diagnostics.empty());
    CHECK_THAT(h.diagnostics.front().message(), Catch::Matchers::ContainsSubstring("gives no definition record"));
    CHECK_FALSE(h.backend.find("TextInput", "testId", "field_reading").has_value());
}

// Mutations, one row each: drop the `into` rule; drop the member lookup; drop the `derive` rule; drop the `with` rule.
TEST_CASE("definition form: the loader checks what it can know before the record exists",
          "[ui][interpreter][forms][definition-values]") {
    morph::ui::Catalog const catalog = definitionCatalog();
    auto const refusalOf = [&catalog](std::string const& text) {
        auto loaded = morph::ui::loadDocumentText(text, morph::ui::LoadOptions{.catalog = catalog});
        return loaded ? std::string{} : loaded.error().message();
    };
    auto const replaced = [](std::string_view piece, std::string_view with) {
        std::string text = resultScreen();
        auto const at = text.find(piece);
        REQUIRE(at != std::string::npos);
        text.replace(at, piece.size(), with);
        return text;
    };
    CHECK_THAT(refusalOf(replaced(R"("into": "values", )", "")),
               Catch::Matchers::ContainsSubstring("names the action member its values go"));
    CHECK_THAT(refusalOf(replaced(R"("into": "values")", R"("into": "result")")),
               Catch::Matchers::ContainsSubstring("`result` is not a member of `Lims_SaveResult`"));
    CHECK_THAT(refusalOf(resultScreen(R"(, "derive": "Lims_SaveResult")")),
               Catch::Matchers::ContainsSubstring("takes no `derive`"));
    CHECK_THAT(refusalOf(replaced(R"("schema": { "ref": "definition" }, "into": "values", )", "")),
               Catch::Matchers::ContainsSubstring("give the `schema`"));
    CHECK(refusalOf(resultScreen()).empty());
}

namespace {

/// @p text with its first @p piece replaced by @p with.
std::string replacedIn(std::string text, std::string_view piece, std::string_view with) {
    auto const at = text.find(piece);
    REQUIRE(at != std::string::npos);
    text.replace(at, piece.size(), with);
    return text;
}

}  // namespace

// Mutations: drop the `erase(into)` (the body carries two `values`); drop the non-record report.
TEST_CASE("definition form: `with` read at submit reports a value that is not a record, or one naming `into`",
          "[ui][interpreter][forms][definition-values]") {
    SECTION("a member named like `into` is reported and left out") {
        Harness h{definitionCatalog()};
        auto const screen = h.mount(replacedIn(resultScreen(), R"({ "obj": { "sampleId": 7 } })",
                                               R"({ "obj": { "sampleId": 7, "values": 1 } })"));
        h.backend.edit(h.byTestId("TextInput", "field_reading"), "7.12");
        h.settle();
        CHECK(
            lastBody(h) ==
            R"({"sampleId":7,"values":{"definition":"ph","version":1,"fields":{"reading":{"num":712,"den":100,"dp":2}}}})");
        REQUIRE(h.diagnostics.size() == 1U);
        CHECK_THAT(h.diagnostics.front().message(), Catch::Matchers::ContainsSubstring("holds the form's values"));
    }
    SECTION("a value that is not a record is reported, and the call carries the values alone") {
        Harness h{definitionCatalog()};
        auto const screen = h.mount(replacedIn(resultScreen(), R"({ "obj": { "sampleId": 7 } })", "5"));
        h.backend.edit(h.byTestId("TextInput", "field_reading"), "7.12");
        h.settle();
        CHECK(lastBody(h) ==
              R"({"values":{"definition":"ph","version":1,"fields":{"reading":{"num":712,"den":100,"dp":2}}}})");
        REQUIRE(h.diagnostics.size() == 1U);
        CHECK_THAT(h.diagnostics.front().message(), Catch::Matchers::ContainsSubstring("this value is not one"));
    }
}

// Mutation: build the form once per element and reuse it on remount (the analyst field stays after the remount).
TEST_CASE("definition form: mounting the form again builds it from the record present then",
          "[ui][interpreter][forms][definition-values]") {
    std::string const screen = R"({
  "vocab": "ui/1", "id": "remount",
  "models": { "sample": { "type": "Lims_SampleModel" } },
  "state": { "definition": { "init": )" +
                               phV1Record() + R"( }, "shown": { "init": true } },
  "view": { "kind": "column", "children": [
    { "kind": "switch", "on": { "ref": "shown" }, "cases": [ { "when": true, "children": [
      { "kind": "form", "id": "res", "model": "sample", "action": "Lims_SaveResult",
        "schema": { "ref": "definition" }, "into": "values" } ] } ] },
    { "kind": "button", "testId": "v2", "label": "v2",
      "onClick": { "set": "definition", "value": { "lit": { "definition": "ph", "version": 2, "schema": )" +
                               std::string{kPhV2} + R"( } } } },
    { "kind": "button", "testId": "hide", "label": "hide", "onClick": { "set": "shown", "value": false } },
    { "kind": "button", "testId": "show", "label": "show", "onClick": { "set": "shown", "value": true } } ] }
})";
    Harness h{definitionCatalog()};
    auto const mounted = h.mount(screen);
    CHECK(h.backend.find("TextInput", "testId", "field_analyst").has_value());
    h.backend.click(h.byTestId("Button", "v2"));
    h.settle();
    CHECK(h.backend.find("TextInput", "testId", "field_analyst").has_value());
    h.backend.click(h.byTestId("Button", "hide"));
    h.settle();
    h.backend.click(h.byTestId("Button", "show"));
    h.settle();
    CHECK(h.diagnostics.empty());
    CHECK_FALSE(h.backend.find("TextInput", "testId", "field_analyst").has_value());
    h.backend.edit(h.byTestId("TextInput", "field_reading"), "7.1");
    h.settle();
    CHECK(lastBody(h) ==
          R"({"values":{"definition":"ph","version":2,"fields":{"reading":{"num":71,"den":10,"dp":1}}}})");
}

// Mutations: drop the `unordered` report (the record case reports nothing); sort the text schema's properties by
// name in the reader (`zeta` is drawn after `alpha`).
TEST_CASE("definition form: a schema as text keeps its field order; a record schema without x-order is reported",
          "[ui][interpreter][forms][definition-values]") {
    constexpr std::string_view kUnordered =
        R"({"type":"object","properties":{"zeta":{"type":"string"},"alpha":{"type":"string"}}})";
    std::string quoted;
    REQUIRE_FALSE(glz::write_json(std::string{kUnordered}, quoted));
    SECTION("text") {
        Harness h{definitionCatalog()};
        auto const screen =
            h.mount(resultScreen({}, R"({ "lit": { "definition": "ph", "version": 1, "schema": )" + quoted + " } }"));
        CHECK(h.diagnostics.empty());
        CHECK(h.byTestId("TextInput", "field_zeta") < h.byTestId("TextInput", "field_alpha"));
    }
    SECTION("record") {
        Harness h{definitionCatalog()};
        auto const screen = h.mount(resultScreen(
            {}, R"({ "lit": { "definition": "ph", "version": 1, "schema": )" + std::string{kUnordered} + " } }"));
        REQUIRE(h.diagnostics.size() == 1U);
        CHECK_THAT(h.diagnostics.front().message(), Catch::Matchers::ContainsSubstring("keeps no property order"));
        CHECK(h.backend.find("TextInput", "testId", "field_zeta").has_value());
    }
}

// Mutation: accept a definition with a read-only field (the form is built).
TEST_CASE("definition form: a definition with a read-only field builds no form",
          "[ui][interpreter][forms][definition-values]") {
    constexpr std::string_view kReadOnly =
        R"({"type":"object","properties":{"total":{"type":"integer","x-readonly":true}}})";
    Harness h{definitionCatalog()};
    auto const screen = h.mount(resultScreen(
        {}, R"({ "lit": { "definition": "ph", "version": 1, "schema": )" + std::string{kReadOnly} + " } }"));
    REQUIRE(h.diagnostics.size() == 1U);
    CHECK_THAT(h.diagnostics.front().message(), Catch::Matchers::ContainsSubstring("calculated, read-only"));
    CHECK_FALSE(h.backend.find("TextInput", "testId", "field_total").has_value());
}

// Mutation: drop the DefinitionValues-shape test of `into` in the loader (`sampleId` is accepted).
TEST_CASE("definition form: `into` must name a DefinitionValues member",
          "[ui][interpreter][forms][definition-values]") {
    auto loaded =
        morph::ui::loadDocumentText(replacedIn(resultScreen(), R"("into": "values")", R"("into": "sampleId")"),
                                    morph::ui::LoadOptions{.catalog = definitionCatalog()});
    REQUIRE_FALSE(loaded);
    CHECK_THAT(loaded.error().message(), Catch::Matchers::ContainsSubstring("is not a DefinitionValues"));
}

namespace {

struct Record {
    std::string_view what;
    std::string_view members;  // The definition record's members, as JSON.
    std::string_view says;     // What the report holds; empty for a record that builds the form.
};

constexpr std::string_view kNamesDefinition = "names its `definition` by a text of 1 to";
constexpr std::string_view kNamesVersion = "gives its `version` as a whole number";
constexpr std::string_view kNamesSchema = "gives its `schema` as a record or JSON text";
constexpr std::string_view kNamesKind = "of a kind a definition form does not take";
constexpr std::string_view kNamesOrder = "keeps no property order";

constexpr std::array kRecords{
    Record{"no id", R"("version":1,"schema":{"properties":{"a":{"type":"string"}}})", kNamesDefinition},
    Record{"a number id", R"("definition":1,"version":1,"schema":{"properties":{"a":{"type":"string"}}})",
           kNamesDefinition},
    Record{"an empty id", R"("definition":"","version":1,"schema":{"properties":{"a":{"type":"string"}}})",
           kNamesDefinition},
    Record{"no version", R"("definition":"d","schema":{"properties":{"a":{"type":"string"}}})", kNamesVersion},
    Record{"a text version", R"("definition":"d","version":"1","schema":{"properties":{"a":{"type":"string"}}})",
           kNamesVersion},
    Record{"a version below 0", R"("definition":"d","version":-1,"schema":{"properties":{"a":{"type":"string"}}})",
           kNamesVersion},
    Record{"a version past 32 bits",
           R"("definition":"d","version":4294967296,"schema":{"properties":{"a":{"type":"string"}}})", kNamesVersion},
    Record{"the largest version",
           R"("definition":"d","version":4294967295,"schema":{"properties":{"a":{"type":"string"}}})", ""},
    Record{"no schema", R"("definition":"d","version":1)", kNamesSchema},
    Record{"a number schema", R"("definition":"d","version":1,"schema":3)", kNamesSchema},
    Record{"one property needs no order", R"("definition":"d","version":1,"schema":{"properties":{"a":{}}})", ""},
    Record{"two in order",
           R"("definition":"d","version":1,"schema":{"properties":{"a":{"x-order":1},"b":{"x-order":0}}})", ""},
    Record{"a property that is no schema", R"("definition":"d","version":1,"schema":{"properties":{"a":true,"b":{}}})",
           "must be a JSON object"},
    Record{"an object inside without order",
           R"("definition":"d","version":1,"schema":{"properties":{"a":{"type":"object","properties":)"
           R"({"x":{"type":"string"},"y":{"type":"string"}}}}})",
           kNamesKind},
    Record{"rows without order",
           R"("definition":"d","version":1,"schema":{"properties":{"a":{"type":"array","items":)"
           R"({"type":"object","properties":{"x":{"type":"string"},"y":{"type":"string"}}}}}})",
           kNamesKind},
    Record{"rows in order",
           R"("definition":"d","version":1,"schema":{"properties":{"a":{"type":"array","items":{"type":"object",)"
           R"("properties":{"x":{"type":"string","x-order":0},"y":{"type":"string","x-order":1}}}}}})",
           ""},
    Record{"a named schema without order",
           R"("definition":"d","version":1,"schema":{"$defs":{"P":{"type":"object","properties":)"
           R"({"x":{"type":"string"},"y":{"type":"string"}}}},"properties":{"a":{"$ref":"#/$defs/P"}}})",
           kNamesKind},
    Record{"an unused named schema without order",
           R"("definition":"d","version":1,"schema":{"$defs":{"P":{"type":"object","properties":)"
           R"({"x":{"type":"string"},"y":{"type":"string"}}}},"properties":{"a":{"type":"string"}}})",
           kNamesOrder},
    Record{"an unused named schema in order",
           R"("definition":"d","version":1,"schema":{"$defs":{"P":{"type":"object","properties":)"
           R"({"x":{"type":"string"}}},"Q":{"anyOf":[{"type":"null"}]}},"properties":{"a":{"type":"string"}}})",
           ""},
    Record{"an unused named choice of schemas without order",
           R"("definition":"d","version":1,"schema":{"$defs":{"P":{"anyOf":[{"type":"object","properties":)"
           R"({"x":{"type":"string"},"y":{"type":"string"}}}]}},"properties":{"a":{"type":"string"}}})",
           kNamesOrder},
    Record{"an unused named list of objects without order",
           R"("definition":"d","version":1,"schema":{"$defs":{"P":{"type":"array","items":{"type":"object",)"
           R"("properties":{"x":{"type":"string"},"y":{"type":"string"}}}}},"properties":{"a":{"type":"string"}}})",
           kNamesOrder},
    Record{"a named schema in order",
           R"("definition":"d","version":1,"schema":{"$defs":{"P":{"type":"object","properties":)"
           R"({"x":{"type":"string"}}}},"properties":{"a":{"$ref":"#/$defs/P"}}})",
           ""},
    Record{"a nullable object without order",
           R"("definition":"d","version":1,"schema":{"properties":{"a":{"anyOf":[{"type":"object","properties":)"
           R"({"x":{"type":"string"},"y":{"type":"string"}}},{"type":"null"}]}}})",
           kNamesKind},
    Record{"a nullable object in order",
           R"("definition":"d","version":1,"schema":{"properties":{"a":{"oneOf":[{"type":"object","properties":)"
           R"({"x":{"type":"string"}}},{"type":"null"}]}}})",
           ""},
};

}  // namespace

// Mutations: in `runtimeDefinition`, accept an empty id; in `everyPropertyOrdered`, skip `$defs`, the branches of a
// nullable object, or the items of an array.
TEST_CASE("definition form: each way a record gives no definition, or loses the order of its fields, is reported",
          "[ui][interpreter][forms][definition-values]") {
    for (Record const& record : kRecords) {
        INFO(record.what);
        Harness h{definitionCatalog()};
        auto const screen = h.mount(resultScreen({}, R"({ "lit": { )" + std::string{record.members} + " } }"));
        std::string const said = h.diagnostics.empty() ? std::string{} : h.diagnostics.front().message();
        INFO(said);
        if (record.says.empty()) {
            CHECK_THAT(said, !Catch::Matchers::ContainsSubstring("the form's `schema`"));
            CHECK_THAT(said, !Catch::Matchers::ContainsSubstring(std::string{kNamesOrder}));
        } else {
            CHECK_THAT(said, Catch::Matchers::ContainsSubstring(std::string{record.says}));
        }
    }
}

// NOLINTEND(modernize-use-designated-initializers)
