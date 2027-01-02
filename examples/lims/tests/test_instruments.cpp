// SPDX-License-Identifier: Apache-2.0
//
// Instruments: bookings that never overlap however they arrive, a service state that gates them, and a calibration
// whose state moves with the clock and tells the screens showing it.

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <morph/core/model.hpp>
#include <morph/core/registry.hpp>
#include <morph/session/session_auth.hpp>
#include <morph/util/datetime.hpp>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "clock.hpp"
#include "lims/lab/core/refusal_codes.hpp"
#include "lims/lab/dto/instrument_dto.hpp"
#include "lims/lab/models/instrument_model.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/models/org_model.hpp"
#include "lims_test_support.hpp"
#include "testkit/backend_rig.hpp"

using lims::test::at;
using lims::test::LabFixture;
using lims::test::ScopedPrincipal;
using morph::ladder::ScopedClockOverride;
using morph::ladder::testkit::BackendRig;
using morph::ladder::testkit::Mode;
using morph::ladder::testkit::ServerConnection;
using morph::time::DateTime;
using morph::time::Timestamp;

namespace {

// The day every case stands on unless it moves the clock.
DateTime today(int hour = 9) { return at(2026, 11, 10, hour); }

// Runs @p action as @p principal through the guard, as every dispatch path does.
template <typename Action>
auto call(std::string const& principal, Action const& action) {
    ScopedPrincipal const scoped{principal};
    lims::InstrumentModel model;
    return morph::model::executeChecked(model, action);
}

// The refusal @p action raises for @p principal: its code, or empty when it was carried out.
template <typename Action>
std::string refusal(std::string const& principal, Action const& action) {
    try {
        static_cast<void>(call(principal, action));
        return {};
    } catch (lims::LimsError const& error) {
        return error.code();
    }
}

lims::InstrumentView registered(std::string const& code, DateTime due = at(2026, 12, 10),
                                lims::SiteId site = lims::test::seededSite()) {
    return call("lab-supervisor", lims::RegisterInstrument{.siteId = site,
                                                           .code = code,
                                                           .name = "Agilent 1260",
                                                           .location = "Room 2.14",
                                                           .serialNumber = "DEAB-1",
                                                           .calibrationDueAt = Timestamp{due},
                                                           .calibrationIntervalDays = 180});
}

lims::BookInstrument booking(lims::InstrumentId instrument, DateTime from, DateTime until,
                             std::string purpose = "Assay run") {
    return {.instrumentId = instrument,
            .purpose = std::move(purpose),
            .startsAt = Timestamp{from},
            .endsAt = Timestamp{until}};
}

lims::InstrumentView current(lims::InstrumentId instrument) {
    auto const listed = call("tech", lims::ListInstruments{}).instruments;
    auto const found = std::ranges::find(listed, instrument, &lims::InstrumentView::id);
    REQUIRE(found != listed.end());
    return *found;
}

}  // namespace

// Mutations: compare `startsAt <= ends` in the overlap query (the touching booking is refused); drop the
// `endsAt > starts` half (the booking after it is refused); drop the instrument condition (the other instrument's
// booking is refused).
TEST_CASE("instruments: two bookings of one instrument never overlap", "[lims][instrument]") {
    LabFixture const fixture;
    ScopedClockOverride const clock{today()};
    auto const hplc = registered("HPLC-01").id;
    auto const other = registered("HPLC-02").id;
    auto const first = call("alice", booking(hplc, today(10), today(12)));
    CHECK(first.bookedBy == "alice");

    CHECK(refusal("fiona", booking(hplc, today(11), today(13))) == lims::kInstrumentBooked);
    CHECK(refusal("fiona", booking(hplc, today(9), today(11))) == lims::kInstrumentBooked);
    CHECK(refusal("fiona", booking(hplc, today(10), today(11))) == lims::kInstrumentBooked);
    CHECK(refusal("fiona", booking(hplc, today(9), today(13))) == lims::kInstrumentBooked);
    // The end is not part of a booking, so another may start at it.
    CHECK(refusal("fiona", booking(hplc, today(12), today(13))).empty());
    CHECK(refusal("fiona", booking(hplc, today(9), today(10))).empty());
    CHECK(refusal("fiona", booking(other, today(10), today(12))).empty());

    auto const listed = call("tech", lims::ListInstrumentBookings{.instrumentId = hplc}).bookings;
    REQUIRE(listed.size() == 3);
    CHECK(listed.at(0).startsAt == Timestamp{today(9)});
    CHECK(listed.at(1).id == first.id);
    CHECK(listed.at(2).startsAt == Timestamp{today(12)});
}

