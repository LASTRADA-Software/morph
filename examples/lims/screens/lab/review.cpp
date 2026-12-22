// SPDX-License-Identifier: Apache-2.0
//
// Review and approval: the samples awaiting verification beside the one chosen. Each result is verified on its own,
// by someone other than the analyst who captured it; the model decides that, and a refusal is shown as the model words
// it. A sample whose every result is verified is published; one that needs more work goes back to the bench with the
// reviewer's reason.

#include <morph/table/query.hpp>
#include <string>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/result_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/dto/verification_dto.hpp"
#include "lims/lab/models/sample_model.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::ButtonEmphasis;

}  // namespace

ui::Screen labReviewScreen() {
    return ui::screen(std::string{kLabReview}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.review.title", "Review and approval"));
        auto const list = screen.model<SampleModel>("list", {.instance = ui::Instance::Private});
        auto const queue =
            screen.query<ListSamples>("queued", list, {{&ListSamples::query, lab::samplesIn("ToBeVerified")}});
        auto const queueRows = queue.value().at(&morph::table::Page<SampleView>::rows);
        auto const queueTable = ui::element("queue");
        auto const reworkDialog = ui::element("reworkDialog");
        auto const reason = screen.state("reason", std::string{});
        auto const chosen = screen.let("chosen", ui::call("first", {queueTable.selection()}));
        auto const sample = lab::openOn(screen, chosen);
        auto const results = screen.query<ListResults>("results", sample.model, {}, {.when = sample.ready});
        auto const verifications =
            screen.query<ListVerifications>("verifications", sample.model, {}, {.when = sample.ready});
        auto const resultRows = results.value().at(&ListResultsResult::results);
        auto const verificationRows = verifications.value().at(&ListVerificationsResult::verifications);
        auto const verifiedIds = screen.let(
            "verifiedIds",
            ui::map(ui::coalesce({verificationRows, ui::AnyHandle{std::vector<std::string>{}}}), "verification",
                    [](ui::AnyHandle const& verification) { return verification.at("resultId"); }));
        auto const verify = screen.mutation<VerifyResult>("verify", sample.model, {.concurrency = ui::Mode::Serial});
        auto const publish =
            screen.mutation<PublishSample>("publish", sample.model, {.concurrency = ui::Mode::Serial});
        auto const rework =
            screen.mutation<ReturnForRework>("rework", sample.model,
                                             {.body = {{&ReturnForRework::reason, reason}},
                                              .concurrency = ui::Mode::Serial,
                                              .onSuccess = {ui::close(reworkDialog), ui::set(reason, std::string{})}});
        auto const allVerified =
            ui::count(resultRows) > 0 && ui::eq(ui::count(verificationRows), ui::count(resultRows));

        auto const queuePanel = ui::panel(
            {ui::table(queueRows, {.key = ui::row(&SampleView::id),
                                   .columns = lab::queueColumns(),
                                   .selectionMode = ui::Selection::Single,
                                   .empty = {ui::emptyState(
                                       {.title = ui::t("lims.lab.review.none", "Nothing awaits review"),
                                        .text = ui::t("lims.lab.review.noneText",
                                                      "A sample appears here once its results are submitted.")})}})
                 .id(queueTable)
                 .a11y("Samples awaiting review")
                 .testId("queue")},
            {.title = ui::t("lims.lab.review.queue", "Awaiting review"), .padding = 2});
        auto const resultsTable =
            ui::table(
                resultRows,
                {.key = ui::row(&ResultView::id),
                 .rowTone =
                     ui::cond(ui::Handle<bool>{ui::row("outOfSpec")}, ui::AnyHandle{"err"}, ui::AnyHandle{nullptr})},
                [&](ui::DeclScope& /*row*/) {
                    auto const verified = ui::includes(verifiedIds, ui::row(&ResultView::id));
                    return std::vector<ui::TableColumn>{
                        {.name = "analysisVersionId",
                         .label = "Analysis version",
                         .cell = lab::cell("analysisVersionId")},
                        {.name = "value", .label = "Value (mg/L)", .cell = lab::cell("value")},
                        {.name = "qualifier", .label = "Qualifier", .cell = lab::cell("qualifier")},
                        {.name = "capturedBy", .label = "Captured by", .cell = lab::cell("capturedBy")},
                        {.name = "verify",
                         .label = "Verification",
                         .cell = ui::row({ui::badge(ui::t("lims.lab.review.verified", "Verified"), ui::AnyHandle{"ok"})
                                              .visible(verified),
                                          ui::button({.label = ui::t("lims.lab.review.verify", "Verify"),
                                                      .onClick = ui::run(verify, {{&VerifyResult::resultId,
                                                                                   ui::row(&ResultView::id)}})})
                                              .visible(!verified)
                                              .testId("verify")})},
                    };
                })
                .a11y("Results")
                .testId("results");
        auto const actions = ui::row({ui::button({.label = ui::t("lims.lab.review.rework", "Return for rework…"),
                                                  .emphasis = ButtonEmphasis::DangerOutline,
                                                  .onClick = ui::open(reworkDialog)})
                                          .enabled(sample.ready)
                                          .testId("returnForRework"),
                                      ui::button({.label = ui::t("lims.lab.review.publish", "Publish"),
                                                  .emphasis = ButtonEmphasis::Primary,
                                                  .onClick = ui::run(publish)})
                                          .enabled(sample.ready && allVerified)
                                          .testId("publish")},
                                     {.gap = 1, .justify = morph::ui::Justify::End});
        auto const reviewPanel =
            ui::panel({ui::text({.text = ui::format("{0} of {1} results verified",
                                                    {ui::count(verificationRows), ui::count(resultRows)})})
                           .testId("verifiedCount"),
                       resultsTable, actions},
                      {.title = ui::t("lims.lab.review.results", "Results"), .padding = 2})
                .visible(sample.ready);
        auto const dialog =
            ui::dialog(reworkDialog,
                       {ui::textInput({.value = reason,
                                       .label = ui::t("lims.lab.review.reason", "Reason"),
                                       .onChange = ui::set(reason, ui::event())})
                            .testId("reworkReason")},
                       {.title = ui::t("lims.lab.review.reworkTitle", "Return the sample for rework"),
                        .cancel = ui::close(ui::self),
                        .actions = {{.id = "cancel", .label = "Cancel", .onClick = ui::close(ui::self)},
                                    {.id = "confirm",
                                     .label = ui::t("lims.lab.review.confirmRework", "Return for rework"),
                                     .emphasis = ButtonEmphasis::Danger,
                                     .enabled = !ui::isEmpty(reason),
                                     .onClick = ui::run(rework)}}})
                .testId("reworkDialog");
        // The queue stands beside the results on a wide window, and above them on a phone.
        return ui::column(
            {lab::failureBanner(
                 {verify.error(), publish.error(), rework.error(), sample.open.error(), results.error()}),
             ui::byWidth(kit::width(screen), {ui::column({queuePanel, reviewPanel}, {.gap = 2})},
                         {ui::row({queuePanel.sizing(ui::percent(35)), reviewPanel.sizing(ui::stretch())},
                                  {.gap = 2, .align = morph::ui::Align::Start})}),
             dialog},
            {.gap = 2});
    });
}

}  // namespace lims::screens
