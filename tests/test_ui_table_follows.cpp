// SPDX-License-Identifier: Apache-2.0

// What a table over a model follows after it is mounted: the row its `highlightKey` names, filters and a sort bound
// over a column a later description brings, the icon of a cell's badge, the language of its headings and of its filter
// menu, the views its open menu showed, the commands of a cell's menu entry and the rows an ended mutation named.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/table/query.hpp>
#include <morph/ui/mount.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_table_support.hpp"

namespace {

using namespace std::chrono_literals;
namespace table = morph::table;
using morph::ui::Key;
using morph::ui::MenuEntry;
using morph::ui::testing::answerPages;
using morph::ui::testing::elementValue;
using morph::ui::testing::headerLabels;
using morph::ui::testing::lastQuery;
using morph::ui::testing::mountShown;
using morph::ui::testing::oldestOpen;
using morph::ui::testing::openCalls;
using morph::ui::testing::pageJsonAt;
using morph::ui::testing::pageJsonOfKeys;
using morph::ui::testing::readJson;
using morph::ui::testing::replyDescribe;
using morph::ui::testing::reportsOf;
using morph::ui::testing::samplesDescription;
using morph::ui::testing::TableHarness;
using morph::ui::testing::tableOf;

// The table `list` with the keys @p tableKeys, after the nodes @p before, under the state @p state.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a test helper; the names say which text is which.
std::string document(std::string_view state, std::string_view before, std::string_view tableKeys) {
    return R"({"vocab":"ui/1","id":"samples","models":{"lab":{"type":"Lims_SampleModel"}},"state":{)" +
           std::string{state} + R"(},"view":{"kind":"column","children":[)" + std::string{before} +
           R"({"kind":"table","id":"list","testId":"list","model":"lab","table":"samples")" + std::string{tableKeys} +
           "}]}}";
}

void click(TableHarness& h, std::string_view testId) {
    h.backend.click(h.byTestId("Button", testId));
    h.settle();
}

}  // namespace

