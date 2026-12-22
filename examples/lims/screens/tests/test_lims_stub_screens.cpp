// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <map>
#include <morph/ui/theme.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lims_screens.hpp"
#include "stub/stub_screens.hpp"
#include "stub_harness.hpp"

using lims::screens::stub::testing::StubScreen;

namespace {

// Mounts every stub screen at @p width, each on its own.
void mountEvery(std::string_view width) {
    for (std::string_view const screenId : lims::screens::stubScreenIds()) {
        INFO(screenId << " at " << width);
        StubScreen screen{screenId, width};
        CHECK(screen.mounted() == std::vector<std::string>{std::string{screenId}});
        screen.requireNoProblems();
    }
}

}  // namespace

// The list is written out, so a screen dropped from the bundle fails here rather than shrinking the loops below.
TEST_CASE("lims stub screens: the ten are listed", "[lims-screens][stub]") {
    CHECK(lims::screens::stubScreenIds() == std::vector<std::string_view>{"lims.stub.esignature", "lims.stub.receipt",
                                                                          "lims.stub.instrument", "lims.stub.audit",
                                                                          "lims.stub.samples", "lims.stub.stability",
                                                                          "lims.stub.plate", "lims.stub.results",
                                                                          "lims.stub.review", "lims.stub.console"});
}

// One case per width: together they take longer than one test's time limit under a sanitizer.
TEST_CASE("lims stub screens: every one mounts at the compact width without a problem", "[lims-screens][stub]") {
    mountEvery("compact");
}

TEST_CASE("lims stub screens: every one mounts at the expanded width without a problem", "[lims-screens][stub]") {
    mountEvery("expanded");
}

// Mutation: drop the `sidebar` surface from the theme index (the rail marks its current entry in the accent again), or
// leave `list.selection` out of its file.
TEST_CASE("lims theme: the sidebar surface fills the current entry and the base keeps the accent bar",
          "[lims-screens][stub]") {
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
    for (std::string const& problem : morph::ui::themeProblems(*index, files)) {
        CHECK_FALSE(problem.contains("sidebar"));
    }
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

// Seven stub screens draw their compact window on a white page; samples and console keep the grey one.
// Mutation: drop a screen's `pageSurface`, or declare the `plainPage` surface nowhere (the page surface is then
// `page` at compact, and the white-page check fails).
TEST_CASE("lims stub screens: seven screens draw a white page at compact only", "[lims-screens][stub]") {
    auto const [screenId, white] = GENERATE(
        std::pair<std::string_view, bool>{"receipt", true}, std::pair<std::string_view, bool>{"instrument", true},
        std::pair<std::string_view, bool>{"audit", true}, std::pair<std::string_view, bool>{"stability", true},
        std::pair<std::string_view, bool>{"plate", true}, std::pair<std::string_view, bool>{"results", true},
        std::pair<std::string_view, bool>{"review", true}, std::pair<std::string_view, bool>{"samples", false},
        std::pair<std::string_view, bool>{"console", false});
    std::string const screen = "lims.stub." + std::string{screenId};
    INFO(screen);
    {
        StubScreen compact{screen, "compact"};
        CHECK(compact.prop("Column", "shell_page", "surface") == (white ? "plainPage" : "page"));
    }
    StubScreen expanded{screen, "expanded"};
    CHECK(expanded.prop("Column", "shell_page", "surface") == "page");
}
