// SPDX-License-Identifier: Apache-2.0

// The same presses in the filter menus of two tables of the same rows, one filtered here and one by the server's own
// answer to its queries: both menus show the same values, ticks and notes, and both tables the same filter and rows.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <glaze/glaze.hpp>
#include <iterator>
#include <memory>
#include <morph/table/description.hpp>
#include <morph/table/query.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/table_rows.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_table_support.hpp"

namespace {

namespace table = morph::table;
using morph::ui::Key;
using morph::ui::testing::openCalls;
using morph::ui::testing::TableHarness;
using morph::ui::testing::tableOf;

struct Column {
    std::string_view id;
    std::string_view kind;  // as a document names it
    table::ColumnKind held;
};

constexpr std::array kColumns{
    Column{.id = "id", .kind = "integer", .held = table::ColumnKind::Integer},
    Column{.id = "name", .kind = "text", .held = table::ColumnKind::Text},
    Column{.id = "weight", .kind = "decimal", .held = table::ColumnKind::Decimal},
    Column{.id = "day", .kind = "date", .held = table::ColumnKind::Date},
    Column{.id = "done", .kind = "bool", .held = table::ColumnKind::Bool},
};

// 60 rows of a dozen names, in capitals or not, weights of two places, days over two years and a flag; every seventh
// row lacks all but its key.
constexpr std::int64_t kRows = 60;

std::string nameOf(std::int64_t key) {
    static constexpr std::array<std::string_view, 12> kNames{"Anna", "anna",  "Bern", "bern a", "Cato", "cato, d",
                                                             "Dora", "éclat", "Emil", "Fritz",  "10",   "9"};
    return std::string{kNames.at(static_cast<std::size_t>(key * 5) % kNames.size())};
}

std::chrono::sys_days dayOf(std::int64_t key) {
    using namespace std::chrono;
    return sys_days{year{2025} / January / 10} + days{(key * 37) % 500};
}

std::string rowsJson() {
    std::string out = "[";
    for (std::int64_t key = 1; key <= kRows; ++key) {
        out += key == 1 ? "" : ",";
        if (key % 7 == 0) {
            out += std::format(R"({{"id":{}}})", key);
        } else {
            out += std::format(
                R"({{"id":{},"name":"{}","weight":{{"num":{},"den":100,"dp":2}},"day":"{:%F}","done":{}}})", key,
                nameOf(key), (key * 311) % 900, dayOf(key), key % 2 == 0);
        }
    }
    return out + "]";
}

// The model's table over the same rows.
table::ServedTable served() {
    table::ServedTable out;
    out.description.id = "samples";
    out.description.label = "Samples";
    out.description.key = "id";
    std::vector<table::ColumnInfo> infos;
    for (Column const& column : kColumns) {
        table::ColumnInfo const info{.id = std::string{column.id}, .kind = column.held};
        infos.push_back(info);
        out.description.columns.push_back(table::TableColumn{.info = info, .label = std::string{column.id}});
    }
    out.description = table::describe(std::move(out.description));
    auto source = std::make_shared<table::VectorSource>(infos);
    std::vector<table::RowId> keys;
    std::vector<std::vector<table::Cell>> cells;
    for (std::int64_t key = 1; key <= kRows; ++key) {
        keys.emplace_back(key);
        if (key % 7 == 0) {
            cells.push_back({table::Cell{key}, table::Cell{}, table::Cell{}, table::Cell{}, table::Cell{}});
        } else {
            cells.push_back(
                {table::Cell{key}, table::Cell{nameOf(key)},
                 table::Cell{morph::math::Rational{morph::math::Numerator{(key * 311) % 900},
                                                   morph::math::Denominator{100}, morph::math::DecimalPlaces{2}}},
                 table::Cell{std::int64_t{dayOf(key).time_since_epoch().count()}}, table::Cell{key % 2 == 0}});
        }
    }
    source->setRows(std::move(keys), std::move(cells));
    out.source = std::move(source);
    out.services.collator = std::make_shared<morph::ui::ValueRowsCollator>();
    return out;
}

std::string overRows() {
    std::string columns;
    for (Column const& column : kColumns) {
        columns += std::format(R"({}{{"id":"{}","label":"{}","kind":"{}","sortable":true,"filterable":true}})",
                               columns.empty() ? "" : ",", column.id, column.id, column.kind);
    }
    return R"({"vocab":"ui/1","id":"samples","state":{"items":{"init":{"lit":)" + rowsJson() +
           R"(}}},"view":{"kind":"table","id":"list","testId":"list","rows":{"ref":"items"},"key":{"row":"id"},)"
           R"("columns":[)" +
           columns + "]}}";
}

// The two screens, moved together.
class Pair {
public:
    Pair() {
        _screens.at(0) = _here.mount(overRows());
        _screens.at(1) = _there.mount(morph::ui::testing::kModelTable);
        morph::ui::testing::replyDescribe(_there, _served.description);
        settle();
    }

