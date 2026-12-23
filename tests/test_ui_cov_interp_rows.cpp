// SPDX-License-Identifier: Apache-2.0

// A rows table's `rowSpans`: the spans a row names reach the table, and a value that is no list of spans is reported.
// The text a column shows for each kind of value, and a timestamp's second or day as it shows and filters by it.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <morph/ui/mount.hpp>
#include <morph/util/datetime.hpp>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"
#include "ui_table_support.hpp"

namespace ui = morph::ui;

namespace {

using ui::testing::Harness;

// Three rows over columns a, b and c, each with the `spans` the case gives it.
std::string spanDocument(std::string const& firstSpans, std::string const& secondSpans) {
    return R"({"vocab":"ui/1","id":"spans",
      "state":{"items":{"init":{"lit":[{"id":1,"a":"a1","b":"b1","c":"c1","spans":)" +
           firstSpans + R"(},{"id":2,"a":"a2","b":"b2","c":"c2","spans":)" + secondSpans +
           R"(},{"id":3,"a":"a3","b":"b3","c":"c3","spans":null}]}}},
      "view":{"kind":"table","testId":"t","rows":{"ref":"items"},"key":{"row":"id"},"rowSpans":{"row":"spans"},
        "columns":[{"id":"a","label":"A"},{"id":"b","label":"B"},{"id":"c","label":"C"}]}})";
}

std::string spansOfRow(Harness const& h, std::string const& key) {
    for (int const row : h.backend.all("Row")) {
        if (h.backend.prop(row, "rowKey") == key) {
            std::string const value = h.backend.prop(row, "rowSpans");
            return value.empty() ? "-" : value;
        }
    }
    return "no row";
}

std::size_t reportsOf(Harness const& h, std::string const& text) {
    return static_cast<std::size_t>(std::ranges::count_if(
        h.diagnostics, [&text](ui::Refusal const& refusal) { return refusal.reason.contains(text); }));
}

// A table `t` over @p count rows, keyed 1 to @p count, whose `at` is the timestamp a date input sets: the
// input `t<key>` writes the state `t<key>`, as no literal holds a timestamp. The column `at` shows its value to the
// second and has the members @p atMembers.
std::string stampsDocument(std::size_t count, std::string_view atMembers) {
    std::string state;
    std::string inputs;
    std::string rows;
    for (std::size_t key = 1; key <= count; ++key) {
        std::string const name = "t" + std::to_string(key);
        std::string const separator = key == 1 ? "" : ",";
        state.append(separator).append(R"(")").append(name).append(R"(":{"type":"timestamp"})");
        inputs.append(R"({"kind":"dateTimeInput","testId":")")
            .append(name)
            .append(R"(","value":{"ref":")")
            .append(name)
            .append(R"("},"onChange":[{"set":")")
            .append(name)
            .append(R"(","value":{"ref":"event"}}]},)");
        rows.append(separator)
            .append(R"({"obj":{"id":)")
            .append(std::to_string(key))
            .append(R"(,"at":{"ref":")")
            .append(name)
            .append(R"("}}})");
    }
    return R"({"vocab":"ui/1","id":"stamps","state":{)" + state + R"(},"view":{"kind":"column","children":[)" +
           inputs + R"({"kind":"table","id":"list","testId":"t","rows":{"list":[)" + rows +
           R"(]},"key":{"row":"id"},"columns":[{"id":"id","label":"Id"},{"id":"at","label":"At",)" +
           std::string{atMembers} + "}]}]}}";
}

// Sets each row's timestamp, the row keyed n taking `millis[n - 1]` milliseconds from 1970-01-01T00:00:00Z.
void setStamps(morph::ui::testing::TableHarness& h, std::vector<std::int64_t> const& millis) {
    for (std::size_t at = 0; at < millis.size(); ++at) {
        morph::time::DateTime const instant{
            std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{millis.at(at)}}};
        h.backend.setDateTime(h.byTestId("DateTimeInput", "t" + std::to_string(at + 1)),
                              morph::time::Timestamp{instant});
        h.settle();
    }
}

// The keys of the rows the table `t` shows, of the keys 1 to @p count.
std::vector<std::int64_t> shownKeys(morph::ui::testing::TableHarness& h, std::int64_t count) {
    int const table = h.byTestId("Table", "t");
    std::vector<std::int64_t> keys;
    for (std::int64_t key = 1; key <= count; ++key) {
        if (h.backend.tableRow(table, ui::Key{key})) {
            keys.push_back(key);
        }
    }
    return keys;
}

}  // namespace

