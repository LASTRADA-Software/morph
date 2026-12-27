// SPDX-License-Identifier: Apache-2.0

// Random edits of a model's table against a server that takes some, refuses some and answers in any order, while
// another person edits the same rows. Whatever happened, a cell without a mark shows what the server holds, and once
// every refused cell is typed again nothing is left unsaved.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <glaze/glaze.hpp>
#include <map>
#include <memory>
#include <morph/table/description.hpp>
#include <morph/table/query.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/value.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ui_table_model_support.hpp"
#include "ui_table_support.hpp"

using namespace table_model_support;

namespace {

constexpr std::int64_t kRows = 12;
constexpr std::array<std::string_view, 3> kEdited{"count", "label", "remark"};

// The model behind the table: its rows, ordered and paged as a query asks, and its two edits.
class Served {
public:
    explicit Served(TableHarness& h) : _h{&h} {
        for (std::int64_t key = 1; key <= kRows; ++key) {
            _rows.emplace(key, editRow(key));
        }
    }

    // The calls neither answered nor stopped.
    [[nodiscard]] std::vector<std::size_t> open() const {
        std::vector<std::size_t> out;
        for (std::size_t index = 0; index < _h->dispatcher.calls.size(); ++index) {
            auto const& call = _h->dispatcher.calls[index];
            if (!call.answered && !call.options.stop.stop_requested()) {
                out.push_back(index);
            }
        }
        return out;
    }

    // Answers the call at @p index: a page, or an edit taken, or refused when @p refuse says so.
    void answer(std::size_t index, bool refuse) {
        std::string const action{_h->dispatcher.calls.at(index).action};
        if (action == "Table.samples") {
            _h->reply(index, page(morph::ui::testing::queryOf(*_h, index)));
            return;
        }
        if (refuse) {
            _h->fail(index);
            return;
        }
        auto const body = morph::ui::parseJson(_h->dispatcher.calls.at(index).body);
        REQUIRE(body.has_value());
        auto const sent = morph::ui::valueFromJson(*body);
        REQUIRE(sent.has_value());
        std::int64_t const key = *sent->field("key")->asInt();
        if (action == "Lims_EditSpecimenCount") {
            put(key, "count", *sent->field("value"));
        } else {
            for (auto const& [member, value] : *sent->field("values")->asRecord()) {
                put(key, member == "remarkText" ? "remark" : member, value);
            }
        }
        _h->reply(index, std::format(R"({{"rows":{{"rows":[{{"key":{}}}]}}}})", key));
        morph::ui::testing::change(*_h, {key});
    }

    // Another person's edit of a cell.
    void elsewhere(std::int64_t key, std::string const& column, table::Cell value) {
        _rows.at(key).insert_or_assign(column, std::move(value));
        morph::ui::testing::change(*_h, {key});
    }

    // The text a cell of the row shows when it shows what is held here.
    [[nodiscard]] std::string text(std::int64_t key, std::string_view column) const {
        table::Cell const& cell = _rows.at(key).find(column)->second;
        if (auto const* const number = std::get_if<std::int64_t>(&cell)) {
            return std::to_string(*number);
        }
        auto const* const words = std::get_if<std::string>(&cell);
        return words == nullptr ? std::string{} : *words;
    }

private:
    void put(std::int64_t key, std::string const& column, Value const& value) {
        table::Cell cell;
        if (value.asInt() != nullptr) {
            cell = *value.asInt();
        } else if (value.asString() != nullptr) {
            cell = *value.asString();
        }
        _rows.at(key).insert_or_assign(column, std::move(cell));
    }

    [[nodiscard]] std::string page(table::TableQuery const& query) const {
        table::TableDescription const description = editDescription();
        std::vector<table::ColumnInfo> infos;
        infos.reserve(description.columns.size());
        for (table::TableColumn const& column : description.columns) {
            infos.push_back(column.info);
        }
        table::VectorSource source{infos};
        std::vector<table::RowId> keys;
        std::vector<std::vector<table::Cell>> cells;
        for (auto const& [key, row] : _rows) {
            keys.emplace_back(key);
            auto& one = cells.emplace_back();
            for (table::ColumnInfo const& info : infos) {
                one.push_back(row.find(info.id)->second);
            }
        }
        source.setRows(std::move(keys), std::move(cells));
        auto const answered = table::apply(source, query, {});
        REQUIRE(answered.has_value());
        auto const snapshot = source.snapshot();
        table::GenericPage out;
        out.revision = description.revision;
        out.columns = query.columns.value_or(std::vector<std::string>{"id", "name", "count", "label", "remark"});
        out.total = answered->total;
        out.offset = answered->offset;
        out.indices = answered->indices;
        out.unmatched = answered->unmatched;
        for (std::size_t const at : answered->rows) {
            out.keys.push_back(snapshot->rowId(at));
            table::GenericRow row;
            for (std::string const& column : out.columns) {
                row.push_back(snapshot->cell(at, table::detail::findColumn(infos, column).value()));
            }
            out.rows.push_back(std::move(row));
        }
        return glz::write_json(out).value_or("");
    }

