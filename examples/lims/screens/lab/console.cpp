// SPDX-License-Identifier: Apache-2.0
//
// The laboratory at a glance, each figure read from the model that owns it: what waits at each step of the samples'
// way and the results out of specification (`LabOverviewModel`), a control chart of one analysis, the instruments that
// need attention (`InstrumentModel`), and the samples in progress beside the one chosen from them (`SampleModel`). The
// screen writes nothing. It follows the laboratory because the records it reads declare what they are derived from: a
// result captured on another screen, or by someone else, moves the figures and the chart here.

#include <array>
#include <cstdint>
#include <morph/table/query.hpp>
#include <string>
#include <utility>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/instrument_dto.hpp"
#include "lims/lab/dto/overview_dto.hpp"
#include "lims/lab/dto/result_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/instrument_model.hpp"
#include "lims/lab/models/lab_overview_model.hpp"
#include "lims/lab/models/sample_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::Align;
using Text = ui::Handle<std::string>;
using Flag = ui::Handle<bool>;
using Count = ui::Handle<std::int64_t>;

ui::Command opens(std::string_view screenId) { return ui::navigate(std::string{screenId}); }

// One figure: what it counts, over how many there are, which opens the screen that works on them.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- a caption and a figure, read at each call
ui::Node tile(ui::AnyHandle const& label, ui::AnyHandle const& value, std::string const& testId,
              std::string_view screenId, bool alarming = false) {
    ui::TextOptions figure{.text = ui::format("{0}", {value}), .role = "display"};
    if (alarming) {
        figure.tone = ui::cond(Count{value} > 0, Text{"err"}, Text{"neutral"});
    }
    return ui::panel({ui::column({lab::muted(label), ui::text(figure).testId("count-" + testId),
                                  ui::button({.label = ui::t("lims.lab.console.open", "Open"),
                                              .emphasis = morph::ui::ButtonEmphasis::Ghost,
                                              .onClick = opens(screenId)})
                                      .a11y(ui::format("{0}: {1}", {label, ui::t("lims.lab.console.open", "Open")}))
                                      .testId("open-" + testId)},
                                 {.gap = 0})},
                     {.padding = 2});
}

ui::Node tiles(ui::AnyHandle const& counts, int columns) {
    return ui::grid({tile(ui::t("lims.lab.console.registered", "To receive"), counts.at(&LabOverviewView::registered),
                          "registered", kLabReceipt),
                     tile(ui::t("lims.lab.console.received", "To start"), counts.at(&LabOverviewView::received),
                          "received", kLabSamples),
                     tile(ui::t("lims.lab.console.inProgress", "In progress"), counts.at(&LabOverviewView::inProgress),
                          "inProgress", kLabResultEntry),
                     tile(ui::t("lims.lab.console.toBeVerified", "Awaiting review"),
                          counts.at(&LabOverviewView::toBeVerified), "toBeVerified", kLabReview),
                     tile(ui::t("lims.lab.console.outOfSpec", "Results out of specification"),
                          counts.at(&LabOverviewView::outOfSpec), "outOfSpec", kLabReview, true)},
                    {.gap = 2,
                     .tracks = std::vector<ui::GridTrack>(static_cast<std::size_t>(columns)),
                     .align = Align::Stretch})
        .testId("tiles");
}

// How many entries a list has, 0 until its read has answered: a text's argument must always have a value.
ui::AnyHandle counted(ui::AnyHandle const& list) {
    return ui::coalesce({ui::count(list), ui::AnyHandle{std::int64_t{0}}});
}

// The instruments that cannot be relied on: out of service, or with a calibration overdue or due soon.
ui::Node instrumentPanel(ui::AnyHandle const& rows) {
    auto const attention = ui::filter(rows, "instrument", [](ui::AnyHandle const& one) -> ui::AnyHandle {
        return ui::ne(one.at("state"), "InService") || ui::ne(one.at("calibration"), "Current");
    });
    auto const inService = ui::filter(rows, "instrument", [](ui::AnyHandle const& one) -> ui::AnyHandle {
        return ui::eq(one.at("state"), "InService");
    });
    return ui::panel(
               {lab::muted(ui::t("lims.lab.console.inService", "{$count} of {$total} in service",
                                 {{"count", counted(inService)}, {"total", counted(rows)}}))
                    .testId("inService"),
                ui::forEach(attention, {.key = ui::row("id"), .gap = 1, .divided = true},
                            [](ui::DeclScope& /*row*/) {
                                return ui::Nodes{ui::row(
                                    {ui::button({.label = ui::row("code"),
                                                 .emphasis = morph::ui::ButtonEmphasis::Ghost,
                                                 .onClick = ui::navigate(
                                                     std::string{kLabInstruments},
                                                     {.params = ui::obj({{"instrumentId", ui::row("id")}})})})
                                         .testId("openInstrument"),
                                     ui::spacer().sizing(ui::stretch()),
                                     kit::statusBadge<InstrumentState>(ui::row("state"), {{"OutOfService", "err"}})
                                         .visible(ui::ne(ui::row("state"), "InService")),
                                     kit::statusBadge<CalibrationState>(ui::row("calibration"),
                                                                        {{"DueSoon", "warn"}, {"Overdue", "err"}})
                                         .visible(ui::ne(ui::row("calibration"), "Current"))},
                                    {.gap = 1, .align = Align::Center})};
                            })
                    .testId("attention"),
                lab::muted(ui::t("lims.lab.console.noAttention", "No instrument needs attention."))
                    .visible(ui::isEmpty(attention))
                    .testId("noAttention")},
               {.title = ui::t("lims.lab.console.instruments", "Instruments"), .padding = 2})
        .testId("instrumentPanel");
}

