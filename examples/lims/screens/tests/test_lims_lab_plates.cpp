// SPDX-License-Identifier: Apache-2.0
//
// The plate screen on the screen harness, over the rung's test database: samples in progress are placed by dragging,
// filling and the keyboard, and the layout `PlateModel` holds afterwards is the one the screen showed.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <map>
#include <morph/ui/value.hpp>
#include <string>
#include <testkit/screen_harness.hpp>
#include <utility>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims/lab/dto/plate_dto.hpp"
#include "lims/lab/models/plate_model.hpp"
#include "lims_test_support.hpp"

namespace {

using morph::examples::testing::ScreenHarness;
using namespace lims::screens::test;

lims::PlateView plate() {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::PlateModel model;
    return model.execute(lims::CreatePlate{.siteId = lims::test::seededSite(), .assay = "ELISA"});
}

// The samples the model holds on the plate, by well.
std::map<std::string, std::string> storedLayout(lims::PlateId plateId) {
    lims::test::ScopedPrincipal const principal{"tech"};
    lims::PlateModel model;
    std::map<std::string, std::string> layout;
    for (auto const& well : model.execute(lims::GetPlate{.plateId = plateId}).wells) {
        layout.emplace(well.well, well.reference);
    }
    return layout;
}

ScreenHarness shown(lims::PlateView const& plate, std::string width = "expanded") {
    return labScreen(lims::screens::kLabPlates, "tech", {{"plateId", morph::ui::Value{*plate.id}}}, std::move(width));
}

int well(ScreenHarness& harness, std::string const& name) { return harness.find("Button", "well-" + name).value(); }

std::string holds(ScreenHarness& harness, std::string const& name) {
    return prop(harness, "Button", "well-" + name, "a11yName");
}

bool toPlace(ScreenHarness& harness, int count) {
    return harness.waitFor([&harness, count] {
        return prop(harness, "Panel", "to-place", "title") == "To place: " + std::to_string(count);
    });
}

using Layout = std::map<std::string, std::string>;

}  // namespace

