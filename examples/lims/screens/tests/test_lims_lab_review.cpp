// SPDX-License-Identifier: Apache-2.0
//
// Review and approval on the screen harness, over the rung's test database: the queue lists the samples awaiting
// verification through `ListSamples`; verifying, publishing and returning for rework are the sample's own
// `VerifyResult`, `PublishSample` and `ReturnForRework`, and the model alone decides who may verify.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <morph/client/source.hpp>
#include <string>
#include <testkit/screen_harness.hpp>
#include <utility>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/dto/verification_dto.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims/org/core/types.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using namespace lims::screens::test;

// The verifications the model holds for the sample.
std::size_t storedVerifications(std::int64_t sampleId) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::SampleModel model;
    model.execute(lims::OpenSample{.sampleId = lims::SampleId{sampleId}});
    return model.execute(lims::ListVerifications{}).verifications.size();
}

ScreenHarness review(std::string user) {
    return ScreenHarness{limsApp(),
                         std::string{lims::screens::kLabReview},
                         RigMode::Local,
                         {},
                         LocalSetup{.db = {}, .user = std::move(user)}};
}

}  // namespace

// Mutation: enable Publish before every result is verified (the model refuses it), or verify the first result of
// another sample.
TEST_CASE("lims lab review: a verifier verifies the result and publishes the sample", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("anna", lims::LimsRole::Verifier));
    auto const sample = seedSample("WW-40", Seeded::ToBeVerified, defineNitrate());
    ScreenHarness harness = review("anna");
    REQUIRE(chooseRow(harness, "queue", sample.id));
    REQUIRE(harness.waitForText("verifiedCount", "0 of 1 results verified"));
    CHECK(prop(harness, "Button", "publish", "enabled") == "false");
    REQUIRE(clickWhenEnabled(harness, "verify"));
    bool const verified = harness.waitFor([&sample] { return storedVerifications(sample.id) == 1; });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    REQUIRE(verified);
    CHECK(harness.waitForText("verifiedCount", "1 of 1 results verified"));
    REQUIRE(clickWhenEnabled(harness, "publish"));
    bool const published =
        harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::Published; });
    reportProblems(harness);
    CHECK(published);
    CHECK(harness.problems().empty());
}

// Mutation: hide the failure banner (the capturer is told nothing), or verify on the screen without the model's check.
TEST_CASE("lims lab review: the analyst who captured a result cannot verify it", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("tech", lims::LimsRole::Verifier));
    auto const sample = seedSample("WW-41", Seeded::ToBeVerified, defineNitrate());
    ScreenHarness harness = review("tech");
    REQUIRE(chooseRow(harness, "queue", sample.id));
    REQUIRE(clickWhenEnabled(harness, "verify"));
    bool const refused = harness.waitFor(
        [&harness] { return prop(harness, "Banner", "failure", "text").contains("cannot also verify"); });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(refused);
    CHECK(storedVerifications(sample.id) == 0);
    CHECK(prop(harness, "Button", "publish", "enabled") == "false");
    CHECK(storedSample(sample.id).state == lims::SampleState::ToBeVerified);
}

// Mutation: send the rework without its reason (the model refuses it, and the sample stays awaiting verification).
TEST_CASE("lims lab review: a sample returned for rework goes back to the bench", "[lims-screens][lab]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("anna", lims::LimsRole::Verifier));
    auto const sample = seedSample("WW-42", Seeded::ToBeVerified, defineNitrate());
    ScreenHarness harness = review("anna");
    REQUIRE(chooseRow(harness, "queue", sample.id));
    REQUIRE(clickWhenEnabled(harness, "returnForRework"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "reworkDialog", "open") == "true"; }));
    harness.edit("reworkReason", "Recheck the dilution");
    REQUIRE(clickWhenEnabled(harness, "action_confirm"));
    bool const returned =
        harness.waitFor([&sample] { return storedSample(sample.id).state == lims::SampleState::InProgress; });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(returned);
}
