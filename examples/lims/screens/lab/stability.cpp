// SPDX-License-Identifier: Apache-2.0
//
// The stability studies beside the pulls of the one chosen. A pull is recorded with one click, by
// `RecordStabilityPull`, which returns the pull as it now stands and declares that the study changed, so the count of
// pulls taken and the next one due follow from the model. A study is signed on the e-signature screen, under its code.

#include <cstdint>
#include <optional>
#include <string>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/stability_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/stability_model.hpp"
#include "stability_parts.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::ButtonEmphasis;

ui::Node studyTable(ui::AnyHandle const& rows, ui::Element const& table) {
    return ui::table(rows,
                     {.key = ui::row(&StabilityStudyView::id),
                      .columns = {{.name = "code",
                                   .label = ui::t("lims.lab.stability.study", "Study"),
                                   .width = ui::content(),
                                   .cell = lab::cell("code")},
                                  {.name = "product",
                                   .label = ui::t("lims.lab.stability.product", "Product"),
                                   .width = ui::stretch(),
                                   .cell = lab::cell("product"),
                                   .shrink = true},
                                  {.name = "pulls",
                                   .label = ui::t("lims.lab.stability.pulls", "Pulls"),
                                   .width = ui::content(),
                                   .cell = ui::text(
                                       {.text = ui::format("{0} / {1}", {ui::row("pullsTaken"), ui::row("pulls")})})}},
                      .selectionMode = ui::Selection::Single,
                      .empty = {ui::emptyState(
                          {.title = ui::t("lims.lab.stability.none", "No stability studies"),
                           .text = ui::t("lims.lab.stability.noneText", "Studies at your sites are listed here.")})}})
        .id(table)
        .a11y("Stability studies")
        .testId("studies");
}

ui::Node pullTable(ui::AnyHandle const& rows, ui::MutationHandle<RecordStabilityPull> const& record) {
    return ui::table(
               rows, {.key = ui::row(&StabilityPullView::id)},
               [&record](ui::DeclScope& /*row*/) {
                   auto const taken = ui::engaged(ui::row(&StabilityPullView::takenAt));
                   return std::vector<ui::TableColumn>{
                       {.name = "dueAt",
                        .label = ui::t("lims.lab.stability.due", "Due"),
                        .width = ui::content(),
                        .cell = ui::text({.text = kit::day(ui::row("dueAt"))})},
                       {.name = "month",
                        .label = ui::t("lims.lab.stability.month", "Month"),
                        .width = ui::content(),
                        .cell = lab::cell("month")},
                       {.name = "condition",
                        .label = ui::t("lims.lab.stability.condition", "Condition"),
                        .width = ui::stretch(),
                        .cell = ui::text({.text = lab::conditionText(ui::row("condition"))})},
                       {.name = "taken",
                        .label = ui::t("lims.lab.stability.taken", "Taken"),
                        .width = ui::content(),
                        .cell = ui::row({ui::text({.text = ui::format("{0}, {1}", {kit::day(ui::row("takenAt")),
                                                                                   ui::row("takenBy")})})
                                             .visible(taken)
                                             .testId("takenBy"),
                                         ui::button({.label = ui::t("lims.lab.stability.record", "Record pull"),
                                                     .onClick = ui::run(record, {{&RecordStabilityPull::pullId,
                                                                                  ui::row(&StabilityPullView::id)}})})
                                             .visible(!taken)
                                             .testId("recordPull")})}};
               })
        .a11y("Pulls")
        .testId("pulls");
}

// The tests the study runs: each analysis by its name in the catalogue, and when it runs.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- the study's tests and the catalogue's analyses, called once
ui::Node testList(ui::AnyHandle const& tests, ui::AnyHandle const& analyses) {
    auto const named =
        ui::call("first", {ui::map(ui::filter(analyses, "analysis",
                                              [](ui::AnyHandle const& analysis) -> ui::AnyHandle {
                                                  return ui::eq(analysis.at("analysisId"), ui::row("analysisId"));
                                              }),
                                   "analysis", [](ui::AnyHandle const& analysis) { return analysis.at("name"); })});
    return ui::forEach(
               tests, {.key = ui::row("analysisId"), .gap = 1},
               [&named](ui::DeclScope& /*row*/) {
                   return ui::Nodes{ui::row({ui::text({.text = named}).sizing(ui::stretch()),
                                             lab::muted(kit::statusWord<StabilityTestTiming>(ui::row("timing")))},
                                            {.gap = 1})};
               })
        .testId("tests");
}

