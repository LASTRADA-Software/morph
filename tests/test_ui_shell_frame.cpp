// SPDX-License-Identifier: Apache-2.0
//
// The shell frame (docs/spec/ui/shell_frame.md): the sidebar with the application's name, the navigator, the
// principal and sign-out, the top bar with the title and the head, and the page; signed out, only the page.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <iterator>
#include <morph/ui/bundle.hpp>
#include <morph/ui/shell_frame.hpp>
#include <morph/ui/testing/recording_backend.hpp>
#include <string>
#include <vector>

using morph::ui::CatalogEntry;
using morph::ui::HeadTrailEnd;
using morph::ui::ShellFrame;
using morph::ui::ShellFrameOptions;
using morph::ui::testing::RecordingBackend;

namespace {

ShellFrameOptions frameOptions(std::vector<std::string>& opened, int& signOuts) {
    ShellFrameOptions options;
    options.applicationName = "Morph Bookmarks";
    options.navigator.entries = {CatalogEntry{.id = "bookmarks.main", .title = "Bookmarks", .group = "Library"},
                                 CatalogEntry{.id = "bookmarks.tags", .title = "Tags", .group = "Library"}};
    options.navigator.onOpen = [&opened](std::string const& id) { opened.push_back(id); };
    options.onSignOut = [&signOuts] { ++signOuts; };
    return options;
}

}  // namespace

// Mutation: put the top bar in the sidebar (its surface reads `sidebar` above the title).
TEST_CASE("shell frame: a sidebar with the navigator, a top bar and the page, on their surfaces", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    frame.setTitle("Bookmarks");
    frame.setPrincipal("alice");

    int const sidebar = backend.find("Row", "testId", "shell_sidebar").value();
    int const topBar = backend.find("Column", "testId", "shell_topbar").value();
    int const page = backend.find("Column", "testId", "shell_page").value();
    CHECK(backend.prop(sidebar, "surface") == "sidebar");
    CHECK(backend.prop(sidebar, "layout") == "fixed(28)/stretch(1)");
    CHECK(backend.prop(topBar, "surface") == "toolbar");
    CHECK(backend.prop(page, "surface") == "page");
    CHECK(backend.prop(backend.find("Text", "testId", "shell_title").value(), "text") == "Bookmarks");
    CHECK(backend.prop(backend.find("Text", "testId", "shell_principal").value(), "text") == "alice");
    CHECK(backend.prop(backend.find("Text", "testId", "shell_application").value(), "text") == "Morph Bookmarks");

    // The principal and the sign-out button sit at the sidebar's foot, below the navigator.
    int const side = backend.children(sidebar).at(1);
    int const navigator = backend.find("Column", "testId", "navigator").value();
    int const principalText = backend.find("Text", "testId", "shell_principal").value();
    int const signOutButton = backend.find("Button", "testId", "shell_signOut").value();
    std::vector<int> const foot = backend.children(side);
    auto const position = [&foot](int widget) { return std::ranges::find(foot, widget) - foot.begin(); };
    CHECK(position(navigator) < position(principalText));
    CHECK(position(principalText) + 1 == position(signOutButton));
    CHECK(backend.prop(navigator, "layout") == "content/stretch(1)");

    backend.click(backend.find("Button", "testId", "nav_bookmarks.tags").value());
    CHECK(opened == std::vector<std::string>{"bookmarks.tags"});
    backend.click(backend.find("Button", "testId", "shell_signOut").value());
    CHECK(signOuts == 1);
}

// Mutation: never show the toast the first time (showToast is a no-op), or stop restarting its dismiss interval on
// a second call (its shown count stops advancing).
TEST_CASE("shell frame: showToast makes the toast widget on first use, under the main content area", "[ui][shell]") {
    using morph::ui::Tone;
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    CHECK(backend.all("Toast").empty());
    frame.showToast("Saved", Tone::Ok);
    auto const toasts = backend.all("Toast");
    REQUIRE(toasts.size() == 1);
    int const toast = toasts.front();
    CHECK(backend.prop(toast, "text") == "Saved");
    CHECK(backend.prop(toast, "tone") == "Ok");
    CHECK(backend.prop(toast, "shown") == "1");
    // A second call while the first is still showing replaces its text and tone, and restarts the interval (the
    // shown count advances again) rather than being a no-op.
    frame.showToast("Saved again", Tone::Warn);
    CHECK(backend.all("Toast").size() == 1);  // made once, not once per call
    CHECK(backend.prop(toast, "text") == "Saved again");
    CHECK(backend.prop(toast, "tone") == "Warn");
    CHECK(backend.prop(toast, "shown") == "2");
}

