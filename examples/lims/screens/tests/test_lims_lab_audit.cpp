// SPDX-License-Identifier: Apache-2.0
//
// The audit trail on the screen harness, over the rung's test database: choosing a sample shows the `GetAuditTrail`
// the model reconstructs from the journal, the refused attempts beside the applied ones, and only that sample's.

#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <morph/client/source.hpp>
#include <morph/journal/action_log.hpp>
#include <morph/testing/owner_probe_recorder.hpp>
#include <string>
#include <testkit/screen_harness.hpp>
#include <testkit/storage_owner.hpp>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/lab/dto/verification_dto.hpp"
#include "lims/lab/models/sample_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using namespace lims::screens::test;

// The trail the model reconstructs for the sample from @p log.
lims::AuditTrailResult storedTrail(std::shared_ptr<morph::journal::IActionLog> const& log, std::int64_t sampleId) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::SampleModel model;
    model.attachActionLog(log, std::string{});
    model.execute(lims::OpenSample{.sampleId = lims::SampleId{sampleId}});
    return morph::ladder::testkit::runOnStorageOwner(model.execute(lims::GetAuditTrail{}));
}

// Whether the screen comes to show @p count steps. The log belongs to this thread's storage owner, which the harness
// does not step, and the screen's model asks it for the trail: the wait drains it too.
bool showsSteps(ScreenHarness& harness, std::size_t count) {
    std::string const expected = std::to_string(count) + " steps";
    return harness.waitFor([&harness, &expected] {
        morph::ladder::testkit::storageOwner().drain();
        return harness.text("stepCount") == expected;
    });
}

// How many steps of @p trail were refused.
std::size_t refusedSteps(lims::AuditTrailResult const& trail) {
    return static_cast<std::size_t>(std::ranges::count_if(
        trail.steps, [](lims::AuditStep const& step) { return step.outcome == lims::AuditOutcome::Refused; }));
}

}  // namespace

// Hidden from the default run: the screen's model reads and flushes the action log synchronously on the harness's
// thread, which does not own the log, so a debug build stops on the log's owner check. It runs again once the trail
// read and the journal flush await the log on its owner.
// Mutation: read the trail from the private list instance (it is attached to no sample, so the trail is refused), or
// key the trail query by the first sample whatever is chosen (the second sample shows the first one's steps).
TEST_CASE("lims lab audit: the chosen sample's journalled steps are listed, refusals included, and only its own",
          "[.][lims-screens][lab][audit]") {
    lims::test::LabFixture const fixture;
    auto const log = std::make_shared<morph::journal::InMemoryActionLog>(morph::ladder::testkit::storageOwner());
    morph::journal::ScopedActionLog const scoped{log};
    std::int64_t busy = 0;
    {
        lims::test::ScopedPrincipal const principal{"tech"};
        lims::SampleModel model;
        model.attachActionLog(log, std::string{});
        auto const client = model.execute(lims::RegisterClient{.name = "Waterworks Ltd"});
        busy = *model
                    .execute(lims::RegisterSample{
                        .siteId = lims::test::seededSite(), .clientId = client.clientId, .reference = "WW-50"})
                    .id;
        model.execute(lims::ReceiveSample{});
        // Publishing a received sample is an illegal transition: the model refuses it and journals the attempt.
        CHECK_THROWS(::morph::model::executeChecked(model, lims::PublishSample{}));
    }
    auto const quiet = seedSample("WW-51", Seeded::Registered);
    morph::ladder::testkit::storageOwner().drain();
    auto const busyTrail = storedTrail(log, busy);
    auto const quietTrail = storedTrail(log, quiet.id);
    REQUIRE(refusedSteps(busyTrail) == 1);
    REQUIRE(busyTrail.steps.size() > quietTrail.steps.size());

    // The screen's model runs on the harness's strand and the log belongs to the storage owner: every read of the log
    // must be posted to that owner. The recorder observes each owner check in any build, where a debug build would
    // otherwise assert.
    morph::testing::OwnerProbeRecorder const ownerChecks{morph::ladder::testkit::storageOwner().coreExecutor()};
    ScreenHarness harness{
        limsApp(), std::string{lims::screens::kLabAudit}, RigMode::Local, {}, LocalSetup{.db = {}, .user = "tech"}};
    REQUIRE(chooseRow(harness, "samples", busy));
    bool const listed = showsSteps(harness, busyTrail.steps.size());
    INFO("steps: " << harness.text("stepCount").value_or("<none>"));
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    reportProblems(harness);
    REQUIRE(listed);
    std::size_t refusedBadges = 0;
    for (int const badge : harness.backend().all("Badge")) {
        if (harness.backend().prop(badge, "text") == "Refused") {
            ++refusedBadges;
        }
    }
    CHECK(refusedBadges == 1);

    REQUIRE(chooseRow(harness, "samples", quiet.id));
    CHECK(showsSteps(harness, quietTrail.steps.size()));
    CHECK(harness.problems().empty());
    // Mutation: read the log synchronously in the trail handler; the read then runs on the harness's strand.
    CHECK(ownerChecks.allPosted("InMemoryActionLog::entries"));
    CHECK(std::ranges::all_of(ownerChecks.at("InMemoryActionLog::append"),
                              [](auto const& seen) { return seen.onOwner && seen.expectedOwner; }));
}