    template <typename Gesture>
    void both(Gesture const& gesture) {
        gesture(_here);
        gesture(_there);
        settle();
    }

    TableHarness& here() { return _here; }
    TableHarness& there() { return _there; }

private:
    void settle() {
        _here.settle();
        _there.settle();
        for (int round = 0; round < 32 && openCalls(_there, "Table.samples") > 0; ++round) {
            std::size_t const index = morph::ui::testing::oldestOpen(_there, "Table.samples");
            auto const page = table::detail::answerQuery(_served, morph::ui::testing::queryOf(_there, index));
            REQUIRE(page.has_value());
            _there.reply(index, glz::write_json(*page).value_or(""));
        }
        REQUIRE(openCalls(_there, "Table.samples") == 0);
    }

    table::ServedTable _served = served();
    TableHarness _here;
    TableHarness _there;
    std::array<std::unique_ptr<morph::ui::Screen>, 2> _screens;
};

// The visible widgets of a kind inside the filter menu, by test id: a list built again holds the same rows under
// other widget ids.
std::vector<int> inMenu(TableHarness const& h, std::string_view kind) {
    std::vector<int> out;
    for (int const widget : h.backend.all(kind)) {
        if (h.backend.prop(widget, "testId").starts_with("table_filter") &&
            morph::ui::testing::shownThroughColumns(h, widget)) {
            out.push_back(widget);
        }
    }
    std::ranges::stable_sort(out, {}, [&](int widget) { return h.backend.prop(widget, "testId"); });
    return out;
}

// What a person sees of the open menu and of the table.
std::string seen(TableHarness& h) {
    std::string out;
    for (std::string_view const kind : {"Checkbox", "Select", "TextInput", "DateTimeInput", "Text", "Button"}) {
        for (int const widget : inMenu(h, kind)) {
            out += std::string{kind};
            for (std::string_view const name :
                 {"testId", "label", "text", "checked", "selected", "value", "enabled", "errors"}) {
                if (h.backend.hasProp(widget, name)) {
                    out += std::format(" {}={}", name, h.backend.prop(widget, name));
                }
            }
            out += "\n";
        }
    }
    out += "rows";
    for (std::string const& key : morph::ui::testing::rowKeys(h, tableOf(h))) {
        out += " " + key;
    }
    return out + "\nfilters " +
           morph::ui::testing::valueToJsonText(morph::ui::testing::elementValue(h, "list", "filters"));
}

// The first line of two texts that differs, of both; empty when they are the same.
std::string difference(std::string_view left, std::string_view right) {
    while (left != right) {
        std::string_view const one = left.substr(0, left.find('\n'));
        std::string_view const other = right.substr(0, right.find('\n'));
        if (one != other || one.size() == left.size() || other.size() == right.size()) {
            return std::string{one} + "\n  against\n" + std::string{other};
        }
        left.remove_prefix(one.size() + 1);
        right.remove_prefix(other.size() + 1);
    }
    return {};
}

}  // namespace