// Mutation: hide only the sidebar (the top bar stays shown signed out).
TEST_CASE("shell frame: signed out, the sidebar and the top bar are hidden", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    frame.showSignedIn(false);
    CHECK(backend.prop(backend.find("Row", "testId", "shell_sidebar").value(), "visible") == "false");
    CHECK(backend.prop(backend.find("Column", "testId", "shell_topbar").value(), "visible") == "false");
    CHECK_FALSE(backend.hasProp(backend.find("Column", "testId", "shell_page").value(), "visible"));
    frame.showSignedIn(true);
    CHECK(backend.prop(backend.find("Row", "testId", "shell_sidebar").value(), "visible") == "true");
}

namespace {

/// Whether @p node is @p ancestor or one of its descendants.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the ancestor, then the node, as a containment reads.
bool within(RecordingBackend const& backend, int ancestor, int node) {
    std::vector<int> pending{ancestor};
    while (!pending.empty()) {
        int const at = pending.back();
        pending.pop_back();
        if (at == node) {
            return true;
        }
        std::ranges::copy(backend.children(at), std::back_inserter(pending));
    }
    return false;
}

}  // namespace

// Mutation: leave `setHeadBar` out of the frame (the bar is never one), or call it with true while compact.
TEST_CASE("shell frame: the top bar is the head bar while expanded, and not while compact", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const topBar = backend.find("Column", "testId", "shell_topbar").value();
    CHECK(backend.prop(topBar, "headBar") == "true");
    frame.setCompact(true);
    CHECK(backend.prop(topBar, "headBar") == "false");
    frame.setCompact(false);
    CHECK(backend.prop(topBar, "headBar") == "true");
    frame.setCompact(true);
    frame.setCompact(false);
    CHECK(backend.prop(topBar, "headBar") == "true");
}

