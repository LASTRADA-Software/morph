// SPDX-License-Identifier: Apache-2.0

// The same gestures on two tables of the same rows: one over the document's own list, sorted and filtered here, and
// one over a model, sorted and filtered by the server. Whatever a person does, both show the same rows, headers,
// selection and focus. A Shift-click after a sort or a filter moved the row clicked before it is left out: the two
// kinds of table then start the range at different rows (`Anchor`).

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <morph/ui/backend.hpp>
#include <morph/ui/mount.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ui_table_support.hpp"

namespace {

using morph::ui::FocusMove;
using morph::ui::HeaderClick;
using morph::ui::Key;
using morph::ui::MenuEntry;
using morph::ui::RowClick;
using morph::ui::testing::elementValue;
using morph::ui::testing::openCalls;
using morph::ui::testing::TableHarness;
using morph::ui::testing::tableOf;

constexpr std::string_view kKeys = R"("id":"list","testId":"list","selectionMode":"multiple","configurable":true)";

// The table over the document's own list of @p rows.
std::string overRows(std::string_view rows) {
    return R"({"vocab":"ui/1","id":"samples","state":{"items":{"init":{"lit":)" + std::string{rows} +
           R"(}}},"view":{"kind":"table",)" + std::string{kKeys} +
           R"(,"rows":{"ref":"items"},"key":{"row":"id"},"columns":[)"
           R"({"id":"id","label":"Id","sortable":true,"filterable":true},)"
           R"({"id":"name","label":"Name","sortable":true,"filterable":true},)"
           R"({"id":"weight","label":"Weight","sortable":true,"filterable":true}]}})";
}

// The table over a model that holds the same rows.
std::string overModel() {
    return R"({"vocab":"ui/1","id":"samples","models":{"lab":{"type":"Lims_SampleModel"}},"view":{"kind":"table",)" +
           std::string{kKeys} + R"(,"model":"lab","table":"samples"}})";
}

// The two screens, moved together.
class Pair {
public:
    explicit Pair(std::string rows) : _rows{std::move(rows)} {
        _screens.at(0) = _here.mount(overRows(_rows));
        _screens.at(1) = _served.mount(overModel());
        morph::ui::testing::replyDescribe(_served, morph::ui::testing::describedFrom(_rows));
        settle();
    }

    // Runs @p gesture on both tables, then answers what the served one asked for.
    template <typename Gesture>
    void both(Gesture const& gesture) {
        gesture(_here, tableOf(_here));
        gesture(_served, tableOf(_served));
        settle();
    }

    // Scrolls both tables to the @p count rows from @p first.
    void scroll(std::size_t first, std::size_t count) {
        _shown = {first, count};
        settle();
    }

    TableHarness& here() { return _here; }
    TableHarness& served() { return _served; }

private:
    // Answers every open call, then keeps the rows in view inside the view, as a front end does: when the view gets
    // shorter than the place scrolled to, it scrolls back to the last rows and reports them.
    void settle() {
        answerAll();
        std::size_t const total = morph::ui::testing::rowKeys(_here, tableOf(_here)).size();
        auto const [first, count] = _shown;
        _shown.first = std::min(first, total - std::min(total, count));
        // A focus move scrolls the table without the pair's doing, so the rows the served table keeps count as well.
        bool const blank = total > 1 && morph::ui::testing::rowKeys(_served, tableOf(_served)).size() <= 1;
        if (_shown != _reported || blank) {
            _reported = _shown;
            for (TableHarness* const h : {&_here, &_served}) {
                h->backend.scrollTable(tableOf(*h), _shown.first, _shown.second);
            }
            answerAll();
        }
    }

