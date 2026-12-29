// SPDX-License-Identifier: Apache-2.0
#include "lims/org/db/job_store.hpp"

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <Lightweight/SqlStatement.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/util/json_write.hpp>
#include <stdexcept>
#include <utility>

namespace lims {

namespace {

using ::morph::jobs::JobRecord;
using ::morph::jobs::JobState;
using ::morph::time::DateTime;
using ::morph::time::Timestamp;

using Params = std::vector<Lightweight::SqlVariant>;

/// The rows that have not ended, and those of them that go on by themselves.
constexpr std::string_view kUnfinished = "state IN (0, 1, 2)";
constexpr std::string_view kMayStep = "state IN (0, 1)";
static_assert(static_cast<int>(JobState::Queued) == 0 && static_cast<int>(JobState::Running) == 1 &&
                  static_cast<int>(JobState::Paused) == 2,
              "the statements spell the states as literals");

[[nodiscard]] long long millis(DateTime instant) { return instant.value.time_since_epoch().count(); }

[[nodiscard]] DateTime instantOf(std::int64_t epochMillis) {
    return DateTime{std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{epochMillis}}};
}

/// The parameters of a statement, in the order of its marks.
template <typename... Values>
[[nodiscard]] Params paramsOf(Values&&... each) {
    Params params;
    params.reserve(sizeof...(each));
    (params.emplace_back(std::forward<Values>(each)), ...);
    return params;
}

/// NULL for an instant that is not set.
[[nodiscard]] Lightweight::SqlVariant optionalMillis(Timestamp const& instant) {
    return instant.value ? Lightweight::SqlVariant{millis(*instant.value)}
                         : Lightweight::SqlVariant{Lightweight::SqlNullValue};
}

/// NULL for an empty text, so that a unique index does not compare it.
[[nodiscard]] Lightweight::SqlVariant optionalText(std::string const& text) {
    return text.empty() ? Lightweight::SqlVariant{Lightweight::SqlNullValue} : Lightweight::SqlVariant{text};
}

[[nodiscard]] JobRecord rowOf(std::string const& json) {
    JobRecord job;
    if (auto const error = glz::read_json(job, json)) {
        throw std::runtime_error{"jobs: a row cannot be read: " + glz::format_error(error, json)};
    }
    return job;
}

[[nodiscard]] std::string jsonOf(JobRecord const& job) {
    auto json = ::morph::json::write(job);
    if (!json) {
        throw std::runtime_error{"jobs: a row cannot be written: " + glz::format_error(json.error())};
    }
    return *std::move(json);
}

/// The columns after `id`, in the order `values` gives them.
constexpr std::array<std::string_view, 12> kColumns{
    "principal", "dedup_key",  "lane",     "state", "begun",  "created_at",
    "ready_at",  "expires_at", "schedule", "model", "action", "record",
};

[[nodiscard]] Params values(JobRecord const& job) {
    return paramsOf(job.principal, optionalText(job.dedupKey), job.lane, static_cast<int>(job.state),
                    job.begun ? 1 : 0, optionalMillis(job.createdAt), optionalMillis(job.readyAt),
                    optionalMillis(job.expiresAt), job.schedule, job.modelType, job.actionType, jsonOf(job));
}

[[nodiscard]] std::size_t change(Lightweight::DataMapper& mapper, std::string const& sql, Params const& params) {
    Lightweight::SqlStatement statement{mapper.Connection()};
    statement.Prepare(sql);
    return statement.ExecuteWithVariants(params).NumRowsAffected();
}

/// The first column of the first row @p sql gives.
template <typename Value>
[[nodiscard]] std::optional<Value> firstOf(Lightweight::DataMapper& mapper, std::string const& sql,
                                           Params const& params) {
    Lightweight::SqlStatement statement{mapper.Connection()};
    statement.Prepare(sql);
    auto cursor = statement.ExecuteWithVariants(params);
    return cursor.FetchRow() ? cursor.template GetNullableColumn<Value>(1) : std::nullopt;
}

[[nodiscard]] std::vector<JobRecord> rowsOf(std::string const& sql, Params const& params) {
    Lightweight::DataMapper mapper;
    Lightweight::SqlStatement statement{mapper.Connection()};
    statement.Prepare(sql);
    auto cursor = statement.ExecuteWithVariants(params);
    std::vector<JobRecord> rows;
    while (cursor.FetchRow()) {
        rows.push_back(rowOf(cursor.GetColumn<std::string>(1)));
    }
    return rows;
}

/// `?, ?, ?` for @p count parameters.
[[nodiscard]] std::string marks(std::size_t count) {
    std::string text;
    for (std::size_t mark = 0; mark < count; ++mark) {
        text += mark == 0 ? "?" : ", ?";
    }
    return text;
}

/// The condition @p query states, its parameters appended to @p params.
[[nodiscard]] std::string conditionOf(::morph::jobs::JobQuery const& query, Params& params) {
    std::string sql{"1 = 1"};
    if (query.principal) {
        sql += " AND principal = ?";
        params.emplace_back(*query.principal);
    }
    if (query.states) {
        // `IN ()` is not SQL everywhere, and an empty list means no row.
        sql += query.states->empty() ? " AND 1 = 0" : " AND state IN (" + marks(query.states->size()) + ")";
        for (JobState const state : *query.states) {
            params.emplace_back(static_cast<int>(state));
        }
    }
    if (query.kinds) {
        sql += " AND (1 = 0";
        for (auto const& kind : *query.kinds) {
            sql += " OR (model = ? AND action = ?)";
            params.emplace_back(kind.modelType);
            params.emplace_back(kind.actionType);
        }
        sql += ")";
    }
    if (query.schedule) {
        sql += " AND schedule = ?";
        params.emplace_back(*query.schedule);
    }
    if (query.expiredAt) {
        sql += " AND expires_at <= ?";
        params.emplace_back(millis(*query.expiredAt));
    }
    if (query.before) {
        sql += " AND (created_at < ? OR (created_at = ? AND id < ?))";
        params.emplace_back(millis(query.before->createdAt));
        params.emplace_back(millis(query.before->createdAt));
        params.emplace_back(query.before->id);
    }
    return sql;
}

}  // namespace