// Mutation: put the head slots back on a line of their own (outside `shell_topbar_main`), start them shown, start the
// top line without the wrap before its children, or leave the lead block without its minimum.
TEST_CASE("shell frame: the head shares the title's wrapping line, its slots shown only when the client says",
          "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const main = backend.find("Row", "testId", "shell_topbar_main").value();
    int const lead = backend.find("Column", "testId", "shell_head_lead").value();
    int const eyebrow = backend.find("Column", "testId", "shell_head_eyebrow").value();
    int const slot = backend.find("Row", "testId", "shell_head").value();
    int const title = backend.find("Text", "testId", "shell_title").value();
    int const menu = backend.find("Menu", "testId", "shell_nav_menu").value();
    // The second line and its scroll are gone.
    CHECK_FALSE(backend.find("Row", "testId", "shell_head_line").has_value());
    CHECK_FALSE(backend.find("Scroll", "testId", "shell_head_scroll").has_value());
    // The wrapping row holds the menu, the lead block (the eyebrow, the title line and the lead slot) and the trail
    // slot; the inline lead shares the title's line.
    CHECK(backend.prop(main, "wrap") == "true");
    CHECK(backend.prop(main, "justify") == "end");
    // The top bar's tools (search, inbox, the person's menu) stand between the menu and the lead block, hidden until
    // the application declares a part.
    int const tools = backend.find("Row", "testId", "shell_topbar_tools").value();
    REQUIRE(backend.children(main).size() == 4);
    CHECK(backend.children(main).at(0) == menu);
    CHECK(backend.children(main).at(1) == tools);
    CHECK(backend.prop(tools, "visible") == "false");
    int const trail = backend.find("Row", "testId", "shell_head_trail").value();
    int const principal = backend.find("Text", "testId", "shell_head_principal").value();
    int const block = backend.children(main).at(2);
    CHECK(backend.prop(block, "layout") == "stretch(1) min=32/content");
    int const titleLine = backend.find("Row", "testId", "shell_title_line").value();
    int const inlineSlot = backend.find("Row", "testId", "shell_head_inline").value();
    CHECK(backend.children(block) == std::vector<int>{eyebrow, titleLine, lead});
    CHECK(backend.prop(titleLine, "wrap") == "true");
    CHECK(backend.children(titleLine) == std::vector<int>{title, inlineSlot});
    // The trail is a wrapping row of the slot and the principal: an empty slot takes no gap before the principal.
    CHECK(backend.children(main).at(3) == trail);
    CHECK(backend.prop(trail, "wrap") == "true");
    CHECK(backend.children(trail) == std::vector<int>{slot, principal});
    std::vector<int> const lineChildren = backend.children(backend.find("Row", "testId", "shell_topbar_line").value());
    CHECK(std::ranges::find(lineChildren, principal) == lineChildren.end());
    // The pad spacers are outside the wrapping row, so every line of it is padded at both ends.
    CHECK(within(backend, backend.find("Row", "testId", "shell_topbar_line").value(), main));
    CHECK_FALSE(backend.hasProp(backend.find("Row", "testId", "shell_topbar_line").value(), "wrap"));

    CHECK(backend.prop(lead, "visible") == "false");
    CHECK(backend.prop(slot, "visible") == "false");
    CHECK(backend.prop(eyebrow, "visible") == "false");
    frame.setHeadShown(true);
    CHECK(backend.prop(lead, "visible") == "true");
    CHECK(backend.prop(slot, "visible") == "true");
    CHECK(backend.prop(eyebrow, "visible") == "true");
    frame.setHeadShown(false);
    CHECK(backend.prop(lead, "visible") == "false");
    CHECK(backend.prop(slot, "visible") == "false");
    CHECK(backend.prop(eyebrow, "visible") == "false");
}

// Control: route the last index to `Navigator::choose`, and sign-out is not called.
TEST_CASE("shell frame: compact, the navigation menu ends with the principal's sign-out entry", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    frame.setPrincipal("alice");
    frame.setCompact(true);
    int const menu = backend.find("Menu", "testId", "shell_nav_menu").value();
    std::string const items = backend.prop(menu, "items");
    CHECK(items.contains("Sign out"));
    CHECK(items.contains("alice"));
    // Entries: the group, then a separator and the sign-out entry; the navigator's own path 0 is the group.
    std::size_t const last = frame.navigator().menuEntries().size() + 1;
    backend.chooseMenuEntry(menu, {last});
    CHECK(signOuts == 1);
    CHECK(opened.empty());
    backend.chooseMenuEntry(menu, {0, 1});
    CHECK(signOuts == 1);
    CHECK(opened == std::vector<std::string>{"bookmarks.tags"});
}

// Control: a frame without a sign-out handler lists no sign-out entry and shows no principal button.
TEST_CASE("shell frame: without a sign-out handler there is no sign-out button and no sign-out entry", "[ui][shell]") {
    RecordingBackend backend;
    ShellFrameOptions options;
    options.applicationName = "App";
    options.navigator.entries = {CatalogEntry{.id = "a.b", .title = "B", .group = "G"}};
    ShellFrame frame{backend, nullptr, std::move(options)};
    frame.setPrincipal("alice");
    frame.setCompact(true);
    CHECK(backend.prop(backend.find("Button", "testId", "shell_signOut").value(), "visible") == "false");
    CHECK_FALSE(backend.prop(backend.find("Menu", "testId", "shell_nav_menu").value(), "items").contains("Sign out"));
}

