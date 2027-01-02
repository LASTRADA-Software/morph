// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <map>
#include <morph/ui/theme.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lab_screen_support.hpp"
#include "lab_screens.hpp"
#include "lims_screens.hpp"
#include "lims_test_support.hpp"

using namespace lims::screens::test;

namespace {

// Mounts every lab screen at @p width over an empty laboratory, each on its own.
void mountEvery(std::string const& width) {
    for (std::string_view const screenId : lims::screens::labScreenIds()) {
        INFO(screenId << " at " << width);
        lims::test::LabFixture const fixture;
        auto screen = labScreen(screenId, "tech", {}, width);
        screen.settle();
        CHECK(screen.mounted() == std::vector<std::string>{std::string{screenId}});
        reportProblems(screen);
        CHECK(screen.problems().empty());
    }
}

}  // namespace

// The list is written out, so a screen dropped from the bundle fails here rather than shrinking the loops below.
TEST_CASE("lims lab screens: every one is listed", "[lims-screens][lab]") {
    CHECK(lims::screens::labScreenIds() ==
          std::vector<std::string_view>{"lims.lab.console", "lims.lab.samples", "lims.lab.receipt",
                                        "lims.lab.resultEntry", "lims.lab.review", "lims.lab.audit",
                                        "lims.lab.esignature", "lims.lab.instruments", "lims.lab.plates",
                                        "lims.lab.stability", "lims.lab.stabilityStudy"});
}

// One case per width: together they take longer than one test's time limit under a sanitizer.
TEST_CASE("lims lab screens: every one mounts at the compact width without a problem", "[lims-screens][lab]") {
    mountEvery("compact");
}

TEST_CASE("lims lab screens: every one mounts at the expanded width without a problem", "[lims-screens][lab]") {
    mountEvery("expanded");
}

// Mutation: drop the `sidebar` surface from the theme index (the rail marks its current entry in the accent again), or
// leave `list.selection` out of its file, or set a control border of `#C3C9D2` on a white control.
TEST_CASE("lims theme: the sidebar surface fills the current entry and the base keeps the accent bar",
          "[lims-screens][lab]") {
    auto const built = lims::screens::bundle();
    REQUIRE(built.has_value());
    std::map<std::string, morph::ui::TokenSet, std::less<>> tokens;
    std::string indexText;
    for (auto const& [hash, file] : (*built)->files) {
        for (auto const& holder : file.holders) {
            if (holder.kind != "theme") {
                continue;
            }
            if (holder.id == "theme/index.json") {
                indexText = file.bytes;
            } else {
                auto parsed = morph::ui::parseTokens(file.bytes);
                REQUIRE(parsed.has_value());
                tokens.emplace(holder.id, std::move(*parsed));
            }
        }
    }
    auto const index = morph::ui::parseThemeIndex(indexText);
    REQUIRE(index.has_value());
    morph::ui::TokenFileLookup const files = [&tokens](std::string_view name) -> morph::ui::TokenSet const* {
        auto const found = tokens.find(name);
        return found == tokens.end() ? nullptr : &found->second;
    };
    CHECK_FALSE(morph::ui::checkTheme(*index, files).has_value());
    // Every layer, the base and each surface, meets the theme's contrast rules: a Qt Quick frontend reports each
    // shortfall as a problem when it loads the theme.
    auto const problems = morph::ui::themeProblems(*index, files);
    for (std::string const& problem : problems) {
        UNSCOPED_INFO(problem);
    }
    CHECK(problems.empty());
    auto const base = morph::ui::resolveTheme(*index, files, {}, {}, {});
    auto const sidebar = morph::ui::resolveTheme(*index, files, {}, {}, "sidebar");
    REQUIRE((base.has_value() && sidebar.has_value()));
    auto const baseValues = morph::ui::themeValues(*base);
    auto const sidebarValues = morph::ui::themeValues(*sidebar);
    CHECK(baseValues.keywords.at("list.selection") == "accent");
    // A phone's control text is 14 px, and a small button (a plate well) is 40 px, or 36 px on the phone.
    CHECK(baseValues.dimensions.at("control.touchTextSize") == 14.0);
    CHECK(baseValues.dimensions.at("button.smallHeight") == 40.0);
    CHECK(baseValues.dimensions.at("button.smallTouchHeight") == 36.0);
    CHECK(sidebarValues.keywords.at("list.selection") == "fill");
    CHECK(sidebarValues.colors.at("color.selection").hex() == "#2b3038");
    // A table's header is a band closed by a rule in the design's border colour.
    CHECK(baseValues.colors.at("color.table.header").hex() == "#fafbfc");
    CHECK(baseValues.colors.at("color.table.headerRule").hex() == "#dde1e6");
    // The console's control chart draws its line in the design's green, the accent.
    CHECK(baseValues.colors.at("color.chart.1").hex() == "#17784a");
    // A page's headline is 18 px, and a tab sits 2 px in from its label with 20 px between tabs.
    CHECK(baseValues.dimensions.at("font.size.headline") == 18.0);
    CHECK(baseValues.dimensions.at("tabs.paddingX") == 2.0);
    CHECK(baseValues.dimensions.at("tabs.gap") == 20.0);
}
