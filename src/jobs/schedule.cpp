// SPDX-License-Identifier: Apache-2.0

#include "morph/jobs/schedule.hpp"

#include <algorithm>
#include <chrono>
#include <concepts>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <version>

namespace morph::jobs {

namespace {

using ::morph::time::DateTime;
using namespace std::chrono_literals;

#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L && !defined(__EMSCRIPTEN__)

/// @brief `std::chrono`'s database. `UTC` is answered without it, so a machine without the files still has that.
class SystemZones final : public IZoneRules {
public:
    [[nodiscard]] bool knows(std::string_view zone) const override {
        if (zone == "UTC") {
            return true;
        }
        try {
            return std::chrono::locate_zone(zone) != nullptr;
        } catch (std::runtime_error const&) {
            // No such zone, or no database.
            return false;
        }
    }
    [[nodiscard]] ZoneTime resolve(std::string_view zone, std::chrono::local_seconds local) const override {
        std::chrono::sys_seconds const plain{local.time_since_epoch()};
        if (zone == "UTC") {
            return {.first = plain, .second = plain};
        }
        auto const info = std::chrono::locate_zone(zone)->get_info(local);
        if (info.result == std::chrono::local_info::nonexistent) {
            return {.kind = ZoneTime::Kind::Skipped, .first = info.first.end, .second = info.first.end};
        }
        auto const first = plain - info.first.offset;
        if (info.result == std::chrono::local_info::ambiguous) {
            return {.kind = ZoneTime::Kind::Repeated, .first = first, .second = plain - info.second.offset};
        }
        return {.first = first, .second = first};
    }
};

#else

/// @brief `UTC` alone.
class SystemZones final : public IZoneRules {
public:
    [[nodiscard]] bool knows(std::string_view zone) const override { return zone == "UTC"; }
    [[nodiscard]] ZoneTime resolve(std::string_view /*zone*/, std::chrono::local_seconds local) const override {
        std::chrono::sys_seconds const plain{local.time_since_epoch()};
        return {.first = plain, .second = plain};
    }
};

#endif

}  // namespace

std::shared_ptr<IZoneRules const> systemZones() {
    static std::shared_ptr<IZoneRules const> const instance = std::make_shared<SystemZones const>();
    return instance;
}

namespace detail {

namespace {

[[noreturn]] void refuse(Schedule const& schedule, std::string const& why) {
    throw std::invalid_argument{"JobsConfig: the schedule `" + schedule.id + "` " + why};
}

/// @brief The local time and the zone of a calendar trigger.
struct Calendar {
    TimeOfDay at;
    std::string_view zone;
};

/// @brief The clock part of a trigger other than `Every`, which has none.
Calendar calendarOf(Trigger const& trigger) {
    return std::visit(
        []<typename T>(T const& kind) -> Calendar {
            if constexpr (std::same_as<T, Every>) {
                return {};
            } else {
                return Calendar{.at = kind.at, .zone = kind.zone};
            }
        },
        trigger);
}

/// @brief Whether a calendar trigger occurs on a day of its zone.
bool occursOn(Trigger const& trigger, std::chrono::local_days day) {
    if (auto const* weekly = std::get_if<Weekly>(&trigger)) {
        return std::ranges::find(weekly->days, std::chrono::weekday{day}) != weekly->days.end();
    }
    if (auto const* monthly = std::get_if<Monthly>(&trigger)) {
        std::chrono::year_month_day const date{day};
        if (auto const* number = std::get_if<int>(&monthly->day)) {
            return date.day() == std::chrono::day{static_cast<unsigned>(*number)};
        }
        return date == std::chrono::year_month_day{date.year() / date.month() / std::chrono::last};
    }
    return true;
}

/// @brief The one instant a calendar trigger occurs at on @p day: a time the clock skips is the instant after the gap,
///        and one it repeats is the first of the two.
DateTime instantOn(Calendar const& calendar, std::chrono::local_days day, IZoneRules const& zones) {
    auto const local = day + std::chrono::hours{calendar.at.hour} + std::chrono::minutes{calendar.at.minute};
    return DateTime{zones.resolve(calendar.zone, local).first};
}

/// @brief The day an instant is on in UTC. In any zone it is that day, the one before or the one after.
std::chrono::local_days utcDay(DateTime instant) {
    return std::chrono::local_days{std::chrono::floor<std::chrono::days>(instant.value).time_since_epoch()};
}

/// @brief More days than lie between two occurrences of any calendar trigger, a day of each end included.
constexpr int kLongestGap = 35;

/// @brief The part of `validateSchedule` that depends on the trigger.
void validateTrigger(Schedule const& schedule, IZoneRules const& zones) {
    if (auto const* every = std::get_if<Every>(&schedule.trigger)) {
        if (every->period < 1s || every->period > std::chrono::days{366}) {
            refuse(schedule, "must have a period of 1 s to 366 days");
        }
        return;
    }
    if (auto const* weekly = std::get_if<Weekly>(&schedule.trigger)) {
        std::set<unsigned> seen;
        for (auto const day : weekly->days) {
            if (!day.ok() || !seen.insert(day.c_encoding()).second) {
                refuse(schedule, "must name each weekday once");
            }
        }
        if (seen.empty()) {
            refuse(schedule, "must name a weekday");
        }
    }
    if (auto const* monthly = std::get_if<Monthly>(&schedule.trigger)) {
        if (auto const* day = std::get_if<int>(&monthly->day); day != nullptr && (*day < 1 || *day > 28)) {
            refuse(schedule, "must be on day 1 to 28, or on LastDay");
        }
    }
    auto const calendar = calendarOf(schedule.trigger);
    if (calendar.at.hour < 0 || calendar.at.hour > 23 || calendar.at.minute < 0 || calendar.at.minute > 59) {
        refuse(schedule, "must be at 00:00 to 23:59");
    }
    if (!zones.knows(calendar.zone)) {
        refuse(schedule, "names the zone `" + std::string{calendar.zone} + "`, which is not known here");
    }
}

}  // namespace

void validateSchedule(Schedule const& schedule, IZoneRules const& zones) {
    if (schedule.id.empty() || schedule.id.size() > kMaxScheduleIdBytes) {
        refuse(schedule, "must have an id of 1 to 128 bytes");
    }
    if (schedule.principal.empty()) {
        refuse(schedule, "must have a principal");
    }
    if (registry().find(schedule.modelType, schedule.actionType) == nullptr) {
        refuse(schedule, "names an action that is not registered as a job");
    }
    if (schedule.missed != Missed::RunOnce && schedule.missed != Missed::Skip) {
        refuse(schedule, "has a `missed` that is not a Missed");
    }
    if (schedule.overlap != Overlap::Skip && schedule.overlap != Overlap::QueueOne) {
        refuse(schedule, "has an `overlap` that is not an Overlap");
    }
    validateTrigger(schedule, zones);
}

DateTime nextOccurrence(Trigger const& trigger, DateTime after, IZoneRules const& zones) {
    if (auto const* every = std::get_if<Every>(&trigger)) {
        std::chrono::milliseconds const period = every->period;
        auto const since = after.value.time_since_epoch();
        auto turn = since / period;
        if (since % period < 0ms) {
            // Division rounds towards the epoch; a time before it lies one period earlier.
            --turn;
        }
        return DateTime{std::chrono::sys_time<std::chrono::milliseconds>{period * (turn + 1)}};
    }
    auto const calendar = calendarOf(trigger);
    auto const start = utcDay(after) - std::chrono::days{1};
    for (int offset = 0; offset <= kLongestGap; ++offset) {
        auto const day = start + std::chrono::days{offset};
        if (occursOn(trigger, day)) {
            if (auto const instant = instantOn(calendar, day, zones); instant > after) {
                return instant;
            }
        }
    }
    throw std::logic_error{"morph::jobs: the zone rules give a schedule no next occurrence"};
}

std::optional<DateTime> lastOccurrence(Trigger const& trigger, DateTime after, DateTime until,
                                       IZoneRules const& zones) {
    std::optional<DateTime> last;
    if (auto const* every = std::get_if<Every>(&trigger)) {
        // One period before the first occurrence after `until`.
        last = DateTime{nextOccurrence(trigger, until, zones).value - every->period};
    } else {
        auto const calendar = calendarOf(trigger);
        auto const start = utcDay(until) + std::chrono::days{1};
        for (int offset = 0; offset <= kLongestGap && !last; ++offset) {
            auto const day = start - std::chrono::days{offset};
            if (occursOn(trigger, day)) {
                if (auto const instant = instantOn(calendar, day, zones); instant <= until) {
                    last = instant;
                }
            }
        }
    }
    return last && *last > after ? last : std::nullopt;
}

std::string occurrenceKey(std::string_view scheduleId, DateTime occurrence) {
    return "schedule:" + std::string{scheduleId} + "@" + occurrence.toIso8601();
}

}  // namespace detail

}  // namespace morph::jobs
