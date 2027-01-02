// SPDX-License-Identifier: Apache-2.0
//
// Laying samples out on a 96-well assay plate: the samples in progress at the plate's site beside its 8 × 12 wells. A
// sample is dragged into a well, or wells are selected and filled with the next samples in order; arrow keys move
// between the wells, Shift with an arrow extends the selection, and Enter assigns a sample to the focused well. The
// template (`lims::plate`) fixes the standards, controls and blank; every other well holds a sample or is empty.
//
// The screen holds only what was edited and not yet saved: `draft` is `null` while it shows the plate as `PlateModel`
// answers it, and the first edit starts it from that answer and remembers the version it came from. Saving sends the
// whole layout with that version, so a layout somebody else saved meanwhile is never overwritten: the model refuses
// it, and the screen offers to drop the edits and show the newer one.

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <morph/table/query.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/core/plate_template.hpp"
#include "lims/lab/dto/plate_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/plate_model.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/org/dto/company_dto.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::Align;
using morph::ui::ButtonEmphasis;
using morph::ui::ControlShape;
using Text = ui::Handle<std::string>;
using Flag = ui::Handle<bool>;
using Count = ui::Handle<std::int64_t>;
using plate::WellKind;
using plate::WellPosition;

// What a well of the template shows: its label, its accessible role and its surface.
struct TemplateWell {
    std::string label;
    Text description;
    std::string surface;
};

TemplateWell templateWellAt(WellPosition position) {
    switch (plate::kindOf(position)) {
        case WellKind::Standard:
            return {.label = "STD" + std::to_string(position.row + 1),
                    .description = ui::t("lims.lab.plates.standardOf", "Standard, {$concentration} ng/mL",
                                         {{"concentration", std::string{plate::kStandards.at(position.row)}}}),
                    .surface = "standard"};
        case WellKind::LowControl:
            return {.label = "QC",
                    .description = ui::t("lims.lab.plates.lowControl", "Low control"),
                    .surface = "control"};
        case WellKind::HighControl:
            return {.label = "QC",
                    .description = ui::t("lims.lab.plates.highControl", "High control"),
                    .surface = "control"};
        case WellKind::Blank:
            return {.label = "B", .description = ui::t("lims.lab.plates.blank", "Blank"), .surface = "blank"};
        case WellKind::Sample:
        default:
            return {.label = "", .description = Text{""}, .surface = "empty"};
    }
}

// The sample wells' names in plate order: filtering this list keeps a selection in plate order.
std::vector<std::string> sampleWellNames() {
    std::vector<std::string> names;
    for (std::size_t index = 0; index < plate::kWellCount; ++index) {
        WellPosition const position = plate::positionAt(index);
        if (plate::kindOf(position) == WellKind::Sample) {
            names.push_back(plate::wellName(position));
        }
    }
    return names;
}

ui::AnyHandle none() { return ui::AnyHandle{std::vector<std::string>{}}; }

// The plate shown, the samples to place on it, and what is being edited.
struct Plate {
    ui::Element assignDialog;
    Flag compact;
    // The plate as the model answers it, and the layout the screen shows: the draft, or the plate's own wells.
    ui::AnyHandle view;
    Flag any;
    ui::AnyHandle draft;
    ui::AnyHandle baseVersion;
    ui::AnyHandle placed;
    Flag edited;
    ui::AnyHandle toPlace;
    ui::AnyHandle selection;
    ui::AnyHandle sampleWells;
    ui::AnyHandle selected;
    ui::AnyHandle emptySelected;
    ui::AnyHandle emptyWells;
    ui::AnyHandle assignWell;
    ui::AnyHandle assignSample;
    // The row of the plate that is open on a phone.
    Text openRow;
    // Each sample well's sample by its reference, or `null` while it is empty, by well name. Named once for each well,
    // so that an expression over a row of wells stays small.
    std::map<std::string, ui::AnyHandle> references;
    // Each well's element, by well name, so arrow keys can move focus to it.
    std::map<std::string, ui::Element> elements;
};

ui::AnyHandle notIn(ui::AnyHandle const& list, ui::AnyHandle const& value) { return !ui::includes(list, value); }

