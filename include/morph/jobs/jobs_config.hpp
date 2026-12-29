// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <chrono>
#include <cstddef>
#include <memory>
#include <vector>

#include "../core/executor.hpp"
#include "../ui/file_store.hpp"
#include "job_store.hpp"
#include "morph/export.hpp"
#include "schedule.hpp"

/// @file
/// @brief `morph::jobs::JobsConfig`: what makes a backend run jobs.
///
/// Specified in `docs/spec/core/jobs.md`.

namespace morph::jobs {

/// @brief What a backend needs to run jobs: `ServerConfig::jobs`, or `LocalBackend::setJobs`.
struct JobsConfig {
    /// @brief Where the jobs are kept. Required.
    std::shared_ptr<IJobStore> store;
    /// @brief The jobs the clock starts; no two with one id.
    std::vector<Schedule> schedules;
    /// @brief Where the files that jobs return are kept; it must keep them (`IFileStore::keepsFiles`). Required when a
    ///        registered job returns a `File`. The server's UI service serves them when it has the same store.
    std::shared_ptr<::morph::ui::IFileStore> files;
    /// @brief The rules of the zones the schedules name; null: `systemZones()`.
    std::shared_ptr<IZoneRules const> zones;
    /// @brief Where the store's calls run, one at a time; null: the backend's worker pool.
    std::shared_ptr<::morph::exec::IExecutor> storeWork;
    /// @brief The most steps that run at once, over all jobs: 1 to 64. Keep it below the number of worker threads.
    std::size_t maxRunning = 2;
    /// @brief The most unfinished jobs a principal may have when it starts one more, at least 1. Only starts are
    /// refused.
    std::size_t maxUnfinishedPerPrincipal = 20;
    /// @brief The most ended jobs kept for one principal, at least 1; past it the oldest is removed.
    std::size_t maxKeptPerPrincipal = 200;
    /// @brief How often the store is asked for work nobody announced: 10 ms to 60 s.
    std::chrono::milliseconds pollInterval{1'000};
    /// @brief How long after a shutdown began a repeatable step still running is asked to stop: 0 to 60 s.
    std::chrono::milliseconds shutdownGrace{5'000};

    /// @brief Refuses a configuration a backend must not run with.
    /// @throws std::invalid_argument naming the member that is null or out of its range, or the schedule and what is
    ///         wrong with it.
    MORPH_API void validate() const;
};

}  // namespace morph::jobs
