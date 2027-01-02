// SPDX-License-Identifier: Apache-2.0
//
// Setting up a stability study in four steps: the product and lot, the storage conditions with the months pulled at
// each, the tests, and a review. Everything entered stays in the screen's state until the last step sends one
// `CreateStabilityStudy`, so a study is stored whole or not at all. The containers a study takes are its pulls times
// the containers per pull; the screen keeps the wizard on the second step while more are needed than were set aside,
// and the model checks the same rule when the study is created.

#include <cstdint>
#include <string>
#include <vector>

#include "kit/kit.hpp"
#include "lab_parts.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/stability_dto.hpp"
#include "lims/lab/models/analysis_catalog_model.hpp"
#include "lims/lab/models/stability_model.hpp"
#include "lims/org/dto/company_dto.hpp"
#include "lims/org/models/org_model.hpp"
#include "stability_parts.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;
using morph::ui::Align;
using Text = ui::Handle<std::string>;
using Flag = ui::Handle<bool>;
using Count = ui::Handle<std::int64_t>;

ui::AnyHandle months(std::vector<std::int64_t> const& chosen) { return ui::AnyHandle{chosen}; }

ui::AnyHandle plan(char const* condition, std::vector<std::int64_t> const& chosen) {
    return ui::obj({{"condition", condition}, {"months", months(chosen)}});
}

// The pulls the guideline ICH Q1A(R2) names for a product stored at room temperature: the set the study opens with.
ui::AnyHandle guidelinePlan() {
    return ui::list({plan("LongTerm", {0, 3, 6, 9, 12, 18, 24, 36}), plan("Intermediate", {3, 6, 9, 12}),
                     plan("Accelerated", {1, 3, 6}), plan("Refrigerated", {})});
}

// What the steps fill in, and what follows from it.
struct Study {
    ui::Element perPullField;
    Flag compact;
    Count step;
    ui::AnyHandle site;
    Text product;
    Text lot;
    ui::AnyHandle start;
    ui::AnyHandle plans;
    Text setAside;
    Text perPull;
    // The analyses the study runs, and those of them that run at the first and the last pull only.
    ui::AnyHandle tests;
    ui::AnyHandle ends;
    // Typed text as a whole number, `null` while it does not spell one.
    ui::AnyHandle setAsideCount;
    ui::AnyHandle perPullCount;
    Count pulls;
    ui::AnyHandle needed;
    Flag enough;
    ui::AnyHandle runs;
    ui::AnyHandle lastPull;
    ui::AnyHandle siteRows;
    ui::AnyHandle analysisRows;
};

ui::AnyHandle none() { return ui::AnyHandle{std::vector<std::int64_t>{}}; }

// The plan as the action takes it: the conditions with at least one pull.
ui::AnyHandle usedPlans(Study const& study) {
    return ui::filter(study.plans, "plan",
                      [](ui::AnyHandle const& item) -> ui::AnyHandle { return ui::count(item.at("months")) > 0; });
}

// The chosen analyses as the action takes them, each with when it runs.
ui::AnyHandle testPlans(Study const& study) {
    return ui::map(study.tests, "test", [&study](ui::AnyHandle const& analysis) {
        return ui::obj(
            {{"analysisId", analysis},
             {"timing", ui::cond(ui::includes(study.ends, analysis), Text{"FirstAndLast"}, Text{"EveryPull"})}});
    });
}

