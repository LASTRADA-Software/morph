// SPDX-License-Identifier: Apache-2.0
//
// The instruments screen on the screen harness, over the rung's test database: what it shows is what
// `InstrumentModel` answers, each write is the model's own action, and a refusal is told in the catalogue's words.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <morph/ui/value.hpp>
#include <morph/util/datetime.hpp>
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

Timestamp inDays(int days, int hours = 0) {
    return Timestamp{*morph::ladder::now() + std::chrono::days{days} + std::chrono::hours{hours}};
}

// An instrument registered by its site's supervisor, its calibration due at @p dueAt.
std::int64_t instrument(std::string const& code, Timestamp dueAt) {
    lims::test::ScopedPrincipal const principal{"lab-supervisor"};
    lims::InstrumentModel model;
    return *model
                .execute(lims::RegisterInstrument{.siteId = lims::test::seededSite(),
                                                  .code = code,
                                                  .name = "Liquid chromatograph",
                                                  .location = "QC lab 2",
                                                  .serialNumber = "DEAB-902114",
                                                  .calibrationDueAt = dueAt,
                                                  .calibrationIntervalDays = 365})
                .id;
}

lims::InstrumentView stored(std::int64_t instrumentId) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::InstrumentModel model;
    for (auto const& one : model.execute(lims::ListInstruments{}).instruments) {
        if (*one.id == instrumentId) {
            return one;
        }
    }
    FAIL("no instrument " << instrumentId);
    return {};
}

std::size_t storedBookings(std::int64_t instrumentId) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::InstrumentModel model;
    return model.execute(lims::ListInstrumentBookings{.instrumentId = lims::InstrumentId{instrumentId}})
        .bookings.size();
}

ScreenHarness shown(std::int64_t instrumentId, std::string user = "tech") {
    return labScreen(lims::screens::kLabInstruments, std::move(user),
                     {{"instrumentId", morph::ui::Value{instrumentId}}});
}

// Opens the note dialog with the button @p button, and waits until it is shown.
void openNote(ScreenHarness& harness, std::string const& button) {
    REQUIRE(clickWhenEnabled(harness, button));
    REQUIRE(harness.waitFor([&harness] { return harness.find("TextInput", "note").has_value(); }));
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- a start and an end, in the order a booking is read
void fillBooking(ScreenHarness& harness, std::string const& purpose, Timestamp from, Timestamp until) {
    REQUIRE(clickWhenEnabled(harness, "book"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "bookDialog", "open") == "true"; }));
    harness.edit("purpose", purpose);
    enterDate(harness, "startsAt", from);
    enterDate(harness, "endsAt", until);
    REQUIRE(clickWhenEnabled(harness, "action_confirmBook"));
}

}  // namespace

// Mutations: keep the log's read from following the chosen instrument; send the maintenance note as a calibration (the
// calibration is no longer overdue after the first step).
TEST_CASE("lims lab instruments: work done and a calibration are recorded, and the record follows",
          "[lims-screens][lab][instrument]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("anna", lims::LimsRole::Verifier));
    auto const instrumentId = instrument("HPLC-02", inDays(-1));
    ScreenHarness harness = labScreen(lims::screens::kLabInstruments);
    REQUIRE(chooseRow(harness, "instruments", instrumentId));
    REQUIRE(harness.waitForText("chosenCode", "HPLC-02"));
    CHECK(prop(harness, "Badge", "chosenCalibration", "text") == "Calibration overdue");

    openNote(harness, "maintenance");
    CHECK(prop(harness, "Button", "action_confirmNote", "enabled") == "false");
    harness.edit("note", "Column changed to C18");
    REQUIRE(clickWhenEnabled(harness, "action_confirmNote"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "noteDialog", "open") != "true"; }));
    CHECK(stored(instrumentId).calibration == lims::CalibrationState::Overdue);

    openNote(harness, "calibrationButton");
    // The note of the last entry is not offered for the next.
    CHECK(prop(harness, "TextInput", "note", "text").empty());
    harness.edit("note", "All points within 0.5 %");
    REQUIRE(clickWhenEnabled(harness, "action_confirmNote"));
    bool const calibrated =
        harness.waitFor([&harness] { return prop(harness, "Badge", "chosenCalibration", "text") == "Calibrated"; });
    reportProblems(harness);
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(calibrated);
    CHECK(stored(instrumentId).calibration == lims::CalibrationState::Current);
    // Registered, maintained, calibrated.
    CHECK(harness.waitFor(
        [&harness] { return harness.backend().children(harness.find("Table", "events").value()).size() >= 3; }));
    CHECK(harness.problems().empty());
}