// The latest results of one analysis against their own mean and spread, and against the specification. The mean and
// the standard deviation are the expression language's exact ones, over the values the chart shows.
ui::Node chartPanel(ui::Scope& screen, ui::ModelHandle<LabOverviewModel> const& overview,
                    ui::AnyHandle const& analyses, std::vector<ui::AnyHandle>& errors) {
    auto const picked = screen.state<ui::Any>("analysis");
    auto const analysis =
        screen.let("shownAnalysis", ui::coalesce({picked, ui::call("first", {analyses}).at("analysisId")}));
    auto const query = screen.query<GetControlChart>("chart", overview, {{&GetControlChart::analysisId, analysis}},
                                                     {.when = ui::engaged(analysis)});
    errors.emplace_back(query.error());
    auto const view = query.value();
    auto const points = view.at(&ControlChartView::points);
    auto const values = screen.let(
        "chartValues", ui::map(points, "point", [](ui::AnyHandle const& point) { return point.at("value"); }));
    auto const enough = ui::count(values) > 1;
    auto const mean = screen.let("chartMean", ui::call("mean", {values}));
    auto const spread = screen.let("chartSpread", ui::call("stdev", {values, ui::AnyHandle{std::int64_t{4}}}));
    auto const sds = [&](std::int64_t count) {
        return ui::AnyHandle{ui::cond(enough, mean + spread * count, ui::AnyHandle{nullptr})};
    };
    using ui::LineStyle;
    auto const chart =
        ui::chart(
            {.summary = ui::t(
                 "lims.lab.console.chartSummary",
                 "The latest {$count} results of {$analysis}, {$outside} of them out of specification",
                 {{"count", counted(points)},
                  {"analysis", ui::coalesce({view.at(&ControlChartView::name), Text{""}})},
                  {"outside", counted(ui::filter(points, "point",
                                                 [](ui::AnyHandle const& point) { return point.at("outOfSpec"); }))}}),
             .series = {{.points = points,
                         .y = [](ui::AnyHandle const& point) { return point.at("value"); },
                         .xLabel = [](ui::AnyHandle const& point) { return point.at("reference"); },
                         .tone = [](ui::AnyHandle const& point) -> ui::AnyHandle {
                             return ui::cond(Flag{point.at("outOfSpec")}, ui::AnyHandle{"err"},
                                             ui::AnyHandle{nullptr});
                         }}},
             .lines = {{.value = sds(2), .label = "+2 SD", .tone = "warn", .style = LineStyle::Dashed},
                       {.value = sds(0), .label = ui::t("lims.lab.console.mean", "Mean")},
                       {.value = sds(-2), .label = "−2 SD", .tone = "warn", .style = LineStyle::Dashed},
                       {.value = view.at(&ControlChartView::specLow),
                        .label = ui::t("lims.lab.console.specLow", "Lower limit"),
                        .tone = "err"},
                       {.value = view.at(&ControlChartView::specHigh),
                        .label = ui::t("lims.lab.console.specHigh", "Upper limit"),
                        .tone = "err"}},
             .yLabel = "mg/L"})
            .sizing(ui::stretch(), ui::fixed(12))
            .visible(!ui::isEmpty(points))
            .testId("chart");
    auto const choices = ui::map(analyses, "analysis", [](ui::AnyHandle const& one) {
        return ui::obj({{"key", one.at("analysisId")}, {"label", one.at("name")}});
    });
    return ui::panel({ui::select({.options = choices,
                                  .selected = analysis,
                                  .label = ui::t("lims.lab.console.analysis", "Analysis"),
                                  .onChoose = ui::set(picked, ui::event())})
                          .testId("analysis"),
                      chart,
                      lab::muted(ui::t("lims.lab.console.noResults", "No measured result to chart yet."))
                          .visible(ui::isEmpty(points))
                          .testId("noResults")},
                     {.title = ui::t("lims.lab.console.control", "Control chart"), .padding = 2});
}

}  // namespace

