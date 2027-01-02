// SPDX-License-Identifier: Apache-2.0

#include "lab_screens.hpp"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "lims_screens.hpp"

namespace lims::screens {

namespace {

namespace ui = morph::ui::author;

// One lab screen: its id, its title's catalogue key and English text, and its builder.
struct LabEntry {
    std::string_view id;
    std::string_view titleKey;
    std::string_view title;
    ui::Screen (*make)() = nullptr;
};

constexpr std::array<LabEntry, 11> kLab{{
    {.id = kLabConsole, .titleKey = "lims.lab.console.title", .title = "Lab overview", .make = &labConsoleScreen},
    {.id = kLabSamples, .titleKey = "lims.lab.samples.title", .title = "Samples", .make = &labSamplesScreen},
    {.id = kLabReceipt, .titleKey = "lims.lab.receipt.title", .title = "Receive samples", .make = &labReceiptScreen},
    {.id = kLabResultEntry,
     .titleKey = "lims.lab.resultEntry.title",
     .title = "Result entry",
     .make = &labResultEntryScreen},
    {.id = kLabReview, .titleKey = "lims.lab.review.title", .title = "Review and approval", .make = &labReviewScreen},
    {.id = kLabAudit, .titleKey = "lims.lab.audit.title", .title = "Audit trail", .make = &labAuditScreen},
    {.id = kLabESignature,
     .titleKey = "lims.lab.esignature.title",
     .title = "E-signature",
     .make = &labESignatureScreen},
    {.id = kLabInstruments,
     .titleKey = "lims.lab.instruments.title",
     .title = "Instruments",
     .make = &labInstrumentsScreen},
    {.id = kLabPlates, .titleKey = "lims.lab.plates.title", .title = "Plates", .make = &labPlatesScreen},
    {.id = kLabStability,
     .titleKey = "lims.lab.stability.title",
     .title = "Stability studies",
     .make = &labStabilityScreen},
    {.id = kLabStabilityStudy,
     .titleKey = "lims.lab.stabilityStudy.title",
     .title = "New stability study",
     .make = &labStabilityStudyScreen},
}};

}  // namespace

void addLabScreens(ui::ScreenRegistry& screens, std::vector<ListedScreen>& listed) {
    for (LabEntry const& entry : kLab) {
        listed.push_back({.id = std::string{entry.id},
                          .module = "lab",
                          .title = ui::t(std::string{entry.titleKey}, std::string{entry.title}),
                          .registered = screens.add(entry.make())});
    }
}

std::vector<std::string_view> labScreenIds() {
    std::vector<std::string_view> ids;
    ids.reserve(std::size(kLab));
    for (LabEntry const& entry : kLab) {
        ids.push_back(entry.id);
    }
    return ids;
}

}  // namespace lims::screens