TEST_CASE("cov rows: a row's spans name a column, and rows and columns from one", "[ui][interpreter][table][cov]") {
    Harness h;
    auto const screen = h.mount(spanDocument(R"([{"column":"a","rows":2},{"column":"b","columns":2}])", "null"));
    CHECK(spansOfRow(h, "1") == "0:2,1:1x2");  // rows default to one
    CHECK(spansOfRow(h, "2") == "-");
    CHECK(reportsOf(h, "rowSpans is") == 0);
}

TEST_CASE("cov rows: spans that are no list of spans are reported once for the table",
          "[ui][interpreter][table][cov]") {
    Harness h;
    auto const screen = h.mount(spanDocument(R"("wide")", R"("wider")"));
    CHECK(spansOfRow(h, "1") == "-");
    CHECK(reportsOf(h, "rowSpans is \"wide\"") == 1);
    CHECK(reportsOf(h, "rowSpans is") == 1);  // the second row's value is not reported again
}

TEST_CASE("cov rows: a span with no column, an unknown one or a count that is no whole number is dropped",
          "[ui][interpreter][table][cov]") {
    Harness h;
    auto const screen = h.mount(spanDocument(
        R"([{"rows":2},{"column":"nope","rows":2},{"column":"a","rows":"two"},{"column":"b","columns":0},)"
        R"({"column":"b","columns":"x"},{"column":"c","rows":-1},{"column":"b","rows":2}])",
        "null"));
    CHECK(spansOfRow(h, "1") == "1:2");  // only the last span is well formed
    CHECK(reportsOf(h, "rowSpans is") == 1);
}

// Mutation: a widget's spans compared with what the new row was told, which is nothing (row 4 keeps the span of row 1,
// whose widget it took).
TEST_CASE("cov rows: a row that takes the widget of a removed spanning row has no span",
          "[ui][interpreter][table][cov]") {
    Harness h;
    std::string document = spanDocument(R"([{"column":"a","rows":2}])", "null");
    std::string const view = R"("view":{"kind":"table")";
    document.replace(
        document.find(view), view.size(),
        R"("view":{"kind":"column","children":[{"kind":"button","testId":"swap","label":"Swap","onClick":)"
        R"([{"set":"items","value":{"lit":[{"id":4,"a":"a4","b":"b4","c":"c4","spans":null},)"
        R"({"id":5,"a":"a5","b":"b5","c":"c5","spans":null},)"
        R"({"id":6,"a":"a6","b":"b6","c":"c6","spans":null}]}}]},{"kind":"table")");
    document.insert(document.rfind('}'), "]}");
    auto const screen = h.mount(document);
    REQUIRE(spansOfRow(h, "1") == "0:2");
    std::set<int> before;
    std::ranges::copy(h.backend.all("Row"), std::inserter(before, before.end()));
    h.backend.click(h.byTestId("Button", "swap"));
    h.settle();
    std::vector<int> const after = h.backend.all("Row");
    REQUIRE(std::ranges::any_of(after, [&before](int row) { return before.contains(row); }));  // widgets are reused
    for (std::string const key : {"4", "5", "6"}) {
        CAPTURE(key);
        std::string const spans = spansOfRow(h, key);
        CHECK((spans == "none" || spans == "-"));
    }
}

// Mutation: tone and label set only when the new row has them (the heading of B keeps row 2's).
TEST_CASE("cov rows: a group heading that takes the widget of a removed row has neither its tone nor its label",
          "[ui][interpreter][table][cov]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab":"ui/1","id":"tones",
      "state":{"items":{"init":{"lit":[{"id":1,"g":"A","tone":null},{"id":2,"g":"A","tone":"err"}]}}},
      "view":{"kind":"column","children":[
        {"kind":"button","testId":"swap","label":"Swap","onClick":[
          {"set":"items","value":{"lit":[{"id":1,"g":"A","tone":null},{"id":3,"g":"B","tone":null}]}}]},
        {"kind":"table","testId":"t","rows":{"ref":"items"},"key":{"row":"id"},"rowTone":{"row":"tone"},
         "rowLabel":{"row":"g"},"group":{"by":{"row":"g"},"heading":{"kind":"text","text":{"row":"key"}}},
         "columns":[{"id":"g","label":"G"}]}]}})");
    auto const headings = [&h] {
        std::vector<int> rows = h.backend.all("Row");
        std::erase_if(rows, [&h](int row) { return h.backend.prop(row, "heading") != "true"; });
        return rows;
    };
    auto const rows = h.backend.all("Row");
    auto const red = std::ranges::find_if(rows, [&h](int row) { return h.backend.prop(row, "tone") == "Err"; });
    REQUIRE(red != rows.end());
    REQUIRE(headings().size() == 1);
    h.backend.click(h.byTestId("Button", "swap"));
    h.settle();
    std::vector<int> const now = headings();
    REQUIRE(now.size() == 2);
    REQUIRE(std::ranges::contains(now, *red));  // B's heading took row 2's widget
    CHECK(h.backend.prop(*red, "tone") == "none");
    CHECK(h.backend.prop(*red, "label").empty());
}