ui::AnyHandle firstOf(ui::AnyHandle const& list) { return ui::call("first", {list}); }

void declareWells(ui::Scope& screen, Plate& plate) {
    for (std::size_t index = 0; index < plate::kWellCount; ++index) {
        WellPosition const position = plate::positionAt(index);
        auto const name = plate::wellName(position);
        plate.elements.emplace(name, ui::element("well" + name));
        if (plate::kindOf(position) == WellKind::Sample) {
            auto const entry = firstOf(ui::filter(plate.placed, "entry", [&name](ui::AnyHandle const& one) {
                return ui::eq(one.at("well"), ui::AnyHandle{name});
            }));
            plate.references.emplace(name, screen.let("reference" + name, entry.at("reference")));
        }
    }
}

// The samples in progress at the plate's site, in the order they were registered.
ui::AnyHandle availableSamples(ui::Scope& screen, Plate const& plate) {
    auto const samples = screen.model<SampleModel>("samples", {.instance = ui::Instance::Private});
    auto const listed = screen.query<ListSamples>(
        "inProgress", samples, {{&ListSamples::query, lab::samplesIn("InProgress")}}, {.when = plate.any});
    return ui::filter(listed.value().at(&morph::table::Page<SampleView>::rows), "sample",
                      [&plate](ui::AnyHandle const& sample) -> ui::AnyHandle {
                          return ui::eq(sample.at("siteId"), plate.view.at(&PlateView::siteId));
                      });
}

Plate declare(ui::Scope& screen, ui::AnyHandle const& view) {
    Plate plate{.assignDialog = ui::element("assign"),
                .compact = screen.let("compact", ui::eq(kit::width(screen), "compact")),
                .view = view,
                .any = ui::engaged(view),
                .draft = screen.state<ui::Any>("draft"),
                .baseVersion = screen.state<ui::Any>("baseVersion"),
                .placed = {},
                .edited = Flag{false},
                .toPlace = {},
                .selection = screen.state<ui::Any>("selection", none()),
                .sampleWells = screen.let("sampleWells", ui::AnyHandle{sampleWellNames()}),
                .selected = {},
                .emptySelected = {},
                .emptyWells = {},
                .assignWell = screen.state<ui::Any>("assignWell"),
                .assignSample = screen.state<ui::Any>("assignSample"),
                .openRow = screen.state("openRow", std::string{"A"}),
                .references = {},
                .elements = {}};
    plate.edited = ui::engaged(plate.draft);
    plate.placed = screen.let("placed", ui::coalesce({plate.draft, view.at(&PlateView::wells), none()}));
    auto const placedIds = screen.let(
        "placedIds", ui::map(plate.placed, "entry", [](ui::AnyHandle const& entry) { return entry.at("sampleId"); }));
    auto const placedWells = screen.let(
        "placedWells", ui::map(plate.placed, "entry", [](ui::AnyHandle const& entry) { return entry.at("well"); }));
    plate.toPlace = screen.let("toPlace", ui::filter(ui::coalesce({availableSamples(screen, plate), none()}), "sample",
                                                     [&placedIds](ui::AnyHandle const& sample) {
                                                         return notIn(placedIds, sample.at("id"));
                                                     }));
    plate.selected = screen.let("selected", ui::filter(plate.sampleWells, "well", [&plate](ui::AnyHandle const& well) {
                                    return ui::includes(plate.selection, well);
                                }));
    auto const emptyOf = [&placedWells](ui::AnyHandle const& wells) {
        return ui::filter(wells, "well",
                          [&placedWells](ui::AnyHandle const& well) { return notIn(placedWells, well); });
    };
    plate.emptySelected = screen.let("emptySelected", emptyOf(plate.selected));
    plate.emptyWells = screen.let("emptyWells", emptyOf(plate.sampleWells));
    declareWells(screen, plate);
    return plate;
}

// ── What the user does to the plate ──────────────────────────────────────────────────────────────────────────────

// @p layout becomes the draft. The first edit remembers the version it started from, which saving sends.
ui::Commands edit(Plate const& plate, ui::AnyHandle const& layout) {
    return {ui::ifThen(!plate.edited, ui::set(plate.baseVersion, plate.view.at(&PlateView::version))),
            ui::set(plate.draft, layout), ui::set(plate.selection, none())};
}

