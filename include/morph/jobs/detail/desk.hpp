// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../../session/session.hpp"
#include "../job_store.hpp"

/// @file
/// @brief What a backend gives the actions of `morph.Jobs`. Specified in `docs/spec/core/jobs.md`.

namespace morph::jobs::detail {

class Runner;

/// @brief The record name of `JobView`.
inline constexpr std::string_view kJobRecord = "Morph_Job";
/// @brief The record name of `ScheduleView`.
inline constexpr std::string_view kScheduleRecord = "Morph_Schedule";

/// @brief A backend's jobs, as the model `Jobs` reaches them.
struct Desk {
    /// @brief What `operated` answers with: the kinds the caller operates, or why the question failed.
    using Kinds = std::function<void(std::expected<std::vector<JobKind>, std::exception_ptr>)>;

    /// @brief The backend's runner.
    std::weak_ptr<Runner> runner;
    /// @brief Asks which of some kinds of job a caller operates, for the answer to be called once, on any thread;
    ///        empty: nobody operates any.
    std::function<void(::morph::session::Context caller, std::vector<JobKind> kinds, Kinds answer)> operated;
};

/// @brief That a job or a schedule changed, for the backend to tell those who may see it.
struct Notice {
    /// @brief The record: `Morph_Job` or `Morph_Schedule`.
    std::string_view record;
    /// @brief Its id.
    std::string id;
    /// @brief The job's principal; absent for a schedule, which only operators see.
    std::optional<std::string> principal;
    /// @brief Its action, whose operators are told.
    JobKind kind;
    /// @brief Whether it is new, so that a list which does not hold it is out of date too.
    bool appeared = false;
};

}  // namespace morph::jobs::detail