TEST_CASE("cov rows: a column shows and copies each kind of value by its display parts",
          "[ui][interpreter][table][cov]") {
    morph::ui::testing::TableHarness h;
    auto const screen = h.mount(R"({"vocab":"ui/1","id":"d",
      "state":{"items":{"init":{"lit":[
        {"id":1,"amount":{"num":12345,"den":1000,"dp":3},"weight":{"num":2,"den":1,"dp":0,"unit":"g"},"flag":true,
         "day":"2026-11-20","code":3,"gone":null,"name":"x"},
        {"id":2,"amount":7,"weight":{"num":5,"den":2,"dp":1},"flag":false,"day":"junk","code":4,"gone":null,"name":"y"}]}}},
      "view":{"kind":"table","id":"t","testId":"t","rows":{"ref":"items"},"key":{"row":"id"},"selectionMode":"multiple",
        "columns":[{"id":"id","label":"Id"},
          {"id":"amount","label":"Amount","decimals":2,"rounding":"halfUp","padPlaces":true,"grouping":true},
          {"id":"weight","label":"Weight","unit":"g"},
          {"id":"flag","label":"Flag","labels":{"lit":[{"operand":"true","text":"Yes"}]}},
          {"id":"day","label":"Day","date":"dd.MM.yyyy"},
          {"id":"code","label":"Code","labels":{"lit":[{"operand":"3","text":"three"}]}},
          {"id":"gone","label":"Gone","empty":"-"},
          {"id":"name","label":"Name"}]}})");
    int const table = h.byTestId("Table", "t");
    CHECK(morph::ui::testing::cellText(h, 1, "amount") == "12.35");  // rounded half up to two places
    CHECK(morph::ui::testing::cellText(h, 2, "amount") == "7.00");   // an integer, padded to them
    CHECK(morph::ui::testing::cellText(h, 1, "weight") == "2 g");    // a quantity keeps its unit
    CHECK(morph::ui::testing::cellText(h, 2, "weight") == "2.5");    // a decimal has none
    CHECK(morph::ui::testing::cellText(h, 1, "flag") == "Yes");      // a flag with a label
    CHECK(morph::ui::testing::cellText(h, 2, "flag") == "false");    // and one without
    CHECK(morph::ui::testing::cellText(h, 1, "code") == "three");
    CHECK(morph::ui::testing::cellText(h, 2, "code") == "4");
    CHECK(morph::ui::testing::cellText(h, 1, "gone") == "-");
    h.backend.selectRows(table, {morph::ui::Key{std::int64_t{1}}, morph::ui::Key{std::int64_t{2}}});
    h.settle();
    morph::ui::testing::pressCopy(h, table);
    CHECK(morph::ui::testing::clipboardText(h) ==
          "1\t12.35\t2 g\tYes\t2026-11-20\tthree\t-\tx\n"
          "2\t7.00\t2.5\tfalse\tjunk\t4\t-\ty");
}