// A well's entry, as `PlateWellView` carries one.
ui::AnyHandle entryOf(ui::AnyHandle const& well, ui::AnyHandle const& sample) {
    return ui::obj({{"well", well}, {"sampleId", sample.at("id")}, {"reference", sample.at("reference")}});
}

// The sample with id @p sampleId into @p well, in place of the sample it held.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- a well's name and a sample's id, named at each call
ui::Commands place(Plate const& plate, ui::AnyHandle const& well, ui::AnyHandle const& sampleId) {
    auto const kept = ui::filter(plate.placed, "entry",
                                 [&well](ui::AnyHandle const& entry) { return ui::ne(entry.at("well"), well); });
    auto const added =
        ui::map(ui::filter(plate.toPlace, "sample",
                           [&sampleId](ui::AnyHandle const& sample) { return ui::eq(sample.at("id"), sampleId); }),
                "sample", [&well](ui::AnyHandle const& sample) { return entryOf(well, sample); });
    return edit(plate, ui::concatLists({kept, added}));
}

// The samples to place, in order, into the wells of @p targets, in plate order, as far as the samples go.
ui::Commands fillWells(Plate const& plate, ui::AnyHandle const& targets) {
    auto const placeable = ui::slice(plate.toPlace, std::int64_t{0}, ui::count(targets));
    auto const added = ui::map(placeable, "sample", [&](ui::AnyHandle const& sample) -> ui::AnyHandle {
        auto const position = ui::call("indexOf", {plate.toPlace, sample});
        return entryOf(firstOf(ui::filter(targets, "well",
                                          [&](ui::AnyHandle const& well) -> ui::AnyHandle {
                                              return ui::eq(ui::call("indexOf", {targets, well}), position);
                                          })),
                       sample);
    });
    return edit(plate, ui::concatLists({plate.placed, added}));
}

Flag canFill(Plate const& plate) { return !ui::isEmpty(plate.toPlace) && !ui::isEmpty(plate.emptyWells); }

ui::Commands clearWells(Plate const& plate) {
    return edit(plate, ui::filter(plate.placed, "entry", [&plate](ui::AnyHandle const& entry) {
                    return notIn(plate.selection, entry.at("well"));
                }));
}

ui::Commands discard(Plate const& plate) {
    return {ui::set(plate.draft, ui::AnyHandle{nullptr}), ui::set(plate.selection, none())};
}

ui::Commands toggleWell(Plate const& plate, ui::AnyHandle const& name) {
    return ui::set(plate.selection,
                   ui::cond(ui::includes(plate.selection, name),
                            ui::filter(plate.selection, "item",
                                       [&name](ui::AnyHandle const& item) { return ui::ne(item, name); }),
                            ui::concatLists({plate.selection, ui::list({name})})));
}

ui::Commands openAssign(Plate const& plate, ui::AnyHandle const& well, ui::AnyHandle const& sampleId) {
    return {ui::set(plate.assignWell, well), ui::set(plate.assignSample, sampleId), ui::open(plate.assignDialog)};
}

// ── The wells ────────────────────────────────────────────────────────────────────────────────────────────────────

struct Step {
    char const* key;
    int rows;
    int columns;
};

constexpr std::array<Step, 4> kSteps{{{.key = "Left", .rows = 0, .columns = -1},
                                      {.key = "Right", .rows = 0, .columns = 1},
                                      {.key = "Up", .rows = -1, .columns = 0},
                                      {.key = "Down", .rows = 1, .columns = 0}}};

