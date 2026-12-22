// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>

#include "stub_harness.hpp"

using lims::screens::stub::testing::StubScreen;

namespace {

constexpr char const* kScreen = "lims.stub.results";

// The result input named @p name.
int resultInput(StubScreen& screen, std::string const& name) {
    auto const found = screen.backend().find("TextInput", "a11yName", name);
    if (!found) {
        throw std::runtime_error{"no result input " + name};
    }
    return *found;
}

bool hasBadge(StubScreen& screen, std::string const& text) {
    return screen.backend().find("Badge", "text", text).has_value();
}

}  // namespace

TEST_CASE("results, expanded: the worksheet grid, its calculations and the change awaiting its reason",
          "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.requireNoProblems();
    // The worksheet line is the head's eyebrow, above the title, with its identifiers in the mono face.
    CHECK(screen.text("head_eyebrow") == "Worksheet WS-2026-0412 · HPLC-02 · method TM-ASSAY-07 v3");
    CHECK(screen.backend()
              .prop(screen.find("Text", "head_eyebrow").value_or(-1), "spans")
              .contains("WS-2026-0412;mono"));
    CHECK(screen.find("Panel", "suitability").has_value());
    CHECK(screen.shows("Table", "results"));
    // Save and Submit sit 8 px apart.
    CHECK(screen.isActionRow("Row", "footer-actions"));
    // Each sample's results sit under a heading row across the worksheet.
    std::size_t headings = 0;
    for (int const row : screen.backend().all("Row")) {
        headings += screen.backend().prop(row, "heading") == "true" ? 1U : 0U;
    }
    CHECK(headings == 2);
    // The heading is strong, its key a strong mono run.
    CHECK(screen.prop("Text", "group", "spans").value_or("").contains("L-26-0381"));
    CHECK(screen.prop("Text", "group", "spans").value_or("").contains("S-26-104176;strong;mono"));
    CHECK(screen.backend().prop(resultInput(screen, "Assay, mean result, S-26-104176"), "text") == "99.4");
    CHECK(screen.backend().prop(resultInput(screen, "Assay, mean result, S-26-104176"), "readonly") == "true");
    CHECK(screen.backend().prop(resultInput(screen, "Total impurities result, S-26-104170"), "text") == "0.24");
    CHECK(screen.backend().find("Text", "text", "RSD 0.28 %").has_value());
    CHECK(hasBadge(screen, "Out of spec: above 0.20"));
    auto const impurityB = screen.backend().find("Row", "rowKey", "\"ib2\"");
    REQUIRE(impurityB.has_value());
    CHECK(screen.backend().prop(impurityB.value_or(0), "tone") == "Err");
    CHECK(screen.text("oos") == "1 result out of specification. Submitting opens an investigation.");
    CHECK(screen.prop("Dialog", "change", "open") == "true");
    // The change line is the dialog's description, as runs: the sample's id mono, the two values strong.
    CHECK(morph::ui::testing::detail::spansCharacters(
              screen.prop("Dialog", "change", "descriptionSpans").value_or("")) ==
          "S-26-104170 · Impurity B: 0.12 % → 0.21 %");
    CHECK(screen.prop("Dialog", "change", "descriptionSpans") ==
          "[S-26-104170;mono, · Impurity B: ,0.12 %;strong, → ,0.21 %;strong]");
    // Submit is enabled under the open dialog, as the design draws it.
    CHECK(screen.prop("Button", "submit", "enabled") == "true");
}

TEST_CASE("results, expanded: Submit with the dialog open needs the reason, and settles the change once it has one",
          "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.edit("comment", "");
    CHECK(screen.waitFor([&screen] { return screen.prop("Button", "action_confirm", "enabled") == "false"; }));
    CHECK(screen.prop("Button", "submit", "enabled") == "true");
    screen.click("submit");
    CHECK(screen.prop("Dialog", "change", "open") == "true");
    screen.edit("comment", "Reintegrated.");
    CHECK(screen.waitFor([&screen] { return screen.prop("Button", "action_confirm", "enabled") == "true"; }));
    screen.click("submit");
    CHECK(screen.waitFor([&screen] { return screen.prop("Dialog", "change", "open") == "false"; }));
    screen.requireNoProblems();
}