Study declare(ui::Scope& screen) {
    auto const org = screen.model<OrgModel>("org");
    auto const catalogue = screen.model<AnalysisCatalogModel>("catalogue");
    auto const sites = screen.query<ListSites>("sites", org);
    auto const analyses = screen.query<ListAnalyses>("analyses", catalogue);
    auto const plans = screen.state<ui::Any>("plans", guidelinePlan());
    auto const setAside = screen.state("setAside", std::string{});
    auto const perPull = screen.state("perPull", std::string{});
    auto const tests = screen.state<ui::Any>("tests", none());
    auto const ends = screen.state<ui::Any>("ends", none());
    auto const start = screen.state<ui::Any>("start");
    auto const setAsideCount = screen.let("setAsideCount", ui::parseDecimal(setAside, 0));
    auto const perPullCount = screen.let("perPullCount", ui::parseDecimal(perPull, 0));
    auto const pulls = screen.let("pulls", Count{ui::sum(ui::map(plans, "plan", [](ui::AnyHandle const& item) {
                                      return ui::count(item.at("months"));
                                  }))});
    auto const needed = screen.let("needed", ui::AnyHandle{pulls * perPullCount});
    auto const given = Flag{ui::engaged(setAsideCount)} && Flag{ui::engaged(perPullCount)};
    auto const enough = screen.let("enough", given && perPullCount > 0 && needed <= setAsideCount && pulls > 0);
    // A test at every pull runs once per pull; one at the first and the last runs twice, or once when they are one.
    auto const runs =
        screen.let("runs", ui::sum(ui::map(tests, "test", [&](ui::AnyHandle const& analysis) -> ui::AnyHandle {
                       return ui::cond(ui::includes(ends, analysis) && pulls > 2, ui::AnyHandle{std::int64_t{2}},
                                       ui::AnyHandle{pulls});
                   })));
    std::vector<std::int64_t> const every{kStabilityMonths.begin(), kStabilityMonths.end()};
    auto const pulled = ui::filter(months(every), "month", [&plans](ui::AnyHandle const& month) -> ui::AnyHandle {
        return ui::call("any", {ui::map(plans, "plan", [&month](ui::AnyHandle const& item) {
                            return ui::includes(item.at("months"), month);
                        })});
    });
    auto const lastPull =
        screen.let("lastPull", kit::day(ui::dateAdd(start, ui::call("max", {pulled}), ui::DateUnit::Months)));
    return {.perPullField = ui::element("perPullInput"),
            .compact = screen.let("compact", ui::eq(kit::width(screen), "compact")),
            .step = screen.state("step", std::int64_t{0}),
            .site = screen.state<ui::Any>("site"),
            .product = screen.state("product", std::string{}),
            .lot = screen.state("lot", std::string{}),
            .start = start,
            .plans = plans,
            .setAside = setAside,
            .perPull = perPull,
            .tests = tests,
            .ends = ends,
            .setAsideCount = setAsideCount,
            .perPullCount = perPullCount,
            .pulls = pulls,
            .needed = needed,
            .enough = enough,
            .runs = runs,
            .lastPull = lastPull,
            .siteRows = sites.value().at(&ListSitesResult::sites),
            .analysisRows = analyses.value().at(&ListAnalysesResult::analyses)};
}

// ── Step 1: the product and its lot ──────────────────────────────────────────────────────────────────────────────

ui::Node productStep(Study const& study) {
    ui::Nodes const fields{
        lab::choiceField(study.siteRows, study.site, ui::t("lims.lab.stabilityStudy.site", "Site"), "site"),
        lab::dateField(study.start, ui::t("lims.lab.stabilityStudy.start", "Study start"), "start", "date"),
        lab::textField(study.product, ui::t("lims.lab.stabilityStudy.product", "Product"), "product"),
        lab::textField(study.lot, ui::t("lims.lab.stabilityStudy.lot", "Lot"), "lot")};
    return ui::panel({ui::byWidth(ui::cond(study.compact, Text{"compact"}, Text{"expanded"}),
                                  {ui::grid(fields, {.gap = 2, .columns = 1})},
                                  {ui::grid(fields, {.gap = 2, .columns = 2})})},
                     {.padding = 2})
        .testId("product-step");
}

// ── Step 2: the conditions and their months ──────────────────────────────────────────────────────────────────────

