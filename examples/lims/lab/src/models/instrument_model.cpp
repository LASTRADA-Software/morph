// SPDX-License-Identifier: Apache-2.0
#include "lims/lab/models/instrument_model.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlError.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <morph/util/datetime.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lims/lab/core/refusal_codes.hpp"
#include "lims/lab/db/lims_entity.hpp"
#include "lims/org/core/calendar.hpp"
#include "lims/org/core/errors.hpp"
#include "lims/org/core/model_support.hpp"
#include "lims/org/db/write_transaction.hpp"
#include "lims/org/models/org_model.hpp"

namespace lims {

namespace {

constexpr std::int64_t kDayMillis = std::chrono::milliseconds{std::chrono::days{1}}.count();
constexpr std::int64_t kNoticeMillis = kCalibrationNoticeDays * kDayMillis;

// The due instant is the first moment of `Overdue`, and the notice before it the first of `DueSoon`, so
// `NextCalibrationChange` names exactly the instants at which this answers something else.
[[nodiscard]] CalibrationState calibrationAt(std::int64_t due, std::int64_t now) {
    if (now >= due) {
        return CalibrationState::Overdue;
    }
    return now >= due - kNoticeMillis ? CalibrationState::DueSoon : CalibrationState::Current;
}

[[nodiscard]] InstrumentView toView(db::InstrumentRecord const& row) {
    return InstrumentView{.id = InstrumentId{static_cast<std::int64_t>(row.id.Value())},
                          .siteId = SiteId{row.siteId.Value()},
                          .code = std::string{row.code.Value().ToStringView()},
                          .name = std::string{row.name.Value().ToStringView()},
                          .location = std::string{row.location.Value().ToStringView()},
                          .serialNumber = std::string{row.serialNumber.Value().ToStringView()},
                          .state = static_cast<InstrumentState>(row.state.Value()),
                          .stateReason = std::string{row.stateReason.Value().ToStringView()},
                          .calibrationDueAt = timestampFromMillis(row.calibrationDueAt.Value()),
                          .calibrationIntervalDays = row.calibrationIntervalDays.Value(),
                          .calibration = calibrationAt(row.calibrationDueAt.Value(), nowMillis())};
}

[[nodiscard]] InstrumentEventView toView(db::InstrumentEventRecord const& row) {
    return InstrumentEventView{.id = InstrumentEventId{static_cast<std::int64_t>(row.id.Value())},
                               .instrumentId = InstrumentId{row.instrumentId.Value()},
                               .kind = static_cast<InstrumentEventKind>(row.kind.Value()),
                               .note = std::string{row.note.Value().ToStringView()},
                               .recordedBy = std::string{row.recordedBy.Value().ToStringView()},
                               .recordedAt = timestampFromMillis(row.recordedAt.Value())};
}

[[nodiscard]] InstrumentBookingView toView(db::InstrumentBookingRecord const& row) {
    return InstrumentBookingView{.id = InstrumentBookingId{static_cast<std::int64_t>(row.id.Value())},
                                 .instrumentId = InstrumentId{row.instrumentId.Value()},
                                 .purpose = std::string{row.purpose.Value().ToStringView()},
                                 .bookedBy = std::string{row.bookedBy.Value().ToStringView()},
                                 .startsAt = timestampFromMillis(row.startsAt.Value()),
                                 .endsAt = timestampFromMillis(row.endsAt.Value())};
}

[[nodiscard]] std::optional<db::InstrumentRecord> instrumentRow(Lightweight::DataMapper& mapper,
                                                                std::int64_t instrument) {
    return mapper.Query<db::InstrumentRecord>()
        .Where(::Lightweight::FieldNameOf<&db::InstrumentRecord::id>, "=", instrument)
        .First();
}

// Moves the instrument's revision, which holds the database's write lock until the transaction ends, and reads the
// instrument after it: whatever the caller then checks stays true until it commits.
[[nodiscard]] db::InstrumentRecord lockedInstrument(Lightweight::DataMapper& mapper, InstrumentId instrument,
                                                    std::string_view action) {
    Lightweight::SqlStatement statement{mapper.Connection()};
    std::string const sql =
        "UPDATE lims_instruments SET revision = revision + 1 WHERE id = " + std::to_string(*instrument);
    if (statement.ExecuteDirect(sql).NumRowsAffected() != 1U) {
        throw NotFound{std::string{action} + ": no such instrument"};
    }
    auto row = instrumentRow(mapper, *instrument);
    if (!row.has_value()) {
        throw NotFound{std::string{action} + ": no such instrument"};
    }
    return *std::move(row);
}

[[nodiscard]] InstrumentEventView appendEvent(Lightweight::DataMapper& mapper, std::int64_t instrument,
                                              InstrumentEventKind kind, std::string const& note) {
    db::InstrumentEventRecord event;
    event.instrumentId = instrument;
    event.kind = static_cast<int>(kind);
    event.note = Lightweight::SqlAnsiString<255>{note};
    event.recordedBy = Lightweight::SqlAnsiString<64>{currentPrincipal()};
    event.recordedAt = nowMillis();
    mapper.Create(event);
    return toView(event);
}

// Changes the instrument and appends @p kind to its log, together or not at all.
[[nodiscard]] InstrumentView changeInstrument(InstrumentId instrument, std::string_view action,
                                              InstrumentEventKind kind, std::string const& note,
                                              std::function<void(db::InstrumentRecord&)> const& change) {
    WriteTransaction transaction;
    auto row = lockedInstrument(transaction.mapper, instrument, action);
    change(row);
    transaction.mapper.Update(row);
    static_cast<void>(appendEvent(transaction.mapper, *instrument, kind, note));
    transaction.commit();
    return toView(row);
}

// The instrument, when the caller holds a role at its site. One they cannot see reads as one that does not exist.
void requireVisible(Lightweight::DataMapper& mapper, InstrumentId instrument, std::string_view action) {
    auto const row = instrumentRow(mapper, *instrument);
    auto const sites = OrgModel::visibleSites(currentPrincipal());
    if (!row.has_value() || std::ranges::find(sites, SiteId{row->siteId.Value()}) == sites.end()) {
        throw NotFound{std::string{action} + ": no such instrument"};
    }
}

[[nodiscard]] bool codeTaken(Lightweight::DataMapper& mapper, RegisterInstrument const& action) {
    return mapper.Query<db::InstrumentRecord>()
        .Where(::Lightweight::FieldNameOf<&db::InstrumentRecord::siteId>, "=", *action.siteId)
        .Where(::Lightweight::FieldNameOf<&db::InstrumentRecord::code>, "=", action.code)
        .First()
        .has_value();
}

[[nodiscard]] std::optional<::morph::time::DateTime> instantOf(std::optional<std::int64_t> const& millis) {
    return millis.has_value() ? timestampFromMillis(*millis).value : std::nullopt;
}

}  // namespace

// Action handlers: the registry calls each on the instance, like every other.
// NOLINTBEGIN(readability-convert-member-functions-to-static)

InstrumentView InstrumentModel::execute(const RegisterInstrument& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{
            "RegisterInstrument: a site, code, name, location, due instant and interval are required"};
    }
    auto const taken = [&action] {
        return Conflict{std::string{kInstrumentCodeTaken},
                        {{.name = "code", .value = action.code}},
                        "RegisterInstrument: the site has an instrument '" + action.code + "'"};
    };
    // Read outside the transaction, so that the transaction's first statement is its insert.
    Lightweight::DataMapper reader;
    if (codeTaken(reader, action)) {
        throw taken();
    }
    WriteTransaction transaction;
    db::InstrumentRecord row;
    row.siteId = *action.siteId;
    row.code = Lightweight::SqlAnsiString<32>{action.code};
    row.name = Lightweight::SqlAnsiString<128>{action.name};
    row.location = Lightweight::SqlAnsiString<128>{action.location};
    row.serialNumber = Lightweight::SqlAnsiString<64>{action.serialNumber};
    row.state = static_cast<int>(InstrumentState::InService);
    row.calibrationDueAt = millisOf(action.calibrationDueAt);
    row.calibrationIntervalDays = static_cast<int>(action.calibrationIntervalDays);
    // A registration of the same code at the same moment wins the unique index, and this one reads as the check would.
    try {
        transaction.mapper.Create(row);
    } catch (Lightweight::SqlException const&) {
        if (codeTaken(reader, action)) {
            throw taken();
        }
        throw;
    }
    static_cast<void>(appendEvent(transaction.mapper, static_cast<std::int64_t>(row.id.Value()),
                                  InstrumentEventKind::Registered, action.name));
    transaction.commit();
    return toView(row);
}