std::string insertJob(Lightweight::DataMapper& mapper, JobRecord const& job) {
    auto params = values(job);
    params.insert(params.begin(), Lightweight::SqlVariant{job.id});
    std::string columns{"id"};
    for (std::string_view const column : kColumns) {
        columns.append(", ").append(column);
    }
    // The rows a second insert meets are skipped, not refused, so the caller's transaction stays usable.
    if (change(mapper,
               "INSERT INTO jobs (" + columns + ") VALUES (" + marks(params.size()) + ") ON CONFLICT DO NOTHING",
               params) == 1U) {
        return job.id;
    }
    if (!job.dedupKey.empty()) {
        if (auto const present =
                firstOf<std::string>(mapper, "SELECT id FROM jobs WHERE principal = ? AND dedup_key = ?",
                                     paramsOf(job.principal, job.dedupKey))) {
            return *present;
        }
    }
    throw std::invalid_argument{"jobs: a job with the id " + job.id + " is stored already"};
}

std::string SqlJobStore::insert(JobRecord const& job) {
    Lightweight::DataMapper mapper;
    return insertJob(mapper, job);
}

std::optional<JobRecord> SqlJobStore::find(std::string_view jobId) {
    auto const rows = rowsOf("SELECT record FROM jobs WHERE id = ?", paramsOf(std::string{jobId}));
    return rows.empty() ? std::nullopt : std::optional{rows.front()};
}

void SqlJobStore::save(JobRecord const& job) {
    std::string assignments;
    for (std::string_view const column : kColumns) {
        assignments.append(assignments.empty() ? "" : ", ").append(column).append(" = ?");
    }
    auto params = values(job);
    params.emplace_back(job.id);
    Lightweight::DataMapper mapper;
    static_cast<void>(change(mapper, "UPDATE jobs SET " + assignments + " WHERE id = ?", params));
}

