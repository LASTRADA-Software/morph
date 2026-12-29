// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Lightweight/DataMapper/DataMapper.hpp>
#include <cstddef>
#include <morph/jobs/job_store.hpp>
#include <morph/util/datetime.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// @file
/// The jobs of this application, kept in its database: `morph::jobs::IJobStore` over the table `jobs`, and the insert
/// an action uses to queue a job in the transaction of its own write.

namespace lims {

/// @brief Queues @p job in the caller's transaction, or nothing when a row with its principal and its non-empty
///        `dedupKey` is there.
///
/// The server finds the row at its next poll after the commit.
/// @param mapper The caller's mapper.
/// @param job The row, as `morph::jobs::prepare` makes it.
/// @return The id of the row that is there now.
/// @throws std::exception when a row with this id is there and is not that row.
std::string insertJob(Lightweight::DataMapper& mapper, ::morph::jobs::JobRecord const& job);

/// @brief The jobs in the default database.
///
/// A row is kept whole, as JSON, beside the columns the store is asked by. Each call opens a connection for its own
/// duration, as every model here does, so it may be used from any thread.
class SqlJobStore final : public ::morph::jobs::IJobStore {
public:
    std::string insert(::morph::jobs::JobRecord const& job) override;
    [[nodiscard]] std::optional<::morph::jobs::JobRecord> find(std::string_view jobId) override;
    void save(::morph::jobs::JobRecord const& job) override;
    [[nodiscard]] std::vector<::morph::jobs::JobRecord> due(::morph::time::DateTime now,
                                                            std::span<std::string const> running,
                                                            std::size_t limit) override;
    [[nodiscard]] std::optional<::morph::time::DateTime> nextReady(::morph::time::DateTime now) override;
    [[nodiscard]] std::vector<::morph::jobs::JobRecord> list(::morph::jobs::JobQuery const& query) override;
    [[nodiscard]] std::size_t count(::morph::jobs::JobQuery const& query) override;
    void remove(std::string_view jobId) override;
    [[nodiscard]] std::vector<::morph::jobs::ScheduleState> schedules() override;
    void saveSchedule(::morph::jobs::ScheduleState const& state) override;
};

}  // namespace lims