TEST_CASE("instruments: a refused booking says who holds the time and for what", "[lims][instrument]") {
    LabFixture const fixture;
    ScopedClockOverride const clock{today()};
    auto const hplc = registered("HPLC-01").id;
    static_cast<void>(call("alice", booking(hplc, today(10), today(12), "Dissolution")));
    try {
        static_cast<void>(call("fiona", booking(hplc, today(11), today(13))));
        FAIL("the overlapping booking was taken");
    } catch (lims::Conflict const& refused) {
        REQUIRE(refused.args().size() == 2);
        CHECK(refused.args().at(0).value == "alice");
        CHECK(refused.args().at(1).value == "Dissolution");
    }
}

// Mutation: look for the overlap before moving the instrument's revision (both threads find the time free in some
// round and both book it).
TEST_CASE("instruments: of two people booking the same time at once, one gets it", "[lims][instrument]") {
    LabFixture const fixture;
    ScopedClockOverride const clock{today()};
    auto const hplc = registered("HPLC-01", at(2027, 6, 1)).id;
    for (int round = 0; round < 10; ++round) {
        std::atomic<int> booked{0};
        std::atomic<int> refused{0};
        std::mutex mutex;
        std::vector<std::string> other;
        auto const day = at(2026, 12, 1U + static_cast<unsigned>(round), 10);
        auto const until = at(2026, 12, 1U + static_cast<unsigned>(round), 12);
        auto const attempt = [&](std::string const& principal) {
            try {
                static_cast<void>(call(principal, booking(hplc, day, until)));
                ++booked;
            } catch (lims::Conflict const&) {
                ++refused;
            } catch (std::exception const& error) {
                std::scoped_lock const lock{mutex};
                other.emplace_back(error.what());
            }
        };
        std::thread first{attempt, std::string{"alice"}};
        std::thread second{attempt, std::string{"fiona"}};
        first.join();
        second.join();
        INFO("round " << round << (other.empty() ? "" : ": " + other.front()));
        CHECK(booked == 1);
        CHECK(refused == 1);
        CHECK(other.empty());
    }
}

// Mutations: drop the out-of-service check from BookInstrument (the booking is taken); drop the state check from
// TakeOutOfService or ReturnToService (the second one succeeds); leave the reason on return.
TEST_CASE("instruments: one out of service cannot be booked until it is returned", "[lims][instrument]") {
    LabFixture const fixture;
    ScopedClockOverride const clock{today()};
    auto const hplc = registered("HPLC-01").id;
    CHECK(refusal("alice", lims::ReturnToService{.instrumentId = hplc, .note = "ok"}) ==
          "lims.refusal.illegalTransition");
    auto const out = call("alice", lims::TakeOutOfService{.instrumentId = hplc, .reason = "Pump unstable"});
    CHECK(out.state == lims::InstrumentState::OutOfService);
    CHECK(out.stateReason == "Pump unstable");
    CHECK(refusal("fiona", booking(hplc, today(10), today(12))) == lims::kInstrumentOutOfService);
    CHECK(refusal("fiona", lims::TakeOutOfService{.instrumentId = hplc, .reason = "again"}) ==
          "lims.refusal.illegalTransition");
    auto const back = call("fiona", lims::ReturnToService{.instrumentId = hplc, .note = "Seals replaced"});
    CHECK(back.state == lims::InstrumentState::InService);
    CHECK(back.stateReason.empty());
    CHECK(refusal("fiona", booking(hplc, today(10), today(12))).empty());

    // The log holds what was carried out, newest first, and nothing of what was refused.
    auto const log = call("tech", lims::ListInstrumentEvents{.instrumentId = hplc}).events;
    REQUIRE(log.size() == 3);
    CHECK(log.at(0).kind == lims::InstrumentEventKind::ReturnedToService);
    CHECK(log.at(0).recordedBy == "fiona");
    CHECK(log.at(1).kind == lims::InstrumentEventKind::TakenOutOfService);
    CHECK(log.at(1).note == "Pump unstable");
    CHECK(log.at(2).kind == lims::InstrumentEventKind::Registered);
}

