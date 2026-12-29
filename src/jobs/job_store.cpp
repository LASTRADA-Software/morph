// SPDX-License-Identifier: Apache-2.0

#include "morph/jobs/job_store.hpp"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace morph::jobs {

namespace {

/// @brief Whether @p one was created before @p other.
bool isOlder(JobRecord const& one, JobRecord const& other) {
    return std::tie(one.createdAt, one.id) < std::tie(other.createdAt, other.id);
}

/// @brief Whether a job in @p state goes on by itself.
bool mayStep(JobState state) {
    switch (state) {
        case JobState::Queued:
        case JobState::Running:
            return true;
        case JobState::Paused:
        case JobState::Succeeded:
        case JobState::Failed:
        case JobState::Cancelled:
        default:  // a number a newer build stored: the row is left alone
            return false;
    }
}

/// @brief Who holds a lane and who is next in it.
struct LaneState {
    std::size_t begun = 0;
    JobRecord const* oldestQueued = nullptr;
};

bool matches(JobQuery const& query, JobRecord const& job) {
    if (query.principal && job.principal != *query.principal) {
        return false;
    }
    if (query.states && !std::ranges::contains(*query.states, job.state)) {
        return false;
    }
    if (query.kinds && !std::ranges::any_of(*query.kinds, [&](JobKind const& kind) {
            return kind.modelType == job.modelType && kind.actionType == job.actionType;
        })) {
        return false;
    }
    if (query.schedule && job.schedule != *query.schedule) {
        return false;
    }
    if (query.expiredAt && (!job.expiresAt.hasValue() || job.expiresAt > ::morph::time::Timestamp{*query.expiredAt})) {
        return false;
    }
    if (query.before) {
        ::morph::time::Timestamp const createdBefore{query.before->createdAt};
        if (std::tie(job.createdAt, job.id) >= std::tie(createdBefore, query.before->id)) {
            return false;
        }
    }
    return true;
}

/// @brief Copies of the first @p limit of @p rows.
std::vector<JobRecord> copyFirst(std::vector<JobRecord const*> const& rows, std::size_t limit) {
    std::vector<JobRecord> copies;
    copies.reserve(std::min(rows.size(), limit));
    for (JobRecord const* row : rows) {
        if (copies.size() >= limit) {
            break;
        }
        copies.push_back(*row);
    }
    return copies;
}

}  // namespace

std::string MemoryJobStore::insert(JobRecord const& job) {
    std::scoped_lock const lock{_mutex};
    if (!job.dedupKey.empty()) {
        for (auto const& [jobId, row] : _rows) {
            if (row.dedupKey == job.dedupKey && row.principal == job.principal) {
                return jobId;
            }
        }
    }
    if (!_rows.try_emplace(job.id, job).second) {
        throw std::invalid_argument{"morph::jobs::MemoryJobStore: a job with this id is stored already"};
    }
    return job.id;
}

std::optional<JobRecord> MemoryJobStore::find(std::string_view jobId) {
    std::scoped_lock const lock{_mutex};
    auto const row = _rows.find(jobId);
    return row == _rows.end() ? std::nullopt : std::optional{row->second};
}

void MemoryJobStore::save(JobRecord const& job) {
    JobRecord copy = job;  // copied first, so that running out of memory leaves the row as it was
    std::scoped_lock const lock{_mutex};
    if (auto const row = _rows.find(job.id); row != _rows.end()) {
        row->second = std::move(copy);
    }
}

std::vector<JobRecord> MemoryJobStore::due(::morph::time::DateTime now, std::span<std::string const> running,
                                           std::size_t limit) {
    std::scoped_lock const lock{_mutex};
    std::unordered_map<std::string_view, LaneState> lanes;
    for (auto const& [jobId, row] : _rows) {
        if (row.lane.empty() || hasEnded(row.state)) {
            continue;
        }
        LaneState& lane = lanes[row.lane];
        lane.begun += row.begun ? 1U : 0U;
        if (row.state == JobState::Queued && (lane.oldestQueued == nullptr || isOlder(row, *lane.oldestQueued))) {
            lane.oldestQueued = &row;
        }
    }
    std::vector<JobRecord const*> rows;
    for (auto const& [jobId, row] : _rows) {
        if (!mayStep(row.state) || row.readyAt > ::morph::time::Timestamp{now} ||
            std::ranges::contains(running, jobId)) {
            continue;
        }
        if (!row.lane.empty()) {
            LaneState const& lane = lanes.at(row.lane);
            bool const free =
                row.begun ? lane.begun == 1
                          : lane.begun == 0 && (lane.oldestQueued == nullptr || !isOlder(*lane.oldestQueued, row));
            if (!free) {
                continue;
            }
        }
        rows.push_back(&row);
    }
    std::ranges::sort(rows, [](JobRecord const* one, JobRecord const* other) {
        return std::tie(one->readyAt, one->createdAt, one->id) < std::tie(other->readyAt, other->createdAt, other->id);
    });
    return copyFirst(rows, limit);
}

std::optional<::morph::time::DateTime> MemoryJobStore::nextReady(::morph::time::DateTime now) {
    std::scoped_lock const lock{_mutex};
    ::morph::time::Timestamp next;
    for (auto const& [jobId, row] : _rows) {
        if (!mayStep(row.state) || row.readyAt <= ::morph::time::Timestamp{now}) {
            continue;
        }
        if (!next.hasValue() || row.readyAt < next) {
            next = row.readyAt;
        }
    }
    return next.value;
}

std::vector<JobRecord> MemoryJobStore::list(JobQuery const& query) {
    std::scoped_lock const lock{_mutex};
    std::vector<JobRecord const*> rows;
    for (auto const& [jobId, row] : _rows) {
        if (matches(query, row)) {
            rows.push_back(&row);
        }
    }
    std::ranges::sort(rows, [&](JobRecord const* one, JobRecord const* other) {
        return query.oldestFirst ? isOlder(*one, *other) : isOlder(*other, *one);
    });
    return copyFirst(rows, query.limit);
}

std::size_t MemoryJobStore::count(JobQuery const& query) {
    std::scoped_lock const lock{_mutex};
    return static_cast<std::size_t>(
        std::ranges::count_if(_rows, [&](auto const& entry) { return matches(query, entry.second); }));
}

void MemoryJobStore::remove(std::string_view jobId) {
    std::scoped_lock const lock{_mutex};
    if (auto const row = _rows.find(jobId); row != _rows.end()) {
        _rows.erase(row);
    }
}

std::vector<ScheduleState> MemoryJobStore::schedules() {
    std::scoped_lock const lock{_mutex};
    std::vector<ScheduleState> states;
    states.reserve(_schedules.size());
    for (auto const& [scheduleId, state] : _schedules) {
        states.push_back(state);
    }
    return states;
}

void MemoryJobStore::saveSchedule(ScheduleState const& state) {
    ScheduleState copy = state;
    std::scoped_lock const lock{_mutex};
    _schedules.insert_or_assign(state.id, std::move(copy));
}

}  // namespace morph::jobs
