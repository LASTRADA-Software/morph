// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/interpreter.hpp>
#include <morph/ui/mount.hpp>
#include <morph/ui/select_list.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <morph/ui/view.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "ui_interpreter_support.hpp"

namespace ui = morph::ui;
using ui::testing::Harness;
using ui::testing::readJson;

namespace {

ui::Key key(std::int64_t value) { return ui::Key{value}; }

ui::SelectOption option(std::int64_t id, std::string label, std::string group = {}, std::string detail = {}) {
    return {.key = key(id), .label = std::move(label), .group = std::move(group), .detail = std::move(detail)};
}

/// The list's rows: each option's label, each heading after `# ` with how many options it has.
std::vector<std::string> shown(ui::SelectList const& list) {
    std::vector<std::string> out;
    for (ui::SelectRow const& row : list.rows()) {
        ui::SelectOption const& at = list.options().at(row.option);
        out.push_back(row.heading ? "# " + at.group + " " + std::to_string(row.count) : at.label);
    }
    return out;
}

using Rows = std::vector<std::string>;

}  // namespace

TEST_CASE("select: a text is found whatever its case, every time, and between whole characters", "[ui][select]") {
    using Matches = std::vector<ui::TextMatch>;
    CHECK(ui::matchesIn("Banana", "AN") == Matches{{.begin = 1, .size = 2}, {.begin = 3, .size = 2}});
    CHECK(ui::matchesIn("aaa", "aa") == Matches{{.begin = 0, .size = 2}});  // no overlaps
    CHECK(ui::matchesIn("\xC3\x9C"
                        "ber",
                        "\xC3\xBC"
                        "b") == Matches{{.begin = 0, .size = 3}});
    CHECK(ui::matchesIn("anything", "").empty());
    CHECK(ui::matchesIn("", "a").empty());
    CHECK(ui::matchesIn("a", "abc").empty());
}

TEST_CASE("select: options are gathered under their groups, those without one first", "[ui][select]") {
    std::vector<ui::SelectOption> const options{option(1, "C++", "Languages", "42"), option(2, "Qt", "Libraries"),
                                                option(3, "Any"), option(4, "Rust", "Languages", "7")};
    ui::SelectList list;
    list.setSearch(ui::SelectSearch::Client);
    list.setOptions(options);
    CHECK(list.rich());
    CHECK(shown(list) == Rows{"Any", "# Languages 2", "C++", "Rust", "# Libraries 1", "Qt"});
    CHECK(list.listed() == 4);
    CHECK(list.spoken(1) == "Languages, 2");
    CHECK(list.spoken(2) == "C++, 42, Languages");
    CHECK(list.spoken(6).empty());

    // A group keeps its place while the search hides its options, and has no heading once it lists none.
    CHECK(list.setSearched("t"));
    CHECK(shown(list) == Rows{"# Languages 1", "Rust", "# Libraries 1", "Qt"});
    CHECK_FALSE(list.setSearched("t"));
    CHECK(list.setSearched("42"));
    CHECK(shown(list) == Rows{"# Languages 1", "C++"});
    CHECK(list.rows().at(1).labelMatches.empty());
    CHECK(list.rows().at(1).detailMatches == std::vector<ui::TextMatch>{{.begin = 0, .size = 2}});
    CHECK(list.setSearched("nothing"));
    CHECK(list.rows().empty());
    CHECK_FALSE(list.highlighted().has_value());
    list.move(ui::SelectMove::Down, 8);  // nowhere to go
    CHECK_FALSE(list.choose(0));
    CHECK(list.open());  // the text was not empty
    CHECK(list.rows().size() == 6);
    CHECK_FALSE(list.open());
}

TEST_CASE("select: a plain list needs nothing more", "[ui][select]") {
    ui::SelectList list;
    list.setOptions({option(1, "One"), option(2, "Two")});
    CHECK_FALSE(list.rich());
    list.setOptions({option(1, "One", "", "first")});
    CHECK(list.rich());
}