// Timestamps to the second: the cell a rows table shows and filters by and the cell it sorts and filters on are both
// the second rounded down, so -1 ms is -1 s. The expected texts and rows are fixed values, not ones computed here.
// The column declares its kind, so the menu reads its cell as a `DateTime` whether or not the column is in use.
// Mutation: truncate the seconds toward zero in either reader (-1 ms shows and filters as 1970-01-01 00:00:00).
TEST_CASE("cov rows: timestamps to the second, a row shows and filters by the second it sorts on",
          "[ui][interpreter][table][cov]") {
    morph::ui::testing::TableHarness h;
    auto const screen = h.mount(stampsDocument(5, R"("kind":"dateTime","date":"yyyy-MM-dd HH:mm:ss")"));
    setStamps(h, {-1001, -1000, -1, 0, 999});
    CHECK(morph::ui::testing::cellText(h, 1, "at") == "1969-12-31 23:59:58");
    CHECK(morph::ui::testing::cellText(h, 2, "at") == "1969-12-31 23:59:59");
    CHECK(morph::ui::testing::cellText(h, 3, "at") == "1969-12-31 23:59:59");
    CHECK(morph::ui::testing::cellText(h, 4, "at") == "1970-01-01 00:00:00");
    CHECK(morph::ui::testing::cellText(h, 5, "at") == "1970-01-01 00:00:00");
    // The menu's filter takes the cell the row shows; the rows it keeps are those whose sorted cell is that second.
    int const table = h.byTestId("Table", "t");
    std::size_t const at = 1;  // the columns are `id` and `at`
    h.backend.chooseCellMenu(table, ui::Key{std::int64_t{3}}, at, {"Filter by this value"});
    h.settle();
    CHECK(shownKeys(h, 5) == std::vector<std::int64_t>{2, 3});
}

// A column that declares no kind is of the kind its cells infer, also for a menu opened before anything sorts or
// filters on it: "Filter by this value" on an inferred `DateTime` cell keeps the rows of that second, whether the
// column's kind is not yet resolved (nothing reads the column) or resolved (a sort on it put it in use). The rows
// are fixed values. Mutation: the menu reading the column's kind as `Text` until the column is in use (the filter
// takes the second count as text and keeps every row).
TEST_CASE("cov rows: a column of no declared kind filters by a timestamp before anything reads the column",
          "[ui][interpreter][table][cov]") {
    morph::ui::testing::TableHarness h;
    auto const screen = h.mount(stampsDocument(5, R"("sortable":true,"date":"yyyy-MM-dd HH:mm:ss")"));
    setStamps(h, {-1001, -1000, -1, 0, 999});
    int const table = h.byTestId("Table", "t");
    std::size_t const at = 1;  // the columns are `id` and `at`
    SECTION("not yet resolved") {}
    SECTION("resolved by a sort") {
        h.backend.clickHeader(table, at);
        h.settle();
    }
    h.backend.chooseCellMenu(table, ui::Key{std::int64_t{3}}, at, {"Filter by this value"});
    h.settle();
    CHECK(shownKeys(h, 5) == std::vector<std::int64_t>{2, 3});
}

// A column that declares itself `date` holds a timestamp as its day, rounded down, in the cell it filters on and in
// the cell a menu opens on, so filtering by a row's value keeps that row. Mutation: read the menu's cell as seconds
// (no row is kept), or truncate the day toward zero (-1 ms keeps the rows of 1970-01-01).
TEST_CASE("cov rows: a date column filters a timestamp by its day, rounded down", "[ui][interpreter][table][cov]") {
    morph::ui::testing::TableHarness h;
    auto const screen = h.mount(stampsDocument(4, R"("kind":"date")"));
    setStamps(h, {86'400'000, 86'399'999, -1, 0});
    int const table = h.byTestId("Table", "t");
    std::size_t const at = 1;  // the columns are `id` and `at`
    SECTION("1970-01-02") {
        h.backend.chooseCellMenu(table, ui::Key{std::int64_t{1}}, at, {"Filter by this value"});
        h.settle();
        CHECK(shownKeys(h, 4) == std::vector<std::int64_t>{1});
    }
    SECTION("1969-12-31") {
        h.backend.chooseCellMenu(table, ui::Key{std::int64_t{3}}, at, {"Filter by this value"});
        h.settle();
        CHECK(shownKeys(h, 4) == std::vector<std::int64_t>{3});
    }
}

// Mutation: the shown text of the kind the value has (a timestamp shows as a date-time) rather than the kind the
// column declares: the day 1970-01-02 shows as "1970-01-02 00:00".
TEST_CASE("cov rows: a date column shows a timestamp as the day it filters by", "[ui][interpreter][table][cov]") {
    morph::ui::testing::TableHarness h;
    auto const screen = h.mount(stampsDocument(2, R"("kind":"date")"));
    setStamps(h, {86'400'000, -1});
    CHECK(morph::ui::testing::cellText(h, 1, "at") == "1970-01-02");
    CHECK(morph::ui::testing::cellText(h, 2, "at") == "1969-12-31");
}