// Mutations: compare with `>` at the due instant or at the notice before it (the state there is the earlier one); skip
// moving the due instant in RecordCalibration (the calibrated instrument stays overdue).
TEST_CASE("instruments: a calibration falls due with the clock, and recording one starts its interval again",
          "[lims][instrument]") {
    LabFixture const fixture;
    auto const due = at(2026, 12, 10);
    auto const notice = at(2026, 12, 3);
    auto const justBefore = [](DateTime instant) { return DateTime{instant.value - std::chrono::milliseconds{1}}; };
    std::optional<ScopedClockOverride> clock;
    auto const moveTo = [&clock](DateTime instant) {
        clock.reset();
        clock.emplace(instant);
    };
    moveTo(today());
    auto const hplc = registered("HPLC-01", due).id;
    moveTo(justBefore(notice));
    CHECK(current(hplc).calibration == lims::CalibrationState::Current);
    CHECK(call("tech", lims::NextCalibrationChange{}) == notice);
    moveTo(notice);
    CHECK(current(hplc).calibration == lims::CalibrationState::DueSoon);
    CHECK(call("tech", lims::NextCalibrationChange{}) == due);
    moveTo(justBefore(due));
    CHECK(current(hplc).calibration == lims::CalibrationState::DueSoon);
    // A booking may run up to the due instant and not past it.
    CHECK(refusal("alice", booking(hplc, due, at(2026, 12, 10, 10))) == lims::kInstrumentCalibrationDue);
    moveTo(due);
    CHECK(current(hplc).calibration == lims::CalibrationState::Overdue);
    CHECK_FALSE(call("tech", lims::NextCalibrationChange{}).has_value());

    auto const calibrated = call("alice", lims::RecordCalibration{.instrumentId = hplc, .note = "Flow rate verified"});
    CHECK(calibrated.calibration == lims::CalibrationState::Current);
    CHECK(calibrated.calibrationDueAt == Timestamp{DateTime{due.value + std::chrono::days{180}}});
    CHECK(refusal("alice", booking(hplc, due, at(2026, 12, 10, 10))).empty());
}

// Mutation: list every booking whatever its end (the one that ended stays listed).
TEST_CASE("instruments: a booking leaves the list at its end, which the clock reader names", "[lims][instrument]") {
    LabFixture const fixture;
    std::optional<ScopedClockOverride> clock;
    clock.emplace(today());
    auto const hplc = registered("HPLC-01").id;
    CHECK_FALSE(call("tech", lims::NextBookingEnd{}).has_value());
    static_cast<void>(call("alice", booking(hplc, today(13), today(15))));
    static_cast<void>(call("alice", booking(hplc, today(10), today(12))));
    CHECK(call("tech", lims::NextBookingEnd{}) == today(12));
    clock.reset();
    clock.emplace(today(12));
    auto const listed = call("tech", lims::ListInstrumentBookings{.instrumentId = hplc}).bookings;
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().startsAt == Timestamp{today(13)});
    CHECK(call("tech", lims::NextBookingEnd{}) == today(15));
    CHECK(refusal("alice", booking(hplc, today(10), today(12))) == "lims.refusal.validation");
}

// The server learns the instant from `NextCalibrationChange` and tells the connection watching the instruments when
// its clock reaches it. Mutation: remove BRIDGE_REGISTER_CHANGES_AT for InstrumentView (the connection hears nothing).
TEST_CASE("instruments: an open screen is told when a calibration falls due", "[lims][instrument][effects]") {
    LabFixture const fixture;
    std::optional<ScopedClockOverride> clock;
    clock.emplace(today());
    static_cast<void>(registered("HPLC-01", at(2026, 11, 12)));
    BackendRig rig{Mode::Socket, 0, lims::test::limsAuthorizer(lims::test::kServiceSecret)};
    morph::session::TokenIssuer const issuer{std::string{lims::test::kServiceSecret}, morph::session::hmacSha256};
    auto const tech = rig.connect();
    REQUIRE(tech->watch({"Lims_Instrument"}, lims::test::signedAs(issuer, "tech")).kind == "ok");
    auto const heardBefore = tech->changes().size();
    CHECK_FALSE(ServerConnection::eventually([&] { return tech->changes().size() > heardBefore; },
                                             std::chrono::milliseconds{200}));
    clock.reset();
    clock.emplace(at(2026, 11, 12));
    CHECK(ServerConnection::eventually([&] { return tech->changes().size() > heardBefore; },
                                       std::chrono::milliseconds{3000}));
}

