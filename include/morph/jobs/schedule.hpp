// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "../util/datetime.hpp"
#include "job.hpp"
#include "morph/export.hpp"

/// @file
/// @brief When a job is started by the clock: `morph::jobs::Schedule`, its triggers, and the rules of a time zone.
///
/// Specified in `docs/spec/core/jobs.md`, "Schedules".

namespace morph::jobs {

/// @brief A time on a wall clock, to the minute.
struct TimeOfDay {
    /// @brief 0 to 23.
    int hour = 0;
    /// @brief 0 to 59.
    int minute = 0;
};

/// @brief The last day of a month, whichever it is.
struct LastDay {};

/// @brief Occurs at each whole multiple of `period` since the Unix epoch.
struct Every {
    /// @brief 1 s to 366 days.
    std::chrono::seconds period{0};
};

/// @brief Occurs once per calendar day of the zone.
struct Daily {
    /// @brief The local time.
    TimeOfDay at;
    /// @brief An IANA zone name, or `UTC`.
    std::string zone;
};

/// @brief Occurs once on each named weekday.
struct Weekly {
    /// @brief The weekdays; at least one, none twice.
    std::vector<std::chrono::weekday> days;
    /// @brief The local time.
    TimeOfDay at;
    /// @brief An IANA zone name, or `UTC`.
    std::string zone;
};

/// @brief Occurs once a month.
struct Monthly {
    /// @brief The day of the month, 1 to 28, or the last one.
    std::variant<int, LastDay> day;
    /// @brief The local time.
    TimeOfDay at;
    /// @brief An IANA zone name, or `UTC`.
    std::string zone;
};

/// @brief When a schedule occurs.
using Trigger = std::variant<Every, Daily, Weekly, Monthly>;

/// @brief What becomes of an occurrence noticed more than 60 s after its time.
enum class Missed : std::uint8_t {
    RunOnce,  ///< One job is queued, however many occurrences were missed.
    Skip,     ///< None is queued.
};

/// @brief What an occurrence does while a job of its schedule is unfinished.
enum class Overlap : std::uint8_t {
    Skip,      ///< Nothing: it is spent.
    QueueOne,  ///< It queues one job behind that one, and nothing while one waits.
};

/// @brief One schedule, as `JobsConfig::schedules` declares it. `schedule()` makes it.
struct Schedule {
    /// @brief Names it in the store; 1 to 128 bytes, unique in the configuration.
    std::string id;
    /// @brief When it occurs.
    Trigger trigger;
    /// @brief Whom its jobs run as; not empty.
    std::string principal;
    /// @brief What a missed occurrence does.
    Missed missed = Missed::RunOnce;
    /// @brief What an occurrence does during an unfinished job of the schedule.
    Overlap overlap = Overlap::Skip;
    /// @brief The model type id of its action.
    std::string modelType;
    /// @brief The action's id.
    std::string actionType;
    /// @brief The action, as JSON.
    std::string payload;
    /// @brief The fingerprint of the payload's shape.
    std::string schema;
};

/// @brief A schedule as it stands.
struct ScheduleStatus {
    /// @brief The schedule's id.
    std::string id;
    /// @brief The model type id of its action.
    std::string modelType;
    /// @brief The action's id.
    std::string actionType;
    /// @brief Whom its jobs run as.
    std::string principal;
    /// @brief Whether it is paused.
    bool paused = false;
    /// @brief When it occurs next; empty while it is paused.
    ::morph::time::Timestamp next;
};

/// @brief A schedule of action @p Action.
/// @tparam Model  The model the action runs on.
/// @tparam Action The action; `BRIDGE_REGISTER_JOB` must have registered it on @p Model.
/// @param scheduleId Names it in the store.
/// @param trigger    When it occurs.
/// @param principal  Whom its jobs run as.
/// @param action     The action to run.
/// @return The schedule, with the default `missed` and `overlap`.
template <typename Model, typename Action>
[[nodiscard]] Schedule schedule(std::string const& scheduleId, Trigger const& trigger, std::string const& principal,
                                Action const& action) {
    static_assert(detail::RegisteredJob<Model, Action>,
                  "schedule: the action is not registered as a job of this model; see BRIDGE_REGISTER_JOB");
    using Traits = ::morph::model::ActionTraits<Action>;
    return {.id = scheduleId,
            .trigger = trigger,
            .principal = principal,
            .modelType = std::string{::morph::model::ModelTraits<Model>::typeId()},
            .actionType = std::string{Traits::typeId()},
            .payload = Traits::toJson(action),
            .schema = Traits::payloadSchema()};
}

/// @brief What a local time is in a zone.
struct ZoneTime {
    /// @brief How many instants show the local time.
    enum class Kind : std::uint8_t {
        Unique,    ///< One.
        Skipped,   ///< None: the clock was set forward over it.
        Repeated,  ///< Two: the clock was set back over it.
    };
    /// @brief Which.
    Kind kind = Kind::Unique;
    /// @brief The instant; for `Skipped` the one the clock was set forward at, for `Repeated` the earlier one.
    std::chrono::sys_seconds first;
    /// @brief The later instant of `Repeated`; unused otherwise.
    std::chrono::sys_seconds second;
};

/// @brief The rules of the time zones a server's schedules name.
///
/// Read on the runner's strand. An exception out of it leaves the schedule alone until the next look.
// NOLINTBEGIN(cppcoreguidelines-special-member-functions)
class IZoneRules {
public:
    virtual ~IZoneRules() = default;
    /// @brief Whether it has the rules of a zone.
    /// @param zone An IANA name.
    /// @return True when `resolve` can be asked for it.
    [[nodiscard]] virtual bool knows(std::string_view zone) const = 0;
    /// @brief What a local time is in a zone.
    /// @param zone  A zone it knows.
    /// @param local The local time.
    /// @return Its kind and instants.
    [[nodiscard]] virtual ZoneTime resolve(std::string_view zone, std::chrono::local_seconds local) const = 0;
};
// NOLINTEND(cppcoreguidelines-special-member-functions)

/// @brief The platform's zones: `std::chrono`'s database, or `UTC` alone where the standard library has none.
/// @return The one instance.
[[nodiscard]] MORPH_API std::shared_ptr<IZoneRules const> systemZones();

/// @cond detail
namespace detail {

/// The longest a schedule's id may be, in bytes.
inline constexpr std::size_t kMaxScheduleIdBytes = 128;
/// An occurrence noticed later than this after its time was missed.
inline constexpr std::chrono::seconds kMissedAfter{60};

/// Refuses a schedule out of its range, with a message naming it.
MORPH_API void validateSchedule(Schedule const& schedule, IZoneRules const& zones);

/// The first occurrence after @p after.
[[nodiscard]] MORPH_API ::morph::time::DateTime nextOccurrence(Trigger const& trigger, ::morph::time::DateTime after,
                                                               IZoneRules const& zones);

/// The last occurrence that is after @p after and not after @p until.
[[nodiscard]] MORPH_API std::optional<::morph::time::DateTime> lastOccurrence(Trigger const& trigger,
                                                                              ::morph::time::DateTime after,
                                                                              ::morph::time::DateTime until,
                                                                              IZoneRules const& zones);

/// The row of a job of @p schedule, created and due at @p now, in the schedule's lane.
[[nodiscard]] MORPH_API JobRecord scheduledRow(Schedule const& schedule, ::morph::time::DateTime now);

/// The `dedupKey` of the job of one occurrence.
[[nodiscard]] MORPH_API std::string occurrenceKey(std::string_view scheduleId, ::morph::time::DateTime occurrence);

}  // namespace detail
/// @endcond

}  // namespace morph::jobs
