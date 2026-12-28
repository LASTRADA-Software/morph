// SPDX-License-Identifier: Apache-2.0
//
// The edits of a table under random steps, against a list of the commits that are waiting or out: drafts typed,
// commits answered in any order, rows fetched, gone, moved onto each other, and columns dropped. Also the one-cell
// edits, whose completions may be called again after the edit settled.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <map>
#include <morph/table/edits.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace table = morph::table;

namespace {

using Outcome = std::expected<void, std::vector<table::FieldError>>;

constexpr std::array<std::string_view, 3> kColumns{"a", "b", "c"};
constexpr std::int64_t kRows = 3;

table::RowId rowAt(std::int64_t at) { return table::RowId{at}; }

// One commit the edits have not settled yet.
struct Waiting {
    std::string id;
    std::vector<std::string> columns;
    bool sent = false;
    bool discarded = false;
    table::RowEditDone done;
};

class Steps {
public:
    explicit Steps(std::uint32_t seed) : _random{seed} {
        if (seed % 5 != 0) {
            _listening = true;
            _edits.onRowSettled([this](table::RowId const& /*row*/, bool refused) {
                ++_heard;
                CHECK(refused == _refusing);
            });
        }
    }

    void step() {
        std::int64_t const row = pick(kRows);
        std::string const column{kColumns.at(below(3))};
        switch (below(14)) {
            case 0:
            case 1:
                _edits.setDraft(rowAt(row), column, std::to_string(below(3)),
                                below(3) == 0 ? std::optional<std::string>{"bad"} : std::nullopt,
                                below(2) == 0 ? std::optional<std::size_t>{below(2)} : std::nullopt);
                break;
            case 2:
                _edits.clearDraft(rowAt(row), column);
                CHECK_FALSE(_edits.draft(rowAt(row), column));
                CHECK_FALSE(_edits.error(rowAt(row), column));
                break;
            case 3:
            case 4:
            case 5:
                commit(row);
                break;
            case 6:
            case 7:
            case 8:
                answer(row);
                break;
            case 9:
                _edits.rowFetched(rowAt(row));
                break;
            case 10:
                absent(row);
                break;
            case 11:
                move(row, pick(kRows));
                break;
            case 12:
                rarer(row, column);
                break;
            default: {
                table::HeldDraft const held = _edits.heldDraft(rowAt(row), column);
                _edits.setDraft(rowAt(row), column, "other", "worse");
                _edits.restoreDraft(rowAt(row), column, held);
                CHECK(_edits.heldDraft(rowAt(row), column) == held);
                break;
            }
        }
        check();
    }

    // Answers what is out until nothing is, and compares what the edits hold then.
    void finish() {
        for (table::RowEditDone const& done : std::exchange(_left, {})) {
            done(std::unexpected(refusal()));
            check();
        }
        for (std::int64_t row = 0; row < kRows; ++row) {
            for (std::size_t left = _waiting[row].size(); left > 0; --left) {
                answer(row);
                check();
            }
            CHECK(_waiting[row].empty());
        }
        CHECK(_heard == (_listening ? _settled : 0));
    }

private:
    // Not a std distribution, whose numbers differ between standard libraries.
    std::size_t below(std::size_t end) { return _random() % end; }
    std::int64_t pick(std::int64_t end) { return static_cast<std::int64_t>(below(static_cast<std::size_t>(end))); }

    void rarer(std::int64_t row, std::string const& column) {
        switch (below(5)) {
            case 4:
                leave();
                break;
            case 0:
                for (std::int64_t each = 0; each < kRows; ++each) {
                    forget(each);
                }
                _edits.forgetRows();
                break;
            case 1:
                _edits.keepColumns(std::vector<std::string>{column});
                for (std::int64_t each = 0; each < kRows; ++each) {
                    for (std::string_view const other : kColumns) {
                        CHECK((other == column || !_edits.draft(rowAt(each), other)));
                        CHECK((other == column || !_edits.error(rowAt(each), other)));
                    }
                }
                break;
            case 2:
                _edits.keepColumns(std::vector<std::string>{kColumns.begin(), kColumns.end()});
                break;
            default:
                _edits.columnsSaved(rowAt(row), {column});
                break;
        }
    }

    void commit(std::int64_t row) {
        Waiting made{.id = std::to_string(++_ids), .columns = {}, .done = {}};
        table::RowEditRequest request{.row = rowAt(row), .cells = {}};
        for (std::string_view const column : kColumns) {
            if (below(2) == 0) {
                made.columns.emplace_back(column);
                request.cells.push_back({.column = std::string{column},
                                         .json = made.id,
                                         .member = below(2) == 0 ? "m" + std::string{column} : std::string{}});
            }
        }
        if (request.cells.empty()) {
            return;
        }
        _waiting[row].push_back(std::move(made));
        _edits.commitRow(std::move(request));
    }

    // What the edits' commit function is called with: a commit goes out once, and only from the front of its row.
    void sent(table::RowEditRequest const& request, table::RowEditDone done) {
        auto const& row = std::get<std::int64_t>(request.row);
        std::vector<Waiting>& waiting = _waiting[row];
        REQUIRE_FALSE(waiting.empty());
        CHECK(waiting.front().id == request.cells.at(0).json);
        CHECK_FALSE(waiting.front().sent);
        waiting.front().sent = true;
        waiting.front().done = std::move(done);
        if (below(6) == 0) {
            settle(row, 0);
        }
    }

