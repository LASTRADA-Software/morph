// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <morph/core/records.hpp>
#include <morph/util/datetime.hpp>
#include <string>
#include <vector>

#include "lims/lab/core/types.hpp"
#include "lims/lab/dto/analysis_dto.hpp"
#include "lims/lab/dto/result_dto.hpp"
#include "lims/lab/dto/sample_dto.hpp"
#include "lims/org/core/types.hpp"
#include "lims/org/dto/company_dto.hpp"
#include "lims/org/dto/role_dto.hpp"

/// @file
/// What the operations console reads: the work at hand counted by state, and an analysis's recent readings against
/// its specification. Neither is stored. Each is computed from the samples and results, so a write on those is a
/// change of these.

namespace lims {

/// @brief The most readings `GetControlChart` answers.
inline constexpr std::size_t kControlChartPoints = 20;

/// @brief Counts the samples at the sites the caller can see.
struct GetLabOverview {
    /// @brief Always ready: it takes no arguments.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

/// @brief The samples not yet finished, by state, and the findings on them.
struct LabOverviewView {
    /// @brief Registered and not yet received.
    std::int64_t registered = 0;
    /// @brief Received, with no work started.
    std::int64_t received = 0;
    /// @brief Being worked.
    std::int64_t inProgress = 0;
    /// @brief Waiting for verification.
    std::int64_t toBeVerified = 0;
    /// @brief Results outside their specification on samples not yet published.
    std::int64_t outOfSpec = 0;
};

/// @brief Reads an analysis's latest readings at the sites the caller can see.
struct GetControlChart {
    /// @brief The analysis.
    AnalysisId analysisId;

    /// @brief Whether an analysis is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return analysisId.hasValue(); }
};

/// @brief One reading of a control chart.
struct ControlChartPoint {
    /// @brief The result.
    ResultId resultId;
    /// @brief The reference of its sample.
    std::string reference;
    /// @brief The reading.
    Concentration value;
    /// @brief Whether it was outside the specification it was captured under.
    bool outOfSpec = false;
    /// @brief When it was captured.
    ::morph::time::Timestamp capturedAt;
};

/// @brief An analysis's latest readings against its current specification.
struct ControlChartView {
    /// @brief The analysis's name.
    std::string name;
    /// @brief The lower limit of its current version; empty without one.
    Concentration specLow;
    /// @brief The upper limit of its current version; empty without one.
    Concentration specHigh;
    /// @brief At most `kControlChartPoints` measured readings, oldest first.
    std::vector<ControlChartPoint> points;
};

}  // namespace lims

BRIDGE_REGISTER_RECORD(
    lims::LabOverviewView, "Lims_LabOverview", ::morph::record::keyless,
    ::morph::record::derivedFrom<lims::SampleView, lims::ResultView, lims::SiteView, lims::RoleAssignmentView>)
BRIDGE_REGISTER_RECORD(lims::ControlChartView, "Lims_ControlChart", ::morph::record::keyless,
                       ::morph::record::derivedFrom<lims::AnalysisVersionView, lims::SampleView, lims::ResultView,
                                                    lims::SiteView, lims::RoleAssignmentView>)
