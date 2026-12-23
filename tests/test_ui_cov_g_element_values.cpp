// SPDX-License-Identifier: Apache-2.0

// A table's element values, read by name from a document, are the same whatever backs the table: each kind of table
// answers the names it has, and a name it has not is null.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <morph/forms/engine/form_session.hpp>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../src/ui/table_values.hpp"
#include "ui_table_support.hpp"

#ifndef MORPH_SOURCE_ROOT
#error "MORPH_SOURCE_ROOT is not defined - tests/CMakeLists.txt must forward the source tree's root"
#endif

namespace {
using namespace morph;
using morph::ui::testing::kModelTable;
using morph::ui::testing::kThree;
using morph::ui::testing::readJson;
using morph::ui::testing::replyDescribe;
using morph::ui::testing::rowsDoc;
using morph::ui::testing::TableHarness;

constexpr std::string_view kRowsSchema = R"({"type":"object","title":"Rows","properties":{
  "rows":{"type":"array","title":"Rows","x-order":0,"items":{"type":"object","properties":{
    "mass":{"type":["object","null"],"title":"Mass","x-decimalPlaces":3,"x-order":0},
    "note":{"type":["string","null"],"title":"Note","x-order":2}}}}}})";

constexpr std::string_view kGrid = R"({"vocab":"ui/1","id":"rows","models":{"sample":{"type":"Lims_SampleModel"}},
  "view":{"kind":"column","children":[
    {"kind":"form","id":"rec","model":"sample","action":"Lims_RecordRows","submit":"explicit"},
    {"kind":"table","id":"t","testId":"t","form":"rec","field":"rows","columns":[{"id":"mass","field":"mass","label":"Mass"},{"id":"note","field":"note","label":"Note"}]}]}})";

// NOLINTNEXTLINE(cert-err58-cpp,bugprone-throwing-static-initialization): a test table; an allocation failure at start-up ends the run either way.
std::vector<std::string_view> const kNames = {
    "layout",  "visibleColumns", "hiddenCount", "filters",      "modifiedCount", "modifiedRows",      "errorCount",
    "editing", "selection",      "busyCount",   "selectionSet", "selectedCount", "selectedCountKind", "activeKey",
    "sort",    "viewCount",      "page",        "pageCount",    "pageFirst",     "pageLast",          "sourceCount",
    "pending", "error",          "failed",      "nothing",      "visible",       "enabled",           "valid"};

struct Expect {
    std::string_view name;
    std::string_view value;
};

// NOLINTNEXTLINE(cert-err58-cpp,bugprone-throwing-static-initialization): a test table; an allocation failure at start-up ends the run either way.
std::vector<Expect> const kRows = {
    {.name = "layout", .value = R"({"hidden":[],"order":["id","name","weight"],"pinned":0,"widths":{}})"},
    {.name = "visibleColumns", .value = R"(["id","name","weight"])"},
    {.name = "hiddenCount", .value = R"(0)"},
    {.name = "filters", .value = R"({"columns":{},"groups":[]})"},
    {.name = "modifiedCount", .value = R"(0)"},
    {.name = "modifiedRows", .value = R"(0)"},
    {.name = "errorCount", .value = R"(0)"},
    {.name = "editing", .value = R"(null)"},
    {.name = "selection", .value = R"([])"},
    {.name = "busyCount", .value = R"(0)"},
    {.name = "selectionSet", .value = R"({"keys":[]})"},
    {.name = "selectedCount", .value = R"(0)"},
    {.name = "selectedCountKind", .value = R"("exact")"},
    {.name = "activeKey", .value = R"(null)"},
    {.name = "sort", .value = R"([])"},
    {.name = "viewCount", .value = R"(3)"},
    {.name = "page", .value = R"(0)"},
    {.name = "pageCount", .value = R"(1)"},
    {.name = "pageFirst", .value = R"(1)"},
    {.name = "pageLast", .value = R"(3)"},
    {.name = "sourceCount", .value = R"(3)"},
    {.name = "pending", .value = R"(false)"},
    {.name = "error", .value = R"(null)"},
    {.name = "failed", .value = R"(null)"},
    {.name = "nothing", .value = R"(null)"},
    {.name = "visible", .value = R"(true)"},
    {.name = "enabled", .value = R"(true)"},
    {.name = "valid", .value = R"(true)"},
};