    void answerAll() {
        _here.settle();
        _served.settle();
        for (int round = 0; round < 32 && openCalls(_served, "Table.samples") > 0; ++round) {
            // Every other time the call made last is answered first, as a server may.
            std::size_t const index = (++_answered % 2) == 0 && open(_served.dispatcher.last("Table.samples"))
                                          ? _served.dispatcher.last("Table.samples")
                                          : morph::ui::testing::oldestOpen(_served, "Table.samples");
            _served.reply(index, morph::ui::testing::pagesOf(_rows, morph::ui::testing::queryOf(_served, index)));
        }
        REQUIRE(openCalls(_served, "Table.samples") == 0);
    }

    [[nodiscard]] bool open(std::size_t index) const {
        auto const& call = _served.dispatcher.calls.at(index);
        return !call.answered && !call.options.stop.stop_requested();
    }

    std::string _rows;
    int _answered = 0;
    std::pair<std::size_t, std::size_t> _shown{0, 20};
    std::optional<std::pair<std::size_t, std::size_t>> _reported;
    TableHarness _here;
    TableHarness _served;
    std::array<std::unique_ptr<morph::ui::Screen>, 2> _screens;
};

// The view row of the row with @p key, or none.
std::optional<std::size_t> viewRowOf(TableHarness& h, Key const& key) {
    std::vector<std::string> const keys = morph::ui::testing::rowKeys(h, tableOf(h));
    auto const at = std::ranges::find(keys, std::to_string(std::get<std::int64_t>(key)));
    return at == keys.end() ? std::nullopt : std::optional{static_cast<std::size_t>(at - keys.begin())};
}

// The row a Shift-click's range starts from. `docs/spec/ui/backend_contract.md` gives a table over a list its anchor
// by key and one over a source its anchor by view row, so both name one row only until a sort or a filter moves it.
class Anchor {
public:
    // The row @p key was clicked on its own, or with Ctrl.
    void clicked(TableHarness& list, Key const& key) {
        _row = {key, viewRowOf(list, key)};
        _moved = false;
    }

    // Looks where the row is after a step; one that has moved is not trusted again, even when it comes back.
    void follow(TableHarness& list) { _moved = _moved || (_row && viewRowOf(list, _row->first) != _row->second); }

    [[nodiscard]] bool moved() const { return _moved; }

private:
    std::optional<std::pair<Key, std::optional<std::size_t>>> _row;
    bool _moved = false;
};

// What a person sees around a table's rows and can act on, one line a part.
std::string seen(TableHarness& h) {
    int const table = tableOf(h);
    std::string out = "headers";
    for (std::size_t column = 0; column < 3; ++column) {
        out += h.backend.headerShown(table, column) ? " " + h.backend.headerText(table, column) : " -";
    }
    out += "\nsort " + h.backend.prop(table, "sort") + "\nfiltered " + h.backend.prop(table, "filtered");
    for (std::string_view const value : {"selection", "visibleColumns", "sort", "filters"}) {
        out += "\n" + std::string{value} + " " + morph::ui::testing::valueToJsonText(elementValue(h, "list", value));
    }
    return out;
}

// The labels of the enabled entries a person could choose without a dialog opening, a submenu's left out.
std::vector<std::string> choices(std::vector<MenuEntry> const& entries, std::vector<std::string_view> const& offered) {
    std::vector<std::string> out;
    for (MenuEntry const& entry : entries) {
        if (entry.enabled && !entry.separator && !entry.heading && entry.items.empty() &&
            std::ranges::contains(offered, std::string_view{entry.label})) {
            out.push_back(entry.label);
        }
    }
    return out;
}

}  // namespace

