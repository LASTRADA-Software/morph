// SPDX-License-Identifier: Apache-2.0
//
// bookmarks' screens on the screen harness (spec 4 §7): every screen validates; signing in installs the principal and
// starts the queries; a bookmark created from the drawer is listed; archiving the selection is one bulk mutation that
// empties the active list, and showing archived ones brings them back. The models run in process over the rung's test
// database.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <morph/client/source.hpp>
#include <morph/ui/view.hpp>
#include <optional>
#include <string>
#include <testkit/bundle_warnings.hpp>
#include <testkit/db_fixture.hpp>
#include <testkit/screen_harness.hpp>
#include <vector>

#include "bookmarks_screens.hpp"

namespace {

using morph::client::LocalApp;
using morph::client::LocalSetup;
using morph::examples::testing::RigMode;
using morph::examples::testing::ScreenHarness;
using morph::ladder::testkit::DbFixture;

LocalApp bookmarksApp() {
    return LocalApp{.name = "bookmarks", .bundle = &bookmarks::screens::bundle, .setUp = [](LocalSetup const&) {
                        bookmarks::screens::prepareLocal();
                    }};
}

ScreenHarness open() {
    return ScreenHarness{
        bookmarksApp(), std::string{bookmarks::screens::kLogin}, RigMode::Local, {}, LocalSetup{.db = {}, .user = {}}};
}

void reportProblems(ScreenHarness const& harness) {
    for (std::string const& problem : harness.problems()) {
        UNSCOPED_INFO(problem);
    }
}

void signIn(ScreenHarness& harness) {
    harness.edit("username", "alice");
    harness.click("signIn");
    REQUIRE(harness.waitForText("count", "0 bookmarks"));
}

/// Creates a bookmark of @p url, the @p nth of the list.
void createBookmark(ScreenHarness& harness, std::string const& url, int nth) {
    harness.click("newBookmark");
    REQUIRE(
        harness.waitFor([&harness] { return harness.findIn("createForm", "TextInput", "field_url").has_value(); }));
    harness.editField("createForm", "url", url);
    REQUIRE(harness.submitForm("createForm"));
    REQUIRE(harness.waitForText("count", std::to_string(nth) + " bookmarks"));
}

}  // namespace

TEST_CASE("bookmarks screens: the screen validates, and the bundle builds", "[bookmarks-screens]") {
    auto const bundle = bookmarks::screens::bundle();
    INFO((bundle ? std::string{} : bundle.error().message()));
    REQUIRE(bundle.has_value());
}

// Every document loads against the catalog the server serves with no refusal and no warning: each mutation's action
// declares its effects, or `none`.
TEST_CASE("bookmarks_bundle_loads_without_warnings", "[bookmarks-screens]") {
    auto const bundle = bookmarks::screens::bundle();
    INFO((bundle ? std::string{} : bundle.error().message()));
    REQUIRE(bundle.has_value());
    std::vector<std::string> const findings = morph::examples::testing::bundleLoadFindings(**bundle);
    for (std::string const& finding : findings) {
        UNSCOPED_INFO(finding);
    }
    CHECK(findings.empty());
}

// Mutation: start the queries before signing in (they fail without a principal).
TEST_CASE("bookmarks screens: signing in starts the queries, and a created bookmark is listed",
          "[bookmarks-screens]") {
    DbFixture fixture;
    ScreenHarness harness = open();
    signIn(harness);
    createBookmark(harness, "https://example.org/a", 1);
    reportProblems(harness);
    CHECK(harness.text("error").value_or("").empty());
    CHECK(harness.problems().empty());
}

// Mutation: archive only the first selected id (one bookmark stays active).
TEST_CASE("bookmarks screens: archiving the selection is one bulk mutation", "[bookmarks-screens]") {
    DbFixture fixture;
    ScreenHarness harness = open();
    signIn(harness);
    createBookmark(harness, "https://example.org/a", 1);
    createBookmark(harness, "https://example.org/b", 2);
    int const table = harness.find("Table", "bookmarks").value();
    std::vector<morph::ui::Key> selected;
    // The count and the table's rows come from separate refreshes, so "2 bookmarks" can show before the second row.
    auto const keyedRows = [&harness, table, &selected] {
        selected.clear();
        for (int const row : harness.backend().children(table)) {
            if (harness.backend().hasProp(row, "rowKey")) {
                selected.emplace_back(std::stoll(harness.backend().prop(row, "rowKey")));
            }
        }
        return selected.size() == 2U;
    };
    REQUIRE(harness.waitFor(keyedRows));
    harness.backend().selectRows(table, selected);
    harness.click("archiveSelected");
    bool const archived = harness.waitForText("count", "0 bookmarks");
    reportProblems(harness);
    CHECK(archived);
    CHECK(harness.problems().empty());
}

// Mutation: drop the archive filter from the query body (the archived bookmarks never come back).
TEST_CASE("bookmarks screens: show archived lists the archived bookmarks again", "[bookmarks-screens]") {
    DbFixture fixture;
    ScreenHarness harness = open();
    signIn(harness);
    createBookmark(harness, "https://example.org/a", 1);
    int const table = harness.find("Table", "bookmarks").value();
    std::vector<morph::ui::Key> selected;
    // The count and the rows are separate updates, so the row is waited for before it is selected.
    REQUIRE(harness.waitFor([&] {
        selected.clear();
        for (int const row : harness.backend().children(table)) {
            if (harness.backend().hasProp(row, "rowKey")) {
                selected.emplace_back(std::stoll(harness.backend().prop(row, "rowKey")));
            }
        }
        return selected.size() == 1;
    }));
    harness.backend().selectRows(table, selected);
    harness.click("archiveSelected");
    REQUIRE(harness.waitForText("count", "0 bookmarks"));
    harness.toggle("showArchived");
    bool const shown = harness.waitForText("count", "1 bookmarks");
    reportProblems(harness);
    CHECK(shown);
    CHECK(harness.problems().empty());
}

// Mutation: drop the table's `empty` (no empty state is mounted, and the table shows its bare header).
TEST_CASE("bookmarks screens: with no bookmarks the empty state shows in the table's place", "[bookmarks-screens]") {
    DbFixture fixture;
    ScreenHarness harness = open();
    signIn(harness);
    // Shown with nothing hidden between it and the page: the empty content sits in a column the table's rows toggle.
    auto const shown = [&harness](char const* kind, char const* testId) {
        std::optional<int> const page = harness.find("Column", "bookmarksPage");
        std::optional<int> const widget = harness.find(kind, testId);
        return page.has_value() && widget.has_value() && harness.shownUnder(*page, *widget);
    };
    CHECK(shown("EmptyState", "noBookmarks"));
    CHECK_FALSE(shown("Table", "bookmarks"));
    createBookmark(harness, "https://example.org/a", 1);
    CHECK(shown("Table", "bookmarks"));
    CHECK_FALSE(shown("EmptyState", "noBookmarks"));
    reportProblems(harness);
    CHECK(harness.problems().empty());
}
