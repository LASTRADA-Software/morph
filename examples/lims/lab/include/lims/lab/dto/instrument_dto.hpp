// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/core/records.hpp>
#include <morph/util/datetime.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "lims/lab/core/types.hpp"
#include "lims/org/authorization/declared_guard.hpp"
#include "lims/org/core/types.hpp"

/// @file
/// Instruments: each with a log, a calibration that falls due, and bookings that never overlap.

namespace lims {

/// @brief Whether an instrument may be used.
enum class InstrumentState : std::uint8_t {
    InService,     ///< It may be booked.
    OutOfService,  ///< It may not, until someone returns it to service.
};

/// @brief Where an instrument's calibration stands now. Read from the clock: it moves with no write.
enum class CalibrationState : std::uint8_t {
    Current,  ///< The next calibration is more than `kCalibrationNoticeDays` away.
    DueSoon,  ///< It falls due within `kCalibrationNoticeDays`.
    Overdue,  ///< Its due instant has passed.
};

/// @brief What an entry of an instrument's log records.
enum class InstrumentEventKind : std::uint8_t {
    Registered,         ///< The instrument was registered.
    Maintenance,        ///< Work was done on it.
    Calibration,        ///< It was calibrated.
    TakenOutOfService,  ///< It was taken out of service.
    ReturnedToService,  ///< It was returned to service.
};

/// @brief How long before its due instant a calibration reads as due soon, in days.
inline constexpr std::int64_t kCalibrationNoticeDays = 7;
/// @brief The longest calibration interval, in days: ten years.
inline constexpr std::int64_t kMaxCalibrationIntervalDays = 3653;
/// @brief The longest instrument code, in bytes.
inline constexpr std::size_t kMaxInstrumentCodeBytes = 32;
/// @brief The longest serial number, in bytes.
inline constexpr std::size_t kMaxSerialNumberBytes = 64;
/// @brief The longest instrument name, location or booking purpose, in bytes.
inline constexpr std::size_t kMaxInstrumentTextBytes = 128;
/// @brief The longest note or reason in an instrument's log, in bytes.
inline constexpr std::size_t kMaxInstrumentNoteBytes = 255;

/// @brief Whether @p text holds something and is at most @p limit bytes.
/// @param text The text.
/// @param limit The limit.
/// @return Whether it fits.
[[nodiscard]] constexpr bool filledWithin(std::string_view text, std::size_t limit) noexcept {
    return !text.empty() && text.size() <= limit;
}

/// @brief One instrument.
struct InstrumentView {
    /// @brief The instrument's id.
    InstrumentId id;
    /// @brief The site it stands at.
    SiteId siteId;
    /// @brief The code on its label, such as `HPLC-02`; unique at its site.
    std::string code;
    /// @brief What it is.
    std::string name;
    /// @brief Where it stands.
    std::string location;
    /// @brief The maker's serial number; empty when none was given.
    std::string serialNumber;
    /// @brief Whether it may be used.
    InstrumentState state = InstrumentState::InService;
    /// @brief Why it is out of service; empty while it is in service.
    std::string stateReason;
    /// @brief When its next calibration falls due.
    ::morph::time::Timestamp calibrationDueAt;
    /// @brief The days from one calibration to the next.
    std::int64_t calibrationIntervalDays = 0;
    /// @brief Where the calibration stood when this was read.
    CalibrationState calibration = CalibrationState::Current;
};

/// @brief One entry of an instrument's log.
struct InstrumentEventView {
    /// @brief The entry's id.
    InstrumentEventId id;
    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief What happened.
    InstrumentEventKind kind = InstrumentEventKind::Registered;
    /// @brief What the person who recorded it wrote.
    std::string note;
    /// @brief Who recorded it.
    std::string recordedBy;
    /// @brief When.
    ::morph::time::Timestamp recordedAt;
};

/// @brief One booking of an instrument.
struct InstrumentBookingView {
    /// @brief The booking's id.
    InstrumentBookingId id;
    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief What it is booked for.
    std::string purpose;
    /// @brief Who booked it.
    std::string bookedBy;
    /// @brief The booking's start.
    ::morph::time::Timestamp startsAt;
    /// @brief The booking's end, which is not part of it: another booking may start then.
    ::morph::time::Timestamp endsAt;
};

/// @brief Registers an instrument at a site, in service. Needs the supervisor role there.
struct RegisterInstrument {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The site.
    SiteId siteId;
    /// @brief The code on its label.
    std::string code;
    /// @brief What it is.
    std::string name;
    /// @brief Where it stands.
    std::string location;
    /// @brief The maker's serial number; may be empty.
    std::string serialNumber;
    /// @brief When its next calibration falls due.
    ::morph::time::Timestamp calibrationDueAt;
    /// @brief The days from one calibration to the next.
    std::int64_t calibrationIntervalDays = 0;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when a site, a code, a name, a location and a due instant are given, each within its length, and
    ///         the interval is 1 to `kMaxCalibrationIntervalDays` days.
    [[nodiscard]] bool validate() const noexcept {
        return siteId.hasValue() && filledWithin(code, kMaxInstrumentCodeBytes) &&
               filledWithin(name, kMaxInstrumentTextBytes) && filledWithin(location, kMaxInstrumentTextBytes) &&
               serialNumber.size() <= kMaxSerialNumberBytes && calibrationDueAt.hasValue() &&
               calibrationIntervalDays >= 1 && calibrationIntervalDays <= kMaxCalibrationIntervalDays;
    }
};

/// @brief Records work done on an instrument.
struct LogMaintenance {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief What was done.
    std::string note;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when an instrument and a note of 1 to 255 bytes are given.
    [[nodiscard]] bool validate() const noexcept {
        return instrumentId.hasValue() && filledWithin(note, kMaxInstrumentNoteBytes);
    }
};

/// @brief Records that an instrument was calibrated now; the next calibration falls due one interval from now.
struct RecordCalibration {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief What was verified.
    std::string note;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when an instrument and a note of 1 to 255 bytes are given.
    [[nodiscard]] bool validate() const noexcept {
        return instrumentId.hasValue() && filledWithin(note, kMaxInstrumentNoteBytes);
    }
};

/// @brief Takes an instrument out of service. Its bookings stay, and nobody can book it until it is returned.
struct TakeOutOfService {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief Why.
    std::string reason;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when an instrument and a reason of 1 to 255 bytes are given.
    [[nodiscard]] bool validate() const noexcept {
        return instrumentId.hasValue() && filledWithin(reason, kMaxInstrumentNoteBytes);
    }
};

/// @brief Returns an instrument to service.
struct ReturnToService {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief What was done about the reason it was out.
    std::string note;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when an instrument and a note of 1 to 255 bytes are given.
    [[nodiscard]] bool validate() const noexcept {
        return instrumentId.hasValue() && filledWithin(note, kMaxInstrumentNoteBytes);
    }
};

/// @brief Books an instrument from `startsAt` up to `endsAt`, for the caller.
///
/// Refused with `lims.instrument.booked` when another booking covers part of the time, `lims.instrument.outOfService`
/// while the instrument is out of service, and `lims.instrument.calibrationDue` when the booking would run past the
/// instant its calibration falls due.
struct BookInstrument {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The instrument.
    InstrumentId instrumentId;
    /// @brief What it is booked for.
    std::string purpose;
    /// @brief The booking's start.
    ::morph::time::Timestamp startsAt;
    /// @brief The booking's end, which is not part of it.
    ::morph::time::Timestamp endsAt;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when an instrument, a purpose of 1 to 128 bytes and a start before the end are given.
    [[nodiscard]] bool validate() const noexcept {
        return instrumentId.hasValue() && filledWithin(purpose, kMaxInstrumentTextBytes) && startsAt.hasValue() &&
               endsAt.hasValue() && *startsAt < *endsAt;
    }
};

/// @brief Lists the instruments of the sites the caller can see, by code.
struct ListInstruments {
    /// @brief Always ready: the listing takes no arguments.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

/// @brief The instruments.
struct ListInstrumentsResult {
    /// @brief The instruments, by code.
    std::vector<InstrumentView> instruments;
};

/// @brief Lists an instrument's log.
struct ListInstrumentEvents {
    /// @brief The instrument.
    InstrumentId instrumentId;

