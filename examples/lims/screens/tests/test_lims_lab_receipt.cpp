// SPDX-License-Identifier: Apache-2.0
//
// Sample receipt on the screen harness, over the rung's test database: a scanned reference finds its sample through
// `ListSamples`, and receiving or rejecting it is the sample's own `ReceiveSample` or `RejectSample`.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <morph/client/source.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <string>
#include <string_view>
#include <testkit/screen_harness.hpp>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using namespace lims::screens::test;

// Scans @p reference into the receipt's scan field, as a barcode reader types it and presses Enter.
void scan(ScreenHarness& harness, std::string_view reference) {
    auto const field = harness.find("TextInput", "scan");
    REQUIRE(field.has_value());
    harness.backend().submit(*field, std::string{reference});
}

ScreenHarness receipt() {
    return ScreenHarness{
        limsApp(), std::string{lims::screens::kLabReceipt}, RigMode::Local, {}, LocalSetup{.db = {}, .user = "tech"}};
}

}  // namespace

// Mutation: run `StartWork` from Receive (refused on a registered sample, so the stored state stays Registered), or
// look the scan up by id rather than by reference (nothing is found).
TEST_CASE("lims lab receipt: a scanned registered sample is received", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const sample = seedSample("WW-20", Seeded::Registered);
    static_cast<void>(seedSample("WW-21", Seeded::Registered));
    ScreenHarness harness = receipt();
    scan(harness, "WW-20");
    REQUIRE(harness.waitForText("sample", "WW-20"));
    reportProblems(harness);
    REQUIRE(clickWhenEnabled(harness, "receive"));
    bool const received =
        harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::Received; });
    reportProblems(harness);
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(received);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutation: send the rejection without its reason (the model refuses it, and the sample stays Registered).
TEST_CASE("lims lab receipt: a scanned sample is rejected with the chosen reason", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const sample = seedSample("WW-22", Seeded::Registered);
    ScreenHarness harness = receipt();
    scan(harness, "WW-22");
    REQUIRE(harness.waitForText("sample", "WW-22"));
    REQUIRE(clickWhenEnabled(harness, "reject"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "rejectDialog", "open") == "true"; }));
    harness.click("action_confirm");
    bool const rejected =
        harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::Rejected; });
    reportProblems(harness);
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(rejected);
}

// Mutation: show the unknown-reference banner whatever the lookup found, or offer Receive for a sample in any state.
TEST_CASE("lims lab receipt: an unknown reference is named, and a received sample is not offered again",
          "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    auto const received = seedSample("WW-23", Seeded::Received);
    ScreenHarness harness = receipt();
    scan(harness, "NOPE-1");
    bool const named =
        harness.waitFor([&harness] { return prop(harness, "Banner", "unknown", "text").contains("NOPE-1"); });
    INFO("unknown: " << prop(harness, "Banner", "unknown", "text"));
    CHECK(named);
    scan(harness, "WW-23");
    REQUIRE(harness.waitForText("sample", "WW-23"));
    CHECK(
        harness.waitFor([&harness] { return prop(harness, "Banner", "notWaiting", "text") == "WW-23 is Received."; }));
    CHECK(prop(harness, "Button", "receive", "enabled") == "false");
    CHECK(storedSample(received.id).state == lims::SampleState::Received);
}
