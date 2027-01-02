// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>

#include "lims/lab/dto/overview_dto.hpp"

namespace lims {

/// @brief The operations console's reads over the samples and the results.
///
/// Its views are registered as derived from the records they are computed from, so a screen showing them refetches
/// after every write on those and no write names a view of this model. Stateless: every answer reads the database.
class LabOverviewModel {
public:
    /// @brief Counts the unfinished samples at the sites the caller can see.
    /// @param action Nothing.
    /// @return The counts; all 0 for a caller who sees no site.
    LabOverviewView execute(const GetLabOverview& action);

    /// @brief An analysis's latest measured readings at the sites the caller can see.
    /// @param action The analysis.
    /// @return The readings and the specification of the analysis's current version.
    /// @throws ValidationError when none is named; `NotFound` when there is no such analysis.
    ControlChartView execute(const GetControlChart& action);
};

}  // namespace lims

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::LabOverviewModel, "LabOverviewModel")
BRIDGE_DECLARE_ACTION(lims::LabOverviewModel, lims::GetLabOverview, "GetLabOverview", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::LabOverviewModel, lims::GetControlChart, "GetControlChart", ::morph::model::Loggable::No)
// NOLINTEND(misc-const-correctness)

/// @brief The overview keeps no state in its model: every answer reads the database.
template <>
struct morph::ui::author::ModelFacts<lims::LabOverviewModel> {
    /// @brief A shared instance is equivalent to a private one.
    static constexpr bool stateless = true;
};