// Control: a no-op setCompact (the sidebar stays shown and the navigation menu hidden); or leave the menu's items
// stale after a count (its first entry keeps the label without it).
TEST_CASE("shell frame: compact, the sidebar and the principal give way to a navigation menu", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    frame.showSignedIn(true);
    int const sidebar = backend.find("Row", "testId", "shell_sidebar").value();
    int const menu = backend.find("Menu", "testId", "shell_nav_menu").value();
    CHECK(backend.prop(menu, "visible") == "false");
    CHECK(backend.prop(menu, "icon") == "nav.menu");
    CHECK(backend.prop(menu, "a11yName") == "Navigation");
    // First in the top bar's wrapping line.
    int const line = backend.find("Row", "testId", "shell_topbar_main").value();
    CHECK(backend.children(line).at(0) == menu);

    frame.setCompact(true);
    CHECK(frame.compact());
    CHECK(backend.prop(sidebar, "visible") == "false");
    CHECK(backend.prop(menu, "visible") == "true");
    frame.navigator().setBadge("bookmarks.tags", morph::ui::NavigatorBadge{.text = "2", .tone = {}});
    CHECK(backend.prop(menu, "items").contains("Tags · 2"));
    backend.chooseMenuEntry(menu, {0, 1});
    CHECK(opened == std::vector<std::string>{"bookmarks.tags"});

    // Signed out, the top bar goes, and the sidebar stays hidden when the frame is no longer compact.
    frame.showSignedIn(false);
    frame.setCompact(false);
    CHECK(backend.prop(sidebar, "visible") == "false");
    frame.showSignedIn(true);
    CHECK(backend.prop(sidebar, "visible") == "true");
    CHECK(backend.prop(menu, "visible") == "false");
}

// Control: ignore the runs (`shell_title` keeps the plain title), or keep them after they are cleared.
TEST_CASE("shell frame: the title draws a screen's runs in place of its plain title, until they are cleared",
          "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const title = backend.find("Text", "testId", "shell_title").value();
    frame.setTitle("Plate PL-0193");
    CHECK(backend.prop(title, "text") == "Plate PL-0193");
    CHECK_FALSE(backend.hasProp(title, "spans"));

    frame.setTitleSpans({{.text = "Plate "}, {.text = "PL-0193", .mono = true}});
    CHECK(backend.prop(title, "spans") == "[Plate ,PL-0193;mono]");
    // A new caption while the runs show does not replace them.
    frame.setTitle("Plate PL-0200");
    CHECK(backend.prop(title, "spans") == "[Plate ,PL-0193;mono]");

    frame.setTitleSpans({});
    CHECK(backend.prop(title, "text") == "Plate PL-0200");
}

// Control: make `setPageInset` a no-op (the spacers stay shown).
TEST_CASE("shell frame: a frame insets its page until it is told the screen insets itself", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const page = backend.find("Column", "testId", "shell_page").value();
    REQUIRE(backend.children(page).size() == 2);
    int const top = backend.children(page).at(0);
    int const padded = backend.children(page).at(1);
    REQUIRE(backend.children(padded).size() == 3);
    int const left = backend.children(padded).at(0);
    int const right = backend.children(padded).at(2);

    CHECK_FALSE(backend.hasProp(top, "visible"));
    frame.setPageInset(false);
    for (int const spacer : {top, left, right}) {
        CHECK(backend.prop(spacer, "visible") == "false");
    }
    frame.setPageInset(true);
    for (int const spacer : {top, left, right}) {
        CHECK(backend.prop(spacer, "visible") == "true");
    }
}

// Control: give the heading the `Section` role (the recording reads `Section`).
TEST_CASE("shell frame: the navigator's group headings are overlines", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const heading = backend.find("Text", "testId", "navigator_group_/Library").value();
    CHECK(backend.prop(heading, "role") == "Overline");
}

// Mutation: ignore the role (the title keeps `Heading`), or set it on the window's title and not the top bar's.
TEST_CASE("shell frame: the top bar's title takes the role it is given, and a new frame draws a heading",
          "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const title = backend.find("Text", "testId", "shell_title").value();
    CHECK(backend.prop(title, "role") == "Heading");
    frame.setTitleRole(morph::ui::TextRole::Headline);
    CHECK(backend.prop(title, "role") == "Headline");
    frame.setTitleRole(morph::ui::TextRole::Heading);
    CHECK(backend.prop(title, "role") == "Heading");
}