TEST_CASE("results, expanded: undoing the change, then editing a result asks for its reason", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.click("action_undo");
    CHECK(screen.waitFor([&screen] { return screen.prop("Dialog", "change", "open") == "false"; }));
    // The dialog closes before the restored values reach the inputs, so the values are waited for in their own right.
    CHECK(screen.waitFor([&screen] {
        return screen.backend().prop(resultInput(screen, "Impurity B result, S-26-104170"), "text") == "0.12";
    }));
    CHECK(screen.backend().prop(resultInput(screen, "Total impurities result, S-26-104170"), "text") == "0.15");
    CHECK(screen.waitFor([&screen] { return !hasBadge(screen, "Out of spec: above 0.20"); }));
    CHECK(screen.text("oos") == "");
    CHECK(screen.prop("Button", "submit", "enabled") == "true");

    screen.backend().submit(resultInput(screen, "Assay, prep 1 result, S-26-104176"), "101.0");
    CHECK(screen.waitFor([&screen] { return screen.prop("Dialog", "change", "open") == "true"; }));
    CHECK(morph::ui::testing::detail::spansCharacters(
              screen.prop("Dialog", "change", "descriptionSpans").value_or("")) ==
          "S-26-104176 · Assay, prep 1: 99.6 % LC → 101.0 % LC");
    CHECK(screen.backend().prop(resultInput(screen, "Assay, mean result, S-26-104176"), "text") == "100.1");
    CHECK(screen.prop("Button", "action_confirm", "enabled") == "false");
    screen.choose("reason", "transcription");
    screen.edit("comment", "Typed from the wrong line of the printout.");
    CHECK(screen.waitFor([&screen] { return screen.prop("Button", "action_confirm", "enabled") == "true"; }));
    screen.click("action_confirm");
    CHECK(screen.waitFor([&screen] { return screen.prop("Dialog", "change", "open") == "false"; }));
    CHECK(screen.backend().prop(resultInput(screen, "Assay, prep 1 result, S-26-104176"), "text") == "101.0");
    screen.requireNoProblems();
}

// Mutation: compute the mean with `mean`, half to even at the preparations' places -> the mean reads 99.4.
TEST_CASE("results: the assay mean is the exact mean rounded once, half up", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.click("action_undo");
    // 99.6 and 99.3: the exact mean 99.45 reports as 99.5; half to even, or a mean rounded first, shows 99.4.
    screen.backend().submit(resultInput(screen, "Assay, prep 2 result, S-26-104176"), "99.3");
    CHECK(screen.waitFor([&screen] {
        return screen.backend().prop(resultInput(screen, "Assay, mean result, S-26-104176"), "text") == "99.5";
    }));
    CHECK(screen.backend().find("Text", "text", "RSD 0.21 %").has_value());
}

