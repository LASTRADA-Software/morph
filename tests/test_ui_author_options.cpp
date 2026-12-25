// SPDX-License-Identifier: Apache-2.0

// What a builder writes for its options: an option left out writes no key, and one given writes its own.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/ui/author.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace ui = morph::ui::author;
using ui::Commands;
using ui::Node;
using ui::Nodes;

// One node as it is built, and the JSON it is written as.
struct Written {
    Node node;
    std::string_view json;
};

void checkEach(std::vector<Written> const& cases) {
    for (Written const& each : cases) {
        auto const text = glz::write_json(each.node.json());
        REQUIRE(text.has_value());
        CHECK(*text == each.json);
    }
}

}  // namespace

// Mutation: in `Node::sizing(width, height)`, write a height that is absent as `content`.
TEST_CASE("author options: an option left out writes no key, and one given writes its own", "[ui][author]") {
    ui::AnyHandle const none{};
    Node const region = ui::pageRegion(Nodes{}, {});
    Node const leaf = ui::text({.text = "a"});
    auto const leaves = [&](ui::DeclScope&) { return Nodes{leaf}; };
    // NOLINTNEXTLINE(modernize-use-designated-initializers): a table of cases, the node and then its text.
    checkEach({
        {leaf.sizing(ui::stretch(), none), R"({"kind":"text","text":"a","sizing":{"lit":{"width":{"stretch":1}}}})"},
        {leaf.sizing(none, ui::content()), R"({"kind":"text","text":"a","sizing":{"lit":{"height":"content"}}})"},
        {leaf.sizing(ui::fixed(3), ui::stretch(2)),
         R"({"kind":"text","text":"a","sizing":{"lit":{"width":{"fixed":3},"height":{"stretch":2}}}})"},
        {leaf.sizing(ui::row("w"), none), R"({"kind":"text","text":"a","sizing":{"obj":{"width":{"row":"w"}}}})"},
        {leaf.sizing(none, ui::row("w")), R"({"kind":"text","text":"a","sizing":{"obj":{"height":{"row":"w"}}}})"},
        {leaf.sizing(ui::fixed(3), ui::row("w")),
         R"({"kind":"text","text":"a","sizing":{"obj":{"width":{"lit":{"fixed":3}},"height":{"row":"w"}})"
         R"(}})"},
        {leaf.drop(none, Commands{}), R"({"kind":"text","text":"a","drop":{"onDrop":[]}})"},
        {leaf.drop("row", Commands{}), R"({"kind":"text","text":"a","drop":{"accepts":"row","onDrop":[]}})"},
        {leaf.drop(none, {"into"}, Commands{}),
         R"({"kind":"text","text":"a","drop":{"positions":{"lit":["into"]},"onDrop":[]}})"},
        {leaf.drop("row", {"into", "after"}, Commands{}),
         R"({"kind":"text","text":"a","drop":{"accepts":"row","positions":{"lit":["into","after"]},"onDr)"
         R"(op":[]}})"},
        {ui::forEach(ui::row("rows"), {.wrap = true}, leaves),
         R"({"kind":"forEach","rows":{"row":"rows"},"wrap":true,"children":[{"kind":"text","text":"a"}]})"},
        {ui::forEach(ui::row("rows"), {.divided = true}, leaves),
         R"({"kind":"forEach","rows":{"row":"rows"},"divided":true,"children":[{"kind":"text","text":"a")"
         R"(}]})"},
        {ui::badge("a"), R"({"kind":"badge","text":"a"})"},
        {ui::badge("a", {}, {}, morph::ui::BadgeStyle::Quiet), R"({"kind":"badge","text":"a","style":"quiet"})"},
        {ui::badge("a", {}, {}, morph::ui::BadgeStyle::Outline), R"({"kind":"badge","text":"a","style":"outline"})"},
        {ui::row(Nodes{leaf}, {.wrap = true}),
         R"({"kind":"row","children":[{"kind":"text","text":"a"}],"wrap":true})"},
        {ui::textInput({.emphasis = morph::ui::InputEmphasis::Prominent}),
         R"({"kind":"textInput","emphasis":"prominent"})"},
        {ui::table(ui::row("rows"), {.key = ui::row("id"),
                                     .columns = {{.name = "a"},
                                                 {.name = "b",
                                                  .label = "B",
                                                  .width = ui::fixed(9),
                                                  .role = "mono",
                                                  .align = morph::ui::Align::End,
                                                  .valign = morph::ui::Align::Start,
                                                  .cell = Nodes{leaf},
                                                  .sortable = true,
                                                  .sortBy = ui::row("c"),
                                                  .wrap = false,
                                                  .shrink = true,
                                                  .filterable = false}}}),
         R"({"kind":"table","rows":{"row":"rows"},"key":{"row":"id"},"columns":[{"id":"a"},{"id":"b","la)"
         R"(bel":"B","width":{"lit":{"fixed":9}},"role":"mono","align":"end","valign":"start","sortable")"
         R"(:true,"wrap":false,"shrink":true,"filterable":false,"sortBy":{"row":"c"},"cell":[{"kind":"te)"
         R"(xt","text":"a"}]}]})"},
        {ui::table(ui::row("rows"), {.showHeader = false,
                                     .virtualizeThreshold = 5,
                                     .virtualizeOverscan = 1,
                                     .selectionMode = ui::Selection::Multiple,
                                     .selectColumn = true,
                                     .valign = morph::ui::Align::Center}),
         R"({"kind":"table","rows":{"row":"rows"},"selectionMode":"multiple","selectColumn":true,"showHe)"
         R"(ader":false,"valign":"center","virtualizeThreshold":5,"virtualizeOverscan":1})"},
        {ui::table(ui::row("rows"), {.group = ui::TableGroup{.by = ui::row("g"), .heading = Nodes{leaf}}}),
         R"({"kind":"table","rows":{"row":"rows"},"group":{"by":{"row":"g"},"heading":[{"kind":"text","t)"
         R"(ext":"a"}]}})"},
        {ui::page(Nodes{region}, {.width = morph::ui::Mm{210}, .height = morph::ui::Mm{297}}),
         R"({"kind":"page","width":210000,"height":297000,"children":[{"kind":"pageRegion","anchor":"top)"
         R"("}]})"},
        {ui::page(Nodes{region}, {.width = morph::ui::Mm{210},
                                  .height = morph::ui::Mm{297},
                                  .margins = morph::ui::PageMargins{morph::ui::Mm{10}}}),
         R"({"kind":"page","width":210000,"height":297000,"margins":10000,"children":[{"kind":"pageRegio)"
         R"(n","anchor":"top"}]})"},
        {ui::page(Nodes{region}, {.width = morph::ui::Mm{210},
                                  .height = morph::ui::Mm{297},
                                  .margins = morph::ui::PageMargins{morph::ui::Mm{10}, morph::ui::Mm{5},
                                                                    morph::ui::Mm{5}, morph::ui::Mm{5}}}),
         R"({"kind":"page","width":210000,"height":297000,"margins":{"lit":{"top":10000,"right":5000,"bo)"
         R"(ttom":5000,"left":5000}},"children":[{"kind":"pageRegion","anchor":"top"}]})"},
        {ui::chart(
             {.summary = "s", .bands = {{.from = 1, .to = 2}, {.from = 3, .to = 4, .label = "b", .tone = "warn"}}}),
         R"({"kind":"chart","summary":"s","series":[],"bands":[{"from":1,"to":2},{"from":3,"to":4,"label)"
         R"(":"b","tone":"warn"}]})"},
    });
}