// Mutations: a filter or a sort applied to one kind of table alone; the served table's window not refetched after a
// change; a hidden column still taking a click; the selection or the focus kept by place rather than by key.
TEST_CASE("table gestures: a table over a list and one over a model that holds it answer every gesture alike",
          "[ui][table][gestures]") {
    std::uint32_t const seed =
        GENERATE(1U, 2U, 3U, 4U, 35U, 158U, 432U, 834U, 1017U, 1034U, 1041U, 1050U, 1060U, 1335U, 1351U);
    CAPTURE(seed);
    Pair pair{morph::ui::testing::mixedRows()};
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same gestures on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    Anchor anchor;
    std::string done;
    for (int step = 0; step < 60; ++step) {
        TableHarness& here = pair.here();
        int const table = tableOf(here);
        std::vector<Key> keys;
        for (std::string const& key : morph::ui::testing::rowKeys(pair.served(), tableOf(pair.served()))) {
            keys.emplace_back(std::int64_t{std::stoll(key)});
        }
        // A person reaches only the columns that are drawn; the last one drawn cannot be hidden.
        std::size_t column = below(3);
        while (!here.backend.headerShown(table, column)) {
            column = (column + 1) % 3;
        }
        switch (below(11)) {
            case 0:
            case 1: {
                HeaderClick const click = below(2) == 0 ? HeaderClick::Plain : HeaderClick::Shift;
                done += std::format("header {} {}\n", column, static_cast<int>(click));
                pair.both([&](TableHarness& h, int at) { h.backend.clickHeader(at, column, click); });
                break;
            }
            case 2:
            case 3: {
                auto const offered = [&](TableHarness& h) {
                    return choices(h.backend.menuOf(tableOf(h), column),
                                   {"Sort ascending", "Sort descending", "Add to sort", "Remove from sort",
                                    "Move left", "Move right", "Pin column", "Unpin column", "Hide column",
                                    "Clear all filters", "Reset columns"});
                };
                std::vector<std::string> const labels = offered(here);
                CHECK(labels == offered(pair.served()));
                if (!labels.empty()) {
                    std::string const& label = labels.at(below(labels.size()));
                    done += std::format("menu {} {}\n", column, label);
                    pair.both([&](TableHarness& h, int at) { h.backend.chooseMenu(at, column, {label}); });
                }
                break;
            }
            case 4: {
                if (keys.empty()) {
                    break;
                }
                Key const& key = keys.at(below(keys.size()));
                auto const offered = [&](TableHarness& h) {
                    return choices(h.backend.rightClickCell(tableOf(h), key, column),
                                   {"Filter by this value", "Exclude this value"});
                };
                std::vector<std::string> const labels = offered(here);
                CHECK(labels == offered(pair.served()));
                if (!labels.empty()) {
                    std::string const& label = labels.at(below(labels.size()));
                    done += std::format("cell {} {}\n", column, label);
                    pair.both([&](TableHarness& h, int at) { h.backend.chooseCellMenu(at, key, column, {label}); });
                }
                break;
            }
            case 5: {
                if (keys.empty()) {
                    break;
                }
                Key const& key = keys.at(below(keys.size()));
                constexpr std::array kClicks{RowClick::Only, RowClick::Toggle, RowClick::Toggle, RowClick::Range};
                RowClick click = kClicks.at(below(kClicks.size()));
                if (click == RowClick::Range && anchor.moved()) {
                    click = RowClick::Only;
                }
                done += std::format("row {}\n", static_cast<int>(click));
                pair.both([&](TableHarness& h, int at) { h.backend.clickRow(at, key, click); });
                if (click != RowClick::Range) {
                    anchor.clicked(here, key);
                }
                break;
            }
            case 6: {
                constexpr std::array kMoves{FocusMove::Up,     FocusMove::Down,    FocusMove::Left,  FocusMove::Right,
                                            FocusMove::Home,   FocusMove::End,     FocusMove::First, FocusMove::Last,
                                            FocusMove::PageUp, FocusMove::PageDown};
                FocusMove const move = kMoves.at(below(kMoves.size()));
                done += std::format("focus {}\n", static_cast<int>(move));
                pair.both([&](TableHarness& h, int at) { h.backend.focusMove(at, move); });
                CAPTURE(done, pair.here().backend.focusCell(table).first,
                        pair.served().backend.focusCell(tableOf(pair.served())).first,
                        pair.here().backend.focusCell(table).second,
                        pair.served().backend.focusCell(tableOf(pair.served())).second);
                CHECK(pair.here().backend.focusCell(table) == pair.served().backend.focusCell(tableOf(pair.served())));
                break;
            }
            case 7: {
                std::size_t const first = below(180);
                done += std::format("scroll {}\n", first);
                pair.scroll(first, 20);
                break;
            }
            case 8: {
                std::optional<int> const units =
                    below(3) == 0 ? std::nullopt : std::optional{6 + static_cast<int>(below(20))};
                done += std::format("resize {} {}\n", column, units.value_or(0));
                pair.both([&](TableHarness& h, int at) { h.backend.resizeColumn(at, column, units); });
                break;
            }
            case 9: {
                done += "copy\n";
                pair.both([](TableHarness& h, int at) { h.backend.pressCopy(at); });
                CAPTURE(done);
                CHECK(pair.here().backend.clipboardText() == pair.served().backend.clipboardText());
                break;
            }
            default: {
                std::size_t const place = below(3);
                done += std::format("move {} {}\n", column, place);
                pair.both([&](TableHarness& h, int at) { h.backend.moveColumn(at, column, place); });
                break;
            }
        }
        anchor.follow(here);
        INFO(done);
        REQUIRE(seen(pair.here()) == seen(pair.served()));
        auto const [focusRow, focusColumn] = pair.here().backend.focusCell(table);
        auto const [servedRow, servedColumn] = pair.served().backend.focusCell(tableOf(pair.served()));
        CHECK(focusRow == servedRow);
        CHECK(focusColumn == servedColumn);
        // The served table holds the rows around the window and the focused one alone, in the order of the other's.
        std::vector<std::string> const all = morph::ui::testing::rowKeys(pair.here(), table);
        std::vector<std::string> const some = morph::ui::testing::rowKeys(pair.served(), tableOf(pair.served()));
        CAPTURE(all, some);
        CHECK(some.empty() == all.empty());
        auto place = all.begin();
        CHECK(std::ranges::all_of(some, [&](std::string const& key) {
            place = std::find(place, all.end(), key);
            return place != all.end();
        }));
    }
}