TEST_CASE("select: the highlight passes headings, stops at the ends and pages by what is shown", "[ui][select]") {
    ui::SelectList list;
    list.setOptions(
        {option(1, "a", "A"), option(2, "b", "A"), option(3, "c", "B"), option(4, "d", "B"), option(5, "e", "C")});
    REQUIRE(shown(list) == Rows{"# A 2", "a", "b", "# B 2", "c", "d", "# C 1", "e"});
    CHECK(list.highlighted() == 1);
    auto const after = [&list](ui::SelectMove move, std::size_t rows = 4) {
        list.move(move, rows);
        return *list.highlighted();
    };
    CHECK(after(ui::SelectMove::Up) == 1);  // the heading at the top is no place to stop
    CHECK(after(ui::SelectMove::Down) == 2);
    CHECK(after(ui::SelectMove::Down) == 4);
    CHECK(after(ui::SelectMove::Up) == 2);
    CHECK(after(ui::SelectMove::PageDown) == 5);
    CHECK(after(ui::SelectMove::PageDown) == 7);
    CHECK(after(ui::SelectMove::Down) == 7);
    CHECK(after(ui::SelectMove::PageUp) == 4);
    CHECK(after(ui::SelectMove::PageUp) == 1);
    CHECK(after(ui::SelectMove::Last) == 7);
    CHECK(after(ui::SelectMove::First) == 1);
    CHECK(after(ui::SelectMove::PageDown, 0) == 2);  // a list with no room still moves
    list.highlight(3);
    CHECK(list.highlighted() == 2);  // a heading is not highlighted
    list.highlight(99);
    CHECK(list.highlighted() == 2);
}

TEST_CASE("select: a typed letter goes to the next option that starts with it, and around", "[ui][select]") {
    ui::SelectList list;
    list.setOptions({option(1, "Beta", "G"), option(2, "alpha", "G"), option(3, "Bravo", "G")});
    list.jump("b");
    CHECK(list.highlighted() == 3);
    list.jump("B");
    CHECK(list.highlighted() == 1);
    list.jump("z");
    CHECK(list.highlighted() == 1);
    list.jump("");
    CHECK(list.highlighted() == 1);
}

TEST_CASE("select: options that arrive while the list is open keep the highlight on its option", "[ui][select]") {
    ui::SelectList list;
    list.setSearch(ui::SelectSearch::Server);
    list.setChosen({key(2)});
    static_cast<void>(list.open());
    list.setOptions({option(1, "One"), option(2, "Two"), option(3, "Three")});
    CHECK(list.highlighted() == 1);  // the first answer highlights what is chosen
    list.move(ui::SelectMove::Down, 8);
    list.setOptions({option(3, "Three"), option(4, "Four")});
    CHECK(list.highlighted() == 0);
    list.setOptions({option(5, "Five"), option(4, "Four")});
    CHECK(list.highlighted() == 0);  // its option is gone: the first
    list.setOptions({});
    CHECK_FALSE(list.highlighted().has_value());
}

TEST_CASE("select: a chosen key the options lack is shown by what is known of it", "[ui][select]") {
    ui::SelectList list;
    SECTION("the server's answer may lack it") {
        list.setSearch(ui::SelectSearch::Server);
        list.setOptions({option(1, "One")});
        list.setChosen({key(7)});
        CHECK(list.shownText().empty());
        list.setChosenLabels({"Seven"});
        CHECK(list.shownText() == "Seven");
        REQUIRE(list.choose(0));
        CHECK(list.shownText() == "One");
        list.setOptions({});
        CHECK(list.shownText() == "One");  // as it was last seen
        list.setChosen({key(8)});
        list.setOptions({option(2, "Two")});
        list.setChosen({key(1)});
        CHECK(list.shownText().empty());  // forgotten once it was not chosen
    }
    SECTION("other lists hold every option, so it marks none") {
        list.setSearch(ui::SelectSearch::Client);
        list.setOptions({option(1, "One")});
        list.setChosen({key(1)});
        list.setOptions({option(2, "Two")});
        CHECK(list.shownText().empty());
        list.setOptions({option(1, "One")});
        CHECK(list.shownText() == "One");
    }
}

TEST_CASE("select: several are chosen in order, and a given text stays with its key", "[ui][select]") {
    ui::SelectList list;
    list.setSearch(ui::SelectSearch::Server);
    list.setMultiple(true);
    list.setOptions({option(1, "One"), option(2, "Two")});
    list.setChosen({key(8), key(9)});
    list.setChosenLabels({"Eight", "Nine"});
    CHECK(list.shownText() == "Eight, Nine");
    REQUIRE(list.choose(1));
    REQUIRE(list.choose(0));
    CHECK(list.chosen() == std::vector<ui::Key>{key(8), key(9), key(2), key(1)});
    CHECK(list.placeOf(key(2)) == 3);
    CHECK(list.placeOf(key(5)) == 0);
    list.setOptions({option(8, "Eight!"), option(1, "One")});
    REQUIRE(list.choose(0));  // takes 8 out: the next text given is still the one of 9
    CHECK(list.chosen() == std::vector<ui::Key>{key(9), key(2), key(1)});
    CHECK(list.shownText() == "Nine, Two, One");
}