ui::Screen labConsoleScreen() {
    return ui::screen(std::string{kLabConsole}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.console.title", "Lab overview"));
        auto const overview = screen.model<LabOverviewModel>("overview");
        auto const catalogue = screen.model<AnalysisCatalogModel>("catalogue");
        auto const instruments = screen.model<InstrumentModel>("instruments");
        auto const samples = screen.model<SampleModel>("list", {.instance = ui::Instance::Private});
        auto const counts = screen.query<GetLabOverview>("counts", overview);
        auto const analyses = screen.query<ListAnalyses>("analyses", catalogue);
        auto const instrumentList = screen.query<ListInstruments>("instrumentList", instruments);
        auto const worklist =
            screen.query<ListSamples>("worklist", samples, {{&ListSamples::query, lab::samplesIn("InProgress")}});
        auto const table = ui::element("worklistTable");
        auto const chosen = screen.let("chosen", ui::call("first", {table.selection()}));
        auto const sample = lab::openOn(screen, chosen);
        auto const results = screen.query<ListResults>("results", sample.model, {}, {.when = sample.ready});
        auto const current = screen.query<GetSample>("current", sample.model, {}, {.when = sample.ready});
        std::vector<ui::AnyHandle> errors{counts.error(),   analyses.error(),    instrumentList.error(),
                                          worklist.error(), sample.open.error(), results.error()};

        auto const chart = chartPanel(screen, overview, analyses.value().at(&ListAnalysesResult::analyses), errors);
        auto const instrumentRows = instrumentPanel(instrumentList.value().at(&ListInstrumentsResult::instruments));
        auto const worklistPanel =
            ui::panel({ui::table(worklist.value().at(&morph::table::Page<SampleView>::rows),
                                 {.key = ui::row(&SampleView::id),
                                  .columns = lab::queueColumns(),
                                  .selectionMode = ui::Selection::Single,
                                  .empty = {ui::emptyState(
                                      {.title = ui::t("lims.lab.resultEntry.none", "No samples in progress"),
                                       .text = ui::t("lims.lab.resultEntry.noneText",
                                                     "A received sample appears here once work on it starts.")})}})
                           .id(table)
                           .a11y("Worklist")
                           .testId("worklist")},
                      {.title = ui::t("lims.lab.console.worklist", "Worklist"), .padding = 2});
        auto const resultRows = results.value().at(&ListResultsResult::results);
        auto const samplePanel =
            ui::panel(
                {ui::forEach(resultRows, {.key = ui::row(&ResultView::id), .gap = 1, .divided = true},
                             [](ui::DeclScope& /*row*/) {
                                 Flag const outside{ui::row("outOfSpec")};
                                 return ui::Nodes{ui::row(
                                     {ui::text({.text = ui::row("value")}).sizing(ui::stretch()),
                                      lab::muted(ui::row("capturedBy")),
                                      ui::badge(ui::cond(outside, ui::t("lims.lab.console.outside", "Out of spec"),
                                                         ui::t("lims.lab.console.within", "Within spec")),
                                                ui::cond(outside, Text{"err"}, Text{"ok"}))},
                                     {.gap = 1, .align = Align::Center})};
                             })
                     .testId("sampleResults"),
                 lab::muted(ui::t("lims.lab.console.noSampleResults", "No results yet."))
                     .visible(ui::isEmpty(resultRows)),
                 ui::row({ui::button({.label = ui::t("lims.lab.console.enter", "Enter results"),
                                      .emphasis = morph::ui::ButtonEmphasis::Primary,
                                      .onClick = opens(kLabResultEntry)})
                              .testId("enterResults")},
                         {.justify = morph::ui::Justify::End})},
                {.title = current.value().at(&SampleView::reference), .padding = 2})
                .visible(sample.ready)
                .testId("samplePane");
        // A wide window sets the chart beside the instruments and the worklist beside its sample; a phone stacks them.
        auto const counted = counts.value();
        return ui::column(
            {lab::failureBanner(errors),
             ui::byWidth(
                 kit::width(screen),
                 {ui::column({tiles(counted, 2), instrumentRows, chart, worklistPanel, samplePanel}, {.gap = 2})},
                 {ui::column({tiles(counted, 5),
                              ui::row({chart.sizing(ui::stretch(17)), instrumentRows.sizing(ui::stretch(10))},
                                      {.gap = 2, .align = Align::Start}),
                              ui::row({worklistPanel.sizing(ui::stretch(17)), samplePanel.sizing(ui::stretch(10))},
                                      {.gap = 2, .align = Align::Start})},
                             {.gap = 2})})},
            {.gap = 2});
    });
}

}  // namespace lims::screens
