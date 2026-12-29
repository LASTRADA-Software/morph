// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../util/datetime.hpp"
#include "job.hpp"
#include "morph/export.hpp"

/// @file
/// @brief The store of jobs: the interface an application implements, and one in memory.
///
/// Specified in `docs/spec/core/jobs.md`, "The store". `morph/testing/job_store_conformance.hpp` checks a store
/// against it.

namespace morph::jobs {

/// @brief A place in the order of creation, which is by `createdAt` and then by `id`.
struct JobPosition {
    /// @brief The row's `createdAt`.
    ::morph::time::DateTime createdAt;
    /// @brief The row's `id`.
    std::string id;
};

/// @brief An action on a model, by their type ids.
struct JobKind {
    /// @brief The model's type id.
    std::string modelType;
    /// @brief The action's type id.
    std::string actionType;
};

/// @brief Which rows `IJobStore::list` and `IJobStore::count` mean: those that match every member that is engaged.
struct JobQuery {
    /// @brief Rows of this principal; engaged and empty: of the unauthenticated one.
    std::optional<std::string> principal;
    /// @brief Rows in one of these states; engaged and empty: none.
    std::optional<std::vector<JobState>> states;
    /// @brief Rows of one of these actions; engaged and empty: none.
    std::optional<std::vector<JobKind>> kinds;
    /// @brief Rows this schedule queued.
    std::optional<std::string> schedule;
    /// @brief Rows whose `expiresAt` is set and not after this.
    std::optional<::morph::time::DateTime> expiredAt;
    /// @brief Rows older than this place.
    std::optional<JobPosition> before;
    /// @brief `list` gives the oldest first instead of the newest.
    bool oldestFirst = false;
    /// @brief The most rows `list` gives; `count` does not read it.
    std::size_t limit = 100;
};

/// @brief What the store keeps of a schedule.
struct ScheduleState {
    /// @brief The schedule's id, unique in a store.
    std::string id;
    /// @brief The last occurrence that was dealt with.
    ::morph::time::DateTime last;
    /// @brief Whether its occurrences are stopped.
    bool paused = false;
};

/// @brief Where jobs are kept. An application implements it over its database.
///
/// Each call is atomic, and durable when it returns. It may block and it may throw; a call that throws has changed
/// nothing. `insert` must be safe beside every other call, from any thread; the others come one at a time.
class IJobStore {
public:
    IJobStore() = default;
    virtual ~IJobStore() = default;
    IJobStore(IJobStore const&) = delete;
    IJobStore& operator=(IJobStore const&) = delete;
    IJobStore(IJobStore&&) = delete;
    IJobStore& operator=(IJobStore&&) = delete;

    /// @brief Stores @p job, or nothing when a row with its principal and its non-empty `dedupKey` is there, whatever
    ///        that row's state.
    /// @param job The row.
    /// @return The id of the row that is there now.
    /// @throws std::exception when a row with this id is there and is not that row.
    virtual std::string insert(JobRecord const& job) = 0;

    /// @brief The row with @p jobId.
    /// @param jobId The job's id.
    /// @return The row, or nothing when there is none.
    [[nodiscard]] virtual std::optional<JobRecord> find(std::string_view jobId) = 0;

    /// @brief Replaces the row with the id of @p job; does nothing when there is none.
    /// @param job The whole row.
    virtual void save(JobRecord const& job) = 0;

    /// @brief The rows that may take a step at @p now.
    ///
    /// A row may when it is `Queued` or `Running`, its `readyAt` is not after @p now, and its lane is free for it: no
    /// other unfinished row of the lane has `begun`, and, if it has not begun itself, no older row of the lane is
    /// `Queued`. Older is the smaller `createdAt`, then the smaller `id`.
    /// @param now     The instant.
    /// @param running The ids of the jobs a step of which runs now. They are not given, and still hold their lanes.
    /// @param limit   The most rows to give.
    /// @return The rows, the earliest `readyAt` first, and of two that are equal the older.
    [[nodiscard]] virtual std::vector<JobRecord> due(::morph::time::DateTime now, std::span<std::string const> running,
                                                     std::size_t limit) = 0;

    /// @brief When the next row that waits for its time is ready.
    /// @param now The instant.
    /// @return The earliest `readyAt` after @p now of a `Queued` or `Running` row, or nothing.
    [[nodiscard]] virtual std::optional<::morph::time::DateTime> nextReady(::morph::time::DateTime now) = 0;

    /// @brief The rows @p query means, in the order of creation it asks for.
    /// @param query Which rows, in which order, and how many.
    /// @return The rows.
    [[nodiscard]] virtual std::vector<JobRecord> list(JobQuery const& query) = 0;

    /// @brief How many rows @p query means, whatever its `limit`.
    /// @param query Which rows.
    /// @return Their number.
    [[nodiscard]] virtual std::size_t count(JobQuery const& query) = 0;

    /// @brief Removes the row with @p jobId; does nothing when there is none.
    /// @param jobId The job's id.
    virtual void remove(std::string_view jobId) = 0;

    /// @brief The state of every schedule saved.
    /// @return The states, in any order.
    [[nodiscard]] virtual std::vector<ScheduleState> schedules() = 0;

    /// @brief Stores @p state in place of the state with its id, if there is one.
    /// @param state The state.
    virtual void saveSchedule(ScheduleState const& state) = 0;
};

/// @brief A store in memory, for tests and for an application whose jobs need not survive its process.
///
/// Every call reads all rows. It may be used from any thread.
class MORPH_API MemoryJobStore final : public IJobStore {
public:
    std::string insert(JobRecord const& job) override;
    [[nodiscard]] std::optional<JobRecord> find(std::string_view jobId) override;
    void save(JobRecord const& job) override;
    [[nodiscard]] std::vector<JobRecord> due(::morph::time::DateTime now, std::span<std::string const> running,
                                             std::size_t limit) override;
    [[nodiscard]] std::optional<::morph::time::DateTime> nextReady(::morph::time::DateTime now) override;
    [[nodiscard]] std::vector<JobRecord> list(JobQuery const& query) override;
    [[nodiscard]] std::size_t count(JobQuery const& query) override;
    void remove(std::string_view jobId) override;
    [[nodiscard]] std::vector<ScheduleState> schedules() override;
    void saveSchedule(ScheduleState const& state) override;

private:
    std::mutex _mutex;
    std::map<std::string, JobRecord, std::less<>> _rows;
    std::map<std::string, ScheduleState, std::less<>> _schedules;
};

}  // namespace morph::jobs
