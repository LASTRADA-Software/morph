// SPDX-License-Identifier: Apache-2.0

#include "stub_screens.hpp"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "lims_screens.hpp"

namespace lims::screens {

namespace {

// One stub screen: its id, its title in the navigator and its builder.
struct StubEntry {
    std::string_view id;
    std::string_view title;
    morph::ui::author::Screen (*make)() = nullptr;
};

constexpr std::array<StubEntry, 10> kStubs{{
    {.id = "lims.stub.esignature", .title = "E-signature", .make = &stub::eSignatureScreen},
    {.id = "lims.stub.receipt", .title = "Sample receipt", .make = &stub::receiptScreen},
    {.id = "lims.stub.instrument", .title = "Instrument record", .make = &stub::instrumentScreen},
    {.id = "lims.stub.audit", .title = "Audit trail", .make = &stub::auditScreen},
    {.id = "lims.stub.samples", .title = "Sample list", .make = &stub::samplesScreen},
    {.id = "lims.stub.stability", .title = "Stability study setup", .make = &stub::stabilityScreen},
    {.id = "lims.stub.plate", .title = "Plate layout", .make = &stub::plateScreen},
    {.id = "lims.stub.results", .title = "Result entry", .make = &stub::resultsScreen},
    {.id = "lims.stub.review", .title = "Review and approval", .make = &stub::reviewScreen},
    {.id = "lims.stub.console", .title = "Lab operations console", .make = &stub::consoleScreen},
}};

}  // namespace

void addStubScreens(morph::ui::author::ScreenRegistry& screens, std::vector<ListedScreen>& listed) {
    for (StubEntry const& entry : kStubs) {
        listed.push_back({.id = std::string{entry.id},
                          .module = "stub",
                          .title = morph::ui::author::Handle<std::string>{std::string{entry.title}},
                          .registered = screens.add(entry.make())});
    }
}

std::vector<std::string_view> stubScreenIds() {
    std::vector<std::string_view> ids;
    for (StubEntry const& entry : kStubs) {
        ids.push_back(entry.id);
    }
    return ids;
}

std::string_view stubNavigation() {
    return R"(,
  "state": { "awaitingReview": { "init": 4 }, "instrumentsOnHold": { "init": 1 } },
  "navigation": [
    { "screen": "lims.stub.review", "text": { "fn": "format", "args": [ "{0}", { "ref": "awaitingReview" } ] },
      "tone": "info", "visible": { "fn": "ne", "args": [ { "ref": "awaitingReview" }, 0 ] } },
    { "screen": "lims.stub.instrument", "text": { "fn": "format", "args": [ "{0}", { "ref": "instrumentsOnHold" } ] },
      "tone": "warn", "visible": { "fn": "ne", "args": [ { "ref": "instrumentsOnHold" }, 0 ] } } ])";
}

}  // namespace lims::screens
