// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/ui/author.hpp>
#include <string_view>
#include <vector>

#include "lims_screens.hpp"

/// @file
/// The stub screens: laboratory screens drawn from the mockups in `design/mockups/stub`, on sample data. Each keeps
/// its records in its own state and calls no model, so what a person does on one changes nothing in the lab.

namespace lims::screens {

/// @brief Registers the stub screens and lists them for the bundle, as the module `stub`.
/// @param screens The registry the screens are added to.
/// @param listed The list the bundle's catalog entries are built from; the stub screens are appended to it.
void addStubScreens(morph::ui::author::ScreenRegistry& screens, std::vector<ListedScreen>& listed);

/// @brief The ids of the stub screens, in the order `addStubScreens` registers them.
/// @return The ids.
[[nodiscard]] std::vector<std::string_view> stubScreenIds();

/// @brief The app document's members for the stub screens: the sample counts the navigator shows on the review and
///        instrument entries. For `addApplicationDocument`, in a bundle that registers these screens.
/// @return JSON members, each led by a comma.
[[nodiscard]] std::string_view stubNavigation();

namespace stub {

/// @brief The e-signature dialog that approves a worksheet.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen eSignatureScreen();

/// @brief Sample receipt at the bench: scan, check, receive, next.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen receiptScreen();

/// @brief An instrument's record, with its status, tabs and actions.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen instrumentScreen();

/// @brief The audit trail, its facets beside a read-only table.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen auditScreen();

/// @brief The sample list, a dense table with bulk actions over the selected rows.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen samplesScreen();

/// @brief Setting up a stability study, its conditions × timepoints grid beside a live summary.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen stabilityScreen();

/// @brief A 96-well plate's layout, samples dragged into wells or filled into the selected ones.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen plateScreen();

/// @brief Result entry on a worksheet, each change asked for its reason.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen resultsScreen();

/// @brief Review and approval, the queue beside the worksheet under review.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen reviewScreen();

/// @brief The lab operations console, its dashboard and worklist beside a sample pane.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen consoleScreen();

}  // namespace stub

}  // namespace lims::screens
