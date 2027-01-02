// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <morph/ui/author.hpp>
#include <string_view>
#include <vector>

#include "lims_screens.hpp"

/// @file
/// The lab module's screens, registered by `lims::screens::bundle()`. Each reads through the lab's queries and writes
/// through `SampleModel`'s actions; none keeps records of its own.

namespace lims::screens {

/// @brief Every sample the caller can see, in a table the engine sorts, filters and pages on the server.
inline constexpr std::string_view kLabSamples = "lims.lab.samples";

/// @brief Sample receipt at the bench: scan a reference, then receive or reject that sample.
inline constexpr std::string_view kLabReceipt = "lims.lab.receipt";

/// @brief Result entry: the samples in progress beside the chosen one's capture form and results.
inline constexpr std::string_view kLabResultEntry = "lims.lab.resultEntry";

/// @brief Review and approval: the samples awaiting verification beside the chosen one's results.
inline constexpr std::string_view kLabReview = "lims.lab.review";

/// @brief The audit trail: a sample's history, reconstructed from the journal.
inline constexpr std::string_view kLabAudit = "lims.lab.audit";

/// @brief The e-signature: signing a record on `SigningModel`, and setting the signing password.
inline constexpr std::string_view kLabESignature = "lims.lab.esignature";

/// @brief The instruments beside the chosen one's record: its details, its bookings and its log.
inline constexpr std::string_view kLabInstruments = "lims.lab.instruments";

/// @brief The stability studies beside the chosen one's pulls.
inline constexpr std::string_view kLabStability = "lims.lab.stability";

/// @brief Setting up a stability study, step by step.
inline constexpr std::string_view kLabStabilityStudy = "lims.lab.stabilityStudy";

/// @brief The assay plates, and laying samples out on the chosen one.
inline constexpr std::string_view kLabPlates = "lims.lab.plates";

/// @brief The laboratory at a glance: what waits where, the instruments, and a control chart.
inline constexpr std::string_view kLabConsole = "lims.lab.console";

/// @brief The sample list.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labSamplesScreen();

/// @brief Sample receipt.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labReceiptScreen();

/// @brief Result entry.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labResultEntryScreen();

/// @brief Review and approval.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labReviewScreen();

/// @brief The audit trail.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labAuditScreen();

/// @brief The e-signature.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labESignatureScreen();

/// @brief The instruments.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labInstrumentsScreen();

/// @brief The stability studies.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labStabilityScreen();

/// @brief Setting up a stability study.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labStabilityStudyScreen();

/// @brief The assay plates.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labPlatesScreen();

/// @brief The laboratory at a glance.
/// @return The screen.
[[nodiscard]] morph::ui::author::Screen labConsoleScreen();

/// @brief Registers the lab module's screens and lists them for the bundle.
/// @param screens The registry the screens are added to.
/// @param listed The list the bundle's catalog entries are built from; the module's screens are appended to it.
void addLabScreens(morph::ui::author::ScreenRegistry& screens, std::vector<ListedScreen>& listed);

/// @brief The ids of the lab module's screens, in the order `addLabScreens` registers them.
/// @return The ids.
[[nodiscard]] std::vector<std::string_view> labScreenIds();

}  // namespace lims::screens