// Mutation: round only the display, comparing the half-to-even mean -> the line shows 105.1 but is within spec.
TEST_CASE("results: the mean compared with its limits is the mean shown", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.click("action_undo");
    // Each edit asks for its reason before the next one.
    for (auto const& [name, value] : {std::pair{"Assay, prep 1 result, S-26-104176", "105.0"},
                                      std::pair{"Assay, prep 2 result, S-26-104176", "105.1"}}) {
        screen.backend().submit(resultInput(screen, name), value);
        REQUIRE(screen.waitFor([&screen] { return screen.prop("Dialog", "change", "open") == "true"; }));
        screen.choose("reason", "transcription");
        screen.edit("comment", "Typed from the wrong line of the printout.");
        REQUIRE(screen.waitFor([&screen] { return screen.prop("Button", "action_confirm", "enabled") == "true"; }));
        screen.click("action_confirm");
        REQUIRE(screen.waitFor([&screen] { return screen.prop("Dialog", "change", "open") == "false"; }));
    }
    // The exact mean 105.05 reports as 105.1, above the 105.0 limit.
    CHECK(screen.waitFor([&screen] {
        return screen.backend().prop(resultInput(screen, "Assay, mean result, S-26-104176"), "text") == "105.1";
    }));
    auto const mean = screen.backend().find("Row", "rowKey", "\"mean\"");
    REQUIRE(mean.has_value());
    CHECK(screen.backend().prop(mean.value_or(0), "tone") == "Err");
    CHECK(hasBadge(screen, "Out of spec: above 105.0"));
}

TEST_CASE("results: a result with more places than its specification is not read", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "expanded"};
    screen.click("action_undo");
    screen.backend().submit(resultInput(screen, "Impurity A result, S-26-104170"), "0.031");
    CHECK(screen.waitFor([&screen] { return hasBadge(screen, "Enter to 2 decimal places"); }));
    CHECK(screen.backend().prop(resultInput(screen, "Impurity A result, S-26-104170"), "errors") ==
          "[Enter to 2 decimal places.]");
    screen.requireNoProblems();
}

TEST_CASE("results, compact: one sample at a time, the reason asked inline", "[lims-screens][stub]") {
    StubScreen screen{kScreen, "compact"};
    screen.requireNoProblems();
    CHECK_FALSE(screen.find("Table", "results").has_value());
    // Each pair of buttons sits 8 px apart.
    CHECK(screen.prop("Row", "pager", "gap") == "2");
    CHECK(screen.prop("Row", "actions", "gap") == "2");
    // The sample is the head's title, in runs, with its ID in the mono face.
    CHECK(screen.prop("Text", "shell_title", "spans") == "[Sample 2 of 2 · ,S-26-104170;mono]");
    CHECK(screen.shows("Column", "inline-reason"));
    CHECK(screen.backend().find("Text", "text", "was 0.12 %").has_value());
    // The evaluation is a tag under the field, not a description.
    CHECK(screen.backend().find("Badge", "text", "Out of spec: above 0.20").has_value());
    CHECK(screen.backend().find("Badge", "text", "Within spec").has_value());
    CHECK(screen.backend().dump().contains("[WS-2026-0412;mono, · HPLC-02]"));
    CHECK(screen.prop("Button", "next", "enabled") == "false");
    screen.click("previous");
    CHECK(screen.waitFor(
        [&screen] { return screen.prop("Text", "shell_title", "spans") == "[Sample 1 of 2 · ,S-26-104176;mono]"; }));
    CHECK(screen.backend().prop(resultInput(screen, "Assay, mean result, S-26-104176"), "text") == "99.4");
    screen.click("next");
    CHECK(screen.waitFor(
        [&screen] { return screen.prop("Text", "shell_title", "spans") == "[Sample 2 of 2 · ,S-26-104170;mono]"; }));
    // The compact layout has no Undo or Confirm: the filled-in reason and comment let Submit stand, and Submit
    // settles the change.
    CHECK_FALSE(screen.find("Button", "undo").has_value());
    CHECK_FALSE(screen.find("Button", "confirm").has_value());
    CHECK(screen.prop("Button", "submit", "enabled") == "true");
    screen.edit("comment", "");
    CHECK(screen.waitFor([&screen] { return screen.prop("Button", "submit", "enabled") == "false"; }));
    screen.edit("comment", "Reintegrated.");
    CHECK(screen.waitFor([&screen] { return screen.prop("Button", "submit", "enabled") == "true"; }));
    screen.click("submit");
    CHECK(screen.waitFor([&screen] { return !screen.shows("Column", "inline-reason"); }));
    screen.requireNoProblems();
}
