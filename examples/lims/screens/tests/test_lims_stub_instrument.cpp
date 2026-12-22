// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "stub_harness.hpp"

using lims::screens::stub::testing::StubScreen;

namespace {

constexpr char const* kScreen = "lims.stub.instrument";

// The overflow menu's entries, by their place in it; a separator stands before taking it out of service.
constexpr std::size_t kRecordCalibration = 0;
constexpr std::size_t kTakeOutOfService = 4;

// The overflow: the head's own menu on expanded, the page's after the large buttons on compact.
void chooseMore(StubScreen& screen, std::size_t entry) {
    auto menu = screen.find("Menu", "head_menu");
    if (!menu) {
        menu = screen.find("Menu", "more");
    }
    if (!menu) {
        throw std::runtime_error{"no overflow menu is mounted"};
    }
    screen.backend().chooseMenuEntry(*menu, std::vector<std::size_t>{entry});
}

}  // namespace

TEST_CASE("instrument, expanded: the head's status and actions, the overflow menu and the record's tabs",
          "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.requireNoProblems();
    // The breadcrumb is the head's eyebrow, above the title.
    CHECK(screen.text("head_eyebrow") == "Instruments › EQ-0142");
    CHECK_FALSE(screen.shows("Text", "head_subtitle"));
    // The title is drawn in the headline role, one step above a page's heading.
    CHECK(screen.prop("Text", "shell_title", "role") == "Headline");
    CHECK(screen.prop("Badge", "head_status_0", "text") == "In service");
    CHECK(screen.prop("Badge", "head_status_1", "text") == "Qualified: IQ, OQ, PQ");
    CHECK(screen.prop("Badge", "head_status_2", "text") == "Calibration due 27-Oct-2026, in 3 days");
    CHECK(screen.shows("Button", "head_action_maintenance"));
    CHECK(screen.shows("Button", "head_action_book"));
    // The overflow is the head's own menu, after its actions, and not in the page.
    CHECK(screen.prop("Menu", "head_menu", "items") ==
          "[Record calibration…,Print equipment label,Export history (PDF),;separator,"
          "Take out of service…;description=needs reason]");
    CHECK_FALSE(screen.find("Menu", "more").has_value());
    CHECK(screen.find("Tabs", "tabs").has_value());
    // The strip sits in the head's white block: it spans the page on the `bar` surface, its tabs inset by a step.
    CHECK(screen.prop("Tabs", "tabs", "inset") == "4");
    CHECK(screen.prop("Tabs", "tabs", "stripSurface") == "bar");
    CHECK(screen.shows("Panel", "details"));
    // The details' captions take the design's 17-unit column.
    CHECK(screen.backend().find("KeyValue", "captionWidth", "17").has_value());
    // The overview's cards sit 12 px apart, across and down.
    CHECK(screen.prop("Row", "overview", "gap") == "3");
    CHECK(screen.prop("Column", "overview-main", "gap") == "3");
    CHECK(screen.prop("Column", "overview-side", "gap") == "3");
    CHECK(screen.find("Column", "qualification").has_value());
    CHECK(screen.prop("Progress", "booking-elapsed", "value") == "0.29");
}

TEST_CASE("instrument, expanded: taking it out of service asks a reason and changes its status",
          "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    chooseMore(screen, kTakeOutOfService);
    REQUIRE(screen.waitFor([&screen] { return screen.find("TextInput", "service-reason").has_value(); }));
    CHECK(screen.prop("Button", "action_takeOut", "enabled") == "false");
    screen.edit("service-reason", "pump pressure unstable");
    REQUIRE(screen.waitFor([&screen] { return screen.prop("Button", "action_takeOut", "enabled") != "false"; }));
    screen.click("action_takeOut");
    CHECK(screen.waitFor([&screen] { return screen.prop("Badge", "head_status_0", "text") == "Out of service"; }));
    CHECK_FALSE(screen.find("TextInput", "service-reason").has_value());
    CHECK(screen.backend()
              .find("Text", "text", "Taken out of service: pump pressure unstable. By A. Meyer.")
              .has_value());
    CHECK_FALSE(screen.shows("Button", "head_action_book"));
    screen.requireNoProblems();
}

TEST_CASE("instrument, expanded: recording a calibration clears the one that was due", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    chooseMore(screen, kRecordCalibration);
    REQUIRE(screen.waitFor([&screen] { return screen.find("TextInput", "log-note").has_value(); }));
    screen.edit("log-note", "Wavelength accuracy and flow rate verified");
    REQUIRE(screen.waitFor([&screen] { return screen.prop("Button", "action_log", "enabled") != "false"; }));
    screen.click("action_log");
    CHECK(screen.waitFor(
        [&screen] { return screen.prop("Badge", "head_status_2", "text") == "Calibrated 24-Oct-2026"; }));
    CHECK(screen.backend()
              .find("Text", "text", "Calibration recorded: Wavelength accuracy and flow rate verified. By A. Meyer.")
              .has_value());
    screen.requireNoProblems();
}

TEST_CASE("instrument, compact: stacked sections, actions in the page, the sections folded", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "compact"};
    screen.requireNoProblems();
    CHECK(screen.text("head_eyebrow") == "EQ-0142");
    CHECK(screen.prop("Badge", "head_status_2", "text") == "Calibration due in 3 days");
    CHECK_FALSE(screen.shows("Button", "head_action_book"));
    CHECK(screen.shows("Button", "book"));
    // The actions row sits in a `bar` column with the strip, which is inset too.
    CHECK(screen.backend().find("Column", "surface", "bar").has_value());
    CHECK(screen.prop("Tabs", "tabs", "inset") == "4");
    CHECK(screen.shows("Button", "maintenance"));
    // Book, Log maintenance and the menu sit 8 px apart.
    CHECK(screen.prop("Row", "actions", "gap") == "2");
    // Compact hides the head's menu entries, so the head draws no menu and the page's follows the large buttons.
    CHECK_FALSE(screen.find("Menu", "head_menu").has_value());
    CHECK(screen.find("Menu", "more").has_value());
    CHECK(screen.prop("KeyValue", "details", "captions") == "Above");
    CHECK(screen.prop("KeyValue", "details", "items")
              .value_or(std::string{})
              .contains("Serial number:[DEAB-902114;mono]"));
    CHECK(screen.prop("Panel", "booking-section", "collapsed") == "false");
    CHECK(screen.prop("Panel", "qualification-section", "collapsed") == "true");
    CHECK(screen.prop("Panel", "events-section", "title") == "Recent events · 3");

    // A panel reports that it is collapsed, so opening the closed section turns the open flag on.
    auto const qualification = screen.find("Panel", "qualification-section");
    REQUIRE(qualification.has_value());
    screen.backend().togglePanel(qualification.value_or(0));
    CHECK(screen.waitFor([&screen] { return screen.prop("Panel", "qualification-section", "collapsed") == "false"; }));
    screen.backend().togglePanel(qualification.value_or(0));
    CHECK(screen.waitFor([&screen] { return screen.prop("Panel", "qualification-section", "collapsed") == "true"; }));

    screen.click("maintenance");
    REQUIRE(screen.waitFor([&screen] { return screen.find("TextInput", "log-note").has_value(); }));
    screen.edit("log-note", "Seals replaced");
    REQUIRE(screen.waitFor([&screen] { return screen.prop("Button", "action_log", "enabled") != "false"; }));
    screen.click("action_log");
    CHECK(
        screen.waitFor([&screen] { return screen.prop("Panel", "events-section", "title") == "Recent events · 4"; }));
    screen.requireNoProblems();
}
