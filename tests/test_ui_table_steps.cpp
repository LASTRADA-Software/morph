// SPDX-License-Identifier: Apache-2.0

// A table that reached its rows, order, columns and scroll step by step shows what one mounted with them shows.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <morph/reactive/runtime.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/value.hpp>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui_dump_support.hpp"
#include "ui_table_support.hpp"

namespace {

using morph::ui::testing::TableHarness;

constexpr std::array<std::string_view, 5> kColumns{"id", "name", "group", "weight", "note"};

struct Row {
    std::int64_t id = 0;
    std::string name;
    std::string group;
    std::int64_t weight = 0;
    std::string note;
    bool merged = false;
    std::string tone;
};

// Everything the document reads from the application, and where the table is scrolled.
struct State {
    std::vector<Row> rows;
    std::string sort = "null";
    std::vector<std::size_t> order{0, 1, 2, 3, 4};
    std::vector<bool> hidden = std::vector<bool>(5, false);
    std::size_t pinned = 0;
    std::size_t first = 0;
    std::size_t count = 8;
};

morph::ui::Value valueOf(std::string_view json) {
    auto const parsed = morph::ui::parseJson(json);
    REQUIRE(parsed.has_value());
    auto value = morph::ui::valueFromJson(*parsed);
    REQUIRE(value.has_value());
    return std::move(*value);
}

morph::ui::ValueRecord factsOf(State const& state) {
    std::string rows = "[";
    for (Row const& row : state.rows) {
        rows += std::format(R"({}{{"id":{},"name":"{}","group":"{}","weight":{},"note":"{}","tone":{},"spans":{}}})",
                            rows.size() == 1 ? "" : ",", row.id, row.name, row.group, row.weight, row.note,
                            row.tone.empty() ? "null" : "\"" + row.tone + "\"",
                            row.merged ? R"([{"column":"name","columns":2}])" : "null");
    }
    rows += "]";
    std::string layout = "[";
    for (std::size_t at = 0; at < state.order.size(); ++at) {
        std::size_t const column = state.order.at(at);
        layout += std::format(R"({}{{"id":"{}","hidden":{},"pinned":{}}})", at == 0 ? "" : ",", kColumns.at(column),
                              state.hidden.at(column) ? "true" : "false", at < state.pinned ? "true" : "false");
    }
    layout += "]";
    morph::ui::ValueRecord facts;
    facts.insert_or_assign("rows", valueOf(rows));
    facts.insert_or_assign("sort", valueOf(state.sort));
    facts.insert_or_assign("layout", valueOf(layout));
    return facts;
}

// A table of rows, grouped or not, that draws a window of its rows or every row with its merged cells.
std::string documentOf(bool grouped, bool window) {
    return std::string{R"({"vocab":"ui/1","id":"s","view":{"kind":"table","id":"t","testId":"t",
      "rows":{"host":"rows"},"key":{"row":"id"},"sort":{"host":"sort"},"layout":{"host":"layout"},
      "rowTone":{"row":"tone"},
      "rowLabel":{"row":"name"},"onSortChange":[],"onLayoutChange":[],
      "summaries":[{"key":"all","label":"All","cells":{"weight":{"fn":"count","args":[{"ref":"rows"}]}}}],
      "bands":[{"label":"Who","columns":{"lit":["name","group"]}}],
      "empty":[{"kind":"text","text":"nothing here"}],)"} +
           (window ? R"("virtualizeThreshold":10,"virtualizeOverscan":2,)" : R"("rowSpans":{"row":"spans"},)") +
           (grouped ? R"("group":{"by":{"row":"group"},"heading":[{"kind":"text","text":{"row":"group"}}],
                          "summaries":[{"key":"sum","cells":{"weight":{"fn":"count","args":[{"ref":"rows"}]}}}]},)"
                    : "") +
           R"("columns":[{"id":"id","kind":"integer","label":"Id","sortable":true},
             {"id":"name","label":"Name","sortable":true,"tone":{"row":"tone"},"tooltip":{"row":"note"}},
             {"id":"group","label":"Group","wrap":true},
             {"id":"weight","kind":"integer","label":"Weight","sortable":true,"align":"end"},
             {"id":"note","label":"Note","shrink":true,"cell":[{"kind":"row","children":[
                {"kind":"text","text":{"row":"note"}},
                {"kind":"badge","text":{"row":"name"},"visible":{"fn":"gt","args":[{"row":"weight"},50]}}]}]}]}})";
}

