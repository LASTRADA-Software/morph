// SPDX-License-Identifier: Apache-2.0

// An amount through every place that writes it as text and reads it back: a form's field, a grid's cell, the
// clipboard, a filter, a model table's cell edit, and the body that is sent. Each case runs every amount in a locale
// with a decimal point and two with a decimal comma, and in the field's canonical unit and its second one.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/forms/engine/form_session.hpp>
#include <morph/table/data_source.hpp>
#include <morph/table/description.hpp>
#include <morph/table/edits.hpp>
#include <morph/ui/expression.hpp>
#include <morph/ui/grid_sources.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/value.hpp>
#include <morph/util/rational.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "grid_test_support.hpp"
#include "ui_table_model_support.hpp"
#include "ui_table_support.hpp"

namespace {

namespace ui = morph::ui;
using morph::math::Rational;
using morph::ui::testing::addAction;
using morph::ui::testing::chooseMenu;
using morph::ui::testing::clickFilter;
using morph::ui::testing::elementOf;
using morph::ui::testing::replyDescribe;
using morph::ui::testing::replyPage;
using morph::ui::testing::TableHarness;
using morph::ui::testing::value;
using table_model_support::chooseOption;
using table_model_support::pressButton;
using table_model_support::typeInto;

constexpr std::array<std::string_view, 3> kLocales{"en", "de", "fr"};

// The units a mass is entered in: the canonical one, then its alternative.
constexpr std::array<std::string_view, 2> kUnits{"kg", "g"};

// Amounts whose text a reader can get wrong: grouped thousands, a third of the digits after the separator (a
// thousands group in the other notation), trailing zeros, no whole part, a sign, and zero.
struct Amount {
    std::string_view mass;  // in kg, at most the three places a mass has
    std::string_view sum;   // at most the two places a sum has
};
constexpr std::array kAmounts{Amount{.mass = "1.234", .sum = "1.23"},
                              Amount{.mass = "1234.5", .sum = "1234.5"},
                              Amount{.mass = "1234567.891", .sum = "-0.05"},
                              Amount{.mass = "-1234.567", .sum = "-1234567.89"},
                              Amount{.mass = "0.005", .sum = "0.1"},
                              Amount{.mass = "1000", .sum = "1000"},
                              Amount{.mass = "0", .sum = "0"},
                              Amount{.mass = "100.1", .sum = "100.25"}};

Rational rational(std::string_view decimal) { return morph::table::parseDecimal(decimal).value(); }

// An amount as a body holds it.
std::string wire(Rational const& amount) {
    return R"({"num":)" + std::to_string(amount.numerator) + R"(,"den":)" + std::to_string(amount.denominator) +
           R"(,"dp":)" + std::to_string(amount.decimalPlaces.value) + "}";
}
std::string wire(std::string_view decimal) { return wire(rational(decimal)); }

// A session's formatting in a locale. The locale table has no French row, so its separators are the application's: a
// decimal comma, and groups set apart by a narrow no-break space.
ui::FormatContext formatIn(std::string_view locale) {
    ui::FormatContext format = ui::testing::formatFor(locale);
    if (locale == "fr") {
        format.numeric.decimalSeparator = ",";
        format.numeric.groupSeparator = "\xE2\x80\xAF";
    }
    return format;
}

// An amount as a user of the locale types it.
std::string spelled(std::string_view locale, std::string_view decimal) {
    std::string out{decimal};
    if (locale != "en") {
        std::ranges::replace(out, '.', ',');
    }
    return out;
}

// The amount a body holds at a member of one of its rows.
Rational amountAt(std::string_view body, std::size_t row, std::string_view member) {
    ui::Value const read = value(body);
    ui::Value const* const rows = read.field("rows");
    REQUIRE(rows != nullptr);
    REQUIRE(rows->asList() != nullptr);
    ui::Value const* const held = rows->asList()->at(row).field(member);
    INFO(body);
    REQUIRE(held != nullptr);
    if (std::int64_t const* const whole = held->asInt()) {
        return rational(std::to_string(*whole));
    }
    REQUIRE(held->asDecimal() != nullptr);
    return held->asDecimal()->value;
}

// A record of weighings: a mass in kg or g and a sum with no unit.
constexpr std::string_view kWeighings = R"({"type":"object","x-submitMode":"explicit","properties":{
  "rows":{"type":"array","title":"Rows","x-order":0,"items":{"type":"object","properties":{
    "mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":3,"x-order":0,
            "ExtUnits":{"unitAscii":"kg","unitUnicode":"kg"},
            "x-unitAlternatives":[{"id":"g","display":"g","decimals":0,"num":1,"den":1000}]},
    "sum":{"type":["object","null"],"title":"Sum","x-decimalPlaces":2,"x-order":1}}}}}})";