InstrumentEventView InstrumentModel::execute(const LogMaintenance& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"LogMaintenance: an instrument and a note of 1 to 255 bytes are required"};
    }
    Lightweight::DataMapper mapper;
    if (!instrumentRow(mapper, *action.instrumentId).has_value()) {
        throw NotFound{"LogMaintenance: no such instrument"};
    }
    return appendEvent(mapper, *action.instrumentId, InstrumentEventKind::Maintenance, action.note);
}

InstrumentView InstrumentModel::execute(const RecordCalibration& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"RecordCalibration: an instrument and a note of 1 to 255 bytes are required"};
    }
    return changeInstrument(action.instrumentId, "RecordCalibration", InstrumentEventKind::Calibration, action.note,
                            [](db::InstrumentRecord& row) {
                                row.calibrationDueAt =
                                    nowMillis() + (row.calibrationIntervalDays.Value() * kDayMillis);
                            });
}

InstrumentView InstrumentModel::execute(const TakeOutOfService& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"TakeOutOfService: an instrument and a reason of 1 to 255 bytes are required"};
    }
    return changeInstrument(
        action.instrumentId, "TakeOutOfService", InstrumentEventKind::TakenOutOfService, action.reason,
        [&action](db::InstrumentRecord& row) {
            if (static_cast<InstrumentState>(row.state.Value()) == InstrumentState::OutOfService) {
                throw IllegalTransition{"TakeOutOfService: the instrument is out of service already"};
            }
            row.state = static_cast<int>(InstrumentState::OutOfService);
            row.stateReason = Lightweight::SqlAnsiString<255>{action.reason};
        });
}