// NOLINTNEXTLINE(cert-err58-cpp,bugprone-throwing-static-initialization): a test table; an allocation failure at start-up ends the run either way.
std::vector<Expect> const kModel = {
    {.name = "layout", .value = R"({"hidden":[],"order":["id","name","c3"],"pinned":0,"widths":{}})"},
    {.name = "visibleColumns", .value = R"(["id","name","c3"])"},
    {.name = "hiddenCount", .value = R"(0)"},
    {.name = "filters", .value = R"({"columns":{},"groups":[]})"},
    {.name = "modifiedCount", .value = R"(0)"},
    {.name = "modifiedRows", .value = R"(0)"},
    {.name = "errorCount", .value = R"(0)"},
    {.name = "editing", .value = R"(null)"},
    {.name = "selection", .value = R"([])"},
    {.name = "busyCount", .value = R"(0)"},
    {.name = "selectionSet", .value = R"({"keys":[]})"},
    {.name = "selectedCount", .value = R"(0)"},
    {.name = "selectedCountKind", .value = R"("exact")"},
    {.name = "activeKey", .value = R"(null)"},
    {.name = "sort", .value = R"([])"},
    {.name = "viewCount", .value = R"(null)"},
    {.name = "page", .value = R"(0)"},
    {.name = "pageCount", .value = R"(1)"},
    {.name = "pageFirst", .value = R"(0)"},
    {.name = "pageLast", .value = R"(0)"},
    {.name = "sourceCount", .value = R"(0)"},
    {.name = "pending", .value = R"(true)"},
    {.name = "error", .value = R"(null)"},
    {.name = "failed", .value = R"([])"},
    {.name = "nothing", .value = R"(null)"},
    {.name = "visible", .value = R"(true)"},
    {.name = "enabled", .value = R"(true)"},
    {.name = "valid", .value = R"(true)"},
};

// NOLINTNEXTLINE(cert-err58-cpp,bugprone-throwing-static-initialization): a test table; an allocation failure at start-up ends the run either way.
std::vector<Expect> const kGridValues = {
    {.name = "layout", .value = R"({"hidden":[],"order":["mass","note"],"pinned":0,"widths":{}})"},
    {.name = "visibleColumns", .value = R"(["mass","note"])"},
    {.name = "hiddenCount", .value = R"(0)"},
    {.name = "filters", .value = R"({"columns":{},"groups":[]})"},
    {.name = "modifiedCount", .value = R"(0)"},
    {.name = "modifiedRows", .value = R"(0)"},
    {.name = "errorCount", .value = R"(0)"},
    {.name = "editing", .value = R"(null)"},
    {.name = "selection", .value = R"(null)"},
    {.name = "busyCount", .value = R"(0)"},
    {.name = "selectionSet", .value = R"({"keys":[]})"},
    {.name = "selectedCount", .value = R"(0)"},
    {.name = "selectedCountKind", .value = R"("exact")"},
    {.name = "activeKey", .value = R"(null)"},
    {.name = "sort", .value = R"([])"},
    {.name = "viewCount", .value = R"(0)"},
    {.name = "page", .value = R"(0)"},
    {.name = "pageCount", .value = R"(1)"},
    {.name = "pageFirst", .value = R"(0)"},
    {.name = "pageLast", .value = R"(0)"},
    {.name = "sourceCount", .value = R"(0)"},
    {.name = "pending", .value = R"(false)"},
    {.name = "error", .value = R"(null)"},
    {.name = "failed", .value = R"(null)"},
    {.name = "nothing", .value = R"(null)"},
    {.name = "visible", .value = R"(true)"},
    {.name = "enabled", .value = R"(true)"},
    {.name = "valid", .value = R"(true)"},
};