    // Settles one of the row's commits that are out; a moved row can have several.
    void answer(std::int64_t row) {
        std::vector<Waiting> const& waiting = _waiting[row];
        std::vector<std::size_t> out;
        for (std::size_t at = 0; at < waiting.size(); ++at) {
            if (waiting.at(at).sent) {
                out.push_back(at);
            }
        }
        if (!out.empty()) {
            settle(row, out.at(below(out.size())));
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a row, then a place among its commits.
    void settle(std::int64_t row, std::size_t at) {
        std::vector<Waiting>& waiting = _waiting[row];
        Waiting const one = std::move(waiting.at(at));
        waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(at));
        _settled += one.discarded ? 0 : 1;
        bool const refused = below(2) == 0;
        // The next commit goes out, and may settle, before this one is heard.
        bool const wasRefusing = std::exchange(_refusing, refused);
        if (!refused) {
            one.done(Outcome{});
        } else {
            one.done(std::unexpected(refusal()));
        }
        _refusing = wasRefusing;
        if (below(4) == 0) {
            one.done(Outcome{});
        }
    }

    std::vector<table::FieldError> refusal() {
        std::vector<table::FieldError> errors;
        constexpr std::array<std::string_view, 5> kNames{"", "a", "mb", "c", "none of them"};
        for (std::size_t each = below(4); each > 0; --each) {
            errors.push_back({.column = std::string{kNames.at(below(5))}, .message = "refused"});
        }
        return errors;
    }

    void forget(std::int64_t row) {
        std::vector<Waiting>& waiting = _waiting[row];
        std::erase_if(waiting, [](Waiting const& each) { return !each.sent; });
        for (Waiting& each : waiting) {
            each.discarded = true;
        }
    }

    // The table goes to other records: what was not sent is handed over once, in a row's order, and what is out
    // neither is heard nor holds back a commit made of the key from now on.
    void leave() {
        std::map<std::int64_t, std::vector<std::string>> unsent;
        for (auto& [row, waiting] : _waiting) {
            for (Waiting& each : waiting) {
                if (each.sent) {
                    _left.push_back(std::move(each.done));
                } else {
                    unsent[row].push_back(each.id);
                }
            }
            waiting.clear();
        }
        std::map<std::int64_t, std::vector<std::string>> handed;
        for (table::RowEditRequest const& request : _edits.leaveRows()) {
            handed[std::get<std::int64_t>(request.row)].push_back(request.cells.at(0).json);
        }
        CHECK(handed == unsent);
        CHECK(_edits.errorCount() == 0);
        CHECK(_edits.modifiedCount() == 0);
    }

    void absent(std::int64_t row) {
        forget(row);
        _edits.rowAbsent(rowAt(row));
        for (std::string_view const column : kColumns) {
            CHECK(_edits.heldDraft(rowAt(row), column) == table::HeldDraft{});
            CHECK(_edits.landing(rowAt(row), column).count == 0);
        }
    }

    void move(std::int64_t from, std::int64_t destination) {
        std::map<std::string_view, std::uint64_t> landings;
        for (std::string_view const column : kColumns) {
            landings[column] = _edits.landing(rowAt(from), column).count +
                               (from == destination ? 0 : _edits.landing(rowAt(destination), column).count);
        }
        if (from != destination) {
            std::ranges::move(std::exchange(_waiting[from], {}), std::back_inserter(_waiting[destination]));
        }
        _edits.moveRow(rowAt(from), rowAt(destination));
        for (std::string_view const column : kColumns) {
            CHECK(_edits.landing(rowAt(destination), column).count == landings[column]);
        }
    }

    // What the edits answer about each cell adds up to what they answer about the table, and an edit is in flight in
    // exactly the cells some waiting commit names.
    void check() {
        std::size_t errors = 0;
        std::size_t modified = 0;
        for (std::int64_t at = 0; at < kRows; ++at) {
            table::RowId const row = rowAt(at);
            bool edited = false;
            for (std::string_view const column : kColumns) {
                errors += _edits.error(row, column) ? 1U : 0U;
                modified += _edits.modified(row, column) ? 1U : 0U;
                edited = edited || _edits.modified(row, column) || _edits.draft(row, column).has_value();
                CHECK(_edits.stale(row, column) == std::ranges::any_of(_waiting[at], [&](Waiting const& each) {
                          return !each.discarded && std::ranges::contains(each.columns, column);
                      }));
            }
            CHECK(_edits.rowEdited(row) == edited);
        }
        CHECK(_edits.errorCount() == errors);
        CHECK(_edits.modifiedCount() == modified);
    }

    std::mt19937 _random;
    std::map<std::int64_t, std::vector<Waiting>> _waiting;
    std::vector<table::RowEditDone> _left;  // of the commits out when the table left its rows
    std::uint64_t _ids = 0;
    int _settled = 0;
    int _heard = 0;
    bool _listening = false;
    bool _refusing = false;
    table::CellEdits _edits{
        [this](table::RowEditRequest const& request, table::RowEditDone done) { sent(request, std::move(done)); }};
};

}  // namespace

// Mutations: in `CellEdits::rowAbsent`, keep the commits that were not sent; in `moveRow`, leave the row's commits
// behind; in `keepColumns`, keep a row's errors.
TEST_CASE("table edits: whatever happens in whatever order, the cells add up to the commits that are out",
          "[table][edits]") {
    std::uint32_t const seed = GENERATE(range(1U, 41U));
    CAPTURE(seed);
    Steps steps{seed};
    for (int step = 0; step < 250; ++step) {
        steps.step();
    }
    steps.finish();
}