std::vector<JobRecord> SqlJobStore::due(DateTime now, std::span<std::string const> running, std::size_t limit) {
    auto params = paramsOf(millis(now));
    std::string sql = "SELECT j.record FROM jobs j WHERE j." + std::string{kMayStep} + " AND j.ready_at <= ?";
    if (!running.empty()) {
        sql += " AND j.id NOT IN (" + marks(running.size()) + ")";
        for (std::string const& jobId : running) {
            params.emplace_back(jobId);
        }
    }
    sql += " AND (j.lane = '' OR (NOT EXISTS (SELECT 1 FROM jobs o WHERE o.lane = j.lane AND o.id <> j.id AND o." +
           std::string{kUnfinished} +
           " AND o.begun = 1)"
           " AND (j.begun = 1 OR NOT EXISTS (SELECT 1 FROM jobs q WHERE q.lane = j.lane AND q.state = 0"
           " AND (q.created_at < j.created_at OR (q.created_at = j.created_at AND q.id < j.id))))))"
           " ORDER BY j.ready_at, j.created_at, j.id LIMIT ?";
    params.emplace_back(static_cast<long long>(limit));
    return rowsOf(sql, params);
}

std::optional<DateTime> SqlJobStore::nextReady(DateTime now) {
    Lightweight::DataMapper mapper;
    auto const next = firstOf<std::int64_t>(
        mapper, "SELECT MIN(ready_at) FROM jobs WHERE " + std::string{kMayStep} + " AND ready_at > ?",
        paramsOf(millis(now)));
    return next ? std::optional{instantOf(*next)} : std::nullopt;
}

std::vector<JobRecord> SqlJobStore::list(::morph::jobs::JobQuery const& query) {
    Params params;
    std::string const direction = query.oldestFirst ? "" : " DESC";
    std::string const sql = "SELECT record FROM jobs WHERE " + conditionOf(query, params) + " ORDER BY created_at" +
                            direction + ", id" + direction + " LIMIT ?";
    params.emplace_back(static_cast<long long>(query.limit));
    return rowsOf(sql, params);
}

std::size_t SqlJobStore::count(::morph::jobs::JobQuery const& query) {
    Params params;
    std::string const sql = "SELECT COUNT(*) FROM jobs WHERE " + conditionOf(query, params);
    Lightweight::DataMapper mapper;
    return static_cast<std::size_t>(firstOf<std::int64_t>(mapper, sql, params).value_or(0));
}

void SqlJobStore::remove(std::string_view jobId) {
    Lightweight::DataMapper mapper;
    static_cast<void>(change(mapper, "DELETE FROM jobs WHERE id = ?", paramsOf(std::string{jobId})));
}

std::vector<::morph::jobs::ScheduleState> SqlJobStore::schedules() {
    Lightweight::DataMapper mapper;
    Lightweight::SqlStatement statement{mapper.Connection()};
    auto cursor = statement.ExecuteDirect("SELECT id, last_at, paused FROM job_schedules");
    std::vector<::morph::jobs::ScheduleState> states;
    while (cursor.FetchRow()) {
        states.push_back({.id = cursor.GetColumn<std::string>(1),
                          .last = instantOf(cursor.GetColumn<std::int64_t>(2)),
                          .paused = cursor.GetColumn<std::int64_t>(3) != 0});
    }
    return states;
}

void SqlJobStore::saveSchedule(::morph::jobs::ScheduleState const& state) {
    Lightweight::DataMapper mapper;
    static_cast<void>(change(mapper,
                             "INSERT INTO job_schedules (id, last_at, paused) VALUES (?, ?, ?) ON CONFLICT (id) DO "
                             "UPDATE SET last_at = excluded.last_at, paused = excluded.paused",
                             paramsOf(state.id, millis(state.last), state.paused ? 1 : 0)));
}

}  // namespace lims
