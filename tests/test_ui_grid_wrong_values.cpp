// SPDX-License-Identifier: Apache-2.0

// The expressions of tables over a form, given values of every shape by the application: the grid shows and takes what
// it can, and shows what it did before once the value is right again.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <memory>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/value.hpp>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "grid_test_support.hpp"
#include "ui_table_support.hpp"

namespace {

namespace ui = morph::ui;
using morph::ui::testing::TableHarness;

// An application value a document reads as `{"host": name}`, and one that is right for its place.
struct Fact {
    std::string_view name;
    std::string_view right;
};

struct Screen {
    std::string_view action;
    std::string_view schema;
    std::string_view table;
    std::string_view prefill;
    std::vector<Fact> facts;
};

Screen rowsScreen() {
    return {
        .action = "Lims_RecordRows",
        .schema = R"({"type":"object","title":"Rows","properties":{
          "rows":{"type":"array","title":"Rows","x-order":0,"items":{"type":"object","properties":{
            "mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":3,"ExtUnits":{"unitAscii":"kg"},
                    "x-unitAlternatives":[{"id":"g","decimals":0,"num":1,"den":1000}],"x-order":0},
            "choice":{"enum":["low","high",null],"title":"Choice","x-order":1},
            "note":{"type":["string","null"],"title":"Note","x-order":2}}}}}})",
        .table = R"({"kind":"table","id":"grid","testId":"t","form":"rec","field":"rows","selectionMode":"cells",
          "selection":{"host":"selection"},"sort":{"host":"sort"},"layout":{"host":"layout"},
          "onSelectionChange":[],"onSortChange":[],"onLayoutChange":[],"onFiltersChange":[],"onActivate":[],
          "headerMenu":[{"label":{"host":"menu.label"},"onClick":[]}],
          "cellMenu":[{"label":{"host":"menu.label"},"checked":{"host":"menu.checked"},"onClick":[]}],
          "columns":[
            {"id":"mass","field":"mass","label":{"host":"label"},"width":{"host":"width"},"sortable":true,
             "decimals":{"host":"decimals"},"unit":{"host":"unit"},"readonly":{"host":"readonly"},
             "tone":{"host":"tone"},"tooltip":{"host":"tooltip"}},
            {"id":"choice","field":"choice","label":"Choice","options":{"host":"options"},"filterable":true},
            {"id":"note","field":"note","label":"Note","placeholder":{"host":"placeholder"},"filterable":true},
            {"id":"sum","label":"Shown","value":{"host":"shown"}}]})",
        .prefill = R"({"rows":[{"mass":{"num":5,"den":2,"dp":3},"note":"b"},{"choice":"low","note":"a"},{}]})",
        .facts = {{.name = "selection", .right = "null"},
                  {.name = "sort", .right = R"([{"column":"mass","direction":"asc"}])"},
                  {.name = "layout", .right = R"([{"id":"note"},{"id":"mass"},{"id":"choice"},{"id":"sum"}])"},
                  {.name = "menu.label", .right = R"("Entry")"},
                  {.name = "menu.checked", .right = "true"},
                  {.name = "label", .right = R"("Mass")"},
                  {.name = "width", .right = "12"},
                  {.name = "decimals", .right = "2"},
                  {.name = "unit", .right = R"("g")"},
                  {.name = "readonly", .right = "false"},
                  {.name = "tone", .right = R"("warn")"},
                  {.name = "tooltip", .right = R"("tip")"},
                  {.name = "options", .right = R"([{"value":"low","label":"Low"},{"value":"high","label":"High"}])"},
                  {.name = "placeholder", .right = R"("-")"},
                  {.name = "shown", .right = "7"}},
    };
}

