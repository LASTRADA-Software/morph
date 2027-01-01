// SPDX-License-Identifier: Apache-2.0

#include "gallery/gallery.hpp"

#include <cstdint>
#include <expected>
#include <memory>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/author_forms.hpp>
#include <morph/ui/service.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gallery/screens.hpp"

BRIDGE_REGISTER_MODEL(gallery::GalleryModel, "Gallery_Model")
BRIDGE_REGISTER_ACTION(gallery::GalleryModel, gallery::ListFacts, "Gallery_ListFacts")
BRIDGE_REGISTER_ACTION(gallery::GalleryModel, gallery::AddFact, "Gallery_AddFact")
BRIDGE_REGISTER_ACTION(gallery::GalleryModel, gallery::ConfirmFact, "Gallery_ConfirmFact")
BRIDGE_REGISTER_ACTION(gallery::GalleryModel, gallery::SubmitFields, "Gallery_SubmitFields")

namespace gallery {

namespace ui = morph::ui::author;

namespace {

// A 4x2 PNG, blue on the left half and amber on the right, inlined so the gallery needs no file store.
constexpr char const* kSwatchPng =
    "iVBORw0KGgoAAAANSUhEUgAAAAQAAAACCAIAAADwyuo0AAAAFUlEQVR4nGOQz38NRF/ncQMRAzIHAJ+CDF2TtgxOAAAAAElFTkSuQmCC";

}  // namespace

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): the bridge calls an action on a model instance.
std::vector<Fact> GalleryModel::execute(ListFacts const& /*action*/) const {
    return {Fact{.id = 1, .label = "Kinds", .value = "34"},
            Fact{.id = 2, .label = "Renderers", .value = "Qt Quick, terminal"},
            Fact{.id = 3, .label = "Vocabulary", .value = "ui/1"}};
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): the bridge calls an action on a model instance.
Fact GalleryModel::execute(AddFact const& action) const {
    return Fact{.id = 4, .label = action.label, .value = action.value};
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): the bridge calls an action on a model instance.
bool GalleryModel::execute(ConfirmFact const& action) const { return action.keep; }

// NOLINTNEXTLINE(readability-convert-member-functions-to-static): the bridge calls an action on a model instance.
std::string GalleryModel::execute(SubmitFields const& /*action*/) const { return "The form was sent"; }

