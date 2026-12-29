// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/jobs/jobs_config.hpp>

/// @file
/// What the server does by itself: the billing schedule, and the store the server's jobs live in.

namespace lims::app {

/// @brief The server's jobs: kept in the database, with `StartDueBillingRuns` once a day at 00:05 UTC as the schedule
///        principal.
///
/// A day the server was down is made up when it is back, by one start that finds every company due.
/// @return The configuration, for `ServerConfig::jobs`.
[[nodiscard]] ::morph::jobs::JobsConfig jobsConfig();

}  // namespace lims::app