// Arrow keys move focus to the neighbouring well; with Shift they also add it to the selection.
ui::Node withArrowKeys(ui::Node node, Plate const& plate, WellPosition position) {
    for (Step const& step : kSteps) {
        auto const row = static_cast<int>(position.row) + step.rows;
        auto const column = static_cast<int>(position.column) + step.columns;
        if (row < 0 || std::cmp_greater_equal(row, plate::kRowNames.size()) || column < 1 ||
            std::cmp_greater(column, plate::kColumns)) {
            continue;
        }
        WellPosition const next{.row = static_cast<std::size_t>(row), .column = static_cast<std::size_t>(column)};
        auto const name = plate::wellName(next);
        ui::Commands extend{ui::focus(plate.elements.at(name))};
        if (plate::kindOf(next) == WellKind::Sample) {
            extend = {ui::ifThen(notIn(plate.selection, name),
                                 ui::set(plate.selection,
                                         ui::concatLists({plate.selection, ui::list({ui::AnyHandle{name}})}))),
                      ui::focus(plate.elements.at(name))};
        }
        node = node.key(step.key, ui::focus(plate.elements.at(name))).key(std::string{"Shift+"} + step.key, extend);
    }
    return node;
}

// A well is a round, dense, semi-bold button in the mono face: a circle for a short label and a stadium for a longer
// one.
ui::ButtonOptions wellOptions(ui::AnyHandle const& label) {
    return {.label = label,
            .shape = ControlShape::Round,
            .size = morph::ui::ButtonSize::Small,
            .mono = true,
            .weight = "semi-bold"};
}

ui::Node well(Plate const& plate, WellPosition position) {
    auto const text = plate::wellName(position);
    auto const name = ui::AnyHandle{text};
    if (plate::kindOf(position) != WellKind::Sample) {
        auto const fixed = templateWellAt(position);
        return withArrowKeys(ui::button(wellOptions(ui::AnyHandle{fixed.label}))
                                 .surface(fixed.surface)
                                 .id(plate.elements.at(text))
                                 .a11y(ui::format("{0}, {1}", {name, fixed.description}))
                                 .testId("well-" + text),
                             plate, position);
    }
    auto const reference = plate.references.at(text);
    auto const filled = ui::engaged(reference);
    auto options = wellOptions(ui::cond(filled, Text{"S"}, Text{"·"}));
    options.onClick = toggleWell(plate, name);
    options.selected = ui::includes(plate.selection, name);
    auto const holds = ui::cond(filled, Text{reference}, ui::t("lims.lab.plates.empty", "Empty"));
    auto const node =
        ui::button(options)
            .id(plate.elements.at(text))
            .a11y(ui::format("{0}, {1}", {name, holds}))
            .tooltip(holds)
            .drop(ui::map(plate.toPlace, "sample", [](ui::AnyHandle const& sample) { return sample.at("id"); }),
                  place(plate, name, ui::event()))
            .key("Enter", openAssign(plate, name, firstOf(plate.toPlace).at("id")))
            .surface(ui::cond(filled, Text{"sample"}, Text{"empty"}))
            .testId("well-" + text);
    return withArrowKeys(node, plate, position);
}

ui::Node plateGrid(Plate const& plate) {
    auto const header = [](std::string const& text) { return lab::muted(text).alignSelf(Align::Center); };
    // The row letters' narrow track, then twelve centred well tracks sharing the panel's width, so a column number
    // sits over its wells. A well keeps its own size inside its track.
    std::vector<ui::GridTrack> tracks{{.width = ui::fixed(3)}};
    std::vector<ui::Node> cells{header("")};
    for (std::size_t column = 1; column <= plate::kColumns; ++column) {
        tracks.push_back({.width = ui::stretch(), .align = Align::Center});
        cells.push_back(header(std::to_string(column)));
    }
    for (std::size_t row = 0; row < plate::kRowNames.size(); ++row) {
        cells.push_back(header(std::string{plate::kRowNames.at(row)}));
        for (std::size_t column = 1; column <= plate::kColumns; ++column) {
            cells.push_back(well(plate, {.row = row, .column = column}));
        }
    }
    return ui::grid(cells, {.gap = 1, .tracks = tracks, .align = Align::Center})
        .a11y(ui::format("{0}", {plate.view.at(&PlateView::code)}))
        .testId("plate");
}