// Mutation: leave the compact gaps alone (the line keeps step 4 and the items step 3), or give the expanded line step
// 3 again.
TEST_CASE("shell frame: the compact top line pads its ends by step 1 and spaces its items by step 2", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const line = backend.find("Row", "testId", "shell_topbar_line").value();
    int const main = backend.find("Row", "testId", "shell_topbar_main").value();
    CHECK(backend.prop(line, "gap") == "4");
    CHECK(backend.prop(main, "gap") == "3");

    frame.setCompact(true);
    CHECK(backend.prop(line, "gap") == "1");
    CHECK(backend.prop(main, "gap") == "2");

    frame.setCompact(false);
    CHECK(backend.prop(line, "gap") == "4");
    CHECK(backend.prop(main, "gap") == "3");
}

// Mutation: a no-op `setLeadInline`, or size the lead block or the slot by the placement.
TEST_CASE("shell frame: an inline lead shows its slot on the title's line and changes no sizing", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const main = backend.find("Row", "testId", "shell_topbar_main").value();
    int const inlineSlot = backend.find("Row", "testId", "shell_head_inline").value();
    int const block = backend.children(main).at(2);
    std::string const blockLayout = backend.prop(block, "layout");
    std::string const slotLayout = backend.prop(inlineSlot, "layout");

    frame.setHeadShown(true);
    CHECK(backend.prop(inlineSlot, "visible") == "false");
    CHECK(backend.prop(block, "layout") == "stretch(1) min=32/content");

    frame.setLeadInline(true);
    CHECK(backend.prop(block, "layout") == blockLayout);
    CHECK(backend.prop(inlineSlot, "layout") == slotLayout);
    CHECK(backend.prop(inlineSlot, "visible") == "true");

    frame.setHeadShown(false);
    CHECK(backend.prop(inlineSlot, "visible") == "false");
    frame.setHeadShown(true);
    frame.setLeadInline(false);
    CHECK(backend.prop(block, "layout") == "stretch(1) min=32/content");
    CHECK(backend.prop(inlineSlot, "visible") == "false");
}

// Mutation: a no-op `setHeadOneLine`.
TEST_CASE("shell frame: a one-line head centres the top line's items, a taller one aligns their tops", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const main = backend.find("Row", "testId", "shell_topbar_main").value();
    CHECK(backend.prop(main, "align") == "start");
    frame.setHeadOneLine(true);
    CHECK(backend.prop(main, "align") == "center");
    frame.setHeadOneLine(false);
    CHECK(backend.prop(main, "align") == "start");
}

// Mutation: set the surface once, in the constructor.
TEST_CASE("shell frame: the top bar's surface is the joined one, else the screen's, else the toolbar", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const bar = backend.find("Column", "testId", "shell_topbar").value();
    CHECK(backend.prop(bar, "surface") == "toolbar");
    frame.setHeadSurface("darkHead");
    CHECK(backend.prop(bar, "surface") == "darkHead");
    frame.setHeadSurface("");
    CHECK(backend.prop(bar, "surface") == "toolbar");

    frame.setHeadJoined(true);
    CHECK(backend.prop(bar, "surface") == "toolbarJoined");
    frame.setHeadSurface("darkHead");
    CHECK(backend.prop(bar, "surface") == "toolbarJoined");
    frame.setCompact(true);
    CHECK(backend.prop(bar, "surface") == "toolbarJoined");
    frame.setHeadJoined(false);
    CHECK(backend.prop(bar, "surface") == "darkHead");
}