constexpr std::size_t kMass = 0;
constexpr std::size_t kSum = 1;

// A screen: the record's grid `g` and its form `rec`, which a button saves, and a table `t` over the same
// two columns whose rows are of state.
std::string screenOf(std::string_view items, bool grouping) {
    return R"({"vocab":"ui/1","id":"weighings","models":{"sample":{"type":"Lims_SampleModel"}},
      "state":{"items":{"init":{"lit":[)" +
           std::string{items} + R"(]}}},
      "view":{"kind":"column","children":[
        {"kind":"form","id":"rec","model":"sample","action":"Lims_RecordWeighings","submit":"explicit"},
        {"kind":"table","id":"g","testId":"g","form":"rec","field":"rows",
         "columns":[{"id":"mass","field":"mass"},{"id":"sum","field":"sum"}]},
        {"kind":"table","id":"t","testId":"t","rows":{"ref":"items"},"key":{"row":"id"},
         "selectionMode":"multiple","columns":[{"id":"mass","label":"Mass"},{"id":"sum","label":"Sum","decimals":2,"grouping":)" +
           (grouping ? "true" : "false") + R"(}]}]}})";
}

struct Weighings {
    TableHarness h;
    std::unique_ptr<ui::Screen> screen;
    morph::forms::FormSession* form = nullptr;

    explicit Weighings(std::string_view locale, std::string_view items = "", bool grouping = false) {
        addAction(h, "Lims_RecordWeighings", std::string{kWeighings}, ui::ActionInfo{.modelType = "Lims_SampleModel"});
        ui::FormatContext format = formatIn(locale);
        for (auto const& [id, base] : {std::pair{"kg", "1"}, std::pair{"g", "0.001"}}) {
            format.units.insert_or_assign(
                id, ui::UnitInfo{.canonical = "kg", .toCanonical = rational(base), .display = {}});
        }
        h.session.setFormatting(format);
        screen = h.mount(screenOf(items, grouping));
        h.settle();
        form = elementOf(*screen, "rec").form.get();
    }

    // Loads a record of these rows.
    void load(std::string_view rows) {
        form->prefill(R"({"rows":[)" + std::string{rows} + "]}");
        h.settle();
    }
    morph::forms::FieldState& field(std::size_t row, std::string_view member) {
        return form->field("rows[" + std::to_string(row) + "]." + std::string{member});
    }
    // Enters a row's mass in one of its units.
    void enterIn(std::size_t row, std::size_t unit) {
        field(row, "mass").switchUnit(unit);
        h.settle();
    }
    // The body a save sends.
    std::string save() {
        std::size_t const before = h.dispatcher.count("Lims_RecordWeighings");
        form->submit();
        h.settle();
        REQUIRE(h.dispatcher.count("Lims_RecordWeighings") == before + 1);
        std::size_t const call = h.dispatcher.last("Lims_RecordWeighings");
        std::string body = h.dispatcher.calls.at(call).body;
        h.reply(call, "{}");
        return body;
    }
    [[nodiscard]] int table(std::string_view testId) const { return h.byTestId("Table", testId); }
    // The keys a table shows, of the first @p rows.
    std::vector<std::int64_t> shown(std::string_view testId, std::int64_t rows) {
        std::vector<std::int64_t> keys;
        for (std::int64_t key = 1; key <= rows; ++key) {
            if (h.backend.tableRow(table(testId), ui::Key{key}).has_value()) {
                keys.push_back(key);
            }
        }
        return keys;
    }
    // Copies a cell of a table and pastes it into a cell of the grid.
    std::string copyInto(std::string_view from, std::size_t row, std::size_t column, std::size_t intoRow,
                         std::size_t intoColumn) {
        h.backend.clickCell(table(from), row, column);
        h.settle();
        h.backend.press(table(from), "Ctrl+C");
        h.settle();
        std::string copied = h.backend.clipboardText();
        h.backend.clickCell(table("g"), intoRow, intoColumn);
        h.settle();
        h.backend.press(table("g"), "Ctrl+V");
        h.settle();
        return copied;
    }
    // Replaces a grid cell's text as a user does, then leaves the cell.
    void retype(std::size_t row, std::size_t column, std::string const& text) {
        h.backend.clickCell(table("g"), row, column);
        h.settle();
        h.backend.typeInto(table("g"), text);
        h.settle();
        h.backend.press(table("g"), "Tab");
        h.settle();
    }
};

std::string rowOf(std::string_view mass, std::string_view sum) {
    return R"({"mass":)" + wire(mass) + R"(,"sum":)" + wire(sum) + "}";
}

// Runs a case for every locale, unit and amount.
template <typename Case>
void everyAmount(Case const& run) {
    for (std::string_view const locale : kLocales) {
        for (std::size_t unit = 0; unit < kUnits.size(); ++unit) {
            for (Amount const& amount : kAmounts) {
                INFO(locale << ", in " << kUnits.at(unit) << ": " << amount.mass << " kg, " << amount.sum);
                run(locale, unit, amount);
            }
        }
    }
}

// The table's row of state: an amount in one of the units.
std::string stateRow(int id, Rational const& mass, std::string_view unit, std::string_view sum) {
    std::string held = wire(mass);
    held.insert(held.size() - 1, R"(,"unit":")" + std::string{unit} + "\"");
    return R"({"id":)" + std::to_string(id) + R"(,"mass":)" + held + R"(,"sum":)" + wire(sum) + "}";
}

// A mass of @p kg in one of the units, at the unit's places: a gram has none.
Rational massIn(std::size_t unit, std::string_view kg) {
    Rational mass = unit == 0 ? rational(kg) : rational(kg) * rational("1000");
    mass.decimalPlaces = morph::math::DecimalPlaces{unit == 0 ? 3U : 0U};
    return mass;
}

// The amount one last place above.
std::string above(std::string_view decimal, std::string_view place) {
    return wire(rational(decimal) + rational(place));
}

// A model's table in a locale, whose `mass` (a decimal of two places) and `weight` (kg or g per cell) are edited in
// the cell: row 1 holds an amount, row 2 none.
struct EditedAmounts {
    TableHarness h;
    std::unique_ptr<ui::Screen> screen;

    EditedAmounts(std::string_view locale, std::size_t unit, Amount const& amount) {
        table_model_support::addEditActions(h);
        h.session.setFormatting(formatIn(locale));
        screen = h.mount(
            R"({"vocab":"ui/1","id":"samples","models":{"sample":{"type":"Lims_SampleModel"}},)"
            R"("view":{"kind":"column","children":[{"kind":"table","id":"t","testId":"t","model":"sample","table":"samples",)"
            R"("columns":[{"id":"mass"},{"id":"weight"}]}]}})");
        table::TableDescription const description = morph::test::grid::specimenTableDescription();
        replyDescribe(h, description);
        std::string columns;
        std::string held;
        std::string blank;
        for (std::string const& column : ui::testing::lastQuery(h).columns.value_or(std::vector<std::string>{})) {
            std::string const comma = columns.empty() ? "" : ",";
            columns += comma + "\"" + column + "\"";
            blank += comma + (column == "key" ? "2" : "null");
            held += comma + (column == "key"      ? "1"
                             : column == "mass"   ? cell(rational(amount.sum))
                             : column == "weight" ? cell(massIn(unit, amount.mass), kUnits.at(unit))
                                                  : "null");
        }
        replyPage(h, R"({"revision":")" + description.revision + R"(","columns":[)" + columns +
                         R"(],"keys":[1,2],"rows":[[)" + held + "],[" + blank + R"(]],"total":2,"offset":0})");
    }

    // A cell as a page writes it.
    static std::string cell(Rational const& amount, std::string_view unit = {}) {
        std::string out = "[" + std::to_string(amount.numerator) + "," + std::to_string(amount.denominator);
        return out + (unit.empty() ? "]" : ",\"" + std::string{unit} + "\"]");
    }
    [[nodiscard]] int table() const { return h.byTestId("Table", "t"); }
    void press(std::string const& chord) {
        h.backend.press(table(), chord);
        h.settle();
    }
    // The amount the latest row edit sends for a member of row 2.
    [[nodiscard]] Rational sent(std::string_view member) const {
        REQUIRE(h.dispatcher.count("Lims_EditSpecimenRow") > 0);
        std::string const& body = h.dispatcher.calls.at(h.dispatcher.last("Lims_EditSpecimenRow")).body;
        INFO(body);
        ui::Value const read = value(body);
        REQUIRE((read.field("key") != nullptr && *read.field("key") == ui::Value{std::int64_t{2}}));
        REQUIRE(read.field("values") != nullptr);
        ui::Value const* const amount = read.field("values")->field(member);
        REQUIRE(amount != nullptr);
        REQUIRE(amount->asDecimal() != nullptr);
        return amount->asDecimal()->value;
    }
};

}  // namespace

// Mutation: `FieldState::switchUnit` converts the draft with the default separators; a typed `1,234` becomes 1234.
TEST_CASE("amounts: a loaded amount is saved as it was loaded, untouched, typed again or in the other unit",
          "[ui][forms][amounts]") {
    everyAmount([](std::string_view locale, std::size_t unit, Amount const& amount) {
        Weighings w{locale};
        w.load(rowOf(amount.mass, amount.sum));
        w.enterIn(0, unit);
        std::string const untouched = w.save();
        CHECK(amountAt(untouched, 0, "mass") == rational(amount.mass));
        CHECK(amountAt(untouched, 0, "sum") == rational(amount.sum));

        std::string const mass = w.field(0, "mass").draft();
        std::string const sum = w.field(0, "sum").draft();
        INFO("shown as " << mass << " and " << sum);
        w.retype(0, kMass, mass);
        w.retype(0, kSum, sum);
        std::string const typed = w.save();
        CHECK(amountAt(typed, 0, "mass") == rational(amount.mass));
        CHECK(amountAt(typed, 0, "sum") == rational(amount.sum));

        // What was typed, entered in the other unit and back.
        for (std::size_t const next : {1 - unit, unit}) {
            w.enterIn(0, next);
            INFO("then in " << kUnits.at(next) << " as " << w.field(0, "mass").draft());
            CHECK(amountAt(w.save(), 0, "mass") == rational(amount.mass));
        }
    });
}

// Mutation: `copiedText` leaves out the unit of an amount; one copied in kg into a cell in g is saved 1000 times less.
TEST_CASE("amounts: a grid's cell copied into a cell of either unit is saved as the same amount",
          "[ui][grid][clipboard][amounts]") {
    everyAmount([](std::string_view locale, std::size_t unit, Amount const& amount) {
        for (std::size_t into = 0; into < kUnits.size(); ++into) {
            INFO("into a cell in " << kUnits.at(into));
            Weighings w{locale};
            w.load(rowOf(amount.mass, amount.sum) + ",{}");
            w.enterIn(0, unit);
            w.enterIn(1, into);
            INFO("copied as " << w.copyInto("g", 0, kMass, 1, kMass) << " and " << w.copyInto("g", 0, kSum, 1, kSum));
            std::string const body = w.save();
            CHECK(amountAt(body, 1, "mass") == rational(amount.mass));
            CHECK(amountAt(body, 1, "sum") == rational(amount.sum));
        }
    });
}

// Mutation: `operandOf` answers a decimal's shown digits; a value is not found by its own cell.
TEST_CASE("amounts: a grid filtered by a cell's value keeps the rows of that amount alone",
          "[ui][grid][filter][amounts]") {
    everyAmount([](std::string_view locale, std::size_t unit, Amount const& amount) {
        Weighings w{locale};
        w.load(rowOf(amount.mass, amount.sum) + "," + rowOf(amount.mass, amount.sum) + R"(,{"mass":)" +
               above(amount.mass, "0.001") + R"(,"sum":)" + above(amount.sum, "0.01") + "}");
        w.enterIn(0, unit);
        for (std::size_t const column : {kMass, kSum}) {
            INFO("column " << column);
            w.h.backend.chooseCellMenu(w.table("g"), ui::Key{std::int64_t{1}}, column, {"Filter by this value"});
            w.h.settle();
            CHECK(w.shown("g", 3) == std::vector<std::int64_t>{1, 2});
            chooseMenu(w.h, w.table("g"), std::nullopt, {"Clear all filters"});
            CHECK(w.shown("g", 3) == std::vector<std::int64_t>{1, 2, 3});
        }
    });
}

// Mutation: `canonicalOperand` reads the typed text with the default separators; `1,23` finds no row.
TEST_CASE("amounts: a table's filter takes a cell's value from its menu, or typed as the cell shows it",
          "[ui][table][filter][amounts]") {
    everyAmount([](std::string_view locale, std::size_t unit, Amount const& amount) {
        // Row 2 holds the same mass in the other unit.
        std::size_t const other = 1 - unit;
        Weighings w{locale,
                    stateRow(1, massIn(unit, amount.mass), kUnits.at(unit), amount.sum) + "," +
                        stateRow(2, massIn(other, amount.mass), kUnits.at(other), amount.sum) + "," +
                        R"({"id":3,"mass":{"num":1,"den":7,"dp":3,"unit":"kg"},"sum":{"num":1,"den":7,"dp":2}})",
                    true};
        int const table = w.table("t");
        for (std::size_t const column : {kMass, kSum}) {
            std::string const shown = ui::testing::cellText(w.h, 1, column == kMass ? "mass" : "sum");
            INFO("column " << column << " shows " << shown);
            w.h.backend.chooseCellMenu(table, ui::Key{std::int64_t{1}}, column, {"Filter by this value"});
            w.h.settle();
            CHECK(w.shown("t", 3) == std::vector<std::int64_t>{1, 2});
            chooseMenu(w.h, table, std::nullopt, {"Clear all filters"});

            clickFilter(w.h, table, column);
            chooseOption(w.h, "table_filter_op_1", "=");
            typeInto(w.h, "table_filter_operand_1", shown);
            pressButton(w.h, "table_filter_apply");
            CHECK(w.shown("t", 3) == std::vector<std::int64_t>{1, 2});
            chooseMenu(w.h, table, std::nullopt, {"Clear all filters"});
            CHECK(w.shown("t", 3) == std::vector<std::int64_t>{1, 2, 3});
        }
    });
}

// Mutation: `takePasted` drops the unit the text names without switching the cell to it.
TEST_CASE("amounts: a table's cell copied into a grid is saved as the same amount",
          "[ui][table][clipboard][amounts]") {
    everyAmount([](std::string_view locale, std::size_t unit, Amount const& amount) {
        for (std::size_t into = 0; into < kUnits.size(); ++into) {
            INFO("into a cell in " << kUnits.at(into));
            Weighings w{locale, stateRow(1, massIn(unit, amount.mass), kUnits.at(unit), amount.sum)};
            w.load("{}");
            w.enterIn(0, into);
            w.h.backend.selectRows(w.table("t"), {ui::Key{std::int64_t{1}}});
            w.h.settle();
            w.h.backend.press(w.table("t"), "Ctrl+C");
            w.h.settle();
            INFO("copied as " << w.h.backend.clipboardText());
            w.h.backend.clickCell(w.table("g"), 0, kMass);
            w.h.settle();
            w.h.backend.press(w.table("g"), "Ctrl+V");
            w.h.settle();
            std::string const body = w.save();
            CHECK(amountAt(body, 0, "mass") == rational(amount.mass));
            CHECK(amountAt(body, 0, "sum") == rational(amount.sum));
        }
    });
}

// Mutation: `pasteField` strips the group separator before it writes the draft.
TEST_CASE("amounts: a grouped amount copied from a table is refused by a grid's cell, and never sent as another",
          "[ui][table][clipboard][amounts]") {
    for (std::string_view const locale : {"en", "de", "fr"}) {
        INFO(locale);
        Weighings w{locale, stateRow(1, rational("1"), "kg", "1234567.89"), true};
        w.load("{}");
        std::string const shown = ui::testing::cellText(w.h, 1, "sum");
        w.h.backend.selectRows(w.table("t"), {ui::Key{std::int64_t{1}}});
        w.h.settle();
        w.h.backend.press(w.table("t"), "Ctrl+C");
        w.h.settle();
        w.h.backend.clickCell(w.table("g"), 0, kMass);
        w.h.settle();
        w.h.backend.press(w.table("g"), "Ctrl+V");
        w.h.settle();
        CHECK(w.field(0, "sum").draft() == shown);
        w.form->submit();
        w.h.settle();
        CHECK(w.h.dispatcher.count("Lims_RecordWeighings") == 0);
    }
}

// Mutation: `ModelGridSource::setSessionFormat` gives the form the default separators; `1,23` is refused.
TEST_CASE("amounts: a model table's cell sends the amount typed into it, and nothing when left as it opened",
          "[ui][table][edit][amounts]") {
    everyAmount([](std::string_view locale, std::size_t unit, Amount const& amount) {
        for (std::string const member : {"mass", "weight"}) {
            Rational const expected = rational(member == "mass" ? amount.sum : amount.mass);
            {
                EditedAmounts e{locale, unit, amount};
                // The editor of an amount with a unit is entered in the field's own, kg.
                std::string const typed = spelled(locale, member == "mass" ? amount.sum : amount.mass);
                INFO(member << " typed as " << typed);
                table_model_support::typeCell(e.h, 1, member, typed);
                CHECK(e.sent(member) == expected);
            }
            {
                // The editor opened on the amount and left as it was changes nothing.
                EditedAmounts e{locale, unit, amount};
                e.h.backend.clickCell(e.table(), 0, ui::testing::columnIndex(e.h, member), true);
                e.h.settle();
                e.press("Tab");
                CHECK(e.h.dispatcher.count("Lims_EditSpecimenRow") == 0);
            }
        }
    });
}