// Mutation: in `stepperParts`, disable Continue on a step that has a field to show the user.
TEST_CASE("author options: Continue follows whether each step can continue and what blocks it", "[ui][author]") {
    Node const leaf = ui::text({.text = "a"});
    auto const step = ui::Handle<std::int64_t>{ui::ref<std::int64_t>("step")};
    auto const pulls = ui::element("pulls");
    ui::StepperStep const ready{.label = "A", .children = leaf, .canContinue = ui::ref<bool>("ok")};
    ui::StepperStep const two{.label = "B", .children = leaf, .canContinue = ui::ref<bool>("two")};
    // NOLINTNEXTLINE(modernize-use-designated-initializers): a table of cases, the node and then its text.
    checkEach({
        {ui::stepperParts({.step = step, .steps = {ready}}).footer,
         R"({"kind":"actionBar","children":[{"kind":"button","label":"Back","onClick":[{"set":"step","va)"
         R"(lue":{"fn":"sub","args":[{"ref":"step"},1]}}],"enabled":{"fn":"gt","args":[{"ref":"step"},0])"
         R"(}},{"kind":"spacer","sizing":{"lit":{"stretch":1}}},{"kind":"button","emphasis":"primary","l)"
         R"(abel":{"if":[{"fn":"eq","args":[{"ref":"step"},0]},"Finish","Continue"]},"onClick":[{"if":[{)"
         R"("fn":"eq","args":[{"ref":"step"},0]},[{"if":[{"ref":"ok"},[]]}]]}],"enabled":{"fn":"or","arg)"
         R"(s":[{"fn":"ne","args":[{"ref":"step"},0]},{"ref":"ok"}]}}]})"},
        {ui::stepperParts({.step = step, .steps = {ready, two}}).footer,
         R"({"kind":"actionBar","children":[{"kind":"button","label":"Back","onClick":[{"set":"step","va)"
         R"(lue":{"fn":"sub","args":[{"ref":"step"},1]}}],"enabled":{"fn":"gt","args":[{"ref":"step"},0])"
         R"(}},{"kind":"spacer","sizing":{"lit":{"stretch":1}}},{"kind":"button","emphasis":"primary","l)"
         R"(abel":{"if":[{"fn":"eq","args":[{"ref":"step"},1]},"Finish","Continue"]},"onClick":[{"if":[{)"
         R"("fn":"eq","args":[{"ref":"step"},0]},[{"if":[{"ref":"ok"},[{"set":"step","value":{"fn":"add")"
         R"(,"args":[{"ref":"step"},1]}}]]}],[{"if":[{"fn":"eq","args":[{"ref":"step"},1]},[{"if":[{"ref)"
         R"(":"two"},[]]}]]}]]}],"enabled":{"fn":"and","args":[{"fn":"or","args":[{"fn":"ne","args":[{"r)"
         R"(ef":"step"},0]},{"ref":"ok"}]},{"fn":"or","args":[{"fn":"ne","args":[{"ref":"step"},1]},{"re)"
         R"(f":"two"}]}]}}]})"},
        {ui::stepperParts(
             {.step = step,
              .steps = {{.label = "A", .children = leaf, .canContinue = ui::ref<bool>("ok"), .blocking = pulls}}})
             .footer,
         R"({"kind":"actionBar","children":[{"kind":"button","label":"Back","onClick":[{"set":"step","va)"
         R"(lue":{"fn":"sub","args":[{"ref":"step"},1]}}],"enabled":{"fn":"gt","args":[{"ref":"step"},0])"
         R"(}},{"kind":"spacer","sizing":{"lit":{"stretch":1}}},{"kind":"button","emphasis":"primary","l)"
         R"(abel":{"if":[{"fn":"eq","args":[{"ref":"step"},0]},"Finish","Continue"]},"onClick":[{"if":[{)"
         R"("fn":"eq","args":[{"ref":"step"},0]},[{"if":[{"ref":"ok"},[],[{"focus":"pulls"}]]}]]}]}]})"},
        {ui::stepperParts({.step = step,
                           .steps = {{.label = "A",
                                      .children = leaf,
                                      .canContinue = ui::ref<bool>("ok"),
                                      .onBlocked = ui::notify("no")}}})
             .footer,
         R"({"kind":"actionBar","children":[{"kind":"button","label":"Back","onClick":[{"set":"step","va)"
         R"(lue":{"fn":"sub","args":[{"ref":"step"},1]}}],"enabled":{"fn":"gt","args":[{"ref":"step"},0])"
         R"(}},{"kind":"spacer","sizing":{"lit":{"stretch":1}}},{"kind":"button","emphasis":"primary","l)"
         R"(abel":{"if":[{"fn":"eq","args":[{"ref":"step"},0]},"Finish","Continue"]},"onClick":[{"if":[{)"
         R"("fn":"eq","args":[{"ref":"step"},0]},[{"if":[{"ref":"ok"},[],[{"notify":"no"}]]}]]}],"enable)"
         R"(d":{"fn":"or","args":[{"fn":"ne","args":[{"ref":"step"},0]},{"ref":"ok"}]}}]})"},
        {ui::stepperParts({.step = step,
                           .steps = {{.label = "A", .children = leaf, .continueLabel = "Go"},
                                     {.label = "B", .children = leaf},
                                     {.label = "C", .children = leaf}}})
             .footer,
         R"({"kind":"actionBar","children":[{"kind":"button","label":"Back","onClick":[{"set":"step","va)"
         R"(lue":{"fn":"sub","args":[{"ref":"step"},1]}}],"enabled":{"fn":"gt","args":[{"ref":"step"},0])"
         R"(}},{"kind":"spacer","sizing":{"lit":{"stretch":1}}},{"kind":"button","emphasis":"primary","l)"
         R"(abel":{"if":[{"fn":"eq","args":[{"ref":"step"},0]},"Go",{"if":[{"fn":"eq","args":[{"ref":"st)"
         R"(ep"},1]},"Continue","Finish"]}]},"onClick":[{"if":[{"fn":"eq","args":[{"ref":"step"},0]},[{")"
         R"(set":"step","value":{"fn":"add","args":[{"ref":"step"},1]}}],[{"if":[{"fn":"eq","args":[{"re)"
         R"(f":"step"},1]},[{"set":"step","value":{"fn":"add","args":[{"ref":"step"},1]}}],[{"if":[{"fn")"
         R"(:"eq","args":[{"ref":"step"},2]},[]]}]]}]]}]}]})"},
    });
}

// Mutation: in `Screen::tool(HeadSearchOptions)`, leave `onSubmit` out.
TEST_CASE("author options: a head tool writes the commands it is given and no others", "[ui][author]") {
    auto const emitted =
        ui::screen("author.head.commands", [](ui::Scope& screen) {
            auto const query = screen.state<std::string>("query", ui::AnyHandle{""});
            screen.title(ui::AnyHandle{"Samples"});
            screen.tool(ui::HeadSearchOptions{
                .id = "q", .label = ui::AnyHandle{"Search"}, .onSubmit = {ui::set(query, ui::event())}});
            screen.tool(ui::HeadSelectOptions{.id = "lab",
                                              .label = ui::AnyHandle{"Lab"},
                                              .options = ui::AnyHandle{"North"},
                                              .onChoose = {ui::set(query, ui::event())}});
            return ui::spacer();
        }).write();
    REQUIRE(emitted.has_value());
    CHECK(emitted->text.contains(
        R"("tools":[{"id":"q","kind":"search","label":"Search","onSubmit":[{"set":"query","value":{"ref":"event"}}]},)"
        R"({"id":"lab","kind":"select","label":"Lab","options":"North",)"
        R"("onChoose":[{"set":"query","value":{"ref":"event"}}]}])"));
}