ui::Screen homeScreen() {
    return ui::screen(std::string{kHomeScreen}, [](ui::Scope& screen) {
        screen.title("Gallery");
        auto model = screen.model<GalleryModel>("gallery");
        auto facts = screen.query<ListFacts>("facts", model);
        auto name = screen.state<std::string>("name");
        auto clicks = screen.state("clicks", std::int64_t{0});
        auto flavour = screen.state("flavour", std::string{"plain"});
        auto checked = screen.state("checked", false);
        auto level = screen.state("level", std::int64_t{3});
        auto part = screen.state("part", std::int64_t{0});
        auto when = screen.state<std::string>("when");
        auto picked = screen.state<std::string>("picked");
        auto colour = screen.state("colour", std::string{"#1f6feb"});
        auto half = screen.state<std::string>("half");
        auto density = screen.choicePoint("density", {"comfortable", "compact"}, "comfortable");
        auto swatch = screen.component(
            "Swatch", {.host = "GallerySwatch", .version = 1, .fallback = ui::badge("Swatch", "info")});
        auto const labelled = screen.part("labelled", {{"label", "string"}, {"value", "string"}}, [](ui::DeclScope&) {
            return ui::row(
                {ui::text({.text = ui::arg<std::string>("label")}), ui::badge(ui::arg<std::string>("value"))});
        });
        auto about = ui::element("about");
        auto side = ui::element("side");

        auto inputs = ui::panel(
            {ui::textInput(
                 {.value = name, .label = "Name", .placeholder = "Your name", .onChange = ui::set(name, ui::event())})
                 .testId("name"),
             ui::text({.text = ui::concat({"Hello, ", name})}).testId("greeting"),
             ui::button({.label = "Click", .onClick = ui::set(clicks, clicks + 1)}).testId("click"),
             ui::text({.text = ui::format("{0} clicks", {clicks})}).testId("clicks"),
             ui::checkbox({.label = "Checked", .checked = checked, .onToggle = ui::set(checked, ui::event())})
                 .testId("checked"),
             ui::select({.options = ui::list({ui::obj({{"key", "plain"}, {"label", "Plain"}}),
                                              ui::obj({{"key", "fancy"}, {"label", "Fancy"}})}),
                         .selected = flavour,
                         .label = "Flavour",
                         .onChoose = ui::set(flavour, ui::event())})
                 .testId("flavour"),
             ui::switchOn(flavour,
                          {ui::Case{"plain", ui::text({.text = "A plain flavour"}).testId("flavour-text")},
                           ui::Case{"fancy", ui::text({.text = "A fancy flavour"}).testId("flavour-text")}},
                          ui::text({.text = "No flavour"})),
             ui::dateTimeInput(when, "When", ui::set(when, ui::event())),
             ui::slider({.value = level,
                         .label = "Level",
                         .min = 0,
                         .max = 10,
                         .step = 1,
                         .onChange = ui::set(level, ui::event())}),
             ui::filePicker({.label = "File", .onPick = ui::set(picked, ui::event())}),
             ui::colorInput({.value = colour,
                             .label = "Colour",
                             .swatches = ui::list({"#1f6feb", "#f59e0b"}),
                             .onChange = ui::set(colour, ui::event())})
                 .testId("colour"),
             ui::image(
                 {.file = kSwatchPng,
                  .from = "bytes",
                  .type = "image/png",
                  .alt = "Two colour halves",
                  .fit = "none",
                  .scale = 16,
                  .regions = ui::list(
                      {ui::obj(
                           {{"id", "blue"}, {"x", 0}, {"y", 0}, {"width", 2}, {"height", 2}, {"label", "Blue half"}}),
                       ui::obj({{"id", "amber"},
                                {"x", 2},
                                {"y", 0},
                                {"width", 2},
                                {"height", 2},
                                {"label", "Amber half"}})}),
                  .selectedRegion = half,
                  .onRegion = ui::set(half, ui::event())})
                 .testId("halves")},
            {.title = "Inputs", .padding = 2});

        auto const layout =
            ui::row({ui::grid({ui::text({.text = "Cell"}), ui::spacer()}, {.gap = 1, .columns = 2}),
                     ui::scroll({ui::text({.text = "Scrolled"})}, "vertical"),
                     ui::tabs({{.label = "One", .children = ui::text({.text = "First tab"})},
                               {.label = "Two", .children = ui::text({.text = "Second tab"})}}),
                     ui::splitter({ui::text({.text = "Left"}), ui::text({.text = "Right"})}, "horizontal")},
                    {.gap = 2});

        auto menus = ui::menu({{.label = "View",
                                .items = {{.label = "Side panel", .onClick = ui::open(side)},
                                          {.label = "About", .onClick = ui::open(about)}}}});

        auto overlays =
            ui::column({ui::button({.label = "About", .onClick = ui::open(about)}),
                        ui::dialog(about, {ui::text({.text = "One document, every node kind."})},
                                   {.title = "About the gallery", .cancel = ui::close(about)}),
                        ui::drawer(side, {ui::text({.text = "A side panel"})}, {.side = "end"}).a11y("Side panel"),
                        ui::busy(facts.pending(), "Loading facts")});

        auto lists = ui::column(
            {ui::boundary({ui::text({.text = ui::format("{0} facts", {ui::count(facts.value())})}).testId("count")},
                          ui::text({.text = "Loading"}), {ui::text({.text = "The facts did not load"})}),
             ui::forEach(facts.value(), {.key = ui::row(&Fact::id)},
                         [](ui::RowScope& /*row*/) { return ui::badge(ui::row("label"), "neutral"); }),
             ui::table(facts.value(),
                       {.key = ui::row(&Fact::id),
                        .columns = {{.name = "label", .label = "Label", .cell = ui::text({.text = ui::row("label")})},
                                    {.name = "value", .label = "Value", .cell = ui::text({.text = ui::row("value")})}},
                        .selectionMode = ui::Selection::Single})
                 .a11y("Facts")
                 .testId("facts"),
             ui::tree(ui::list({ui::obj({{"id", std::int64_t{1}},
                                         {"label", "Layout"},
                                         {"kids", ui::list({ui::obj({{"id", std::int64_t{2}}, {"label", "column"}}),
                                                            ui::obj({{"id", std::int64_t{3}}, {"label", "row"}})})}}),
                                ui::obj({{"id", std::int64_t{4}}, {"label", "Inputs"}})}),
                      {.key = ui::row("id"),
                       .nested = ui::row("kids"),
                       .expanded = ui::list({std::int64_t{1}}),
                       .selected = part,
                       .label = "Kinds",
                       .onSelect = ui::set(part, ui::event())},
                      [](ui::RowScope& /*row*/) { return ui::text({.text = ui::row("label")}); })
                 .testId("kinds"),
             ui::keyValue(facts.value()), ui::place(labelled, {{"label", "Written"}, {"value", "once"}}),
             ui::place(labelled, {{"label", "Placed"}, {"value", "twice"}})});

        auto feedback = ui::column(
            {ui::banner({.tone = "info", .text = "Every node kind of ui/1 the interpreter lowers is on this screen"}),
             ui::badge("New", "success"), ui::progress(level / 10, "Level"),
             ui::steps(ui::list({ui::obj({{"name", "one"}, {"label", "Open"}}),
                                 ui::obj({{"name", "two"}, {"label", "Look"}}),
                                 ui::obj({{"name", "three"}, {"label", "Close"}})}),
                       1),
             ui::chart({.summary = "Three readings, rising from 1 to 4, the last above the target of 3",
                        .series = {{.points = ui::list({ui::obj({{"day", "Mon"}, {"reading", std::int64_t{1}}}),
                                                        ui::obj({{"day", "Tue"}, {"reading", std::int64_t{2}}}),
                                                        ui::obj({{"day", "Wed"}, {"reading", std::int64_t{4}}})}),
                                    .y = [](ui::AnyHandle const& point) { return point.at("reading"); },
                                    .xLabel = [](ui::AnyHandle const& point) { return point.at("day"); }}},
                        .lines = {{.value = std::int64_t{3}, .label = "Target", .style = ui::LineStyle::Dashed}},
                        .yLabel = "Readings"})
                 .sizing(ui::stretch(), ui::fixed(6))
                 .testId("chart"),
             ui::emptyState({.title = "Nothing here", .text = "An empty state"}),
             ui::group({ui::text({.text = "A labelled set of inputs"})},
                       {.label = "Group", .required = true, .description = "A group's description"}),
             ui::collapsible({ui::text({.text = "Inside"})}, {.title = "More", .open = checked}),
             ui::dropZone({ui::text({.text = "Drop files here"})}, {.onDrop = ui::set(picked, "dropped")}),
             ui::actionBar({ui::button({.label = "Cancel"}),
                            ui::button({.label = "Save", .emphasis = morph::ui::ButtonEmphasis::Primary})}),
             ui::customize(density), ui::custom(swatch).a11y("Swatch")});

        auto const forms =
            ui::panel({ui::form<AddFact>(model).id(ui::element("addFact")).testId("addFact"),
                       ui::collection<FactsView>(model).id(ui::element("factsView")).testId("factsView"),
                       ui::wizard<FactWizard>(model).id(ui::element("factWizard")).testId("factWizard")},
                      {.title = "Forms", .padding = 2});

        auto const paper = ui::localeScope(
            {ui::page({ui::pageRegion({ui::text({.text = "Letterhead"})}, {.anchor = morph::ui::PageAnchor::Top}),
                       ui::pageRegion({ui::text({.text = "Page 1 of 1"})}, {.anchor = morph::ui::PageAnchor::Bottom})},
                      {.width = 210, .height = 297, .margins = morph::ui::PageMargins{morph::ui::Mm{20}}})
                 .a11y("A4 sheet")},
            "de");

        return ui::column({menus, inputs, layout, overlays, lists, feedback, paper, forms}, {.gap = 3});
    });
}