Screen fixedScreen() {
    return {
        .action = "Lims_SetLimits",
        .schema = morph::test::grid::kSetLimits,
        .table = R"({"kind":"table","id":"grid","testId":"t","form":"rec","selectionMode":"cells",
          "selection":{"host":"selection"},"onSelectionChange":[],
          "columns":[{"id":"min","label":{"host":"label"},"width":{"host":"width"}},{"id":"max","label":"Max"}],
          "layoutRows":[
            {"key":"density","label":{"host":"row.label"},
             "cells":{"min":{"field":"limits.density.min","decimals":{"host":"decimals"},"unit":{"host":"unit"},
                             "readonly":{"host":"readonly"},"placeholder":{"host":"placeholder"}},
                      "max":{"field":"limits.density.max"}}},
            {"key":"count","label":"Count","cells":{"min":{"field":"limits.count"},"max":{"value":{"host":"shown"}}}},
            {"forEach":"specimens","rows":[{"key":"mass","label":{"host":"row.label"},
             "cells":{"min":{"field":"mass","readonly":{"host":"readonly"}}}}]}]})",
        .prefill = R"({"limits":{"count":4},"specimens":[{},{}]})",
        .facts = {{.name = "selection", .right = "null"},
                  {.name = "label", .right = R"("Min")"},
                  {.name = "width", .right = "12"},
                  {.name = "row.label", .right = R"("Density")"},
                  {.name = "decimals", .right = "2"},
                  {.name = "unit", .right = "null"},
                  {.name = "readonly", .right = "false"},
                  {.name = "placeholder", .right = R"("-")"},
                  {.name = "shown", .right = "7"}},
    };
}

ui::Value valueOf(std::string_view json) {
    auto const parsed = ui::parseJson(json);
    REQUIRE(parsed.has_value());
    auto value = ui::valueFromJson(*parsed);
    REQUIRE(value.has_value());
    return std::move(*value);
}

// The screen without the numbers of its widgets, which a part built again has new ones of.
std::string shown(TableHarness const& h) {
    static std::regex const numbers{"#[0-9]+"};
    return std::regex_replace(h.backend.dump(), numbers, "#");
}

}  // namespace

// Mutation: read the column of a grid's `sort` key as a text without asking whether it is one.
TEST_CASE("wrong values: a table over a form shows what it can of a value of another shape, and recovers",
          "[ui][grid][interpreter][wrong-values]") {
    Screen const screen = GENERATE(rowsScreen(), fixedScreen());
    CAPTURE(screen.action);
    TableHarness h;
    ui::testing::addAction(h, std::string{screen.action}, std::string{screen.schema},
                           ui::ActionInfo{.modelType = "Lims_SampleModel"});
    ui::ValueRecord right;
    for (Fact const& fact : screen.facts) {
        right.insert_or_assign(std::string{fact.name}, valueOf(fact.right));
    }
    h.session.setHostValues(right);
    auto const mounted =
        h.mount(R"({"vocab":"ui/1","id":"s","models":{"sample":{"type":"Lims_SampleModel"}},
      "view":{"kind":"column","children":[{"kind":"form","id":"rec","model":"sample","action":")" +
                std::string{screen.action} + R"(","submit":"explicit"},)" + std::string{screen.table} + "]}}");
    ui::testing::elementOf(*mounted, "rec").form->prefill(screen.prefill);
    h.settle();
    int const table = h.byTestId("Table", "t");
    std::string const before = shown(h);
    for (Fact const& fact : screen.facts) {
        CAPTURE(fact.name);
        for (std::string_view const wrong :
             {"null", "true", "0", "-1", "30", "1000000000000", R"("")", R"("x")", R"("kg")",
              R"({"num":5,"den":2,"dp":1})", "[]", R"(["a",1,null,"low"])", R"({"a":1})",
              R"([{"column":"none","direction":"asc"},{"column":"note","direction":"up"},{"column":3},4])",
              R"([{"id":"note","width":-4},{"id":"none"},{"id":3},5])", R"([{"value":"mid"},{"label":"no value"}])",
              R"({"anchor":{"key":"count","column":"min"},"focus":{"key":"none","column":"max"}})",
              R"({"anchor":{"key":7,"column":"none"},"focus":3})"}) {
            CAPTURE(wrong);
            ui::ValueRecord values = right;
            values.insert_or_assign(std::string{fact.name}, valueOf(wrong));
            h.session.setHostValues(std::move(values));
            h.settle();
            REQUIRE(h.probe.count(morph::reactive::detail::site::kEffectThrew) == 0);
            REQUIRE(h.backend.exists(table));
            h.session.setHostValues(right);
            h.settle();
            REQUIRE(shown(h) == before);
        }
    }
}