// Mutations: give RegisterInstrument any role (alice registers one); read the scope anywhere instead of at the site
// (the other site's analyst books); drop `visibleSites` from a read (the other site's analyst sees it).
TEST_CASE("instruments: only people of the site see and use them, and only its supervisor registers them",
          "[lims][instrument][authorization]") {
    LabFixture const fixture;
    ScopedClockOverride const clock{today()};
    auto const hplc = registered("HPLC-01").id;
    lims::SiteId field;
    {
        ScopedPrincipal const supervisor{"lab-supervisor"};
        lims::OrgModel org;
        field = morph::model::executeChecked(
                    org, lims::CreateSite{.companyId = lims::test::seededCompany(), .name = "Field"})
                    .id;
    }
    static_cast<void>(lims::test::grant("outsider", lims::LimsRole::Supervisor, lims::Scope{field}));

    CHECK(refusal("alice", lims::RegisterInstrument{.siteId = lims::test::seededSite(),
                                                    .code = "X",
                                                    .name = "X",
                                                    .location = "X",
                                                    .serialNumber = {},
                                                    .calibrationDueAt = Timestamp{at(2027, 1, 1)},
                                                    .calibrationIntervalDays = 1}) == "lims.refusal.forbidden");
    CHECK(refusal("outsider", booking(hplc, today(10), today(12))) == "lims.refusal.forbidden");
    CHECK(refusal("outsider", lims::LogMaintenance{.instrumentId = hplc, .note = "n"}) == "lims.refusal.forbidden");
    CHECK(refusal("outsider", lims::TakeOutOfService{.instrumentId = hplc, .reason = "n"}) ==
          "lims.refusal.forbidden");
    CHECK(call("outsider", lims::ListInstruments{}).instruments.empty());
    CHECK(refusal("outsider", lims::ListInstrumentEvents{.instrumentId = hplc}) == "lims.refusal.notFound");
    CHECK(refusal("outsider", lims::ListInstrumentBookings{.instrumentId = hplc}) == "lims.refusal.notFound");
    // An unknown instrument has no site, so a write on it is refused as one elsewhere is.
    CHECK(refusal("alice", booking(lims::InstrumentId{999}, today(10), today(12))) == "lims.refusal.forbidden");
}

TEST_CASE("instruments: a site has each code once, and a malformed request stores nothing", "[lims][instrument]") {
    LabFixture const fixture;
    ScopedClockOverride const clock{today()};
    auto const hplc = registered("HPLC-01").id;
    lims::RegisterInstrument const again{.siteId = lims::test::seededSite(),
                                         .code = "HPLC-01",
                                         .name = "Other",
                                         .location = "Room 1",
                                         .serialNumber = {},
                                         .calibrationDueAt = Timestamp{at(2027, 1, 1)},
                                         .calibrationIntervalDays = 30};
    CHECK(refusal("lab-supervisor", again) == lims::kInstrumentCodeTaken);

    auto const invalid = [](auto action, auto const& spoil) {
        spoil(action);
        return !action.validate();
    };
    CHECK(again.validate());
    CHECK(invalid(again, [](auto& action) { action.code.clear(); }));
    CHECK(invalid(again, [](auto& action) { action.code.assign(33, 'x'); }));
    CHECK(invalid(again, [](auto& action) { action.calibrationIntervalDays = 0; }));
    CHECK(invalid(again, [](auto& action) { action.calibrationIntervalDays = 3654; }));
    CHECK(invalid(again, [](auto& action) { action.calibrationDueAt = {}; }));
    CHECK(invalid(booking(hplc, today(10), today(12)), [](auto& action) { action.endsAt = action.startsAt; }));
    CHECK(invalid(booking(hplc, today(10), today(12)), [](auto& action) { action.purpose.clear(); }));
    CHECK(invalid(lims::LogMaintenance{.instrumentId = hplc, .note = "n"},
                  [](auto& action) { action.note.assign(256, 'x'); }));
    CHECK(call("tech", lims::ListInstruments{}).instruments.size() == 1);
}
