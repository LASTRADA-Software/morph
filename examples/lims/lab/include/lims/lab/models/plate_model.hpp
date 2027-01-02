// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/core/effects.hpp>
#include <morph/core/registry.hpp>
#include <morph/ui/author.hpp>

#include "lims/lab/dto/plate_dto.hpp"

namespace lims {

/// @brief Plate layouts, each saved whole.
///
/// A screen edits a layout in its own state and sends all of it with the version it started from. The save moves the
/// version only if it is still that one, so of two people who edited the same version one is stored and the other is
/// told who was first, and no layout is ever a mix of both. Stateless: every answer reads the database.
class PlateModel {
public:
    /// @brief Creates an empty plate.
    /// @param action The site and the assay.
    /// @return It, at version 1.
    /// @throws ValidationError for a malformed request.
    PlateView execute(const CreatePlate& action);

    /// @brief Replaces a plate's layout.
    /// @param action The plate, the version it was edited from and the whole layout.
    /// @return The plate as it now is, one version on.
    /// @throws ValidationError for a malformed layout; `NotFound` when there is no such plate; `Conflict`
    ///         (`lims.plate.changed`) when the plate was saved after that version, and
    ///         (`lims.plate.sampleUnavailable`) when a newly placed sample is not in progress at the plate's site.
    PlateView execute(const SavePlateLayout& action);

    /// @brief The plates of the sites the caller can see.
    /// @param action Nothing.
    /// @return The plates, newest first.
    ListPlatesResult execute(const ListPlates& action);

    /// @brief One plate.
    /// @param action The plate.
    /// @return It.
    /// @throws ValidationError when none is named; `NotFound` when the caller can see no such plate.
    PlateView execute(const GetPlate& action);
};

}  // namespace lims

// Each action's declared rule must be visible wherever the action is executed: the guard the action names judges it.
#include "lims/lab/authorization/lab_authorization.hpp"

// The declaration macros declare a non-const status object each.
// NOLINTBEGIN(misc-const-correctness)
BRIDGE_DECLARE_MODEL(lims::PlateModel, "PlateModel")
BRIDGE_DECLARE_ACTION(lims::PlateModel, lims::CreatePlate, "CreatePlate")
BRIDGE_REGISTER_EFFECTS(lims::CreatePlate, ::morph::effects::changes<lims::PlateView>)
// A save answers the plate as it now is, so a screen showing it needs no second read.
BRIDGE_DECLARE_ACTION(lims::PlateModel, lims::SavePlateLayout, "SavePlateLayout")
BRIDGE_REGISTER_EFFECTS(lims::SavePlateLayout, ::morph::effects::updates<lims::PlateView>)
BRIDGE_DECLARE_ACTION(lims::PlateModel, lims::ListPlates, "ListPlates", ::morph::model::Loggable::No)
BRIDGE_DECLARE_ACTION(lims::PlateModel, lims::GetPlate, "GetPlate", ::morph::model::Loggable::No)
// NOLINTEND(misc-const-correctness)

/// @brief Plates keep no state in their model: every answer reads the database.
template <>
struct morph::ui::author::ModelFacts<lims::PlateModel> {
    /// @brief A shared instance is equivalent to a private one.
    static constexpr bool stateless = true;
};