// Mutation: list the options by looking each one's group up in the rows so far -> minutes, not milliseconds.
TEST_CASE("select: a list of many options in many groups is searched at once", "[ui][select]") {
    std::vector<ui::SelectOption> options;
    options.reserve(1000);
    for (int at = 0; at < 1000; ++at) {
        options.push_back(option(at, "option " + std::to_string(at), "group " + std::to_string(at % 100), "detail"));
    }
    ui::SelectList list;
    list.setSearch(ui::SelectSearch::Client);
    list.setOptions(options);
    CHECK(list.rows().size() == 1100);
    CHECK(list.setSearched("99"));
    // 99, 199, ..., 999 and 990 to 998: the ten of group 99, and nine more.
    CHECK(list.listed() == 19);
}

TEST_CASE("select: the loader refuses what has no meaning", "[ui][select]") {
    auto const load = [](std::string_view keys) {
        return ui::loadDocumentText(
            R"({"vocab": "ui/1", "id": "t", "state": {"s": {"init": null}}, "view": {"kind": "select", "label": "x",
                "options": {"lit": ["a"]})" +
            std::string{keys} + "}}");
    };
    auto const refusedAt = [&load](std::string_view keys) {
        auto const document = load(keys);
        return document.has_value() ? std::string{"loads"} : document.error().path;
    };
    CHECK(refusedAt(R"(, "search": "client")") == "loads");
    CHECK(refusedAt(R"(, "search": "none", "style": "radio")") == "loads");
    CHECK(refusedAt(R"(, "search": "client", "style": "dropdown", "multiple": true, "onStale": "clear")") == "loads");
    CHECK(refusedAt(R"(, "search": "server", "selectedLabel": "A", "onSearch": [], "onStale": "keep")") == "loads");
    CHECK(refusedAt(R"(, "search": "fuzzy")") == "/view/search");
    CHECK(refusedAt(R"(, "search": "client", "style": "radio")") == "/view/search");
    CHECK(refusedAt(R"(, "search": "client", "style": {"ref": "s"})") == "/view/search");
    CHECK(refusedAt(R"(, "multiple": true, "style": "segmented")") == "/view/multiple");
    CHECK(refusedAt(R"(, "multiple": "yes")") == "/view/multiple");
    CHECK(refusedAt(R"(, "search": "server", "onStale": "clear")") == "/view/onStale");
    CHECK(refusedAt(R"(, "search": "client", "onSearch": [])") == "/view/onSearch");
    CHECK(refusedAt(R"(, "selectedLabel": "A")") == "/view/selectedLabel");
}

TEST_CASE("select: a document's options carry a group and a detail, and its search finds them", "[ui][select]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "tags", "state": {"tag": {"init": null}},
      "view": {"kind": "select", "testId": "tag", "label": "Tag", "search": "client", "selected": {"ref": "tag"},
        "options": {"lit": [{"key": "cpp", "label": "C++", "group": "Languages", "detail": 42},
                            {"key": "any", "label": "Any", "group": null}]},
        "onChoose": [{"set": "tag", "value": {"ref": "event"}}]}})");
    int const tag = h.byTestId("Select", "tag");
    CHECK(h.backend.prop(tag, "search") == "Client");
    CHECK(h.backend.prop(tag, "options") == R"(["cpp":C++/Languages/42,"any":Any])");
    h.backend.open(tag);
    h.backend.search(tag, "4");
    CHECK(shown(h.backend.selectList(tag)) == Rows{"# Languages 1", "C++"});
    h.backend.choose(tag, ui::Key{std::string{"any"}});  // not listed
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "tag"})") == "null");
    h.backend.choose(tag, ui::Key{std::string{"cpp"}});
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "tag"})") == R"("cpp")");
    CHECK(h.backend.selectList(tag).shownText() == "C++");
}

TEST_CASE("select: a server's search reports each text and shows the label given for a choice it lacks",
          "[ui][select]") {
    Harness h;
    auto const screen = h.mount(R"({"vocab": "ui/1", "id": "tags",
      "state": {"tag": {"init": 7}, "text": {"init": "-"}, "name": {"init": "Seven"}, "found": {"init": {"lit": ["a"]}}},
      "view": {"kind": "select", "testId": "tag", "label": "Tag", "search": "server", "selected": {"ref": "tag"},
        "selectedLabel": {"ref": "name"}, "options": {"ref": "found"},
        "onSearch": [{"set": "text", "value": {"ref": "event"}}],
        "onChoose": [{"set": "tag", "value": {"ref": "event"}}]}})");
    int const tag = h.byTestId("Select", "tag");
    CHECK(h.backend.selectList(tag).shownText() == "Seven");
    h.backend.open(tag);
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "text"})") == R"("-")");
    h.backend.search(tag, "zz");
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "text"})") == R"("zz")");
    CHECK(shown(h.backend.selectList(tag)) == Rows{"a"});
    h.backend.open(tag);
    h.settle();
    CHECK(readJson(*screen, R"({"ref": "text"})") == R"("")");
}