// Mutation: a no-op `setPrincipalInHead`.
TEST_CASE("shell frame: the principal can sit in the top bar instead of the sidebar, and compact shows it in neither",
          "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    frame.setPrincipal("Dr. A. Meyer");
    int const sidebarPrincipal = backend.find("Text", "testId", "shell_principal").value();
    int const headPrincipal = backend.find("Text", "testId", "shell_head_principal").value();
    CHECK(backend.prop(sidebarPrincipal, "visible") != "false");
    CHECK(backend.prop(headPrincipal, "visible") == "false");

    frame.setPrincipalInHead(true);
    CHECK(backend.prop(headPrincipal, "text") == "Dr. A. Meyer");
    CHECK(backend.prop(headPrincipal, "visible") == "true");
    CHECK(backend.prop(sidebarPrincipal, "visible") == "false");
    int const trail = backend.find("Row", "testId", "shell_head_trail").value();
    CHECK(backend.children(trail).back() == headPrincipal);

    frame.setCompact(true);
    CHECK(backend.prop(headPrincipal, "visible") == "false");
    CHECK(backend.prop(sidebarPrincipal, "visible") == "false");
}

// Mutation: ignore the name, or leave the empty name as the surface.
TEST_CASE("shell frame: the page area is drawn on the surface the screen asks for, else page", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const page = backend.find("Column", "testId", "shell_page").value();
    CHECK(backend.prop(page, "surface") == "page");
    frame.setPageSurface("plainPage");
    CHECK(backend.prop(page, "surface") == "plainPage");
    frame.setPageSurface("");
    CHECK(backend.prop(page, "surface") == "page");
}

// Mutation: show the trail whatever its children do, or leave the principal's visibility to `showChrome` alone.
TEST_CASE(
    "shell frame: the head's trail shows while the head or the principal does, and the principal follows its name",
    "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const trail = backend.find("Row", "testId", "shell_head_trail").value();
    int const principal = backend.find("Text", "testId", "shell_head_principal").value();
    CHECK(backend.prop(trail, "visible") == "false");

    frame.setHeadShown(true);
    CHECK(backend.prop(trail, "visible") == "true");
    CHECK(backend.prop(principal, "visible") == "false");
    frame.setHeadShown(false);
    CHECK(backend.prop(trail, "visible") == "false");

    // Signing in again runs the chrome with the previous name still set, and the name arrives after it.
    frame.setPrincipalInHead(true);
    frame.setPrincipal("alice");
    CHECK(backend.prop(principal, "visible") == "true");
    CHECK(backend.prop(trail, "visible") == "true");
    frame.setPrincipal("");
    frame.showSignedIn(false);
    frame.showSignedIn(true);
    CHECK(backend.prop(principal, "visible") == "false");
    CHECK(backend.prop(trail, "visible") == "false");
    frame.setPrincipal("bob");
    CHECK(backend.prop(principal, "visible") == "true");

    frame.setCompact(true);
    CHECK(backend.prop(principal, "visible") == "false");
    CHECK(backend.prop(trail, "visible") == "false");
}

// Mutation: leave the bar's gap at step 2 compact.
TEST_CASE("shell frame: the compact top bar pads above and below its line by step 1", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const bar = backend.find("Column", "testId", "shell_topbar").value();
    CHECK(backend.prop(bar, "gap") == "2");
    frame.setCompact(true);
    CHECK(backend.prop(bar, "gap") == "1");
    frame.setCompact(false);
    CHECK(backend.prop(bar, "gap") == "2");
}

// Mutation: ignore the head's height or its framed end, so every compact head pads by step 1; or give the expanded bar
// the larger inset.
TEST_CASE("shell frame: a compact bar pads a head taller than one line, or one that ends framed, by step 3",
          "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const bar = backend.find("Column", "testId", "shell_topbar").value();
    frame.setCompact(true);
    frame.setHeadOneLine(true);
    CHECK(backend.prop(bar, "gap") == "1");
    frame.setHeadOneLine(false);
    CHECK(backend.prop(bar, "gap") == "3");
    frame.setHeadOneLine(true);
    frame.setTrailEnd(HeadTrailEnd::Framed);
    CHECK(backend.prop(bar, "gap") == "3");
    frame.setTrailEnd(HeadTrailEnd::Unframed);
    CHECK(backend.prop(bar, "gap") == "1");
    frame.setTrailEnd(HeadTrailEnd::None);
    CHECK(backend.prop(bar, "gap") == "1");

    frame.setHeadOneLine(false);
    frame.setTrailEnd(HeadTrailEnd::Framed);
    frame.setCompact(false);
    CHECK(backend.prop(bar, "gap") == "2");
}

