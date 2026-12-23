// SPDX-License-Identifier: Apache-2.0
//
// The lab's sample list on the screen harness, over the rung's test database: the table lists the samples through
// `ListSamples`, and receiving the chosen one is the sample's own `ReceiveSample`.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <morph/client/source.hpp>
#include <string>
#include <testkit/screen_harness.hpp>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using namespace lims::screens::test;

}  // namespace

// Mutation: run `StartWork` from the Receive button (the stored sample goes nowhere, StartWork being refused on a
// registered sample), or list the samples from the stub's records (the seeded sample is never listed).
TEST_CASE("lims lab samples: the chosen registered sample is received", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const sample = seedSample("WW-10", Seeded::Registered);
    ScreenHarness harness{
        limsApp(), std::string{lims::screens::kLabSamples}, RigMode::Local, {}, LocalSetup{.db = {}, .user = "tech"}};
    REQUIRE(chooseRow(harness, "samples", sample.id));
    REQUIRE(harness.waitForText("chosen", "WW-10"));
    REQUIRE(clickWhenEnabled(harness, "receive"));
    bool const received =
        harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::Received; });
    reportProblems(harness);
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(received);
    // The reply refreshes the chosen sample, so receiving it again is not offered.
    CHECK(harness.waitFor([&harness] { return prop(harness, "Button", "receive", "enabled") == "false"; }));
    CHECK(harness.problems().empty());
}

// Mutation: drop the failure banner (nothing tells the technician the receipt was refused).
TEST_CASE("lims lab samples: a sample received elsewhere meanwhile is refused, and the refusal is shown",
          "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const sample = seedSample("WW-11", Seeded::Registered);
    ScreenHarness harness{
        limsApp(), std::string{lims::screens::kLabSamples}, RigMode::Local, {}, LocalSetup{.db = {}, .user = "tech"}};
    REQUIRE(chooseRow(harness, "samples", sample.id));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Button", "receive", "enabled") != "false"; }));
    {
        lims::test::ScopedPrincipal const principal{"alice"};
        lims::SampleModel other;
        other.execute(lims::OpenSample{.sampleId = lims::SampleId{sample.id}});
        other.execute(lims::ReceiveSample{});
    }
    harness.click("receive");
    bool const refused = harness.waitFor([&harness] { return !prop(harness, "Banner", "failure", "text").empty(); });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(refused);
    CHECK(storedSample(sample.id).state == lims::SampleState::Received);
}