InstrumentView InstrumentModel::execute(const ReturnToService& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"ReturnToService: an instrument and a note of 1 to 255 bytes are required"};
    }
    return changeInstrument(action.instrumentId, "ReturnToService", InstrumentEventKind::ReturnedToService,
                            action.note, [](db::InstrumentRecord& row) {
                                if (static_cast<InstrumentState>(row.state.Value()) == InstrumentState::InService) {
                                    throw IllegalTransition{"ReturnToService: the instrument is in service already"};
                                }
                                row.state = static_cast<int>(InstrumentState::InService);
                                row.stateReason = Lightweight::SqlAnsiString<255>{};
                            });
}

InstrumentBookingView InstrumentModel::execute(const BookInstrument& action) {
    requirePrincipal();
    if (!action.validate()) {
        throw ValidationError{"BookInstrument: an instrument, a purpose and a start before the end are required"};
    }
    std::int64_t const starts = millisOf(action.startsAt);
    std::int64_t const ends = millisOf(action.endsAt);
    if (ends <= nowMillis()) {
        throw ValidationError{"BookInstrument: the booking ended already"};
    }
    WriteTransaction transaction;
    auto const instrument = lockedInstrument(transaction.mapper, action.instrumentId, "BookInstrument");
    if (static_cast<InstrumentState>(instrument.state.Value()) == InstrumentState::OutOfService) {
        throw IllegalTransition{
            std::string{kInstrumentOutOfService},
            {{.name = "reason", .value = std::string{instrument.stateReason.Value().ToStringView()}}},
            "BookInstrument: the instrument is out of service"};
    }
    if (ends > instrument.calibrationDueAt.Value()) {
        throw Conflict{std::string{kInstrumentCalibrationDue},
                       {},
                       "BookInstrument: the booking runs past the instant the calibration falls due"};
    }
    // The end is not part of a booking, so one may start at the instant another ends.
    auto const overlapping =
        transaction.mapper.Query<db::InstrumentBookingRecord>()
            .Where(::Lightweight::FieldNameOf<&db::InstrumentBookingRecord::instrumentId>, "=", *action.instrumentId)
            .Where(::Lightweight::FieldNameOf<&db::InstrumentBookingRecord::startsAt>, "<", ends)
            .Where(::Lightweight::FieldNameOf<&db::InstrumentBookingRecord::endsAt>, ">", starts)
            .First();
    if (overlapping.has_value()) {
        throw Conflict{
            std::string{kInstrumentBooked},
            {{.name = "bookedBy", .value = OrgModel::displayNameOf(overlapping->bookedBy.Value().ToStringView())},
             {.name = "purpose", .value = std::string{overlapping->purpose.Value().ToStringView()}}},
            "BookInstrument: another booking covers part of that time"};
    }
    db::InstrumentBookingRecord row;
    row.instrumentId = *action.instrumentId;
    row.purpose = Lightweight::SqlAnsiString<128>{action.purpose};
    row.bookedBy = Lightweight::SqlAnsiString<64>{currentPrincipal()};
    row.startsAt = starts;
    row.endsAt = ends;
    transaction.mapper.Create(row);
    transaction.commit();
    return toView(row);
}

