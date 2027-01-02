// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>
#include <morph/util/datetime.hpp>
#include <optional>

#include "lims/lab/dto/instrument_dto.hpp"

namespace lims {

/// @brief Instruments, their logs and their bookings.
///
/// Two bookings of one instrument never overlap, however they arrive: every write on an instrument first moves its
/// revision inside the write's transaction, which makes the database run writes on one instrument one after another,
/// and the overlap is looked for after that. Where a calibration stands is read from the clock, so the model also
/// answers when that next changes, and the framework refreshes the screens showing it then. Stateless: every answer
/// reads the database.
class InstrumentModel {
public:
    /// @brief Registers an instrument, in service.
    /// @param action The instrument.
    /// @return It as stored.
    /// @throws ValidationError for a malformed request; `Conflict` (`lims.instrument.codeTaken`) when the site has an
    ///         instrument with that code.
    InstrumentView execute(const RegisterInstrument& action);

    /// @brief Records maintenance.
    /// @param action The instrument and the note.
    /// @return The log entry.
    /// @throws ValidationError for a malformed request; `NotFound` when there is no such instrument.
    InstrumentEventView execute(const LogMaintenance& action);

    /// @brief Records a calibration made now and moves the due instant one interval on from now.
    /// @param action The instrument and the note.
    /// @return The instrument as it now is.
    /// @throws ValidationError for a malformed request; `NotFound` when there is no such instrument.
    InstrumentView execute(const RecordCalibration& action);

    /// @brief Takes an instrument out of service.
    /// @param action The instrument and the reason.
    /// @return The instrument as it now is.
    /// @throws ValidationError for a malformed request; `NotFound` when there is no such instrument;
    ///         `IllegalTransition` when it is out of service already.
    InstrumentView execute(const TakeOutOfService& action);

    /// @brief Returns an instrument to service.
    /// @param action The instrument and the note.
    /// @return The instrument as it now is.
    /// @throws ValidationError for a malformed request; `NotFound` when there is no such instrument;
    ///         `IllegalTransition` when it is in service already.
    InstrumentView execute(const ReturnToService& action);

    /// @brief Books an instrument for the caller.
    /// @param action The instrument, the purpose and the time.
    /// @return The booking.
    /// @throws ValidationError for a malformed request or a booking that ended already; `NotFound` when there is no
    ///         such instrument; `IllegalTransition` (`lims.instrument.outOfService`) while it is out of service;
    ///         `Conflict` (`lims.instrument.calibrationDue`) when the booking runs past the calibration's due
    ///         instant, and (`lims.instrument.booked`) when another booking covers part of it.
    InstrumentBookingView execute(const BookInstrument& action);

    /// @brief The instruments of the sites the caller can see.
    /// @param action Nothing.
    /// @return The instruments, by code.
    ListInstrumentsResult execute(const ListInstruments& action);

    /// @brief An instrument's log.
    /// @param action The instrument.
    /// @return Its entries, newest first.
    /// @throws ValidationError when none is named; `NotFound` when the caller can see no such instrument.
    ListInstrumentEventsResult execute(const ListInstrumentEvents& action);

    /// @brief An instrument's bookings that have not ended.
    /// @param action The instrument.
    /// @return Its bookings, by start.
    /// @throws ValidationError when none is named; `NotFound` when the caller can see no such instrument.
    ListInstrumentBookingsResult execute(const ListInstrumentBookings& action);

    /// @brief When some instrument's calibration next becomes due soon or overdue.
    /// @param action Nothing.
    /// @return The instant; nothing when every calibration is overdue already or there is no instrument.
    std::optional<::morph::time::DateTime> execute(const NextCalibrationChange& action);

    /// @brief When the booking that ends next ends.
    /// @param action Nothing.
    /// @return The instant; nothing when no booking is still to end.
    std::optional<::morph::time::DateTime> execute(const NextBookingEnd& action);
};

}  // namespace lims

// Each action's declared rule must be visible wherever the action is executed: the guard the action names judges it.
#include "lims/lab/authorization/lab_authorization.hpp"

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::InstrumentModel, "InstrumentModel")
// Every write also appends to the instrument's log.
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::RegisterInstrument, "RegisterInstrument")
BRIDGE_REGISTER_EFFECTS(lims::RegisterInstrument, ::morph::effects::changes<lims::InstrumentView>,
                        ::morph::effects::changes<lims::InstrumentEventView>)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::LogMaintenance, "LogMaintenance")
BRIDGE_REGISTER_EFFECTS(lims::LogMaintenance, ::morph::effects::changes<lims::InstrumentEventView>)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::RecordCalibration, "RecordCalibration")
BRIDGE_REGISTER_EFFECTS(lims::RecordCalibration, ::morph::effects::updates<lims::InstrumentView>,
                        ::morph::effects::changes<lims::InstrumentEventView>)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::TakeOutOfService, "TakeOutOfService")
BRIDGE_REGISTER_EFFECTS(lims::TakeOutOfService, ::morph::effects::updates<lims::InstrumentView>,
                        ::morph::effects::changes<lims::InstrumentEventView>)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::ReturnToService, "ReturnToService")
BRIDGE_REGISTER_EFFECTS(lims::ReturnToService, ::morph::effects::updates<lims::InstrumentView>,
                        ::morph::effects::changes<lims::InstrumentEventView>)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::BookInstrument, "BookInstrument")
BRIDGE_REGISTER_EFFECTS(lims::BookInstrument, ::morph::effects::changes<lims::InstrumentBookingView>)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::ListInstruments, "ListInstruments", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::ListInstrumentEvents, "ListInstrumentEvents",
                      ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::ListInstrumentBookings, "ListInstrumentBookings",
                      ::morph::model::Loggable::No)
// What the clock changes with no write: where a calibration stands, and which bookings are still to end.
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::NextCalibrationChange, "NextCalibrationChange",
                      ::morph::model::Loggable::No)
BRIDGE_REGISTER_CHANGES_AT(lims::InstrumentModel, lims::NextCalibrationChange, lims::InstrumentView)
BRIDGE_DECLARE_ACTION(lims::InstrumentModel, lims::NextBookingEnd, "NextBookingEnd", ::morph::model::Loggable::No)
BRIDGE_REGISTER_CHANGES_AT(lims::InstrumentModel, lims::NextBookingEnd, lims::InstrumentBookingView)
// NOLINTEND(misc-const-correctness)

/// @brief Instruments keep no state in their model: every answer reads the database.
template <>
struct morph::ui::author::ModelFacts<lims::InstrumentModel> {
    /// @brief A shared instance is equivalent to a private one.
    static constexpr bool stateless = true;
};