TEST_CASE("select: several choices are a list of values in the order chosen", "[ui][select]") {
    Harness h;
    std::string_view const bound = R"(, "selected": {"ref": "picked"})";
    std::string_view const stale = R"(, "onStale": "clear")";
    auto const mount = [&h](std::string_view more) {
        return h.mount(R"({"vocab": "ui/1", "id": "tags",
          "state": {"picked": {"init": {"lit": [9]}}, "last": {"init": null}, "offered": {"init": {"lit": [1, 2, 3]}}},
          "view": {"kind": "column", "children": [
            {"kind": "select", "id": "tags", "testId": "tags", "label": "Tags", "multiple": true,
             "options": {"ref": "offered"})" +
                       std::string{more} +
                       R"(, "onChoose": [{"set": "picked", "value": {"ref": "event"}}]},
            {"kind": "button", "testId": "fewer", "label": "x", "onClick": [{"set": "offered", "value": {"lit": [3]}}]}]}})");
    };
    SECTION("bound, a key the options lack keeps its value") {
        auto const screen = mount(bound);
        int const tags = h.byTestId("Select", "tags");
        CHECK(h.backend.prop(tags, "multiple") == "true");
        h.backend.choose(tags, key(3));
        h.settle();
        h.backend.choose(tags, key(1));
        h.settle();
        CHECK(readJson(*screen, R"({"ref": "picked"})") == "[9,3,1]");
        CHECK(readJson(*screen, R"({"ref": "tags.selectedOption"})") == "[3,1]");
        h.backend.choose(tags, key(3));
        h.settle();
        CHECK(readJson(*screen, R"({"ref": "tags.selected"})") == "[9,1]");
    }
    SECTION("unbound, it starts empty and loses what goes stale") {
        auto const screen = mount(stale);
        int const tags = h.byTestId("Select", "tags");
        CHECK(readJson(*screen, R"({"ref": "tags.selected"})") == "[]");
        h.backend.choose(tags, key(2));
        h.settle();
        h.backend.choose(tags, key(3));
        h.settle();
        CHECK(readJson(*screen, R"({"ref": "tags.selected"})") == "[2,3]");
        h.backend.click(h.byTestId("Button", "fewer"));
        h.settle();
        CHECK(readJson(*screen, R"({"ref": "tags.selected"})") == "[3]");
        CHECK(h.backend.prop(tags, "chosen") == "[3]");
    }
}

TEST_CASE("select: the author API writes the keys the loader reads", "[ui][select]") {
    using namespace morph::ui::author;
    Node const node = select({.options = "a",
                              .label = "Tags",
                              .multiple = true,
                              .search = morph::ui::SelectSearch::Server,
                              .selectedLabel = "A"});
    std::string const json = glz::write_json(node.json()).value_or("");
    CHECK(json.contains(R"("multiple":true)"));
    CHECK(json.contains(R"("search":"server")"));
    CHECK(json.contains(R"("selectedLabel")"));
    CHECK(ui::loadDocumentText(R"({"vocab": "ui/1", "id": "t", "view": )" + json + "}").has_value());
}

TEST_CASE("select: a mount refuses a search or several choices outside a dropdown", "[ui][select]") {
    Harness h;
    auto const mount = [&h](ui::Select spec) {
        ui::Mounted const view{h.runtime, h.backend, ui::select(std::move(spec))};
    };
    CHECK_THROWS_AS(mount({.multiple = true, .style = ui::SelectStyle::Radio}), std::logic_error);
    CHECK_THROWS_AS(mount({.search = ui::SelectSearch::Client, .style = ui::SelectStyle::Segmented}),
                    std::logic_error);
    CHECK_NOTHROW(mount({.multiple = true, .search = ui::SelectSearch::Client}));
}

// Mutation: drop the search or the several choices without a word -> a user chooses from a list nobody can narrow.
TEST_CASE("select: a backend without a search line or several choices refuses them", "[ui][select]") {
    Harness h;
    auto const made = h.backend.createSelect(nullptr, ui::SelectStyle::Dropdown);
    // The interface's own defaults, which a backend that overrides neither keeps.
    CHECK_THROWS_AS(made->SelectWidget::setSearch(ui::SelectSearch::Client), std::logic_error);
    CHECK_THROWS_AS(made->SelectWidget::setSearch(ui::SelectSearch::Server), std::logic_error);
    CHECK_THROWS_AS(made->SelectWidget::setMultiple(true), std::logic_error);
    CHECK_NOTHROW(made->SelectWidget::setSearch(ui::SelectSearch::None));
    CHECK_NOTHROW(made->SelectWidget::setMultiple(false));
}