ui::Node details(ui::AnyHandle const& view) {
    auto const pair = [](ui::AnyHandle const& label, ui::AnyHandle const& value) {
        return ui::obj({{"label", label}, {"value", value}});
    };
    return ui::keyValue(
               {.items = ui::list(
                    {pair(ui::t("lims.lab.stability.product", "Product"), view.at(&StabilityStudyView::product)),
                     pair(ui::t("lims.lab.stability.lot", "Lot"), view.at(&StabilityStudyView::lot)),
                     pair(ui::t("lims.lab.stability.start", "Study start"),
                          kit::day(view.at(&StabilityStudyView::startsOn))),
                     pair(ui::t("lims.lab.stability.containers", "Containers"),
                          ui::t("lims.lab.stability.containersText", "{$setAside} set aside, {$perPull} per pull",
                                {{"setAside", view.at(&StabilityStudyView::containersSetAside)},
                                 {"perPull", view.at(&StabilityStudyView::containersPerPull)}})),
                     pair(ui::t("lims.lab.stability.next", "Next pull"),
                          ui::cond(ui::engaged(view.at(&StabilityStudyView::nextPullAt)),
                                   kit::day(view.at(&StabilityStudyView::nextPullAt)),
                                   ui::t("lims.lab.stability.allTaken", "Every pull is taken")))}),
                .captionWidth = 17})
        .testId("details");
}

}  // namespace

ui::Screen labStabilityScreen() {
    return ui::screen(std::string{kLabStability}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.stability.title", "Stability studies"));
        // The study an opener names, as the wizard names the one it created; a row chosen here takes its place.
        auto const named = screen.param<std::optional<std::int64_t>>("studyId");
        auto const model = screen.model<StabilityModel>("stability");
        auto const catalogue = screen.model<AnalysisCatalogModel>("catalogue");
        auto const list = screen.query<ListStabilityStudies>("studies", model);
        auto const analyses = screen.query<ListAnalyses>("analyses", catalogue);
        auto const rows = list.value().at(&ListStabilityStudiesResult::studies);
        auto const table = ui::element("studyTable");
        auto const chosen = screen.let("chosen", ui::coalesce({ui::call("first", {table.selection()}), named}));
        auto const view = screen.let("view", lab::rowOf(rows, chosen));
        auto const any = ui::engaged(view);
        auto const pulls =
            screen.query<ListStabilityPulls>("pulls", model, {{&ListStabilityPulls::studyId, chosen}}, {.when = any});
        auto const record = screen.mutation<RecordStabilityPull>("record", model, {.concurrency = ui::Mode::Serial});
        screen.action({.id = "newStudy",
                       .label = ui::t("lims.lab.stability.new", "New study"),
                       .emphasis = ButtonEmphasis::Primary,
                       .onClick = ui::navigate(std::string{kLabStabilityStudy})});

        auto const head = ui::row(
            {ui::text({.text = view.at(&StabilityStudyView::code), .role = std::string{"section"}})
                 .sizing(ui::stretch())
                 .testId("chosenCode"),
             ui::button({.label = ui::t("lims.lab.stability.sign", "Sign…"),
                         .onClick = ui::navigate(std::string{kLabESignature},
                                                 {.params = ui::obj({{"record", view.at(&StabilityStudyView::code)}}),
                                                  .as = ui::OpenAs::Dialog})})
                 .testId("sign")},
            {.gap = 1, .align = morph::ui::Align::Center});
        auto const study =
            ui::column({ui::panel({ui::column({head, details(view)}, {.gap = 2})}, {.padding = 2}),
                        ui::panel({pullTable(pulls.value().at(&ListStabilityPullsResult::pulls), record)},
                                  {.title = ui::t("lims.lab.stability.pulls", "Pulls"), .padding = 2}),
                        ui::panel({testList(view.at(&StabilityStudyView::tests),
                                            analyses.value().at(&ListAnalysesResult::analyses))},
                                  {.title = ui::t("lims.lab.stability.tests", "Tests"), .padding = 2})},
                       {.gap = 2})
                .visible(any)
                .testId("study");
        return ui::column(
            {lab::failureBanner({list.error(), pulls.error(), analyses.error(), lab::failureOf(record)}),
             lab::listAndDetail(
                 screen,
                 ui::panel({studyTable(rows, table)},
                           {.title = ui::t("lims.lab.stability.title", "Stability studies"), .padding = 2}),
                 study)},
            {.gap = 2});
    });
}

}  // namespace lims::screens