    TableHarness* _h;
    std::map<std::int64_t, CompanionRow> _rows;
};

// The marks a cell of a realized row draws; none for a row that is not realized.
std::optional<std::string> marksOf(TableHarness& h, std::int64_t key, std::string_view column) {
    if (!h.backend.tableRow(h.byTestId("Table", "t"), Key{key})) {
        return std::nullopt;
    }
    return morph::ui::testing::cellMarks(h, key, column);
}

}  // namespace

// Mutations: an answered edit's draft kept over the fetched row, or dropped before it; a refused draft lost; a row
// changed by another person not fetched; an answer that comes after a later edit of the cell taken for that edit's.
TEST_CASE("table edits: a cell without a mark shows what the server holds, whatever was typed, taken and refused",
          "[ui][table][edit][gestures]") {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U, 1021U, 1045U);
    bool const byRow = GENERATE(false, true);
    CAPTURE(seed, byRow);
    TableHarness h;
    addEditActions(h);
    Served served{h};
    auto const screen = h.mount(editDoc(byRow ? R"(,"editMode":"row")" : ""));
    morph::ui::testing::replyDescribe(h, morph::ui::testing::describeJson(editDescription()));
    int const table = h.byTestId("Table", "t");
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same edits on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    auto const settleAll = [&] {
        for (int round = 0; round < 200 && !served.open().empty(); ++round) {
            served.answer(served.open().front(), false);
        }
        REQUIRE(served.open().empty());
    };
    settleAll();
    h.backend.scrollTable(table, 0, static_cast<std::size_t>(kRows));
    h.settle();
    std::string done;
    auto const clickCell = [&](std::size_t viewRow, std::string_view column, bool twice) {
        h.backend.clickCell(table, viewRow, morph::ui::testing::columnIndex(h, column), twice);
        h.settle();
    };
    for (int step = 0; step < 150; ++step) {
        std::string_view const column = kEdited.at(below(kEdited.size()));
        std::size_t const viewRow = below(static_cast<std::size_t>(kRows));
        switch (below(9)) {
            case 0:
            case 1:
                done += std::format("click {} {}\n", viewRow, column);
                clickCell(viewRow, column, below(2) == 0);
                break;
            case 2:
            case 3: {
                std::string const text = std::to_string(below(14));  // 11 to 13 are over the count's maximum
                done += "type " + text + "\n";
                h.backend.typeInto(table, text);
                h.settle();
                break;
            }
            case 4:
            case 5: {
                constexpr std::array<std::string_view, 10> kChords{
                    "Enter", "Enter", "Tab", "Shift+Tab", "Escape", "F2", "Delete", "Tab", "Enter", "Ctrl+Enter"};
                std::string const chord{kChords.at(below(kChords.size()))};
                done += chord + "\n";
                h.backend.press(table, chord);
                h.settle();
                break;
            }
            case 6:
            case 7: {
                std::vector<std::size_t> const open = served.open();
                if (!open.empty()) {
                    std::size_t const index = open.at(below(open.size()));
                    bool const refuse = below(4) == 0;
                    done += std::format("answer {} {}\n", h.dispatcher.calls.at(index).action, refuse ? "no" : "yes");
                    served.answer(index, refuse);
                }
                break;
            }
            default: {
                std::int64_t const key = 1 + static_cast<std::int64_t>(below(static_cast<std::size_t>(kRows)));
                done += std::format("elsewhere {} {}\n", key, column);
                served.elsewhere(
                    key, std::string{column},
                    column == "count" ? table::Cell{std::int64_t{7}} : table::Cell{std::string{"theirs"}});
                break;
            }
        }
    }
    INFO(done);
    auto const agree = [&] {
        std::size_t marked = 0;
        for (std::int64_t key = 1; key <= kRows; ++key) {
            for (std::string_view const column : kEdited) {
                std::optional<std::string> const marks = marksOf(h, key, column);
                REQUIRE(marks.has_value());
                CAPTURE(key, column, *marks);
                if (marks->empty()) {
                    CHECK(morph::ui::testing::cellText(h, key, column) == served.text(key, column));
                } else {
                    ++marked;
                }
            }
        }
        return marked;
    };
    h.backend.press(table, "Escape");
    h.settle();
    // Two clicks: the first cell may be the focused one, and only leaving a row sends its edits.
    clickCell(1, "count", false);
    clickCell(0, "count", false);
    settleAll();
    static_cast<void>(agree());
    // What is still unsaved was refused or cannot be read: typed again as something the server takes, it is saved.
    for (int round = 0; round < 3; ++round) {
        for (std::size_t viewRow = 0; viewRow < static_cast<std::size_t>(kRows); ++viewRow) {
            for (std::string_view const column : kEdited) {
                std::int64_t const key = 1 + static_cast<std::int64_t>(viewRow);
                if (!marksOf(h, key, column).value_or("").empty()) {
                    typeCell(h, viewRow, column, "3");
                    settleAll();
                }
            }
        }
        clickCell(1, "count", false);
        clickCell(0, "count", false);
        settleAll();
    }
    CHECK(agree() == 0);
    CHECK(h.dispatcher.count("Lims_EditSpecimenCount") + h.dispatcher.count("Lims_EditSpecimenRow") > 5);
}