ListInstrumentsResult InstrumentModel::execute(const ListInstruments& action) {
    static_cast<void>(action);
    std::vector<std::int64_t> sites;
    for (SiteId const site : OrgModel::visibleSites(currentPrincipal())) {
        sites.push_back(*site);
    }
    ListInstrumentsResult result;
    if (sites.empty()) {
        return result;
    }
    Lightweight::DataMapper mapper;
    auto const rows = mapper.Query<db::InstrumentRecord>()
                          .WhereIn(::Lightweight::FieldNameOf<&db::InstrumentRecord::siteId>, sites)
                          .All();
    result.instruments.reserve(rows.size());
    for (auto const& row : rows) {
        result.instruments.push_back(toView(row));
    }
    std::ranges::sort(result.instruments, [](InstrumentView const& lhs, InstrumentView const& rhs) {
        return std::pair{std::string_view{lhs.code}, *lhs.id} < std::pair{std::string_view{rhs.code}, *rhs.id};
    });
    return result;
}

ListInstrumentEventsResult InstrumentModel::execute(const ListInstrumentEvents& action) {
    if (!action.validate()) {
        throw ValidationError{"ListInstrumentEvents: an instrument is required"};
    }
    Lightweight::DataMapper mapper;
    requireVisible(mapper, action.instrumentId, "ListInstrumentEvents");
    auto const rows =
        mapper.Query<db::InstrumentEventRecord>()
            .Where(::Lightweight::FieldNameOf<&db::InstrumentEventRecord::instrumentId>, "=", *action.instrumentId)
            .All();
    ListInstrumentEventsResult result;
    result.events.reserve(rows.size());
    for (auto const& row : rows) {
        result.events.push_back(toView(row));
    }
    // By id, which also orders two entries of one millisecond.
    std::ranges::sort(result.events, std::ranges::greater{},
                      [](InstrumentEventView const& event) { return *event.id; });
    return result;
}

ListInstrumentBookingsResult InstrumentModel::execute(const ListInstrumentBookings& action) {
    if (!action.validate()) {
        throw ValidationError{"ListInstrumentBookings: an instrument is required"};
    }
    Lightweight::DataMapper mapper;
    requireVisible(mapper, action.instrumentId, "ListInstrumentBookings");
    auto rows =
        mapper.Query<db::InstrumentBookingRecord>()
            .Where(::Lightweight::FieldNameOf<&db::InstrumentBookingRecord::instrumentId>, "=", *action.instrumentId)
            .Where(::Lightweight::FieldNameOf<&db::InstrumentBookingRecord::endsAt>, ">", nowMillis())
            .All();
    std::ranges::sort(rows, {}, [](db::InstrumentBookingRecord const& row) { return row.startsAt.Value(); });
    ListInstrumentBookingsResult result;
    result.bookings.reserve(rows.size());
    for (auto const& row : rows) {
        result.bookings.push_back(toView(row));
    }
    return result;
}

std::optional<::morph::time::DateTime> InstrumentModel::execute(const NextCalibrationChange& action) {
    static_cast<void>(action);
    Lightweight::DataMapper mapper;
    std::int64_t const now = nowMillis();
    std::optional<std::int64_t> next;
    auto const consider = [&next, now](std::int64_t instant) {
        if (instant > now && (!next.has_value() || instant < *next)) {
            next = instant;
        }
    };
    for (auto const& row : mapper.Query<db::InstrumentRecord>()
                               .Where(::Lightweight::FieldNameOf<&db::InstrumentRecord::calibrationDueAt>, ">", now)
                               .All()) {
        consider(row.calibrationDueAt.Value() - kNoticeMillis);
        consider(row.calibrationDueAt.Value());
    }
    return instantOf(next);
}

std::optional<::morph::time::DateTime> InstrumentModel::execute(const NextBookingEnd& action) {
    static_cast<void>(action);
    Lightweight::DataMapper mapper;
    std::optional<std::int64_t> next;
    for (auto const& row :
         mapper.Query<db::InstrumentBookingRecord>()
             .Where(::Lightweight::FieldNameOf<&db::InstrumentBookingRecord::endsAt>, ">", nowMillis())
             .All()) {
        next = std::min(next.value_or(row.endsAt.Value()), row.endsAt.Value());
    }
    return instantOf(next);
}

// NOLINTEND(readability-convert-member-functions-to-static)

}  // namespace lims

// The registrars are compiled here, once, rather than in every translation unit that includes the header.
// The registration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_REGISTER_MODEL_SOURCE(lims::InstrumentModel)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::RegisterInstrument)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::LogMaintenance)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::RecordCalibration)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::TakeOutOfService)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::ReturnToService)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::BookInstrument)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::ListInstruments)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::ListInstrumentEvents)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::ListInstrumentBookings)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::NextCalibrationChange)
BRIDGE_REGISTER_ACTION_SOURCE(lims::InstrumentModel, lims::NextBookingEnd)
// NOLINTEND(misc-const-correctness)