ui::Node legend() {
    // A round mono badge on the well's own surface, so the surface's roles colour it, then what it means.
    auto const chip = [](char const* label, char const* surface, ui::AnyHandle const& meaning) {
        return ui::row(
            {ui::badge(
                 {.text = label, .style = morph::ui::BadgeStyle::Outline, .shape = ControlShape::Round, .mono = true})
                 .surface(surface),
             lab::muted(meaning)},
            {.gap = 1, .align = Align::Center});
    };
    return ui::row({chip("STD", "standard", ui::t("lims.lab.plates.standard", "Standard")),
                    chip("QC", "control", ui::t("lims.lab.plates.control", "Control")),
                    chip("B", "blank", ui::t("lims.lab.plates.blank", "Blank")),
                    chip("S", "sample", ui::t("lims.lab.plates.sample", "Sample")),
                    chip("·", "empty", ui::t("lims.lab.plates.empty", "Empty"))},
                   {.gap = 3, .align = Align::Center, .wrap = true})
        .testId("legend");
}

// ── The samples to place, and the selection ──────────────────────────────────────────────────────────────────────

ui::Node sources(Plate const& plate) {
    return ui::panel(
               {ui::forEach(
                    plate.toPlace, {.key = ui::row("id"), .gap = 1, .divided = true},
                    [&plate](ui::DeclScope& /*row*/) {
                        auto const sample = ui::row("id");
                        auto const target = ui::coalesce({firstOf(plate.emptySelected), firstOf(plate.emptyWells)});
                        return ui::Nodes{
                            ui::row({ui::text({.text = ui::row("reference"), .role = "mono"}).sizing(ui::stretch()),
                                     ui::button({.label = ui::t("lims.lab.plates.assign", "Assign…"),
                                                 .onClick = openAssign(plate, target, sample)})
                                         .testId("assignSource")},
                                    {.gap = 1, .align = Align::Center})
                                .drag(sample)
                                .a11y(ui::t("lims.lab.plates.drag", "{$sample}, drag into a well",
                                            {{"sample", ui::row("reference")}}))
                                .testId("source")};
                    })
                    .testId("sources"),
                lab::muted(ui::t("lims.lab.plates.allPlaced", "No sample in progress at the site is left to place."))
                    .visible(ui::isEmpty(plate.toPlace))
                    .testId("allPlaced")},
               {.title = ui::t("lims.lab.plates.toPlace", "To place: {$count}", {{"count", ui::count(plate.toPlace)}}),
                .padding = 2})
        .testId("to-place");
}

ui::Node selectionBar(Plate const& plate) {
    // One well by what it holds, several by how many they are.
    auto const only = firstOf(plate.selected);
    auto const held = firstOf(ui::filter(
        plate.placed, "entry", [&only](ui::AnyHandle const& entry) { return ui::eq(entry.at("well"), only); }));
    auto const line = ui::cond(
        ui::eq(ui::count(plate.selected), std::int64_t{1}),
        Text{ui::format("{0} · {1}",
                        {only, ui::coalesce({held.at("reference"), ui::t("lims.lab.plates.empty", "Empty")})})},
        ui::t("lims.lab.plates.selected", "{$count} wells selected", {{"count", ui::count(plate.selected)}}));
    return ui::panel({ui::row({ui::text({.text = line}).sizing(ui::stretch()).testId("selected"),
                               ui::button({.label = ui::t("lims.lab.plates.fill", "Fill in order"),
                                           .onClick = fillWells(plate, plate.emptySelected)})
                                   .enabled(!ui::isEmpty(plate.emptySelected) && !ui::isEmpty(plate.toPlace))
                                   .testId("fill"),
                               ui::button({.label = ui::t("lims.lab.plates.clear", "Clear wells"),
                                           .emphasis = ButtonEmphasis::Ghost,
                                           .onClick = clearWells(plate)})
                                   .testId("clear")},
                              {.gap = 1, .align = Align::Center})},
                     {.padding = 1})
        .surface("selected")
        .visible(!ui::isEmpty(plate.selected))
        .testId("selection");
}

