// SPDX-License-Identifier: Apache-2.0
//
// Result entry: the samples in progress beside the one chosen. Choosing a sample attaches its keyed instance; the
// capture form records a result against it, in the unit and to the places its analysis version declares, and the
// results it already has are listed under the form. Submitting the sample for verification takes it off the bench.
// Every write is one of the sample's own actions, and their declared effects refresh the queue and the results.

#include <morph/table/query.hpp>
#include <string>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/result_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/sample_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;

// The chosen sample's results: what each says, whether it is within its specification, and who captured it.
ui::Node resultsTable(ui::AnyHandle const& rows) {
    return ui::table(rows,
                     {.key = ui::row(&ResultView::id),
                      .columns = {{.name = "analysisVersionId",
                                   .label = "Analysis version",
                                   .cell = lab::cell("analysisVersionId")},
                                  {.name = "value", .label = "Value (mg/L)", .cell = lab::cell("value")},
                                  {.name = "qualifier", .label = "Qualifier", .cell = lab::cell("qualifier")},
                                  {.name = "outOfSpec",
                                   .label = "Specification",
                                   .cell = ui::badge(
                                       ui::cond(ui::Handle<bool>{ui::row("outOfSpec")},
                                                ui::Handle<std::string>{"Out of spec"},
                                                ui::Handle<std::string>{"Within spec"}),
                                       ui::cond(ui::Handle<bool>{ui::row("outOfSpec")}, ui::Handle<std::string>{"err"},
                                                ui::Handle<std::string>{"ok"}))},
                                  {.name = "capturedBy", .label = "Captured by", .cell = lab::cell("capturedBy")}},
                      .rowTone = ui::cond(ui::Handle<bool>{ui::row("outOfSpec")}, ui::AnyHandle{"err"},
                                          ui::AnyHandle{nullptr})})
        .a11y("Results")
        .testId("results");
}

}  // namespace

ui::Screen labResultEntryScreen() {
    return ui::screen(std::string{kLabResultEntry}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.resultEntry.title", "Result entry"));
        auto const list = screen.model<SampleModel>("list", {.instance = ui::Instance::Private});
        auto const queue =
            screen.query<ListSamples>("queued", list, {{&ListSamples::query, lab::samplesIn("InProgress")}});
        auto const queueRows = queue.value().at(&morph::table::Page<SampleView>::rows);
        auto const queueTable = ui::element("queue");
        auto const chosen = screen.let("chosen", ui::call("first", {queueTable.selection()}));
        auto const sample = lab::openOn(screen, chosen);
        auto const results = screen.query<ListResults>("results", sample.model, {}, {.when = sample.ready});
        auto const resultRows = results.value().at(&ListResultsResult::results);
        auto const submit =
            screen.mutation<SubmitForVerification>("submit", sample.model, {.concurrency = ui::Mode::Serial});

        auto const queuePanel = ui::panel(
            {ui::table(queueRows, {.key = ui::row(&SampleView::id),
                                   .columns = lab::queueColumns(),
                                   .selectionMode = ui::Selection::Single,
                                   .empty = {ui::emptyState(
                                       {.title = ui::t("lims.lab.resultEntry.none", "No samples in progress"),
                                        .text = ui::t("lims.lab.resultEntry.noneText",
                                                      "A received sample appears here once work on it starts.")})}})
                 .id(queueTable)
                 .a11y("Samples in progress")
                 .testId("queue")},
            {.title = ui::t("lims.lab.resultEntry.queue", "In progress"), .padding = 2});
        auto const entry =
            ui::column({ui::form<CaptureConcentration>(
                            sample.model, {.fields = {{&CaptureConcentration::reportedValue, {.omit = true}}}})
                            .id(ui::element("capture"))
                            .testId("capture"),
                        ui::text({.text = ui::format("{0} results", {ui::count(resultRows)})}).testId("resultCount"),
                        resultsTable(resultRows),
                        ui::row({ui::button({.label = ui::t("lims.lab.resultEntry.submit", "Submit for verification"),
                                             .emphasis = morph::ui::ButtonEmphasis::Primary,
                                             .onClick = ui::run(submit)})
                                     .enabled(sample.ready && ui::count(resultRows) > 0)
                                     .testId("submit")},
                                {.justify = morph::ui::Justify::End})},
                       {.gap = 2});
        auto const entryPanel =
            ui::panel({entry}, {.title = ui::t("lims.lab.resultEntry.entry", "Results"), .padding = 2})
                .visible(sample.ready)
                .testId("entry");
        // The queue stands beside the entry on a wide window, and above it on a phone.
        return ui::column({lab::failureBanner({submit.error(), sample.open.error(), results.error()}),
                           ui::byWidth(kit::width(screen), {ui::column({queuePanel, entryPanel}, {.gap = 2})},
                                       {ui::row({queuePanel.sizing(ui::percent(35)), entryPanel.sizing(ui::stretch())},
                                                {.gap = 2, .align = morph::ui::Align::Start})})},
                          {.gap = 2});
    });
}

}  // namespace lims::screens