// One table on its own backend, in a given state.
class Shown {
public:
    Shown(bool grouped, bool window, State const& state) {
        _h.session.setHostValues(factsOf(state));
        _screen = _h.mount(documentOf(grouped, window));
        scroll(state);
    }

    void take(State const& state) {
        _h.session.setHostValues(factsOf(state));
        _h.settle();
        scroll(state);
    }

    // The table alone, without the numbers of its widgets.
    [[nodiscard]] std::string text() {
        // A row whose tone, label or merged cells went is written with none, and one that never had them with nothing.
        REQUIRE(_h.probe.count(morph::reactive::detail::site::kEffectThrew) == 0);
        std::string all = morph::ui::testing::withoutNumbers(_h.backend.dump());
        for (std::string_view const none : {" tone=none", " rowSpans=none"}) {
            all = morph::ui::testing::replaced(std::move(all), none, "");
        }
        all = morph::ui::testing::replaced(std::move(all), " label= ", " ");
        std::size_t const start = all.find("Table ");
        REQUIRE(start != std::string::npos);
        std::size_t const line = all.rfind('\n', start) + 1;
        std::string const indent = all.substr(line, start - line);
        std::size_t end = all.find('\n', start) + 1;
        while (end < all.size() && all.compare(end, indent.size() + 1, indent + " ") == 0) {
            end = all.find('\n', end) + 1;
        }
        return all.substr(line, end - line);
    }

private:
    void scroll(State const& state) {
        _h.backend.scrollTable(_h.byTestId("Table", "t"), state.first, state.count);
        _h.settle();
    }

    TableHarness _h;
    std::unique_ptr<morph::ui::Screen> _screen;
};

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