// The row's condition with @p month added to its pulls or taken off them, as the check box now says.
ui::Commands toggleMonth(Study const& study, std::int64_t month) {
    return ui::set(
        study.plans, ui::map(study.plans, "plan", [month](ui::AnyHandle const& item) -> ui::AnyHandle {
            auto const chosen = item.at("months");
            auto const without = ui::filter(
                chosen, "month", [month](ui::AnyHandle const& one) -> ui::AnyHandle { return ui::ne(one, month); });
            auto const toggled = ui::cond(Flag{ui::event()}, ui::concatLists({chosen, months({month})}), without);
            return ui::cond(ui::eq(item.at("condition"), ui::row("condition")),
                            ui::obj({{"condition", item.at("condition")}, {"months", toggled}}), item);
        }));
}

// The check box of one month, in the scope of its condition's row.
ui::Node monthBox(Study const& study, std::int64_t month, bool labelled) {
    auto const number = std::to_string(month);
    return ui::checkbox({.label = labelled ? ui::AnyHandle{number} : ui::AnyHandle{""},
                         .checked = ui::includes(ui::row("months"), ui::AnyHandle{month}),
                         .onToggle = toggleMonth(study, month)})
        .a11y(ui::format("{0}, {1}", {lab::climate(ui::row("condition")), ui::AnyHandle{number}}))
        .testId("month-" + number);
}

// On a wide window a condition is a row of the matrix, on a phone a card of its own.
ui::Node monthMatrix(Study const& study) {
    std::vector<ui::TableColumn> columns{{.name = "condition",
                                          .label = ui::t("lims.lab.stability.condition", "Condition"),
                                          .width = ui::stretch(),
                                          .cell = ui::text({.text = lab::conditionText(ui::row("condition"))})}};
    for (std::int64_t const month : kStabilityMonths) {
        columns.push_back({.name = "m" + std::to_string(month),
                           .label = std::to_string(month),
                           .width = ui::fixed(3),
                           .align = Align::Center,
                           .cell = monthBox(study, month, false)});
    }
    return ui::table(study.plans, {.key = ui::row("condition"), .columns = columns})
        .a11y("Storage conditions and months")
        .testId("matrix");
}

ui::Node monthCards(Study const& study) {
    return ui::forEach(
               study.plans, {.key = ui::row("condition"), .gap = 2},
               [&study](ui::DeclScope& /*row*/) {
                   std::vector<ui::Node> boxes;
                   boxes.reserve(kStabilityMonths.size());
                   for (std::int64_t const month : kStabilityMonths) {
                       boxes.push_back(monthBox(study, month, true));
                   }
                   return ui::Nodes{ui::panel({ui::grid(boxes, {.gap = 1, .columns = 3})},
                                              {.title = lab::conditionText(ui::row("condition")), .padding = 2})};
               })
        .testId("conditions");
}

// A count, or 0 while its field holds no number: a text's argument must always have a value, also while it is hidden.
ui::AnyHandle orZero(ui::AnyHandle const& count) { return ui::coalesce({count, ui::AnyHandle{std::int64_t{0}}}); }

ui::Node conditionsStep(Study const& study) {
    auto const message = ui::t("lims.lab.stabilityStudy.needed",
                               "{$pulls} pulls of {$perPull} take {$needed} containers, {$setAside} are set aside.",
                               {{"pulls", study.pulls},
                                {"perPull", orZero(study.perPullCount)},
                                {"needed", orZero(study.needed)},
                                {"setAside", orZero(study.setAsideCount)}});
    auto const counted = Flag{ui::engaged(study.setAsideCount)} && Flag{ui::engaged(study.perPullCount)};
    auto const fields = ui::panel(
        {ui::row(
             {lab::textField(study.setAside, ui::t("lims.lab.stabilityStudy.setAside", "Containers set aside"),
                             "setAside")
                  .sizing(ui::stretch()),
              lab::textField(study.perPull, ui::t("lims.lab.stabilityStudy.perPull", "Containers per pull"), "perPull")
                  .id(study.perPullField)
                  .sizing(ui::stretch())},
             {.gap = 2, .align = Align::Start}),
         ui::text({.text = message, .role = ui::cond(study.enough, Text{"muted"}, Text{"error"})})
             .visible(counted)
             .testId("needed")},
        {.padding = 2});
    auto const heading =
        ui::row({ui::text({.text = ui::t("lims.lab.stabilityStudy.months", "Months pulled at each condition"),
                           .role = "section"})
                     .sizing(ui::stretch()),
                 ui::button({.label = ui::t("lims.lab.stabilityStudy.guideline", "Use ICH Q1A(R2)"),
                             .emphasis = morph::ui::ButtonEmphasis::Ghost,
                             .onClick = ui::set(study.plans, guidelinePlan())})
                     .testId("guideline")},
                {.gap = 1, .align = Align::Center});
    return ui::column({fields, ui::byWidth(ui::cond(study.compact, Text{"compact"}, Text{"expanded"}),
                                           {ui::column({heading, monthCards(study)}, {.gap = 2})},
                                           {ui::panel({heading, monthMatrix(study)}, {.padding = 2})})},
                      {.gap = 2})
        .testId("conditions-step");
}