ui::Node assignDialog(Plate const& plate) {
    auto const wells = ui::map(plate.emptyWells, "well",
                               [](ui::AnyHandle const& one) { return ui::obj({{"id", one}, {"name", one}}); });
    auto const samples = ui::map(plate.toPlace, "sample", [](ui::AnyHandle const& sample) {
        return ui::obj({{"id", sample.at("id")}, {"name", sample.at("reference")}});
    });
    return ui::dialog(plate.assignDialog,
                      {lab::choiceField(samples, plate.assignSample, ui::t("lims.lab.plates.sample", "Sample"),
                                        "assignSample"),
                       lab::choiceField(wells, plate.assignWell, ui::t("lims.lab.plates.well", "Well"), "assignWell")},
                      {.title = ui::t("lims.lab.plates.assignTitle", "Assign a sample to a well"),
                       .cancel = ui::close(ui::self),
                       .actions = {{.id = "cancelAssign",
                                    .label = ui::t("lims.lab.plates.cancel", "Cancel"),
                                    .onClick = ui::close(ui::self)},
                                   {.id = "assign",
                                    .label = ui::t("lims.lab.plates.confirmAssign", "Assign"),
                                    .emphasis = ButtonEmphasis::Primary,
                                    .enabled = ui::engaged(plate.assignWell) && ui::engaged(plate.assignSample),
                                    .onClick = {ui::seq(place(plate, plate.assignWell, plate.assignSample)),
                                                ui::close(ui::self)}}}})
        .testId("assignDialog");
}

// ── The layouts ──────────────────────────────────────────────────────────────────────────────────────────────────

ui::Node expandedEditor(Plate const& plate) {
    auto const wells = ui::column(
        {selectionBar(plate), ui::panel({plateGrid(plate)}, {.padding = 2}), legend(),
         lab::muted(ui::t("lims.lab.plates.keys",
                          "Click selects a well. Arrow keys move between wells, Shift with an arrow key extends the "
                          "selection, and Enter assigns a sample to the focused well."))},
        {.gap = 2});
    return ui::row({sources(plate).sizing(ui::fixed(30)), wells.sizing(ui::stretch())},
                   {.gap = 2, .align = Align::Start});
}

// One well's line on a phone: its marker, which selects it, what it holds, and a way to assign a sample while empty.
ui::Node wellLine(Plate const& plate, WellPosition position) {
    auto const text = plate::wellName(position);
    auto const name = ui::AnyHandle{text};
    auto const lineOf = [&text](ui::Node const& marker, ui::AnyHandle const& holds, ui::Nodes const& end) {
        return ui::row({marker.testId("marker-" + text),
                        ui::text({.text = ui::format("{0} · {1}", {ui::AnyHandle{text}, holds})})
                            .sizing(ui::stretch())
                            .testId("line-" + text),
                        ui::row(end)},
                       {.gap = 2, .align = Align::Center});
    };
    if (plate::kindOf(position) != WellKind::Sample) {
        auto const fixed = templateWellAt(position);
        return lineOf(ui::button(wellOptions(ui::AnyHandle{fixed.label})).surface(fixed.surface), fixed.description,
                      {});
    }
    auto const reference = plate.references.at(text);
    auto const filled = ui::engaged(reference);
    auto options = wellOptions(ui::cond(filled, Text{"S"}, Text{"·"}));
    options.onClick = toggleWell(plate, name);
    options.selected = ui::includes(plate.selection, name);
    return lineOf(ui::button(options)
                      .surface(ui::cond(filled, Text{"sample"}, Text{"empty"}))
                      .a11y(ui::t("lims.lab.plates.select", "Select {$well}", {{"well", name}})),
                  ui::cond(filled, Text{reference}, ui::t("lims.lab.plates.empty", "Empty")),
                  {ui::button({.label = ui::t("lims.lab.plates.assign", "Assign…"),
                               .onClick = openAssign(plate, name, firstOf(plate.toPlace).at("id"))})
                       .visible(!filled)
                       .testId("assign-" + text)});
}