// Mutation: a held reply of a column's values answers every later question about values, whatever its search, its
// column and the filter around it.
TEST_CASE("filter menu: over a list and over a model that holds it, the same presses give the same filter",
          "[ui][table][filter][gestures]") {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U);
    CAPTURE(seed);
    Pair pair;
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same presses on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    std::string done;
    // The served table then holds every row, as the other one does.
    pair.both([](TableHarness& h) { h.backend.scrollTable(tableOf(h), 0, kRows); });
    for (int step = 0; step < 90; ++step) {
        if (inMenu(pair.here(), "Button").empty()) {
            std::size_t const column = below(kColumns.size());
            done += std::format("open {}\n", kColumns.at(column).id);
            pair.both([&](TableHarness& h) { h.backend.clickFilter(tableOf(h), column); });
        } else {
            constexpr std::array<std::string_view, 7> kKinds{"Checkbox",  "Checkbox",      "Select", "Select",
                                                             "TextInput", "DateTimeInput", "Button"};
            std::string_view const kind = kKinds.at(below(kKinds.size()));
            std::vector<int> const offered = inMenu(pair.here(), kind);
            if (offered.empty()) {
                continue;
            }
            REQUIRE(inMenu(pair.there(), kind).size() == offered.size());
            std::size_t const which = below(offered.size());
            std::string const name = pair.here().backend.prop(offered.at(which), "testId");
            auto const press = [&](auto const& gesture) {
                pair.both([&](TableHarness& h) { gesture(h, inMenu(h, kind).at(which)); });
            };
            if (kind == "Checkbox") {
                done += "toggle " + name + "\n";
                press([](TableHarness& h, int widget) { h.backend.toggle(widget); });
            } else if (kind == "Button") {
                done += "press " + name + "\n";
                press([](TableHarness& h, int widget) { h.backend.click(widget); });
            } else if (kind == "TextInput") {
                constexpr std::array<std::string_view, 10> kTexts{"a",   "bern", "cato, d", "1", "3",
                                                                  "5.5", "",     "é",       "x", "2025"};
                std::string const text{kTexts.at(below(kTexts.size()))};
                done += std::format("type {} \"{}\"\n", name, text);
                press([&](TableHarness& h, int widget) { h.backend.edit(widget, text); });
            } else if (kind == "DateTimeInput") {
                auto const day = dayOf(1 + static_cast<std::int64_t>(below(kRows)));
                done += std::format("pick {} {:%F}\n", name, day);
                press([&](TableHarness& h, int widget) {
                    h.backend.setDateTime(widget, morph::time::Timestamp{morph::time::DateTime{
                                                      std::chrono::sys_time<std::chrono::milliseconds>{day}}});
                });
            } else {
                constexpr std::array<std::string_view, 16> kLabels{
                    "equals", "does not equal", "contains", "begins with", "ends with", "=", "≠", "<", "≤", ">",
                    "≥",      "between",        "and",      "or",          "And",       "Or"};
                std::string const options = pair.here().backend.prop(offered.at(which), "options");
                std::vector<std::string_view> labels;
                std::ranges::copy_if(kLabels, std::back_inserter(labels), [&](std::string_view label) {
                    return options.contains("\"" + std::string{label} + "\"");
                });
                if (labels.empty()) {
                    continue;
                }
                std::string const label{labels.at(below(labels.size()))};
                done += std::format("choose {} {}\n", name, label);
                press([&](TableHarness& h, int widget) { h.backend.choose(widget, Key{label}); });
            }
        }
        INFO(done);
        std::string const apart = difference(seen(pair.here()), seen(pair.there()));
        CAPTURE(apart);
        REQUIRE(apart.empty());
    }
}