// ── Step 3: the tests ────────────────────────────────────────────────────────────────────────────────────────────

// @p list with the row's analysis added or taken out, as the check box now says.
ui::Commands toggleAnalysis(ui::AnyHandle const& list) {
    auto const analysisId = ui::row("analysisId");
    return ui::set(list, ui::cond(Flag{ui::event()}, ui::concatLists({list, ui::list({analysisId})}),
                                  ui::filter(list, "one", [&analysisId](ui::AnyHandle const& one) -> ui::AnyHandle {
                                      return ui::ne(one, analysisId);
                                  })));
}

ui::Node testsStep(Study const& study) {
    auto const analysisId = ui::row("analysisId");
    auto const table =
        ui::table(
            study.analysisRows,
            {.key = analysisId,
             .columns = {{.name = "name",
                          .label = ui::t("lims.lab.stabilityStudy.test", "Test"),
                          .width = ui::stretch(),
                          .cell = ui::checkbox({.label = ui::row("name"),
                                                .checked = ui::includes(study.tests, analysisId),
                                                .onToggle = toggleAnalysis(study.tests)})
                                      .testId("include")},
                         {.name = "ends",
                          .label = ui::t("lims.lab.stabilityStudy.endsOnly", "First and last pull only"),
                          .width = ui::content(),
                          .cell = ui::checkbox({.label = "",
                                                .checked = ui::includes(study.ends, analysisId),
                                                .onToggle = toggleAnalysis(study.ends)})
                                      .enabled(ui::includes(study.tests, analysisId))
                                      .a11y(ui::t("lims.lab.stabilityStudy.endsOnlyOf",
                                                  "{$test}, first and last pull only", {{"test", ui::row("name")}}))
                                      .testId("ends")}},
             .empty = {ui::emptyState({.title = ui::t("lims.lab.stabilityStudy.noTests", "No analyses are defined"),
                                       .text = ui::t("lims.lab.stabilityStudy.noTestsText",
                                                     "A study runs analyses of the catalogue, which is empty.")})}})
            .a11y("Tests")
            .testId("tests");
    return ui::column(
               {ui::panel({table}, {.padding = 2}),
                lab::muted(ui::t("lims.lab.stabilityStudy.runs",
                                 "{$tests} tests, {$runs} test runs over {$pulls} pulls",
                                 {{"tests", ui::count(study.tests)}, {"runs", study.runs}, {"pulls", study.pulls}}))
                    .testId("runs")},
               {.gap = 2})
        .testId("tests-step");
}

// ── Step 4: the review ───────────────────────────────────────────────────────────────────────────────────────────