// The wells listed by row, one row of the plate open at a time.
ui::Node compactEditor(Plate const& plate) {
    std::vector<ui::Node> rows;
    rows.reserve(plate::kRowNames.size());
    for (std::size_t row = 0; row < plate::kRowNames.size(); ++row) {
        std::string const letter{plate::kRowNames.at(row)};
        std::vector<ui::Node> lines;
        std::vector<ui::AnyHandle> references;
        for (std::size_t column = 1; column <= plate::kColumns; ++column) {
            WellPosition const position{.row = row, .column = column};
            lines.push_back(wellLine(plate, position));
            if (plate::kindOf(position) == WellKind::Sample) {
                references.push_back(plate.references.at(plate::wellName(position)));
            }
        }
        auto const filled =
            ui::count(ui::filter(ui::list(references), "item",
                                 [](ui::AnyHandle const& item) -> ui::AnyHandle { return ui::engaged(item); }));
        rows.push_back(
            ui::collapsible(
                {ui::column(lines, {.gap = 1})},
                {.title = ui::t(
                     "lims.lab.plates.row", "Row {$row}: {$filled} of {$wells} filled",
                     {{"row", letter}, {"filled", filled}, {"wells", static_cast<std::int64_t>(references.size())}}),
                 .open = ui::eq(plate.openRow, letter),
                 .onToggle =
                     ui::set(plate.openRow, ui::cond(Flag{ui::event()}, ui::AnyHandle{letter}, ui::AnyHandle{""}))})
                .testId("row-" + letter));
    }
    auto const fill = ui::button({.label = ui::t("lims.lab.plates.autoFill", "Fill empty wells"),
                                  .onClick = fillWells(plate, plate.emptyWells)})
                          .enabled(canFill(plate))
                          .testId("autoFill");
    return ui::column({fill, selectionBar(plate), ui::column(rows, {.divided = true})}, {.gap = 2});
}

// Making a plate, the head's other dialog: the site and the assay it is for.
ui::Node declareCreation(ui::Scope& screen, ui::ModelHandle<PlateModel> const& model, ui::AnyHandle const& picked,
                         Flag const& edited) {
    auto const element = ui::element("createDialog");
    auto const org = screen.model<OrgModel>("org");
    auto const sites = screen.query<ListSites>("sites", org);
    auto const site = screen.state<ui::Any>("site");
    auto const assay = screen.state("assay", std::string{});
    // The mutation's own result, which its success commands read.
    auto const createdId = ui::MutationHandle<CreatePlate>{"create"}.result().at(&PlateView::id);
    auto const create = screen.mutation<CreatePlate>(
        "create", model,
        {.body = {{&CreatePlate::siteId, site}, {&CreatePlate::assay, assay}},
         .concurrency = ui::Mode::Serial,
         .onSuccess = {ui::set(picked, createdId), ui::set(assay, std::string{}), ui::close(element)}});
    screen.action(
        {.id = "create",
         .label = ui::t("lims.lab.plates.new", "New plate"),
         // While a layout is being edited its own actions take the place, so a phone's head holds two at most.
         .visible = !edited,
         .onClick = ui::open(element)});
    return ui::dialog(element,
                      {lab::failureBanner({lab::failureOf(create)}).testId("createFailure"),
                       lab::choiceField(sites.value().at(&ListSitesResult::sites), site,
                                        ui::t("lims.lab.plates.site", "Site"), "site"),
                       lab::textField(assay, ui::t("lims.lab.plates.assay", "Assay"), "assay")},
                      {.title = ui::t("lims.lab.plates.new", "New plate"),
                       .cancel = ui::close(ui::self),
                       .actions = {{.id = "cancelCreate",
                                    .label = ui::t("lims.lab.plates.cancel", "Cancel"),
                                    .onClick = ui::close(ui::self)},
                                   {.id = "confirmCreate",
                                    .label = ui::t("lims.lab.plates.confirmCreate", "Create"),
                                    .emphasis = ButtonEmphasis::Primary,
                                    .enabled = ui::engaged(site) && !ui::isEmpty(assay),
                                    .onClick = ui::run(create)}}})
        .testId("createDialog");
}

}  // namespace