void check(TableHarness& h, std::unique_ptr<ui::Screen> const& screen, std::string_view id,
           std::vector<Expect> const& expected) {
    static_cast<void>(h);
    for (Expect const& e : expected) {
        CAPTURE(e.name);
        CHECK(readJson(*screen, R"({"ref":")" + std::string{id} + "." + std::string{e.name} + R"("})") == e.value);
    }
}

}  // namespace

TEST_CASE("covg element values: a table over rows answers the names a table has", "[covg][ui][table]") {
    TableHarness h;
    auto screen = h.mount(rowsDoc(kThree));
    check(h, screen, "list", kRows);
}

TEST_CASE("covg element values: a model table that has not been answered yet is pending", "[covg][ui][table]") {
    TableHarness h;
    auto screen = h.mount(std::string{kModelTable});
    replyDescribe(h);
    check(h, screen, "list", kModel);
}

// Mutation: leave `viewCountKind`, `undecided`, `awaiting` or `failed` out of the loader's list of table values (the
// document is refused: "the table `list` has no value `…`").
TEST_CASE("covg element values: a document reads a model table's counts by name, and the loader takes each",
          "[covg][ui][table]") {
    TableHarness h;
    std::string const text =
        R"({"vocab":"ui/1","id":"samples","models":{"lab":{"type":"Lims_SampleModel"}},"view":{"kind":"column",)"
        R"("children":[{"kind":"text","testId":"counts","text":{"fn":"format","args":["{0} {1} {2} {3}",)"
        R"({"fn":"coalesce","args":[{"ref":"list.viewCountKind"},"none"]},{"ref":"list.undecided"},)"
        R"({"fn":"count","args":[{"ref":"list.awaiting"}]},{"fn":"count","args":[{"ref":"list.failed"}]}]}},)"
        R"({"kind":"table","id":"list","testId":"list","model":"lab","table":"samples"}]}})";
    auto screen = h.mount(text);
    replyDescribe(h);
    CHECK(h.diagnostics.empty());
    // No rows reply yet: the total is unknown, so its kind is null; nothing is undecided, awaited or failed.
    CHECK(h.text("counts") == "none 0 0 0");
}

TEST_CASE("covg element values: a form grid answers its edits and its selection", "[covg][ui][table]") {
    TableHarness h;
    ui::testing::addAction(h, "Lims_RecordRows", std::string{kRowsSchema},
                           ui::ActionInfo{.modelType = "Lims_SampleModel"});
    auto screen = h.mount(std::string{kGrid});
    ui::testing::elementOf(*screen, "rec").form->prefill(R"({"rows":[{},{}]})");
    h.settle();
    check(h, screen, "t", kGridValues);
}

TEST_CASE("covg element values: a selection of rows and the busy rows of a table are counted", "[covg][ui][table]") {
    TableHarness h;
    std::string const text = rowsDoc(kThree, R"(,"selectionMode":"multiple")");
    auto screen = h.mount(text);
    int const table = h.backend.all("Table").front();
    h.backend.clickRow(table, ui::Key{std::string{"a"}});
    h.backend.ctrlClickRow(table, ui::Key{std::string{"c"}});
    h.settle();
    CHECK(readJson(*screen, R"({"ref":"list.selectedCount"})") == "2");
    CHECK(readJson(*screen, R"({"ref":"list.selectedCountKind"})") == R"("exact")");
    CHECK(readJson(*screen, R"({"ref":"list.selection"})") == R"(["a","c"])");
    CHECK(readJson(*screen, R"({"ref":"list.selectionSet"})") == R"({"keys":["a","c"]})");
}