// Mutation: run the lookup again for each change of the value `highlightKey` reads: a second request for the key goes
// out, and its answer scrolls the table back to the row.
TEST_CASE("model table: highlightKey that comes to the same key again does not look the row up again", "[ui][table]") {
    TableHarness h;
    auto const screen = mountShown(h,
                                   document(R"("plan":{"init":{"lit":{"step":5012,"note":"a"}}})",
                                            R"({"kind":"button","label":"n","testId":"note","onClick":[)"
                                            R"({"set":"plan","value":{"lit":{"step":5012,"note":"b"}}}]},)"
                                            R"({"kind":"button","label":"s","testId":"step","onClick":[)"
                                            R"({"set":"plan","value":{"lit":{"step":77,"note":"b"}}}]},)",
                                            R"(,"highlightKey":{"ref":"plan.step"})"),
                                   9'093);
    auto const lookups = [&h] {
        std::size_t count = 0;
        for (std::size_t at = 0; at < h.dispatcher.calls.size(); ++at) {
            count +=
                h.dispatcher.calls[at].action == "Table.samples" && morph::ui::testing::queryOf(h, at).keys.has_value()
                    ? 1
                    : 0;
        }
        return count;
    };
    std::size_t const before = lookups();
    REQUIRE(before > 0);
    click(h, "note");
    CHECK(readJson(*screen, R"({"ref":"plan.note"})") == R"("b")");
    CHECK(lookups() == before);
    click(h, "step");
    CHECK(lookups() == before + 1);
}

// Mutation: evaluate the bound filters and sort only when the bound value changes: the table that got the column
// shows its rows without either.
TEST_CASE("model table: a bound filter and sort over a column not described yet are applied once it is",
          "[ui][table]") {
    TableHarness h;
    auto const screen =
        mountShown(h,
                   document(R"("f":{"init":{"lit":null}},"s":{"init":{"lit":[]}})",
                            R"({"kind":"button","label":"p","testId":"param","onClick":[)"
                            R"({"set":"f","value":{"lit":{"columns":{"c4":{"include":[{"gt":"2"}]}}}}},)"
                            R"({"set":"s","value":{"lit":[{"column":"c4","direction":"desc"}]}}]},)",
                            R"(,"filters":{"ref":"f"},"sort":{"ref":"s"})"),
                   5);
    click(h, "param");
    CHECK_FALSE(lastQuery(h).filters.columns.contains("c4"));
    morph::ui::testing::fireEvent(h, "Lims_SampleModel.samples", {});
    h.advance(1s);
    table::TableDescription const wider = samplesDescription(4);
    h.reply(oldestOpen(h, "Table.samples"), pageJsonAt(wider.revision, 0, 5, 5, h.columnIds(0, 3)));
    replyDescribe(h, wider);
    REQUIRE(openCalls(h, "Table.samples") > 0);
    table::TableQuery const query = lastQuery(h);
    REQUIRE(query.filters.columns.contains("c4"));
    CHECK(query.filters.columns.at("c4").include.front().gt == "2");
    REQUIRE(query.sort.size() == 1);
    CHECK(query.sort.front().column == "c4");
}

// Mutation: keep a cell's nodes when the row widget is given to a row of another key: the badge keeps the icon read
// once for the row before.
TEST_CASE("model table: a cell of a row widget taken for another row has that row's icon", "[ui][table]") {
    TableHarness h;
    auto const screen =
        mountShown(h,
                   document("", "",
                            R"(,"columns":[{"id":"id"},{"id":"name","cell":[{"kind":"badge",)"
                            R"("text":{"row":"name"},"icon":{"if":[{"fn":"eq","args":[{"row":"name"},"row-1"]},)"
                            R"("check",{"if":[{"fn":"eq","args":[{"row":"name"},"row-4"]},"box","clock"]}]}}]}])"),
                   3);
    auto const icons = [&h] {
        std::vector<std::string> out;
        for (int const badge : h.backend.all("Badge")) {
            out.push_back(h.backend.prop(badge, "text") + " " + h.backend.prop(badge, "icon"));
        }
        std::ranges::sort(out);
        return out;
    };
    REQUIRE(icons() == std::vector<std::string>{"row-0 clock", "row-1 check", "row-2 clock"});
    h.backend.clickHeader(tableOf(h), 1);
    h.settle();
    h.reply(oldestOpen(h, "Table.samples"),
            pageJsonOfKeys(0, {3, 4, 5}, 3, lastQuery(h).columns.value_or(std::vector<std::string>{})));
    CHECK(icons() == std::vector<std::string>{"row-3 clock", "row-4 box", "row-5 clock"});
}

// Mutation: read a heading's text when the columns are first laid out alone: the heading stays "Name" beside the
// other texts of the screen.
TEST_CASE("model table: a heading taken from the catalogue follows the session's language", "[ui][table]") {
    TableHarness h;
    h.session.setTranslations([](std::string_view key, std::string_view locale) -> std::optional<std::string> {
        return key == "sample.name" && locale == "de" ? std::optional<std::string>{"Bezeichnung"} : std::nullopt;
    });
    auto const screen = mountShown(
        h, document("", "", R"(,"columns":[{"id":"id"},{"id":"name","label":{"t":"sample.name","fallback":"Name"}}])"),
        3);
    CHECK(headerLabels(h) == std::vector<std::string>{"Id", "Name"});
    h.session.setLocale("de");
    h.settle();
    CHECK(headerLabels(h) == std::vector<std::string>{"Id", "Bezeichnung"});
    h.session.setLocale("en");
    h.settle();
    CHECK(headerLabels(h) == std::vector<std::string>{"Id", "Name"});
}

// Mutation: leave a node's scope out of what a cell reads of its row: `c3` is not asked for, and the dialog's state
// starts from null.
TEST_CASE("model table: a row column that only a cell's scope reads is fetched with the rows", "[ui][table]") {
    TableHarness h;
    auto const screen = h.mount(document(
        "", "",
        R"(,"columns":[{"id":"id"},{"id":"name","cell":[{"kind":"dialog","id":"edit","scope":{"state":{"text":)"
        R"({"init":{"row":"c3"}}}},"children":[{"kind":"text","text":{"ref":"text"}}]}]}])"));
    replyDescribe(h);
    std::vector<std::string> const asked = lastQuery(h).columns.value_or(std::vector<std::string>{});
    CHECK(std::ranges::contains(asked, std::string{"c3"}));
}

// Mutation: let the entry's scope end with the menu's entries: the reply finds it gone, and `done` stays false.
TEST_CASE("model table: a cell's menu entry waiting for a reply goes on after another cell's menu was opened",
          "[ui][table][menu]") {
    TableHarness h;
    addAction(h, "Lims_Slow", R"({"type":"object","properties":{}})",
              morph::ui::ActionInfo{.modelType = "Lims_SampleModel"});
    std::string text =
        document(R"("done":{"init":{"lit":false}})", "",
                 R"(,"cellMenu":[{"label":"Go","onClick":[{"seq":[{"run":"slow"},{"set":"done","value":true}]}]}])");
    text.insert(text.find(R"("view":)"),
                R"("mutations":{"slow":{"model":"lab","action":"Lims_Slow","body":{"obj":{}}}},)");
    auto const screen = mountShown(h, text, 3);
    int const list = tableOf(h);
    h.backend.chooseCellMenu(list, Key{std::int64_t{1}}, 1, {"Go"});
    h.settle();
    REQUIRE(openCalls(h, "Lims_Slow") == 1);
    static_cast<void>(h.backend.rightClickCell(list, Key{std::int64_t{2}}, 1));
    h.settle();
    CHECK(readJson(*screen, R"({"ref":"done"})") == "false");
    h.reply(oldestOpen(h, "Lims_Slow"), "{}");
    CHECK(readJson(*screen, R"({"ref":"done"})") == "true");
}

// Mutation: let a mutation that ends with a run in flight tell the session nothing: row 1 stays marked as busy, with
// no reply to come that would free it.
TEST_CASE("model table: the rows of a run whose mutation ended are free once it is answered", "[ui][table][busy]") {
    TableHarness h;
    addAction(h, "Lims_Slow", R"({"type":"object","properties":{"row":{"x-rowOf":"Lims_SampleModel.samples"}}})",
              morph::ui::ActionInfo{.modelType = "Lims_SampleModel"});
    auto const screen =
        mountShown(h,
                   document("",
                            R"({"kind":"button","label":"o","testId":"open","onClick":[{"open":"dlg"}]},)"
                            R"({"kind":"dialog","id":"dlg","scope":{"mutations":{)"
                            R"("slow":{"model":"lab","action":"Lims_Slow","body":{"obj":{"row":1}}}}},"children":[)"
                            R"({"kind":"button","label":"g","testId":"go","onClick":[{"run":"slow"}]},)"
                            R"({"kind":"button","label":"c","testId":"close","onClick":[{"close":"dlg"}]}]},)",
                            ""),
                   3);
    morph::ui::TableRows const& rows = *morph::ui::testing::elementOf(*screen, "list").tableRows;
    click(h, "open");
    click(h, "go");
    REQUIRE(openCalls(h, "Lims_Slow") == 1);
    std::size_t const sent = oldestOpen(h, "Lims_Slow");
    CHECK(rows.states().isBusy(table::RowId{std::int64_t{1}}));
    click(h, "close");
    h.dispatcher.calls.at(sent).promise.resolve("{}");
    h.settle();
    CHECK_FALSE(rows.states().isBusy(table::RowId{std::int64_t{1}}));
}