// Mutation: the inset on `Framed` only (a head with no trail ends at step 1), `Unframed` treated as `None`, a no-op
// `setTrailEnd`, or the inset shown expanded.
TEST_CASE("shell frame: the trailing inset follows what ends the compact line", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const inset = backend.find("Row", "testId", "shell_trail_end_inset").value();
    int const line = backend.find("Row", "testId", "shell_topbar_line").value();
    int const main = backend.find("Row", "testId", "shell_topbar_main").value();
    std::vector<int> const lineChildren = backend.children(line);
    auto const at = [&lineChildren](int widget) {
        return std::ranges::find(lineChildren, widget) - lineChildren.begin();
    };
    CHECK(at(inset) == at(main) + 1);
    CHECK(backend.prop(inset, "visible") == "false");

    // Expanded, whatever ends the line: the line's own end pad, step 4, is the page's gutter.
    for (HeadTrailEnd const end : {HeadTrailEnd::None, HeadTrailEnd::Unframed, HeadTrailEnd::Framed}) {
        frame.setTrailEnd(end);
        CHECK(backend.prop(inset, "visible") == "false");
    }
    frame.setCompact(true);
    // The lead's text or badges end the line: they reach their box's edge, so the inset stands the gutter.
    frame.setTrailEnd(HeadTrailEnd::None);
    CHECK(backend.prop(inset, "visible") == "true");
    frame.setTrailEnd(HeadTrailEnd::Framed);
    CHECK(backend.prop(inset, "visible") == "true");
    // A button that pads itself ends the line: it needs no inset.
    frame.setTrailEnd(HeadTrailEnd::Unframed);
    CHECK(backend.prop(inset, "visible") == "false");
    frame.setTrailEnd(HeadTrailEnd::Framed);
    frame.setCompact(false);
    CHECK(backend.prop(inset, "visible") == "false");
}

// Mutation: leave `showBarInset()` out of `setHeadOneLine` (the bar's gap stays at the step the last other setter
// left), or ignore the end in `showTrail` (the inset follows the head's height). Leaving `showTrail()` out of
// `setHeadOneLine` survives: the inset reads no input that call changes.
TEST_CASE("shell frame: the compact inset and padding agree whatever order the setters are called in", "[ui][shell]") {
    RecordingBackend backend;
    std::vector<std::string> opened;
    int signOuts = 0;
    ShellFrame frame{backend, nullptr, frameOptions(opened, signOuts)};
    int const inset = backend.find("Row", "testId", "shell_trail_end_inset").value();
    int const bar = backend.find("Column", "testId", "shell_topbar").value();

    frame.setCompact(true);
    frame.setTrailEnd(HeadTrailEnd::Unframed);
    CHECK(backend.prop(inset, "visible") == "false");
    frame.setTrailEnd(HeadTrailEnd::None);
    frame.setHeadOneLine(false);
    CHECK(backend.prop(inset, "visible") == "true");
    CHECK(backend.prop(bar, "gap") == "3");

    frame.setHeadOneLine(true);
    CHECK(backend.prop(bar, "gap") == "1");
    frame.setHeadOneLine(false);
    CHECK(backend.prop(bar, "gap") == "3");
    CHECK(backend.prop(inset, "visible") == "true");
}