namespace {

// A rows table `t` over the state `items`, a page of @p pageSize rows, with a text over the raw list and a text over
// the table's element values; the buttons write @p fill rows (ids 1 up) and then one row into `items`.
std::string laggingTable(int fill, int pageSize) {
    auto const rowsUpTo = [](int last) {
        std::string rows;
        for (int id = 1; id <= last; ++id) {
            rows += (id == 1 ? "" : ",") + std::string{R"({"id":)"} + std::to_string(id) + R"(,"n":)" +
                    std::to_string(id) + "}";
        }
        return "[" + rows + "]";
    };
    return std::string{R"({"vocab":"ui/1","id":"lag","state":{"items":{"init":{"lit":[]}}},
      "view":{"kind":"column","children":[
        {"kind":"text","testId":"raw","text":{"fn":"format","args":["{0}",{"fn":"count","args":[{"ref":"items"}]}]}},
        {"kind":"text","testId":"values","text":{"fn":"format","args":["{0} {1} {2}",
          {"ref":"t.viewCount"},{"ref":"t.pageFirst"},{"ref":"t.pageLast"}]}},
        {"kind":"table","id":"t","rows":{"ref":"items"},"key":{"row":"id"},"pageSize":)"} +
           std::to_string(pageSize) + R"(,
          "columns":[{"id":"n","label":"N"}]},
        {"kind":"button","testId":"fill","label":"fill","onClick":[{"set":"items","value":{"lit":)" +
           rowsUpTo(fill) + R"(}}]},
        {"kind":"button","testId":"shrink","label":"shrink","onClick":[{"set":"items","value":{"lit":)" +
           rowsUpTo(1) + R"(}}]}]}})";
}

// What one owner turn left on the screen: the text over the raw list, the element values, and the rows drawn.
struct Turn {
    std::string raw;
    std::string values;
    std::size_t drawn = 0;
};

Turn turnOf(ui::testing::Harness const& h) {
    return Turn{.raw = h.text("raw"),
                .values = h.text("values"),
                .drawn = h.backend.children(h.backend.all("Table").front()).size()};
}

// The element values agree with the drawn page: no rows and a count of 0, or a page of `pageLast - pageFirst + 1`
// rows.
bool valuesAgree(Turn const& turn) {
    std::istringstream read{turn.values};
    std::size_t viewCount = 0;
    std::size_t first = 0;
    std::size_t last = 0;
    read >> viewCount >> first >> last;
    if (turn.drawn == 0) {
        return viewCount == 0;
    }
    return viewCount > 0 && last + 1 >= first && last + 1 - first == turn.drawn;
}

// Clicks @p button, then runs the owner one task at a time, and returns what each turn left.
std::vector<Turn> turnsAfter(ui::testing::Harness& h, std::string_view button) {
    h.backend.click(h.byTestId("Button", button));
    std::vector<Turn> turns{turnOf(h)};
    while (h.owner.runOne()) {
        turns.push_back(turnOf(h));
    }
    return turns;
}

}  // namespace

// Mutations: write the table's version outside the flush that draws its page (the element values follow one turn
// late); leave the engine of a small table unflushed after its rows are assigned (the rows follow the raw list one
// turn late).
TEST_CASE("covg element values: a rows table's element values change in the turn its drawn rows do",
          "[covg][ui][table]") {
    struct Size {
        char const* name;
        int fill;
        bool sameTurnAsRaw;
    };
    // Under the engine's small-table bound the rows are ordered in one step; above it they arrive in steps, later.
    auto const size =
        GENERATE(Size{.name = "small", .fill = 3, .sameTurnAsRaw = true},
                 Size{.name = "above the engine's small-table bound", .fill = 2100, .sameTurnAsRaw = false});
    CAPTURE(size.name);
    ui::testing::Harness h;
    auto screen = h.mount(laggingTable(size.fill, 25));
    REQUIRE(turnOf(h).drawn == 0);
    for (std::string_view const button : {"fill", "shrink"}) {
        CAPTURE(button);
        std::vector<Turn> const turns = turnsAfter(h, button);
        for (std::size_t at = 0; at < turns.size(); ++at) {
            CAPTURE(at, turns.at(at).raw, turns.at(at).values, turns.at(at).drawn);
            CHECK(valuesAgree(turns.at(at)));
        }
        Turn const& last = turns.back();
        std::string const expected = button == "fill" ? std::to_string(size.fill) : "1";
        CHECK(last.raw == expected);
        CHECK(last.values.starts_with(expected + " "));
        if (size.sameTurnAsRaw) {
            // The first turn that shows the new raw count shows the new rows and values too.
            auto const changed = std::ranges::find_if(turns, [&](Turn const& turn) { return turn.raw == expected; });
            REQUIRE(changed != turns.end());
            CHECK(changed->values == last.values);
            CHECK(changed->drawn == last.drawn);
        }
    }
}

// Mutation: put `hoveredKey` back in the loader's list of table values.
TEST_CASE("covg element values: a document reading a table's hoveredKey is refused", "[covg][ui][table]") {
    std::string const text =
        R"({"vocab":"ui/1","id":"samples","state":{"items":{"init":{"lit":)" + std::string{kThree} +
        R"(}}},"view":{"kind":"column","children":[)"
        R"({"kind":"text","testId":"hovered","text":{"fn":"coalesce","args":[{"ref":"list.hoveredKey"},"none"]}},)"
        R"({"kind":"table","id":"list","testId":"list","rows":{"ref":"items"},"key":{"row":"id"},)"
        R"("columns":[{"id":"id","label":"Id"},{"id":"name","label":"Name"}]}]}})";
    CHECK(ui::testing::refusalOf(text).contains("the table `list` has no value `hoveredKey`"));
}

// The loader takes the names in `kTableValues`, and the interpreter writes each name it answers as `tableValue("…")`,
// which refuses at compile time a name the list does not hold. This closes the other direction: a listed name that
// no `tableValue("…")` in src/ui answers reads null on every table, a promise the document vocabulary makes and the
// interpreter does not keep. The two sets must agree.
// Mutation: add a name to `kTableValues` without answering it, or delete one of the interpreter's answers.
TEST_CASE("covg element values: every table value the loader takes is one the interpreter answers",
          "[covg][ui][table]") {
    namespace fs = std::filesystem;
    fs::path const sources = fs::path{MORPH_SOURCE_ROOT} / "src" / "ui";
    REQUIRE(fs::is_directory(sources));
    // A plain scan, not std::regex: libstdc++'s regex executor trips gcc's -Walloc-zero under -Werror.
    constexpr std::string_view opener{"tableValue(\""};
    std::set<std::string> answered;
    std::size_t files = 0;
    for (auto const& entry : fs::directory_iterator{sources}) {
        std::string const extension = entry.path().extension().string();
        if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".hpp")) {
            continue;
        }
        ++files;
        std::ifstream in{entry.path(), std::ios::binary};
        std::string const source{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
        for (std::size_t at = source.find(opener); at != std::string::npos; at = source.find(opener, at + 1)) {
            std::size_t const begin = at + opener.size();
            std::size_t end = begin;
            while (end < source.size() &&
                   ((source[end] >= 'A' && source[end] <= 'Z') || (source[end] >= 'a' && source[end] <= 'z'))) {
                ++end;
            }
            if (end > begin && source.compare(end, 2, "\")") == 0) {
                answered.insert(source.substr(begin, end - begin));
            }
        }
    }
    REQUIRE(files > 0);
    std::set<std::string> listed;
    for (std::string_view const name : ui::detail::kTableValues) {
        listed.insert(std::string{name});
    }
    std::vector<std::string> unanswered;
    std::ranges::set_difference(listed, answered, std::back_inserter(unanswered));
    std::vector<std::string> unlisted;
    std::ranges::set_difference(answered, listed, std::back_inserter(unlisted));
    CAPTURE(unanswered, unlisted);
    CHECK(unanswered.empty());
    CHECK(unlisted.empty());
}