ui::Screen fieldsScreen() {
    return ui::screen(std::string{kFieldsScreen}, [](ui::Scope& screen) {
        screen.title("Form fields");
        auto const model = screen.model<GalleryModel>("gallery");
        auto const reply = screen.state<std::string>("reply");
        return ui::column({ui::form<SubmitFields>(model, {.onSuccess = {ui::set(reply, ui::event())}})
                               .id(ui::element("fields"))
                               .testId("fields"),
                           ui::text({.text = reply}).testId("reply").visible(ui::engaged(reply))},
                          {.gap = 2});
    });
}

std::expected<std::shared_ptr<morph::ui::ServedBundle const>, morph::ui::Refusal> bundle() {
    ui::ScreenRegistry screens;
    auto home = screens.add(homeScreen());
    if (!home) {
        return std::unexpected(std::move(home.error()));
    }
    auto fields = screens.add(fieldsScreen());
    if (!fields) {
        return std::unexpected(std::move(fields.error()));
    }
    morph::ui::UiRegistry served{morph::ui::ApplicationInfo{.id = std::string{kApplicationId}, .version = "1.0"},
                                 screens.catalog()};
    morph::ui::CatalogEntry homeEntry;
    homeEntry.id = std::string{kHomeScreen};
    homeEntry.title = "Gallery";
    if (auto added = served.addScreen(std::move(homeEntry), (*home)->text); !added) {
        return std::unexpected(std::move(added.error()));
    }
    morph::ui::CatalogEntry fieldsEntry;
    fieldsEntry.id = std::string{kFieldsScreen};
    fieldsEntry.title = "Form fields";
    if (auto added = served.addScreen(std::move(fieldsEntry), (*fields)->text); !added) {
        return std::unexpected(std::move(added.error()));
    }
    return served.build();
}

morph::client::LocalApp localApp() {
    return morph::client::LocalApp{.name = std::string{kApplicationId}, .bundle = &bundle, .setUp = {}};
}

}  // namespace gallery
