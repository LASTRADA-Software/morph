// SPDX-License-Identifier: Apache-2.0
//
// The audit trail: the samples the caller can see beside the history of the one chosen. The history is the sample's
// `GetAuditTrail`, which the model reconstructs from the journal alone: who did what, when, and whether it was applied
// or refused, with the refusal's reason. The screen is read-only; the trail is a record derived from the samples,
// their results, verifications and conflicts, so any change to those refreshes it.

#include <morph/table/query.hpp>
#include <string>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/dto/verification_dto.hpp"
#include "lims/lab/models/sample_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;

// The trail's steps, oldest first. A refused step is tinted and carries the refusal's reason.
ui::Node stepsTable(ui::AnyHandle const& steps) {
    auto const refused = ui::eq(ui::row("outcome"), "Refused");
    return ui::table(steps,
                     {.key = ui::row(&AuditStep::position),
                      .columns = {{.name = "at", .label = "When", .cell = lab::cell("at")},
                                  {.name = "principal", .label = "Who", .cell = lab::cell("principal")},
                                  {.name = "action", .label = "Action", .cell = lab::cell("action")},
                                  {.name = "outcome",
                                   .label = "Outcome",
                                   .cell = ui::badge(ui::cond(refused, ui::t("lims.lab.audit.refused", "Refused"),
                                                              ui::t("lims.lab.audit.applied", "Applied")),
                                                     ui::cond(refused, ui::AnyHandle{"err"}, ui::AnyHandle{"ok"}))},
                                  {.name = "detail", .label = "Reason", .cell = lab::cell("detail")}},
                      .rowTone = ui::cond(refused, ui::AnyHandle{"err"}, ui::AnyHandle{nullptr}),
                      .empty = {ui::emptyState({.title = ui::t("lims.lab.audit.noSteps", "No recorded steps"),
                                                .text = ui::t("lims.lab.audit.noStepsText",
                                                              "The journal holds nothing for this sample.")})}})
        .a11y("Audit trail")
        .testId("steps");
}

}  // namespace

ui::Screen labAuditScreen() {
    return ui::screen(std::string{kLabAudit}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.audit.title", "Audit trail"));
        auto const list = screen.model<SampleModel>("list", {.instance = ui::Instance::Private});
        auto const samples = screen.query<ListSamples>("samples", list);
        auto const sampleTable = ui::element("sampleTable");
        auto const chosen = screen.let("chosen", ui::call("first", {sampleTable.selection()}));
        auto const sample = lab::openOn(screen, chosen);
        auto const trail = screen.query<GetAuditTrail>("trail", sample.model, {}, {.when = sample.ready});
        auto const steps = trail.value().at(&AuditTrailResult::steps);

        auto const samplesPanel = ui::panel(
            {ui::table(samples.value().at(&morph::table::Page<SampleView>::rows),
                       {.key = ui::row(&SampleView::id),
                        .columns = lab::queueColumns(),
                        .selectionMode = ui::Selection::Single,
                        .empty = {ui::emptyState({.title = ui::t("lims.lab.audit.noSamples", "No samples"),
                                                  .text = ui::t("lims.lab.audit.noSamplesText",
                                                                "Samples at your sites are listed here.")})}})
                 .id(sampleTable)
                 .a11y("Samples")
                 .testId("samples")},
            {.title = ui::t("lims.lab.audit.samples", "Samples"), .padding = 2});
        auto const trailPanel =
            ui::panel({ui::text({.text = ui::format("{0} steps", {ui::count(steps)})}).testId("stepCount"),
                       stepsTable(steps)},
                      {.title = ui::t("lims.lab.audit.trail", "History"), .padding = 2})
                .visible(sample.ready);
        // The samples stand beside the history on a wide window, and above it on a phone.
        return ui::column(
            {lab::failureBanner({sample.open.error(), trail.error(), samples.error()}),
             ui::byWidth(kit::width(screen), {ui::column({samplesPanel, trailPanel}, {.gap = 2})},
                         {ui::row({samplesPanel.sizing(ui::percent(35)), trailPanel.sizing(ui::stretch())},
                                  {.gap = 2, .align = morph::ui::Align::Start})})},
            {.gap = 2});
    });
}

}  // namespace lims::screens
