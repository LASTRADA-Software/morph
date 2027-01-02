// SPDX-License-Identifier: Apache-2.0
//
// The lab overview on the screen harness, over the rung's test database: its figures, its chart and its instruments
// are what the models answer, and they move when a sample does.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>
#include <testkit/screen_harness.hpp>

#include "clock.hpp"
#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/instrument_dto.hpp"
#include "lims/lab/models/instrument_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::examples::testing::ScreenHarness;
using morph::time::Timestamp;
using namespace lims::screens::test;

void instrument(std::string const& code, int dueInDays) {
    lims::test::ScopedPrincipal const principal{"lab-supervisor"};
    lims::InstrumentModel model;
    static_cast<void>(model.execute(
        lims::RegisterInstrument{.siteId = lims::test::seededSite(),
                                 .code = code,
                                 .name = "Liquid chromatograph",
                                 .location = "QC lab 2",
                                 .serialNumber = "",
                                 .calibrationDueAt = Timestamp{*morph::ladder::now() + std::chrono::days{dueInDays}},
                                 .calibrationIntervalDays = 365}));
}

}  // namespace

// Mutations: show one count under another's caption; list every instrument as needing attention.
TEST_CASE("lims lab overview: what waits at each step and what needs attention", "[lims-screens][lab][overview]") {
    lims::test::LabFixture const fixture;
    auto const nitrate = defineNitrate();
    static_cast<void>(seedSample("WW-1", Seeded::Registered));
    static_cast<void>(seedSample("WW-2", Seeded::Registered));
    static_cast<void>(seedSample("WW-3", Seeded::Received));
    auto const captured = seedSample("WW-4", Seeded::Captured, nitrate);
    static_cast<void>(seedSample("WW-5", Seeded::ToBeVerified, nitrate));
    instrument("HPLC-01", 90);
    instrument("HPLC-02", -1);
    ScreenHarness harness = labScreen(lims::screens::kLabConsole);
    CHECK(harness.waitForText("count-registered", "2"));
    CHECK(harness.text("count-received") == "1");
    CHECK(harness.text("count-inProgress") == "1");
    CHECK(harness.text("count-toBeVerified") == "1");
    CHECK(harness.text("count-outOfSpec") == "0");
    CHECK(harness.waitForText("inService", "2 of 2 in service"));
    REQUIRE(harness.waitFor([&harness] { return harness.find("Button", "openInstrument").has_value(); }));
    CHECK(harness.findAll("Button", "openInstrument").size() == 1);
    CHECK(prop(harness, "Button", "openInstrument", "label") == "HPLC-02");
    // The chart draws the two results of the one analysis.
    CHECK(harness.waitFor([&harness] {
        return prop(harness, "Chart", "chart", "summary")
            .contains("The latest 2 results of Nitrate, 0 of them out of specification");
    }));
    REQUIRE(chooseRow(harness, "worklist", captured.id));
    CHECK(harness.waitFor([&harness] { return prop(harness, "Panel", "samplePane", "title") == "WW-4"; }));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutations: draw the mean in place of a limit; take the spread once; leave the second result out of the mean.
TEST_CASE("lims lab overview: the chart draws the results' mean and two standard deviations either side",
          "[lims-screens][lab][overview]") {
    lims::test::LabFixture const fixture;
    auto const nitrate = defineNitrate();
    static_cast<void>(seedSample("WW-1", Seeded::Captured, nitrate));
    auto const second = seedSample("WW-2", Seeded::InProgress);
    {
        // 12.5 and 13.5: a mean of 13, and a standard deviation of the square root of a half.
        lims::test::ScopedPrincipal const principal{"tech"};
        lims::SampleModel model;
        model.execute(lims::OpenSample{.sampleId = lims::SampleId{second.id}});
        model.execute(lims::CaptureConcentration{
            .analysisVersionId = lims::AnalysisVersionId{nitrate},
            .value = lims::Concentration{morph::math::Rational{morph::math::Numerator{27}, morph::math::Denominator{2},
                                                               morph::math::DecimalPlaces{3}}},
        });
    }
    ScreenHarness harness = labScreen(lims::screens::kLabConsole);
    bool const drawn = harness.waitFor([&harness] {
        auto const lines = prop(harness, "Chart", "chart", "lines");
        return lines.contains("+2 SD@14.414") && lines.contains("Mean@13;") && lines.contains("−2 SD@11.585");
    });
    INFO("lines: " << prop(harness, "Chart", "chart", "lines"));
    CHECK(drawn);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutation: leave `SampleView` out of what `LabOverviewView` is derived from (the count stays at one).
TEST_CASE("lims lab overview: the figures follow a sample that moves on", "[lims-screens][lab][overview]") {
    lims::test::LabFixture const fixture;
    auto const sample = seedSample("WW-4", Seeded::Captured, defineNitrate());
    ScreenHarness harness = labScreen(lims::screens::kLabConsole);
    REQUIRE(harness.waitForText("count-inProgress", "1"));
    // The sample is submitted on the result entry screen the tile opens, in the same client.
    harness.click("open-inProgress");
    REQUIRE(harness.waitFor([&harness] { return harness.find("Table", "queue").has_value(); }));
    REQUIRE(chooseRow(harness, "queue", sample.id));
    REQUIRE(clickWhenEnabled(harness, "submit"));
    REQUIRE(harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::ToBeVerified; }));
    harness.click("nav_lims.lab.console");
    CHECK(harness.waitForText("count-inProgress", "0"));
    CHECK(harness.waitForText("count-toBeVerified", "1"));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}
