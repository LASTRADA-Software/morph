// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/core/registry.hpp>
#include <morph/jobs/jobs.hpp>
#include <morph/ui/author.hpp>
#include <morph/ui/author_jobs.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/// @file
/// @brief A screen that is a jobs list, and the `ListJobs` replies a test answers it with, for the tests of the
///        list on each front end.

namespace morph::ui::testing {

/// @brief The registry holding the screen `jobs`, a jobs list with @p options.
/// @param options The list's options.
/// @return The registry.
inline author::ScreenRegistry jobsScreens(author::JobsListOptions const& options = {}) {
    author::ScreenRegistry screens;
    auto const added = screens.add(author::screen(
        "jobs", [&options](author::Scope& screen) { return author::column({author::jobsList(screen, options)}); }));
    if (!added) {
        FAIL(added.error().message());
    }
    return screens;
}

/// @brief A job of the person `ana`, exporting orders.
/// @param id    Its id.
/// @param state Its state, a `jobs::stateName`.
/// @return The job.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the id, then the state, as every caller writes them.
inline jobs::JobView exportJob(std::string id, std::string state) {
    jobs::JobView job;
    job.id = std::move(id);
    job.model = "Orders";
    job.action = "ExportOrders";
    job.principal = "ana";
    job.state = std::move(state);
    job.createdAt = {morph::time::DateTime{}};
    return job;
}

/// @brief The reply of `ListJobs`.
/// @param jobs The jobs.
/// @param next Where the next page starts.
/// @return The JSON.
inline std::string jobsReply(std::vector<jobs::JobView> jobs, std::optional<jobs::JobPosition> next = std::nullopt) {
    return model::ActionTraits<jobs::ListJobs>::resultToJson(
        jobs::JobList{.jobs = std::move(jobs), .next = std::move(next)});
}

}  // namespace morph::ui::testing
