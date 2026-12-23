// SPDX-License-Identifier: Apache-2.0
//
// Result entry on the screen harness, over the rung's test database: the queue lists the samples in progress through
// `ListSamples`, the capture form runs the chosen sample's `CaptureConcentration`, and submitting it is the sample's
// `SubmitForVerification`.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/client/source.hpp>
#include <string>
#include <testkit/screen_harness.hpp>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/result_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using namespace lims::screens::test;

// The results the model holds for the sample.
std::size_t storedResults(std::int64_t sampleId) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::SampleModel model;
    model.execute(lims::OpenSample{.sampleId = lims::SampleId{sampleId}});
    return model.execute(lims::ListResults{}).results.size();
}

// Mounts result entry as `tech` and chooses the sample in the queue, waiting for its capture form.
void openOn(ScreenHarness& harness, std::int64_t sampleId) {
    REQUIRE(chooseRow(harness, "queue", sampleId));
    // The form loads once the sample is attached; typing before that would be overwritten.
    REQUIRE(harness.waitFor([&harness] {
        return prop(harness, "Panel", "entry", "visible") != "false" &&
               harness.findIn("capture", "TextInput", "field_value").has_value();
    }));
    harness.settle();
}

// Types the analysis version into the capture form, whichever field the form draws for it.
void enterAnalysis(ScreenHarness& harness, std::int64_t analysisVersionId) {
    if (harness.findIn("capture", "TextInput", "field_analysisVersionId")) {
        harness.editField("capture", "analysisVersionId", std::to_string(analysisVersionId));
    } else {
        harness.chooseField("capture", "analysisVersionId", std::to_string(analysisVersionId));
    }
}

}  // namespace

// Mutation: bind the form to the private list instance (it is attached to no sample, so the capture is refused and
// nothing is stored), or submit from the screen before any result exists.
TEST_CASE("lims lab result entry: a captured result is stored and the sample goes to verification",
          "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const nitrate = defineNitrate();
    auto const sample = seedSample("WW-30", Seeded::InProgress);
    ScreenHarness harness{limsApp(),
                          std::string{lims::screens::kLabResultEntry},
                          RigMode::Local,
                          {},
                          LocalSetup{.db = {}, .user = "tech"}};
    openOn(harness, sample.id);
    CHECK(prop(harness, "Button", "submit", "enabled") == "false");
    enterAnalysis(harness, nitrate);
    harness.editField("capture", "value", "1.25");
    bool const sent = harness.submitForm("capture");
    reportProblems(harness);
    REQUIRE(sent);
    bool const stored = harness.waitFor([&sample] { return storedResults(sample.id) == 1; });
    reportProblems(harness);
    CHECK(stored);
    CHECK(harness.waitForText("resultCount", "1 results"));
    REQUIRE(clickWhenEnabled(harness, "submit"));
    bool const submitted =
        harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::ToBeVerified; });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(submitted);
    CHECK(harness.problems().empty());
}

// Mutation: round the typed value to the analysis' places before it is sent (the finer reading would be stored).
TEST_CASE("lims lab result entry: a reading finer than its analysis declares is refused and nothing is stored",
          "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const nitrate = defineNitrate();
    auto const sample = seedSample("WW-31", Seeded::InProgress);
    ScreenHarness harness{limsApp(),
                          std::string{lims::screens::kLabResultEntry},
                          RigMode::Local,
                          {},
                          LocalSetup{.db = {}, .user = "tech"}};
    openOn(harness, sample.id);
    enterAnalysis(harness, nitrate);
    harness.editField("capture", "value", "1.2345");
    static_cast<void>(harness.submitForm("capture"));
    harness.settle();
    CHECK(storedResults(sample.id) == 0);
    CHECK(storedSample(sample.id).state == lims::SampleState::InProgress);
    CHECK(prop(harness, "Button", "submit", "enabled") == "false");
}