// Mutations: leave Book enabled whatever the state; show the out-of-service reason of no instrument.
TEST_CASE("lims lab instruments: one out of service cannot be booked until it is returned",
          "[lims-screens][lab][instrument]") {
    lims::test::LabFixture const fixture;
    auto const instrumentId = instrument("HPLC-02", inDays(90));
    ScreenHarness harness = shown(instrumentId);
    openNote(harness, "takeOut");
    harness.edit("note", "Pump leaks");
    REQUIRE(clickWhenEnabled(harness, "action_confirmNote"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Badge", "chosenState", "text") == "Out of service"; }));
    CHECK(harness.text("stateReason") == "Pump leaks");
    CHECK(prop(harness, "Button", "book", "enabled") == "false");
    CHECK(stored(instrumentId).state == lims::InstrumentState::OutOfService);

    openNote(harness, "giveBack");
    harness.edit("note", "Seal replaced");
    REQUIRE(clickWhenEnabled(harness, "action_confirmNote"));
    CHECK(harness.waitFor([&harness] { return prop(harness, "Button", "book", "enabled") != "false"; }));
    CHECK(stored(instrumentId).state == lims::InstrumentState::InService);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutations: close the dialog whatever the model answers; show the refusal's code in place of its words.
TEST_CASE("lims lab instruments: a booking is made, and one over it is refused in words",
          "[lims-screens][lab][instrument]") {
    lims::test::LabFixture const fixture;
    auto const instrumentId = instrument("HPLC-02", inDays(90));
    ScreenHarness harness = shown(instrumentId);
    fillBooking(harness, "Assay of WW-10", inDays(1), inDays(1, 4));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "bookDialog", "open") != "true"; }));
    CHECK(storedBookings(instrumentId) == 1);

    fillBooking(harness, "Dissolution", inDays(1, 2), inDays(1, 6));
    bool const refused = harness.waitFor([&harness] {
        return prop(harness, "Banner", "bookFailure", "text") ==
               "tech has booked the instrument for Assay of WW-10 at that time.";
    });
    INFO("failure: " << prop(harness, "Banner", "bookFailure", "text"));
    CHECK(refused);
    // The dialog stays open on what was entered, so another time can be chosen.
    CHECK(prop(harness, "Dialog", "bookDialog", "open") == "true");
    CHECK(storedBookings(instrumentId) == 1);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutation: leave a field out of `RegisterInstrument`'s body (the model refuses it, and nothing is listed).
TEST_CASE("lims lab instruments: a supervisor registers an instrument", "[lims-screens][lab][instrument]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(lims::test::grant("anna", lims::LimsRole::Supervisor));
    ScreenHarness harness = labScreen(lims::screens::kLabInstruments, "anna");
    REQUIRE(clickWhenEnabled(harness, "head_action_register"));
    REQUIRE(chooseId(harness, "site", *lims::test::seededSite()));
    harness.edit("code", "KF-01");
    harness.edit("name", "Karl Fischer titrator");
    harness.edit("location", "QC lab 1");
    CHECK(prop(harness, "Button", "action_confirmRegister", "enabled") == "false");
    enterDate(harness, "dueAt", inDays(30));
    REQUIRE(clickWhenEnabled(harness, "action_confirmRegister"));
    bool const closed =
        harness.waitFor([&harness] { return prop(harness, "Dialog", "registerDialog", "open") != "true"; });
    INFO("failure: " << prop(harness, "Banner", "registerFailure", "text"));
    REQUIRE(closed);
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::InstrumentModel model;
    auto const listed = model.execute(lims::ListInstruments{}).instruments;
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().code == "KF-01");
    CHECK(listed.front().calibrationIntervalDays == 365);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}
