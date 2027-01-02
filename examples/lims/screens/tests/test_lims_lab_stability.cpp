// SPDX-License-Identifier: Apache-2.0
//
// The stability screens on the screen harness, over the rung's test database: the steps end in one
// `CreateStabilityStudy`, and a pull is recorded from the list of studies.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/ui/value.hpp>
#include <morph/util/datetime.hpp>
#include <morph/util/rational.hpp>
#include <string>
#include <testkit/screen_harness.hpp>
#include <utility>
#include <vector>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/stability_dto.hpp"
#include "lims/lab/models/stability_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::examples::testing::ScreenHarness;
using morph::time::Timestamp;
using namespace lims::screens::test;

std::vector<lims::StabilityStudyView> storedStudies() {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::StabilityModel model;
    return model.execute(lims::ListStabilityStudies{}).studies;
}

// The analysis of the version `defineNitrate` answers.
std::int64_t nitrate() {
    static_cast<void>(defineNitrate());
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::AnalysisCatalogModel catalog;
    return *catalog.execute(lims::ListAnalyses{}).analyses.front().analysisId;
}

lims::Count containers(std::int64_t count) {
    return lims::Count{morph::math::Rational{count, morph::math::DecimalPlaces{0}}};
}

lims::StabilityStudyView study(std::int64_t analysis) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::StabilityModel model;
    return model.execute(lims::CreateStabilityStudy{
        .siteId = lims::test::seededSite(),
        .product = "Paracetamol 500 mg",
        .lot = "L-26-0381",
        .startsOn = Timestamp{lims::test::at(2027, 1, 31, 0)},
        .containersSetAside = containers(10),
        .containersPerPull = containers(2),
        .conditions = {{.condition = lims::StorageCondition::LongTerm, .months = {0, 3}}},
        .tests = {{.analysisId = lims::AnalysisId{analysis}, .timing = lims::StabilityTestTiming::EveryPull}}});
}

ScreenHarness wizard(std::string width = "expanded") {
    return labScreen(lims::screens::kLabStabilityStudy, "tech", {}, std::move(width));
}

// Fills the first step and continues to the second.
void fillProduct(ScreenHarness& harness) {
    REQUIRE(chooseId(harness, "site", *lims::test::seededSite()));
    harness.edit("product", "Paracetamol 500 mg");
    harness.edit("lot", "L-26-0381");
    CHECK(prop(harness, "Button", "continue", "enabled") == "false");
    enterDate(harness, "start", Timestamp{lims::test::at(2027, 1, 31, 0)});
    REQUIRE(clickWhenEnabled(harness, "continue"));
    REQUIRE(harness.waitFor([&harness] { return harness.find("TextInput", "setAside").has_value(); }));
}

}  // namespace

// Mutations: send the conditions with no month (the model refuses the plan); send every test at every pull; open the
// list without the study just created.
TEST_CASE("lims lab stability: the steps create one study with its pulls and tests",
          "[lims-screens][lab][stability]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(nitrate());
    ScreenHarness harness = wizard();
    fillProduct(harness);
    harness.edit("setAside", "40");
    harness.edit("perPull", "2");
    // The guideline's 15 pulls: 8 long term, 4 intermediate, 3 accelerated.
    CHECK(harness.waitForText("needed", "15 pulls of 2 take 30 containers, 40 are set aside."));
    // The last long-term pull is taken off, so 14 stay.
    harness.toggle("month-36");
    CHECK(harness.waitForText("needed", "14 pulls of 2 take 28 containers, 40 are set aside."));
    harness.click("continue");
    REQUIRE(harness.waitFor([&harness] { return harness.find("Checkbox", "include").has_value(); }));
    CHECK(prop(harness, "Button", "continue", "enabled") == "false");
    harness.toggle("include");
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Checkbox", "ends", "enabled") != "false"; }));
    harness.toggle("ends");
    CHECK(harness.waitForText("runs", "1 tests, 2 test runs over 14 pulls"));
    REQUIRE(clickWhenEnabled(harness, "continue"));
    REQUIRE(harness.waitFor([&harness] { return harness.find("KeyValue", "review").has_value(); }));
    CHECK(storedStudies().empty());
    harness.click("continue");
    bool const opened = harness.waitForText("chosenCode", "STB-0001");
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(opened);
    auto const studies = storedStudies();
    REQUIRE(studies.size() == 1);
    CHECK(studies.front().pulls == 14);
    CHECK(studies.front().containersPerPull == 2);
    REQUIRE(studies.front().tests.size() == 1);
    CHECK(studies.front().tests.front().timing == lims::StabilityTestTiming::FirstAndLast);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutation: let the second step continue whatever the containers.
TEST_CASE("lims lab stability: more containers than were set aside keep the wizard on its step",
          "[lims-screens][lab][stability]") {
    lims::test::LabFixture const fixture;
    for (std::string const width : {"compact", "expanded"}) {
        INFO(width);
        ScreenHarness harness = wizard(width);
        fillProduct(harness);
        harness.edit("setAside", "29");
        harness.edit("perPull", "2");
        CHECK(harness.waitForText("needed", "15 pulls of 2 take 30 containers, 29 are set aside."));
        harness.click("continue");
        CHECK(harness.backend().focused() == harness.find("TextInput", "perPull"));
        CHECK(harness.find("TextInput", "setAside").has_value());
        harness.edit("setAside", "30");
        harness.click("continue");
        CHECK(harness.waitFor([&harness] { return !harness.find("TextInput", "setAside").has_value(); }));
        reportProblems(harness);
        CHECK(harness.problems().empty());
    }
}

// Mutations: record the first pull whichever row was clicked; leave the count of pulls taken to the next visit.
TEST_CASE("lims lab stability: a pull is recorded and the study follows", "[lims-screens][lab][stability]") {
    lims::test::LabFixture const fixture;
    auto const made = study(nitrate());
    ScreenHarness harness = labScreen(lims::screens::kLabStability);
    REQUIRE(chooseRow(harness, "studies", *made.id));
    REQUIRE(harness.waitForText("chosenCode", made.code));
    REQUIRE(harness.waitFor([&harness] { return harness.findAll("Button", "recordPull").size() == 2; }));
    harness.clickNth("recordPull", 1);
    bool const recorded = harness.waitFor([] { return storedStudies().front().pullsTaken == 1; });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    REQUIRE(recorded);
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::StabilityModel model;
    auto const pulls = model.execute(lims::ListStabilityPulls{.studyId = made.id}).pulls;
    CHECK_FALSE(pulls.at(0).takenAt.hasValue());
    CHECK(pulls.at(1).takenBy == "tech");
    reportProblems(harness);
    CHECK(harness.problems().empty());
}