// Mutations: drop `focusShifted` from `follow` (the list's mark stays where the row was); clamp to no last row (the
// mark is past the rows).
TEST_CASE("table gestures: the focus mark is on the same row of both tables once a filter moved or hid that row",
          "[ui][table][gestures][focus]") {
    auto const start = GENERATE(3, 5, 15);
    CAPTURE(start);
    Pair pair{morph::ui::testing::mixedRows()};
    auto const focus = [](TableHarness& h) { return h.backend.focusCell(tableOf(h)).first; };
    auto const rowAt = [&pair](std::size_t index) {
        return morph::ui::testing::rowKeys(pair.here(), tableOf(pair.here())).at(index);
    };
    auto const choose = [&pair](int key, std::string_view label) {
        pair.both([key, label](TableHarness& h, int at) {
            h.backend.chooseCellMenu(at, Key{std::int64_t{key}}, 1, {std::string{label}});
        });
    };
    pair.both([start](TableHarness& h, int at) {
        for (int down = 0; down < start; ++down) {
            h.backend.focusMove(at, FocusMove::Down);
        }
    });
    REQUIRE(rowAt(focus(pair.here())) == std::to_string(start));
    // Hidden with its name's other rows: the focus is on the row now at its place.
    choose(start, "Exclude this value");
    CHECK(rowAt(focus(pair.here())) == (start == 15 ? "18" : std::to_string(start + 1)));
    CHECK(focus(pair.here()) == focus(pair.served()));
    // Kept while the rows before it go.
    choose(start + 2, "Filter by this value");
    CHECK(rowAt(focus(pair.here())) == std::to_string(start + 2));
    CHECK(focus(pair.here()) == focus(pair.served()));
    // Hidden with every row: at the start, where the first row to come back is.
    choose(start + 2, "Exclude this value");
    REQUIRE(morph::ui::testing::rowKeys(pair.here(), tableOf(pair.here())).empty());
    CHECK(focus(pair.here()) == 0);
    CHECK(focus(pair.served()) == 0);
}