// Changes one table step by step, and sees after each step that it shows what a table over the same state from the
// start shows. The four cases below take a kind of table each, so that none runs past a sanitizer run's limit for one
// test.
void checkSteps(bool grouped, bool window) {
    std::uint32_t const seed = GENERATE(1U, 2U, 3U, 4U, 5U, 6U);
    CAPTURE(seed, grouped, window);
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed): the same steps on every run.
    std::mt19937 random{seed};
    auto const below = [&random](std::size_t count) { return random() % count; };
    constexpr std::array<std::string_view, 3> kGroups{"ash", "birch", "cedar"};
    constexpr std::array<std::string_view, 4> kNames{"Anna", "Bern", "Cato", "Dora"};
    constexpr std::array<std::string_view, 3> kTones{"", "warn", "err"};
    std::int64_t last = 0;
    auto const made = [&] {
        return Row{.id = ++last,
                   .name = std::string{kNames.at(below(kNames.size()))},
                   .group = std::string{kGroups.at(below(kGroups.size()))},
                   .weight = static_cast<std::int64_t>(below(100)),
                   .note = below(3) == 0 ? "" : std::format("note {}", last),
                   .merged = below(6) == 0,
                   .tone = std::string{kTones.at(below(kTones.size()))}};
    };
    State state;
    for (std::size_t at = below(25); at > 0; --at) {
        state.rows.push_back(made());
    }
    Shown stepped{grouped, window, state};
    std::string done;
    for (int step = 0; step < 60; ++step) {
        switch (below(12)) {
            case 0:
            case 1: {
                std::size_t const at = below(state.rows.size() + 1);
                done += std::format("insert at {}\n", at);
                state.rows.insert(state.rows.begin() + static_cast<std::ptrdiff_t>(at), made());
                break;
            }
            case 2:
                if (!state.rows.empty()) {
                    std::size_t const at = below(state.rows.size());
                    done += std::format("remove at {}\n", at);
                    state.rows.erase(state.rows.begin() + static_cast<std::ptrdiff_t>(at));
                }
                break;
            case 3:
            case 4:
                if (!state.rows.empty()) {
                    std::size_t const at = below(state.rows.size());
                    done += std::format("change at {}\n", at);
                    std::int64_t const id = state.rows.at(at).id;
                    state.rows.at(at) = made();
                    state.rows.at(at).id = id;
                }
                break;
            case 5:
                if (state.rows.size() > 1) {
                    std::size_t const from = below(state.rows.size());
                    done += std::format("rotate at {}\n", from);
                    std::ranges::rotate(state.rows, state.rows.begin() + static_cast<std::ptrdiff_t>(from));
                }
                break;
            case 6: {
                constexpr std::array<std::string_view, 4> kSorts{
                    "null", R"([{"column":"name","direction":"asc"}])", R"([{"column":"weight","direction":"desc"}])",
                    R"([{"column":"name","direction":"desc"},{"column":"id","direction":"desc"}])"};
                state.sort = kSorts.at(below(kSorts.size()));
                done += "sort " + state.sort + "\n";
                break;
            }
            case 7: {
                std::size_t const one = below(state.order.size());
                std::size_t const other = below(state.order.size());
                std::swap(state.order.at(one), state.order.at(other));
                done += std::format("swap columns {} {}\n", one, other);
                break;
            }
            case 8: {
                std::size_t const column = 1 + below(4);
                state.hidden.at(column) = !state.hidden.at(column);
                done += std::format("hide or show {}\n", kColumns.at(column));
                break;
            }
            case 9:
                state.pinned = below(3);
                done += std::format("pin {}\n", state.pinned);
                break;
            case 10:
                if (below(6) == 0) {
                    done += "clear\n";
                    state.rows.clear();
                }
                break;
            default:
                state.first = below(state.rows.size() + 3);
                state.count = 1 + below(12);
                done += std::format("scroll {} {}\n", state.first, state.count);
                break;
        }
        stepped.take(state);
        INFO(done);
        if (state.rows.empty()) {
            continue;  // the table is hidden, and its empty content shown: what it would show is seen once it is back
        }
        std::string const apart = difference(stepped.text(), Shown{grouped, window, state}.text());
        CAPTURE(apart);
        REQUIRE(apart.empty());
    }
}

}  // namespace

// Mutation: in `Mounter::assignRow`, keep the merged cells a row asked for when it asks for none any more.
TEST_CASE("table steps: a table that draws every row shows what one over the same state shows",
          "[ui][table][gestures]") {
    checkSteps(/*grouped=*/false, /*window=*/false);
}

// Mutation: in `Mounter::assignRow`, keep the merged cells a row asked for when it asks for none any more.
TEST_CASE("table steps: a table in groups that draws every row shows what one over the same state shows",
          "[ui][table][gestures]") {
    checkSteps(/*grouped=*/true, /*window=*/false);
}

// Mutation: in `Mounter::assignRow`, leave the tone of a slot that now shows a row without one as it was.
TEST_CASE("table steps: a table that draws a window of its rows shows what one over the same state shows",
          "[ui][table][gestures]") {
    checkSteps(/*grouped=*/false, /*window=*/true);
}

// Mutation: in `Mounter::assignRow`, leave the tone of a slot that now shows a row without one as it was.
TEST_CASE("table steps: a table in groups that draws a window of its rows shows what one over the same state shows",
          "[ui][table][gestures]") {
    checkSteps(/*grouped=*/true, /*window=*/true);
}
