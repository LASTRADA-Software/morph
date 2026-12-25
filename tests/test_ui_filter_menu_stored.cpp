// SPDX-License-Identifier: Apache-2.0

// The filter menu over filters a table already holds: whatever the column's kind, the condition, its operands and the
// session's number format, opening the menu and typing the same operand again leaves the filter as it was stored.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <morph/reactive/runtime.hpp>
#include <morph/table/filter.hpp>
#include <morph/table/query.hpp>
#include <morph/testing/step_executor.hpp>
#include <morph/ui/table_config.hpp>
#include <morph/ui/table_filter_menu.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_table_support.hpp"

namespace {

namespace ui = morph::ui;
namespace table = morph::table;
using table::ColumnKind;

constexpr std::array kKinds{ColumnKind::Text,   ColumnKind::Integer, ColumnKind::Key,      ColumnKind::Decimal,
                            ColumnKind::Number, ColumnKind::Measure, ColumnKind::Quantity, ColumnKind::Date,
                            ColumnKind::Bool,   ColumnKind::Custom,  ColumnKind::DateTime};

// Operands a filter may hold: what each kind's own conditions store, and texts that are no value of a numeric kind.
constexpr std::array<std::string_view, 16> kOperands{"5",
                                                     "-12",
                                                     "1.25",
                                                     "-0.5",
                                                     "1234567.5",
                                                     "1234 g",
                                                     "1.5 kg",
                                                     "-3 g",
                                                     "abc",
                                                     "1.",
                                                     ".5",
                                                     "2026-01-31",
                                                     "2026-01-31T10:00:00Z",
                                                     "true",
                                                     "-",
                                                     "1.2.3"};

struct Rig {
    morph::testing::StepExecutor owner;
    morph::reactive::Runtime runtime{owner};
    table::FilterSpec spec;
    std::size_t applied = 0;
    std::size_t touched = 0;
    ui::FormatContext format;
    ui::FilterMenu menu{runtime};

    explicit Rig(std::string_view locale) : format{ui::testing::formatFor(std::string{locale})} {
        ui::FilterMenuHost host;
        host.filters = [this] { return spec; };
        host.apply = [this](table::FilterSpec next) {
            ++applied;
            spec = std::move(next);
            return true;
        };
        host.touch = [this] { ++touched; };
        host.format = [this]() -> ui::FormatContext const& { return format; };
        menu.setHost(std::move(host));
    }
};

// How the menu is opened: on one column, on a declared group of three, or on three columns grouped by hand.
enum class Over : std::uint8_t { Column, Group, Formed };

ui::FilterTarget target(Over over, ColumnKind kind) {
    ui::FilterTarget out;
    out.label = "Field";
    out.listed = false;
    out.shown = table::TableColumn{.info = {.id = "a", .kind = kind}, .label = "Field"};
    if (kind == ColumnKind::Measure) {
        out.unitList = {table::UnitInfo{.id = "g"}, table::UnitInfo{.id = "kg"}};
        out.unitChoices = {"g", "kg"};
    }
    if (over == Over::Column) {
        out.column = "a";
        return out;
    }
    out.columns = {"a", "b", "c"};
    out.formed = over == Over::Formed;
    out.group = over == Over::Group ? "abc" : "";
    return out;
}

table::FilterSpec stored(Over over, std::vector<table::FilterEntry> entries, table::Combine combine,
                         table::ColumnCount match) {
    table::FilterSpec spec;
    if (over == Over::Column) {
        spec.columns.emplace("a",
                             table::ColumnFilter{.combine = combine, .include = std::move(entries), .exclude = {}});
        return spec;
    }
    spec.groups.push_back(table::GroupFilter{
        .group = over == Over::Group ? "abc" : "",
        .columns = over == Over::Formed ? std::vector<std::string>{"a", "b", "c"} : std::vector<std::string>{},
        .mode = table::GroupMode::Columns,
        .match = match,
        .combine = combine,
        .include = std::move(entries),
        .exclude = {}});
    return spec;
}

constexpr std::array kMatches{table::ColumnCount{.kind = table::ColumnCount::Kind::Any, .n = 1},
                              table::ColumnCount{.kind = table::ColumnCount::Kind::All, .n = 1},
                              table::ColumnCount{.kind = table::ColumnCount::Kind::AtLeast, .n = 2},
                              table::ColumnCount{.kind = table::ColumnCount::Kind::Exactly, .n = 0}};

}  // namespace

// Mutation: in `shownOperand`, format a text whose fraction is empty ("1." reads as "1"); in `sendConditions`, write
// the group's match as its default.
TEST_CASE("filter menu: typing a stored condition's operand again leaves the stored filter",
          "[ui][table][filter_menu]") {
    std::size_t shown = 0;
    for (std::string_view const locale : {"en", "de"}) {
        for (ColumnKind const kind : kKinds) {
            for (Over const over : {Over::Column, Over::Group, Over::Formed}) {
                std::size_t turn = 0;
                for (ui::ConditionOp const op : ui::conditionOps(kind)) {
                    for (std::string_view const operand : kOperands) {
                        ++turn;
                        std::string_view const upper = op == ui::ConditionOp::Between ? operand : std::string_view{};
                        std::vector<table::FilterEntry> entries{
                            ui::conditionEntry(op, std::string{operand}, std::string{upper}, false)};
                        if (turn % 3 == 0) {
                            entries.push_back(ui::conditionEntry(ui::ConditionOp::Equals, "7", {}, false));
                        }
                        Rig rig{locale};
                        rig.spec =
                            stored(over, std::move(entries), turn % 2 == 0 ? table::Combine::All : table::Combine::Any,
                                   kMatches.at(turn % kMatches.size()));
                        table::FilterSpec const before = rig.spec;
                        rig.menu.open(target(over, kind));
                        rig.owner.runAll();
                        INFO(std::format("{} kind {} over {} op {} operand {}", locale, static_cast<int>(kind),
                                         static_cast<int>(over), static_cast<int>(op), operand));
                        ui::FilterMenuState const open = rig.menu.state();
                        REQUIRE_FALSE(open.unshown);
                        REQUIRE(open.conditions.front().op == op);
                        rig.menu.setOperand(0, open.conditions.front().operand);
                        rig.owner.runAll();
                        CHECK(rig.applied == 0);
                        CHECK(rig.touched > 0);
                        CHECK(rig.spec == before);
                        shown += rig.menu.state().conditions.front().invalid ? 0U : 1U;
                    }
                }
            }
        }
    }
    // Most of them read: the menu did send, and found the filter it would write already there.
    CHECK(shown > 2000);
}