ui::Screen labPlatesScreen() {
    return ui::screen(std::string{kLabPlates}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.plates.title", "Plates"));
        // The plate an opener names; one chosen here takes its place.
        auto const named = screen.param<std::optional<std::int64_t>>("plateId");
        auto const model = screen.model<PlateModel>("plates");
        auto const list = screen.query<ListPlates>("list", model);
        auto const rows = list.value().at(&ListPlatesResult::plates);
        auto const picked = screen.state<ui::Any>("picked");
        auto const chosen = screen.let("chosen", ui::coalesce({picked, named}));
        Plate const plate = declare(screen, screen.let("view", lab::rowOf(rows, chosen)));
        auto const& view = plate.view;
        auto const placements = ui::map(plate.placed, "entry", [](ui::AnyHandle const& entry) {
            return ui::obj({{"well", entry.at("well")}, {"sampleId", entry.at("sampleId")}});
        });
        auto const save =
            screen.mutation<SavePlateLayout>("save", model,
                                             {.body = {{&SavePlateLayout::plateId, chosen},
                                                       {&SavePlateLayout::baseVersion, plate.baseVersion},
                                                       {&SavePlateLayout::placements, placements}},
                                              .onSuccess = discard(plate),
                                              // A save is refused when somebody else saved first: theirs is fetched,
                                              // so that it can be compared with the draft and taken over.
                                              .onError = ui::refetch(list)});
        screen.dirty(plate.edited);
        auto const creation = declareCreation(screen, model, picked, plate.edited);
        // A phone has it above the wells, where the head's line has no room for a third button.
        screen.action({.id = "autoFill",
                       .label = ui::t("lims.lab.plates.autoFill", "Fill empty wells"),
                       .enabled = plate.any && canFill(plate),
                       .visible = !plate.compact,
                       .onClick = fillWells(plate, plate.emptyWells)});
        screen.action({.id = "discard",
                       .label = ui::t("lims.lab.plates.discard", "Discard changes"),
                       .visible = plate.edited,
                       .onClick = discard(plate)});
        screen.action({.id = "save",
                       .label = ui::t("lims.lab.plates.save", "Save layout"),
                       .emphasis = ButtonEmphasis::Primary,
                       .enabled = plate.edited && !save.pending(),
                       .onClick = ui::run(save)});

        // Empty until the plate's read has answered: a text's argument must always have a value.
        auto const savedBy = ui::coalesce({view.at(&PlateView::savedBy), ui::AnyHandle{""}});

        // Somebody else saved the plate while it was being edited: saving would be refused, so the screen says so
        // first.
        auto const overtaken = plate.edited && ui::ne(view.at(&PlateView::version), plate.baseVersion);
        auto const changed =
            ui::banner(
                {.tone = "warn",
                 .text = ui::t("lims.lab.plates.overtaken",
                               "{$savedBy} saved this plate after you started editing it.", {{"savedBy", savedBy}}),
                 .action = ui::ActionPart{.label = ui::t("lims.lab.plates.showTheirs", "Drop my changes"),
                                          .onClick = discard(plate)}})
                .visible(overtaken)
                .testId("overtaken");
        auto const plates = ui::map(rows, "plate", [](ui::AnyHandle const& one) {
            return ui::obj(
                {{"id", one.at("id")}, {"name", ui::format("{0} · {1}", {one.at("code"), one.at("assay")})}});
        });
        auto const choice = ui::row(
            {lab::choiceField(plates, picked, ui::t("lims.lab.plates.plate", "Plate"), "plates")
                 .with("selected", chosen)
                 // The draft belongs to the plate it was started on.
                 .enabled(!plate.edited)
                 .sizing(ui::stretch())
                 // What it can shrink to: without it, a wrapping row keeps a field at its natural width.
                 .minWidth(30)
                 .maxWidth(60),
             lab::muted(
                 ui::t("lims.lab.plates.saved", "Saved by {$who}, {$when}",
                       {{"who", savedBy},
                        {"when", ui::coalesce({lab::moment(view.at(&PlateView::savedAt)), ui::AnyHandle{""}})}}))
                 .visible(plate.any)
                 .testId("saved")},
            {.gap = 2, .align = Align::End, .wrap = true});
        return ui::column(
            {lab::failureBanner({list.error(), lab::failureOf(save)}), changed, choice,
             ui::emptyState({.title = ui::t("lims.lab.plates.none", "No plate chosen"),
                             .text = ui::t("lims.lab.plates.noneText", "Choose a plate, or make a new one.")})
                 .visible(!plate.any),
             ui::column({ui::byWidth(kit::width(screen), {compactEditor(plate)}, {expandedEditor(plate)})})
                 .visible(plate.any)
                 .testId("editor"),
             assignDialog(plate), creation},
            {.gap = 2});
    });
}

}  // namespace lims::screens