ui::Node reviewStep(Study const& study) {
    auto const pair = [](ui::AnyHandle const& label, ui::AnyHandle const& value) {
        return ui::obj({{"label", label}, {"value", value}});
    };
    return ui::panel(
               {ui::keyValue(
                    {.items = ui::list(
                         {pair(ui::t("lims.lab.stabilityStudy.site", "Site"),
                               lab::rowOf(study.siteRows, study.site).at("name")),
                          pair(ui::t("lims.lab.stabilityStudy.product", "Product"), study.product),
                          pair(ui::t("lims.lab.stabilityStudy.lot", "Lot"), study.lot),
                          pair(ui::t("lims.lab.stabilityStudy.start", "Study start"), kit::day(study.start)),
                          pair(ui::t("lims.lab.stabilityStudy.lastPull", "Last pull"), study.lastPull),
                          pair(ui::t("lims.lab.stabilityStudy.pulls", "Pulls"), ui::format("{0}", {study.pulls})),
                          pair(ui::t("lims.lab.stabilityStudy.containers", "Containers"),
                               ui::format("{0} / {1}", {study.needed, study.setAsideCount})),
                          pair(ui::t("lims.lab.stabilityStudy.tests", "Tests"),
                               ui::format("{0}", {ui::count(study.tests)}))}),
                     .captionWidth = 17})
                    .testId("review"),
                lab::muted(ui::t("lims.lab.stabilityStudy.reviewText",
                                 "Creating the study schedules its pulls. It is signed from the list of studies."))},
               {.padding = 2})
        .testId("review-step");
}

}  // namespace

ui::Screen labStabilityStudyScreen() {
    return ui::screen(std::string{kLabStabilityStudy}, [](ui::Scope& screen) {
        kit::pageHead(screen, "lab", ui::t("lims.lab.stabilityStudy.title", "New stability study"));
        auto const model = screen.model<StabilityModel>("stability");
        Study const study = declare(screen);
        auto const created = screen.state("created", false);
        // The mutation's own result, which its success commands read.
        auto const createdId = ui::MutationHandle<CreateStabilityStudy>{"create"}.result().at(&StabilityStudyView::id);
        auto const create = screen.mutation<CreateStabilityStudy>(
            "create", model,
            {.body = {{&CreateStabilityStudy::siteId, study.site},
                      {&CreateStabilityStudy::product, study.product},
                      {&CreateStabilityStudy::lot, study.lot},
                      {&CreateStabilityStudy::startsOn, study.start},
                      {&CreateStabilityStudy::containersSetAside, study.setAsideCount},
                      {&CreateStabilityStudy::containersPerPull, study.perPullCount},
                      {&CreateStabilityStudy::conditions, usedPlans(study)},
                      {&CreateStabilityStudy::tests, testPlans(study)}},
             .onSuccess = {ui::set(created, true),
                           ui::navigate(std::string{kLabStability}, {.params = ui::obj({{"studyId", createdId}})})}});
        // What was typed is lost with the screen until the study is created.
        screen.dirty(!created && (!ui::isEmpty(study.product) || !ui::isEmpty(study.lot)));
        auto const hasProduct = Flag{ui::engaged(study.site)} && Flag{ui::engaged(study.start)} &&
                                !ui::isEmpty(study.product) && !ui::isEmpty(study.lot);
        auto const parts = ui::stepperParts(
            {.step = study.step,
             .steps = {{.label = "Product and lot", .children = productStep(study), .canContinue = hasProduct},
                       {.label = "Conditions",
                        .children = conditionsStep(study),
                        .canContinue = study.enough,
                        .blocking = study.perPullField},
                       {.label = "Tests", .children = testsStep(study), .canContinue = ui::count(study.tests) > 0},
                       {.label = "Review",
                        .children = reviewStep(study),
                        .canContinue = !create.pending() && !created}},
             .finishLabel = "Create study",
             .onFinish = ui::run(create),
             .labelled = !study.compact,
             .testIdPrefix = std::string{}});
        return ui::pinned({ui::column({lab::failureBanner({lab::failureOf(create)}), parts.body}, {.gap = 2})},
                          {.top = {parts.indicator}, .bottom = {parts.footer}})
            .sizing(ui::stretch(), ui::stretch());
    });
}

}  // namespace lims::screens