// Mutations: list every sample, whatever its state (WW-9 is offered); leave the sample among those to place; drop
// `placements` from the save's body (the stored layout stays empty).
TEST_CASE("lims lab plates: a sample dragged into a well is saved there", "[lims-screens][lab][plate]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(seedSample("WW-9", Seeded::Received));
    static_cast<void>(seedSample("WW-10", Seeded::InProgress));
    static_cast<void>(seedSample("WW-11", Seeded::InProgress));
    auto const made = plate();
    ScreenHarness harness = shown(made);
    REQUIRE(toPlace(harness, 2));
    CHECK(prop(harness, "Button", "head_action_save", "enabled") == "false");
    REQUIRE(harness.backend().drag(harness.find("Row", "source").value(), well(harness, "D5")));
    CHECK(harness.waitFor([&harness] { return holds(harness, "D5") == "D5, WW-10"; }));
    CHECK(toPlace(harness, 1));
    // The template's wells take no sample.
    CHECK_FALSE(harness.backend().drag(harness.find("Row", "source").value(), well(harness, "A1")));
    CHECK(holds(harness, "A1") == "A1, Standard, 100 ng/mL");
    CHECK(storedLayout(made.id).empty());

    REQUIRE(clickWhenEnabled(harness, "head_action_save"));
    bool const saved =
        harness.waitFor([&harness] { return prop(harness, "Button", "head_action_save", "enabled") == "false"; });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(saved);
    CHECK(harness.waitFor([&made] { return storedLayout(made.id) == Layout{{"D5", "WW-10"}}; }));
    // The screen shows the saved plate, not the draft it dropped.
    CHECK(harness.waitFor([&harness] { return holds(harness, "D5") == "D5, WW-10"; }));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutations: pair every selected well with the first sample; fill the wells in the order they were clicked; keep the
// cleared samples out of those to place.
TEST_CASE("lims lab plates: the selected wells are filled in plate order, and cleared", "[lims-screens][lab][plate]") {
    lims::test::LabFixture const fixture;
    for (std::string const reference : {"WW-10", "WW-11", "WW-12"}) {
        static_cast<void>(seedSample(reference, Seeded::InProgress));
    }
    auto const made = plate();
    ScreenHarness harness = shown(made);
    REQUIRE(toPlace(harness, 3));
    harness.click("well-B3");
    harness.click("well-A3");
    REQUIRE(harness.waitForText("selected", "2 wells selected"));
    harness.click("fill");
    CHECK(harness.waitFor([&harness] { return holds(harness, "B3") == "B3, WW-11"; }));
    CHECK(holds(harness, "A3") == "A3, WW-10");
    CHECK(toPlace(harness, 1));

    harness.click("well-A3");
    REQUIRE(harness.waitForText("selected", "A3 · WW-10"));
    harness.click("clear");
    CHECK(harness.waitFor([&harness] { return holds(harness, "A3") == "A3, Empty"; }));
    CHECK(toPlace(harness, 2));

    harness.click("head_action_autoFill");
    CHECK(toPlace(harness, 0));
    REQUIRE(clickWhenEnabled(harness, "head_action_save"));
    CHECK(harness.waitFor(
        [&made] { return storedLayout(made.id) == Layout{{"A3", "WW-10"}, {"A4", "WW-12"}, {"B3", "WW-11"}}; }));
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutations: move focus two wells at once; leave the assign dialog's well as it was.
TEST_CASE("lims lab plates: the keyboard moves between wells and assigns a sample", "[lims-screens][lab][plate]") {
    lims::test::LabFixture const fixture;
    static_cast<void>(seedSample("WW-10", Seeded::InProgress));
    ScreenHarness harness = shown(plate());
    REQUIRE(toPlace(harness, 1));
    CHECK(harness.backend().press(well(harness, "A3"), "Right"));
    CHECK(harness.backend().focused() == well(harness, "A4"));
    CHECK(harness.backend().press(well(harness, "A4"), "Shift+Down"));
    CHECK(harness.backend().focused() == well(harness, "B4"));
    CHECK(harness.waitForText("selected", "B4 · Empty"));
    CHECK(harness.backend().press(well(harness, "B4"), "Enter"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "assignDialog", "open") == "true"; }));
    REQUIRE(clickWhenEnabled(harness, "action_assign"));
    CHECK(harness.waitFor([&harness] { return holds(harness, "B4") == "B4, WW-10"; }));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutations: send the plate's current version in place of the draft's (the other person's layout is overwritten); hide
// the banner; keep the draft when it is dropped; drop `onError` (the newer layout is never shown).
TEST_CASE("lims lab plates: a layout saved meanwhile is not overwritten", "[lims-screens][lab][plate]") {
    lims::test::LabFixture const fixture;
    auto const first = seedSample("WW-10", Seeded::InProgress);
    static_cast<void>(seedSample("WW-11", Seeded::InProgress));
    auto const made = plate();
    ScreenHarness harness = shown(made);
    REQUIRE(toPlace(harness, 2));
    REQUIRE(harness.backend().drag(harness.find("Row", "source").value(), well(harness, "D5")));
    REQUIRE(harness.waitFor([&harness] { return holds(harness, "D5") == "D5, WW-10"; }));
    {
        lims::test::ScopedPrincipal const principal{"alice"};
        lims::PlateModel model;
        static_cast<void>(model.execute(
            lims::SavePlateLayout{.plateId = made.id,
                                  .baseVersion = made.version,
                                  .placements = {{.well = "C3", .sampleId = lims::SampleId{first.id}}}}));
    }
    REQUIRE(clickWhenEnabled(harness, "head_action_save"));
    bool const refused = harness.waitFor([&harness] {
        return prop(harness, "Banner", "failure", "text") ==
               "alice saved this plate after you opened it. Nothing was saved.";
    });
    INFO("failure: " << prop(harness, "Banner", "failure", "text"));
    CHECK(refused);
    CHECK(storedLayout(made.id) == Layout{{"C3", "WW-10"}});
    // The draft is still there to compare, until it is dropped for the newer layout.
    CHECK(holds(harness, "D5") == "D5, WW-10");
    REQUIRE(clickWhenEnabled(harness, "head_action_discard"));
    CHECK(harness.waitFor([&harness] { return holds(harness, "D5") == "D5, Empty"; }));
    CHECK(harness.waitFor([&harness] { return holds(harness, "C3") == "C3, WW-10"; }));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutations: show the grid at every width (no line names a well); leave the fill button to the wide head alone.
TEST_CASE("lims lab plates: a phone lists the wells by row and assigns one", "[lims-screens][lab][plate]") {
    lims::test::LabFixture const fixture;
    auto const sample = seedSample("WW-10", Seeded::InProgress);
    static_cast<void>(seedSample("WW-11", Seeded::InProgress));
    ScreenHarness harness = shown(plate(), "compact");
    REQUIRE(harness.waitForText("line-A3", "A3 · Empty"));
    REQUIRE(clickWhenEnabled(harness, "assign-A3"));
    REQUIRE(harness.waitFor([&harness] { return prop(harness, "Dialog", "assignDialog", "open") == "true"; }));
    REQUIRE(chooseId(harness, "assignSample", sample.id));
    REQUIRE(clickWhenEnabled(harness, "action_assign"));
    CHECK(harness.waitForText("line-A3", "A3 · WW-10"));
    REQUIRE(clickWhenEnabled(harness, "autoFill"));
    CHECK(harness.waitForText("line-A4", "A4 · WW-11"));
    // The head's one line holds the edit's two actions.
    CHECK(harness.find("Button", "head_action_discard").has_value());
    CHECK_FALSE(harness.find("Button", "head_action_create").has_value());
    reportProblems(harness);
    CHECK(harness.problems().empty());
}

// Mutation: leave the new plate unchosen.
TEST_CASE("lims lab plates: a new plate is made and shown", "[lims-screens][lab][plate]") {
    lims::test::LabFixture const fixture;
    ScreenHarness harness = labScreen(lims::screens::kLabPlates);
    REQUIRE(clickWhenEnabled(harness, "head_action_create"));
    REQUIRE(chooseId(harness, "site", *lims::test::seededSite()));
    harness.edit("assay", "Host cell protein");
    REQUIRE(clickWhenEnabled(harness, "action_confirmCreate"));
    bool const shownPlate =
        harness.waitFor([&harness] { return prop(harness, "Grid", "plate", "a11yName") == "PL-0001"; });
    INFO("failure: " << prop(harness, "Banner", "createFailure", "text"));
    CHECK(shownPlate);
    reportProblems(harness);
    CHECK(harness.problems().empty());
}
