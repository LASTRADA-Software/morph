// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>

#include "lims/lab/dto/stability_dto.hpp"

namespace lims {

/// @brief Stability studies, their planned pulls and their tests.
///
/// A study is created whole by one action in one transaction, so a wizard keeps its steps in its own state and the
/// database never holds half a study. Stateless: every answer reads the database.
class StabilityModel {
public:
    /// @brief Creates a study with every pull and test it plans.
    /// @param action The study.
    /// @return It as stored.
    /// @throws ValidationError for a malformed study, or (`lims.stability.containers`) when its pulls take more
    ///         containers than are set aside; `NotFound` when a test names no analysis there is.
    StabilityStudyView execute(const CreateStabilityStudy& action);

    /// @brief Records that the caller took a pull now.
    /// @param action The pull.
    /// @return It as it now is.
    /// @throws ValidationError when none is named; `NotFound` when there is no such pull; `IllegalTransition` when it
    ///         was taken already.
    StabilityPullView execute(const RecordStabilityPull& action);

    /// @brief The studies of the sites the caller can see.
    /// @param action Nothing.
    /// @return The studies, newest first.
    ListStabilityStudiesResult execute(const ListStabilityStudies& action);

    /// @brief A study's pulls.
    /// @param action The study.
    /// @return Its pulls, by due day and then by condition.
    /// @throws ValidationError when none is named; `NotFound` when the caller can see no such study.
    ListStabilityPullsResult execute(const ListStabilityPulls& action);
};

}  // namespace lims

// Each action's declared rule must be visible wherever the action is executed: the guard the action names judges it.
#include "lims/lab/authorization/lab_authorization.hpp"

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::StabilityModel, "StabilityModel")
BRIDGE_DECLARE_ACTION(lims::StabilityModel, lims::CreateStabilityStudy, "CreateStabilityStudy")
BRIDGE_REGISTER_EFFECTS(lims::CreateStabilityStudy, ::morph::effects::changes<lims::StabilityStudyView>,
                        ::morph::effects::changes<lims::StabilityPullView>)
// A taken pull also moves its study's count and next due day.
BRIDGE_DECLARE_ACTION(lims::StabilityModel, lims::RecordStabilityPull, "RecordStabilityPull")
BRIDGE_REGISTER_EFFECTS(lims::RecordStabilityPull, ::morph::effects::updates<lims::StabilityPullView>,
                        ::morph::effects::changes<lims::StabilityStudyView>)
BRIDGE_DECLARE_ACTION(lims::StabilityModel, lims::ListStabilityStudies, "ListStabilityStudies",
                      ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::StabilityModel, lims::ListStabilityPulls, "ListStabilityPulls",
                      ::morph::model::Loggable::No)
// NOLINTEND(misc-const-correctness)

/// @brief Studies keep no state in their model: every answer reads the database.
template <>
struct morph::ui::author::ModelFacts<lims::StabilityModel> {
    /// @brief A shared instance is equivalent to a private one.
    static constexpr bool stateless = true;
};