    /// @brief Whether an instrument is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return instrumentId.hasValue(); }
};

/// @brief An instrument's log.
struct ListInstrumentEventsResult {
    /// @brief The entries, newest first.
    std::vector<InstrumentEventView> events;
};

/// @brief Lists an instrument's bookings that have not ended.
struct ListInstrumentBookings {
    /// @brief The instrument.
    InstrumentId instrumentId;

    /// @brief Whether an instrument is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return instrumentId.hasValue(); }
};

/// @brief An instrument's bookings.
struct ListInstrumentBookingsResult {
    /// @brief The bookings, by start.
    std::vector<InstrumentBookingView> bookings;
};

/// @brief Asks when some instrument's `CalibrationState` next changes with no write, for the framework's clock reader.
struct NextCalibrationChange {
    /// @brief Always ready: it names nothing.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

/// @brief Asks when the next booking ends, which takes it off its instrument's list with no write, for the
///        framework's clock reader.
struct NextBookingEnd {
    /// @brief Always ready: it names nothing.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

}  // namespace lims

/// @brief Reflects `InstrumentState` as its enumerator name.
template <>
struct glz::meta<lims::InstrumentState> {
    using enum lims::InstrumentState;

    /// @brief The enumerator ⇄ name mapping glaze reads and writes.
    static constexpr auto value = glz::enumerate(InService, OutOfService);
};

/// @brief Reflects `CalibrationState` as its enumerator name.
template <>
struct glz::meta<lims::CalibrationState> {
    using enum lims::CalibrationState;

    /// @brief The enumerator ⇄ name mapping glaze reads and writes.
    static constexpr auto value = glz::enumerate(Current, DueSoon, Overdue);
};

/// @brief Reflects `InstrumentEventKind` as its enumerator name.
template <>
struct glz::meta<lims::InstrumentEventKind> {
    using enum lims::InstrumentEventKind;

    /// @brief The enumerator ⇄ name mapping glaze reads and writes.
    static constexpr auto value =
        glz::enumerate(Registered, Maintenance, Calibration, TakenOutOfService, ReturnedToService);
};

BRIDGE_REGISTER_RECORD(lims::InstrumentView, "Lims_Instrument")
BRIDGE_REGISTER_RECORD(lims::InstrumentEventView, "Lims_InstrumentEvent")
BRIDGE_REGISTER_RECORD(lims::InstrumentBookingView, "Lims_InstrumentBooking")
