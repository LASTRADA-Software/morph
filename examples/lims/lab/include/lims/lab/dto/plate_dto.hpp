// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <glaze/glaze.hpp>
#include <morph/core/records.hpp>
#include <morph/util/datetime.hpp>
#include <string>
#include <vector>

#include "lims/lab/core/plate_template.hpp"
#include "lims/lab/core/types.hpp"
#include "lims/org/authorization/declared_guard.hpp"
#include "lims/org/core/types.hpp"

/// @file
/// Plate layouts. A layout is edited on the screen and saved whole, naming the version it was edited from: a save made
/// from an older version than the stored one is refused, so nobody's layout is overwritten unseen.

namespace lims {

/// @brief The longest assay name a plate takes, in bytes.
inline constexpr std::size_t kMaxAssayBytes = 128;

/// @brief One sample in one well, as a save names it.
struct PlatePlacement {
    /// @brief The well's name, such as `B3`.
    std::string well;
    /// @brief The sample.
    SampleId sampleId;
};

/// @brief One sample in one well, as a plate shows it.
struct PlateWellView {
    /// @brief The well's name.
    std::string well;
    /// @brief The sample.
    SampleId sampleId;
    /// @brief The sample's reference.
    std::string reference;
};

/// @brief One plate and its layout.
struct PlateView {
    /// @brief The plate's id.
    PlateId id;
    /// @brief The site it is prepared at.
    SiteId siteId;
    /// @brief The code on its label, `PL-` and its id.
    std::string code;
    /// @brief The assay it is laid out for.
    std::string assay;
    /// @brief The layout's version, which a save names.
    std::int64_t version = 1;
    /// @brief Who saved that version.
    std::string savedBy;
    /// @brief When.
    ::morph::time::Timestamp savedAt;
    /// @brief The samples, in plate order.
    std::vector<PlateWellView> wells;
};

/// @brief Creates an empty plate at a site.
struct CreatePlate {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The site.
    SiteId siteId;
    /// @brief The assay.
    std::string assay;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the request is well-formed.
    /// @return `true` when a site and an assay of 1 to 128 bytes are given.
    [[nodiscard]] bool validate() const noexcept {
        return siteId.hasValue() && !assay.empty() && assay.size() <= kMaxAssayBytes;
    }
};

/// @brief Replaces a plate's whole layout.
///
/// Refused with `lims.plate.changed` when the plate was saved after `baseVersion`, and with
/// `lims.plate.sampleUnavailable` when a sample the stored layout does not hold is not in progress at the plate's
/// site. A sample already on the plate may stay whatever became of it.
struct SavePlateLayout {
    using guard = ::lims::DeclaredRuleGuard;

    /// @brief The plate.
    PlateId plateId;
    /// @brief The version this layout was edited from.
    std::int64_t baseVersion = 0;
    /// @brief Every sample on the plate; a stored one that is not here is taken off.
    std::vector<PlatePlacement> placements;

    /// @brief Sent by its button, never per keystroke.
    static constexpr bool explicitSubmit = true;

    /// @brief Whether the layout is well-formed.
    /// @return `true` when a plate and a version are named, every placement names a sample and a well the template
    ///         leaves for samples, and no well and no sample appears twice.
    [[nodiscard]] bool validate() const {
        if (!plateId.hasValue() || baseVersion < 1 || placements.size() > plate::kWellCount) {
            return false;
        }
        for (std::size_t at = 0; at < placements.size(); ++at) {
            PlatePlacement const& one = placements[at];
            if (!one.sampleId.hasValue() || !plate::takesSample(one.well)) {
                return false;
            }
            for (std::size_t before = 0; before < at; ++before) {
                if (placements[before].well == one.well || placements[before].sampleId == one.sampleId) {
                    return false;
                }
            }
        }
        return true;
    }
};

/// @brief Lists the plates of the sites the caller can see, newest first.
struct ListPlates {
    /// @brief Always ready: the listing takes no arguments.
    /// @return `true`.
    [[nodiscard]] static bool validate() noexcept { return true; }
};

/// @brief The plates.
struct ListPlatesResult {
    /// @brief The plates, newest first.
    std::vector<PlateView> plates;
};

/// @brief Reads one plate.
struct GetPlate {
    /// @brief The plate.
    PlateId plateId;

    /// @brief Whether a plate is named.
    /// @return `true` when it is.
    [[nodiscard]] bool validate() const noexcept { return plateId.hasValue(); }
};

}  // namespace lims

BRIDGE_REGISTER_RECORD(lims::PlateView, "Lims_Plate")