namespace {

// Three entries in two groups, with a pin on the last.
ShellFrameOptions navigatorOptions(bool compact) {
    ShellFrameOptions options;
    options.applicationName = "Morph Bookmarks";
    options.navigator.entries = {CatalogEntry{.id = "bookmarks.main", .title = "Bookmarks", .group = "Library"},
                                 CatalogEntry{.id = "bookmarks.tags", .title = "Tags", .group = "Library"},
                                 CatalogEntry{.id = "bookmarks.trash", .title = "Trash", .group = "Bin"}};
    options.navigator.pins = {"bookmarks.trash"};
    options.onSignOut = [] {};
    options.compact = compact;
    return options;
}

// What a navigator is told while its frame is compact: a count, the current screen, a pin and a custom screen.
void tellNavigator(ShellFrame& frame) {
    morph::ui::Navigator& navigator = frame.navigator();
    CHECK(navigator.setBadge("bookmarks.main", morph::ui::NavigatorBadge{.text = "4", .tone = morph::ui::Tone::Info}));
    navigator.setCurrent("bookmarks.tags");
    CHECK(navigator.pin("bookmarks.main"));
    navigator.setCustom({morph::ui::NavigatorCustomEntry{
        .id = "custom:1", .title = "Home", .savedBy = "ann", .mine = false, .broken = ""}});
}

// The widget tree without the widgets' ids, which follow the order they were made in: the digits after each `#` go.
std::string treeOf(RecordingBackend const& backend) {
    std::string const dump = backend.dump();
    std::string tree;
    tree.reserve(dump.size());
    bool afterHash = false;
    for (char const letter : dump) {
        bool const digit = letter >= '0' && letter <= '9';
        if (!(afterHash && digit)) {
            tree.push_back(letter);
            afterHash = letter == '#';
        }
    }
    return tree;
}

}  // namespace

// Mutation: build the navigator in the frame's constructor whatever the form (its entries exist while compact), or
// leave the current entry or the counts out of a late build (the trees differ in `selected` or the badge).
TEST_CASE("shell frame: a frame started compact makes the navigator when the sidebar first shows, as it would have",
          "[ui][shell]") {
    RecordingBackend late;
    ShellFrame compact{late, nullptr, navigatorOptions(true)};
    CHECK(compact.compact());
    CHECK_FALSE(compact.navigator().built());
    int const root = late.find("Column", "testId", "navigator").value();
    CHECK(late.children(root).empty());
    tellNavigator(compact);
    CHECK_FALSE(late.find("Button", "testId", "nav_bookmarks.main").has_value());
    CHECK(late.children(root).empty());

    RecordingBackend early;
    ShellFrame wide{early, nullptr, navigatorOptions(false)};
    CHECK(wide.navigator().built());
    wide.setCompact(true);
    tellNavigator(wide);

    // The navigation menu and the navigator's answers do not depend on the widgets.
    CHECK(compact.navigator().menuEntries() == wide.navigator().menuEntries());
    CHECK(compact.navigator().badgeOf("bookmarks.main") == wide.navigator().badgeOf("bookmarks.main"));
    CHECK(compact.navigator().current() == "bookmarks.tags");
    CHECK(late.prop(late.find("Menu", "testId", "shell_nav_menu").value(), "items") ==
          early.prop(early.find("Menu", "testId", "shell_nav_menu").value(), "items"));

    compact.setCompact(false);
    wide.setCompact(false);
    CHECK(compact.navigator().built());
    int const tags = late.find("Button", "testId", "nav_bookmarks.tags").value();
    CHECK(late.prop(tags, "selected") == "true");
    CHECK(late.prop(late.find("Badge", "testId", "nav_badge_bookmarks.main").value(), "text") == "4");
    CHECK(late.find("Button", "testId", "pin_bookmarks.main").has_value());
    CHECK(late.find("Button", "testId", "nav_custom:1").has_value());
    CHECK(treeOf(late) == treeOf(early));
}

// Mutation: let a second `build()` make the widgets again (the sidebar's first show logs widgets made and destroyed).
TEST_CASE("shell frame: focusing the navigator's search builds it first, compact or not", "[ui][shell]") {
    RecordingBackend backend;
    ShellFrame frame{backend, nullptr, navigatorOptions(true)};
    frame.navigator().focusSearch();
    CHECK(frame.navigator().built());
    int const search = backend.find("TextInput", "testId", "navigator_search").value();
    CHECK(backend.focused() == search);
    // Built once: the sidebar's first show makes and destroys nothing.
    backend.clearLog();
    frame.setCompact(false);
    CHECK(std::ranges::none_of(backend.log(), [](std::string const& line) {
        return line.starts_with("create ") || line.starts_with("destroy ");
    }));
}
