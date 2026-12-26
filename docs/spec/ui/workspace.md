# The workspace shell (`ui::WorkspaceModel`, `ui::Workspace`)

`include/morph/ui/workspace_model.hpp` and `include/morph/ui/workspace.hpp`. Spec 6 §7 and §15: tabs over screens,
each one screen instance, mounted through a `DocumentScreenHost` into the tab's own page. `WorkspaceModel` holds the
tab logic with no widgets, for an application's own tab strip; `Workspace` is the framework's tab bar over it.

## Contents

- [Model](#model)
- [Shape](#shape)
- [Opening](#opening)
- [Opening in place](#opening-in-place)
- [Closing](#closing)
- [Switching](#switching)
- [The head row](#the-head-row)
- [Captions](#captions)
- [Start and record](#start-and-record)
- [Overlays](#overlays)
- [Host screens](#host-screens)
- [Navigator and pins](#navigator-and-pins)
- [Design decisions](#design-decisions)

## Model

`WorkspaceModel(runtime, host, WorkspaceModelOptions)` holds the tabs: which screens are open, in which order, which
one is active, and how they open, close and are recorded. The rules of the sections below are its own; `Workspace`
answers them by index over its order.

- **Options.** `WorkspaceModelOptions` is `WorkspaceOptions` (`screens`, `hosts`, `onRecord`, `scheduler`,
  `recordDelay`, `onChanged`, `diagnostics`) and two callbacks. `mountPage(tab, screenId, params)` makes the tab's page and mounts
  the screen in it, a document screen or a host screen alike, and answers its handle, which the model owns.
  `unmountPage(tab)` is called after the tab's handle is destroyed, so the application destroys the page.
- **Tabs.** A tab is a `WorkspaceTabId`, issued when it opens and never reused. `open` answers the tab it opened or
  focused, and `openTab` the same as a `WorkspaceOpened{tab, mounted}`, `mounted` false when an open tab was focused; `activate`, `close`, `closeOthers` take one; `closeAll`, `closeSaved`, `forceCloseAll`, `start`, `next`,
  `previous`, `record` and `flushRecord` are as below.
- **Observed values.** `tabs()` is a `reactive::Computed` of the open tabs in order, each a
  `WorkspaceTabState{id, screenId, identity, title, dirty}` that follows its handle; `active()` one of the active
  tab. Both are equality-gated, so an Effect over `tabs()` runs once per open, close, move, and change of a tab's
  title, unsaved state or identity. `order()` lists the open tabs' ids without tracking, and `handleOf(tab)` is a
  tab's handle. `onChanged` is called after each such change, at once.
- **Identity and routes.** `DocumentScreenHost` is borrowed for `identityOf`, `routeOf` and `parseRoute`; mounting
  is `mountPage`'s.
- **Misuse.** An empty `mountPage` is `std::invalid_argument` at construction; a `mountPage` that throws is answered
  as a `MountError` with the exception's text, and opens nothing; a `WorkspaceTabId` the model does not hold (never
  issued, or closed) is `std::out_of_range` from every member that takes one, except `handleOf`, which answers null.
- The destructor unmounts every screen without asking, newest first, each followed by its `unmountPage`, then
  cancels every call no mount adopted (`DocumentScreenHost::cancelUnclaimedCalls`), as `forceCloseAll` does.

## Shape

- `Workspace(runtime, backend, host, options, parent)` builds a `WorkspaceModel` whose `mountPage` makes a page slot
  of its bar, mounts the screen into it (a host screen from `hosts`) and the head row above it, and whose
  `unmountPage` destroys the page; `model()` answers it. It makes a `TabsWidget` appended to `parent` (a backend root
  when it is null): the shell's root, which the host places. Each tab is a page slot of that bar, and its screen is
  mounted into it with `DocumentScreenHost::mountInto`. On each change of the model the bar shows its tabs in order,
  with their captions, the active one selected and its page alone visible, and moves a page the model moved. The
  strip of tab buttons shows with two tabs or more and hides with one (`setBarShown(tabs > 1)`): one tab needs no
  strip to choose it by, and the chords work with it hidden. There is no option to show it for one tab; an
  application that wants a strip of its own builds it over `WorkspaceModel`. The bar
  and every page stretch both ways, so a screen whose root stretches fills the page and lays itself out. Every page
  slot is scrollable (`SlotWidget::setScrollable(true)`): a screen whose root keeps its content height is shown at
  that height and scrolls inside the page, so no screen is cut off at the window's edge. Scrolling every page
  instead would leave a stretching root no height to stretch to. A stretching root is never shorter than its
  `minHeight`: while the page is shorter than that, the page scrolls it at that height. A page whose content cannot be narrower than the page (a row of content-sized children wider than the window, say) scrolls sideways on Qt Quick and shows a horizontal bar; one that fits is laid out at the page's width.
- `WorkspaceOptions::chrome(tab, screenId)` is a shell's window chrome for one tab, mounted at the top of the tab's
  page, above the head row, in either head placement; a null node mounts nothing. The generic client's custom screens
  chrome (the draft bar, **Source**, **Open as**) is one ([`custom_screens.md`](custom_screens.md#the-client)).
- `WorkspaceOptions::screens` gives a screen id's catalog facts, `WorkspaceScreen{singleton, reuseEmpty, host,
  available}`; empty treats every screen as a plain, available document screen.
- Tabs keep the order they were opened in, so a page slot's index is its tab's. `tabs()` lists them as
  `WorkspaceTab{screenId, identity, caption}`; `active()` is the shown tab's index, `std::nullopt` while none is open.
- An application routes its host's `onNavigate` to `openTab`, so a document's `navigate` opens or focuses a tab, or
  to `openOverlay` when `as` asks for a dialog or a drawer ([Overlays](#overlays)), and settles the call of a
  navigation that mounted nothing ([host.md](host.md#documentscreenhost)).
- The destructor closes every overlay without asking, newest first, then unmounts every tab's screen the same way.

- `handleOf(index)` is a tab's `ScreenHandle`, and `activeHandle()` the active tab's; null past the end or with no
  tab. A client remounts a tab's screen through it on a development reload and reaches its inspector.
- `forceCloseAll()` closes every overlay, then every tab, without running a close guard, newest first: what signing
  out does, since no guard may keep a screen of the principal who is leaving. A callee goes before the opener its
  call answers, so the opener's `onCancel` runs in a live scope, as closing tabs newest first already does; then
  every call no mount adopted is cancelled.
- `WorkspaceOptions::onChanged` is called after the open tabs, their captions or the active tab changed, so a client's
  top bar can follow the active tab's title.

## Opening

`open(screenId, params)` answers the index of the tab it opened or focused, which becomes the active one:

1. the identity the screen would have is `host.identityOf(screenId, params)`;
2. the first tab of that screen with that identity is focused, and a `singleton` screen's tab is focused whatever
   the params;
3. a `reuseEmpty` screen opened with an identity replaces its tab that has no identity and no unsaved changes: the
   new screen takes that tab's place, and the placeholder is closed with `forceClose`, which is safe because it
   holds nothing;
4. otherwise a new tab is appended.

A refused mount answers its `MountError` and opens nothing; its page is destroyed with it. `openTab(screenId,
params)` opens the same way and answers `WorkspaceOpened{tab, mounted}`: `mounted` is false when step 2 focused an
open tab, which is when a host settles the navigation's call rather than leave it for a later mount.

## Opening in place

`WorkspaceModel::openInPlace(tab, screenId, params, done)` opens another screen in a tab's place, which is what a
shell's **Open as** does.

1. When another tab already shows that screen with those params (by identity, or a `singleton` screen whatever the
   params), that tab is focused, the given tab is left as it is, nothing is mounted, and `done` answers the focused
   tab, as `openTab` does when it focuses.
2. Otherwise the new screen is mounted first, beside the tab, and the record is written in that order, so a refused
   mount opens nothing and the tab stays.
3. The tab's screen is then asked to close through its close guard, as any close is (spec 6 §3). A tab that shows a
   draft is asked first like any dirty tab: when the guard keeps it, the draft and the tab stay and the new screen is
   closed without asking. When it closes, the new screen is made the active tab before the old one is removed, so no
   other tab is activated meanwhile, and takes the old one's place in the order and in the record.

**Open as** on the screen and params the tab already shows mounts a fresh copy and swaps it in through the guard: a
reload that asks first when the tab is dirty.

`done` answers the tab now showing the screen, or why nothing changed: a refused mount, a screen that stayed open, or a
new screen that was closed before the old one answered. Until the close is answered, the new screen is a tab beside the
old one.

**The replaced screen is destroyed in a later task**, since the command that replaced it may still be running in it.
Until then it is out of the workspace, and nothing it does reaches the host.

## Closing

- `close(index, done)`, `closeOthers(index, done)`, `closeAll(done)` and `closeSaved(done)` (the tabs without
  unsaved changes) run each screen's `requestClose` (spec 6 §3), one tab at a time, and stop at the first screen that
  stays open: `done(false)`. `done(true)` when every tab asked closed. A dirty screen without `onClose` goes to the
  `CloseGuard` the application gave the host.
- A closed tab's reactive scope, screen and page are destroyed in that order: the model destroys the first two,
  then `unmountPage` lets the page go. When the active tab closes, the most
  recently used of the rest is shown.
- Ctrl+W closes the active tab.

The drafts of an overlay opened from a tab count as the tab's: `dirtyTabs` and the question before closing name them.

## Switching

- `activate(index)` shows a tab, keeps exactly its page visible and makes it the most recently used. A user's pick on
  the bar does the same.
- `next()` (Ctrl+Tab) and `previous()` (Ctrl+Shift+Tab) walk the tabs in most-recently-used order. Repeated presses
  walk the order as it was at the first of them, so the user can reach every tab; any other activation starts a new
  walk. After a chord the focus goes to the page now shown, or to the bar when nothing in it takes the focus, so the
  next chord reaches the bar again. The bar takes the three chords through `Widget::setKeys`; a document cannot declare
  them (`document.hpp` refuses reserved chords at load).

## The head row

With `HeadPlacement::InPage`, the default, the shell mounts a row over the handle's `head()` above each tab's
screen, in its page: one wrapping row (`head`, gap 2, `align: start`, `justify: end`) of a lead and a trail. The lead (`head_lead`) is a
row of gap 1 that wraps, `align: center`, and stretches from `kHeadLeadMinimum` (32) units: the subtitle (muted; the screen's `subtitleSpans` as the text's runs when it gives them, else its plain subtitle as one run) and the badges, whose holder wraps too, so they sit beside one another while they fit and wrap under one another where they do not. (A wrapping row holding a wrapping row is sized from its children's one-line widths, so the width a row was last laid out at never feeds back into the width it asks for.) The trail (`head_trail`) is a wrapping action bar (`ActionBar` with `wrap`, `align: center`), so its parts, and the buttons within each, are the theme's `actions.gap` apart (8 px unless the theme sets it) and a part with nothing in it takes no gap after the last action:
the tools, the actions as buttons and the head's own menu. Where the trail fits beside the lead (32 units, or its natural width where that is less), the lead takes
the rest of the width; where it does not, the trail drops to a line of its own at the trailing edge. The test ids are
`head`, `head_lead`, `head_trail`, `head_subtitle`, `head_status_<n>` (the badge's place among the visible
ones; a badge's text and tone follow in place, and a place that comes to hold another icon, as when a badge before it
hides, is drawn again with that badge's icon), `head_tool_<id>`, `head_action_<id>` and `head_menu`. A tool is a `TextInput` (a search) or a dropdown
`Select`, keyed by its id: its value is bound to the tool's, it draws no caption, its label is its accessible name,
its width is the tool's (none for 0), and it is disabled while the tool is; an edit or a choice goes to
`ScreenHead::edit`, Enter in a search to `ScreenHead::submit`, and the field shows what the document binds. A button is disabled while its action is, and a click runs the action through
`ScreenHead::run`. The menu is a button-style `menu` drawing the framework icon `more` alone, its accessible name and
tooltip the head's `menuLabel()` (`More actions` for a head that has none); it is drawn again whenever the entries'
shape (their ids, separators and submenus) changes, and each entry's label, description, check mark and enablement
are bound to the head's. Choosing an entry calls `ScreenHead::choose` with the id of the entry that was drawn, so an
entry the screen has hidden since is refused by name and never mistaken for its neighbour. The row is hidden while
the head has no subtitle, badges, tools, actions or menu entries, so a screen without them looks as it would without the
row; a handle without a
head (a host screen) gets no row. The row is mounted after the screen, since it reads the handle, and moved above it.
It reads the head through the model, a tracked read of `tabs()`, so a row mounted while the model is still opening
the tab reads the head once the model holds it, and one whose handle has gone reads nothing.

With `HeadPlacement::External`, `mountPage` mounts no head row and a page holds only its screen: the host mounts
`headPartsForActive()` where it chooses.

`Workspace::headPartsForActive()` builds the same head as three parts, the eyebrow, the lead and the trail (`HeadParts`), for whichever
tab is active, as public `Node`s a host can mount somewhere else entirely (a client's own shell chrome) —
`morph::client::Shell` constructs its `Workspace` with `HeadPlacement::External` and mounts the lead into
`ShellFrame::headLeadSlot()` and the trail into `ShellFrame::headSlot()`, on the top bar's one line, and shows the slots
while `activeHeadShown()` holds, so the head shows once. The lead built for a shell has no minimum width of its own:
the host places it, and the shell's lead block keeps the one 32-unit minimum, capped at its natural width. A minimum on
the lead row too would raise the block's natural width to 32 units whenever the lead shows, and a trail that fits
beside a short lead would wrap to a line of its own. The in-page head's lead keeps its minimum, which is the rule there.

The lead is built once per place, each copy shown only while the head's `leadPlacement` is that place (`leadHasContent`
and the placement), so a hidden copy is in neither the layout nor the accessibility tree:

| Place | Part | Test ids | Size |
|---|---|---|---|
| `below` | `HeadParts::lead` | `head_lead`, `head_subtitle`, `head_status_<n>` | stretches from the 32-unit minimum (in the page); no minimum for a shell |
| `inline` | `HeadParts::inlineLead` | `head_lead_inline`, `head_subtitle_inline`, `head_status_inline_<n>` | stretches, with no minimum: it fills the width the title line gives it, so its subtitle wraps there |
| `end` | inside `HeadParts::trail`, between the tools and the actions | `head_lead_end`, `head_subtitle_end`, `head_status_end_<n>` | content-sized |

A shell whose application declares [parts](shell_parts.md) (search, inbox or the principal's menu) builds its workspace
with `HeadPlacement::InPageTitled`: the head is in the page, the top bar holds the parts, and `headPartsForActive()` is
not mounted into the frame. A screen reads the shell's scope as `{"env": "context"}`, and the workspace opens the screens a
search hit names as tabs (`navigate`, `as: tab`) in the order given, the first one active. `Workspace::dirtyTabs()` counts
the tabs with unsaved changes and `closeDirtyTabs()` closes them without asking, for the shell's scope switch.

A lead at the `end` counts as trail content. With `HeadPlacement::InPage` the tab bar carries the title, so `inline`
draws as `below` there, and `end` sits in the trail; with one tab the strip is hidden and no title is drawn, which suits
a host that draws the title itself.

With `HeadPlacement::InPageTitled` the page's head draws the title itself, so it shows with one tab too: the head
block (`head_block`) is the eyebrow, then a title line (`head_title_line`, a row of gap 2, `align: center`, stretched),
then the head row. The title line holds the title (`head_title`: the tab's caption, with ` •` while it has unsaved
changes, in the role the screen's `titleRole` asks for, `Heading` without one, and drawn as the screen's `titleSpans`
when it gives them, each followed as the screen's state changes) and the `inline` lead (`head_lead_inline`), so
`inline` is honoured there and the head row shows for its trail alone while the lead is inline. The block always shows,
since a title always has a caption; a handle without a head (a host screen) still gets no head. `activeLeadPlacement()` is a tracked read of the active
head's place (`Below` with no active tab), `activeHeadOneLine()` of whether the head has no eyebrow and nothing under the
title (`true` with no active tab), `activeTitleRole()` of the role the screen asks for its title (`Heading` with no active tab), `activeHeadJoined()` of whether the page continues the head's block (the screen's
`headJoined`, and the page not inset: two tabs inset it), and `activeHeadSurface()` of the surface the screen asks the
top bar to be drawn on (empty with none); `activePageSurface()` is the same read of the surface it asks the page area
to be drawn on (empty with none or with no active tab). `activeHeadTrailEnd()` is a tracked read of what ends the trail, as `HeadTrailEnd`: the last element in the trail's order (tools, actions, then the head menu). A head menu, or a last action that is icon-only or ghost, is `Unframed`; any other last action is `Framed`; with no action and no menu a head tool is `Framed`; an empty trail, or no active tab, is `None`. The shell tells the frame, which stands the line's end step 4 from a compact bar's edge unless the end is `Unframed`. A trail button of an `actionButton` with `iconOnly` has an empty label, and the
action's label as its accessible name and tooltip. The head's eyebrow (`HeadParts::eyebrow`, `head_eyebrow`) is the screen's `eyebrowSpans` as the muted text's runs when
it gives them, else its plain `eyebrow` as one run, hidden while there is none; a shell draws it above the title, and
the in-page head draws it as a line above the head row (`head_block`, a column of the eyebrow and `head`). A head with
only an eyebrow has content. `activePageInset()` is a tracked read of whether the shell insets the page: true with no active tab, true while the
tab strip shows (two tabs or more: the strip is a child of the page and would touch the window's edges), and
otherwise false exactly when the active screen's head reports `pageEdge` (a host screen's head reports none, so its
page is inset). `activeTitleSpans()` is a tracked read of the active tab's title runs, empty while the screen gives none: a shell
draws them in its top bar in place of the tab's caption, and follows them as the screen's state changes, which the
`onChanged` callback on a caption does not report. `activeHeadShown()` is a tracked read: true while the active
tab's head has an eyebrow, a subtitle, a badge, a tool, an action or a menu entry. It and the parts' own visibility share one rule,
so the two cannot disagree. It reads
`WorkspaceModel::active()` directly, not the public `Workspace::active()` index, since the index is a position in
the tab bar, not an identity, and is unsafe to compare across a close. With no tab open it returns two defined,
invisible rows — never a null `Node` — so a caller mounting them need not handle a null case itself.

## Captions

A tab's caption is its screen's `title`, followed by ` •` while `dirty` is true. Each tab of the model has an effect
over its handle's `title`, `dirty` and `identity` that bumps `tabs()` and calls `onChanged`, on which the bar re-sends
every caption and the selection with `setTabs` and `setSelected`. A tab is
re-keyed without any action: `open` reads each tab's identity from its handle when it looks.

## Start and record

- **The record.** `WorkspaceOptions::onRecord` receives the open tabs' routes, in order, each time the tabs change:
  when a tab opens, closes or is replaced.
  - A document screen's route is `DocumentScreenHost::routeOf`, and a host screen's is its catalog id.
  - A tab whose params have no route form is left out.
  - With `WorkspaceOptions::scheduler`, the record is written once, `recordDelay` after the last change of a
    burst. `flushRecord()` writes it at once and cancels the pending write, as sign-out does before the session
    is cleared. `record()` is the list as it would be written now.
- **The start.** `start(WorkspaceStart{start, fallback, recorded})` answers the number of tabs it opened, and makes
  the first of them active.
  - With `start == "resume"` it opens every recorded route that reads back and whose screen is `available`, in
    order. Skipped: an unknown screen, a param that no longer parses, and an unavailable entry. The `fallback`
    opens when none did.
  - Any other `start` is the screen id to open.

What `onRecord` throws is logged: the record is the application's and the tab opens without it.

## Overlays

`openOverlay(request)` shows a document screen over the tabs, as `NavigateRequest::as` asks: `dialog` a
`DialogWidget`, `drawer` a `DrawerWidget` on the end side, made under the workspace's parent (a backend root when it
has none). It is what a host's `onNavigate` calls for those two, and stays inside the call protocol of
[host.md](host.md#documentscreenhost):

- **The call.** The screen is mounted into the overlay with `DocumentScreenHost::mountInto`, so the mount adopts the
  navigation's call. An overlay always mounts a new instance and never focuses an open tab, so a call is never left
  unclaimed; a catalog `singleton` limits tabs, and a singleton screen open in a tab may be open in an overlay too.
- **Documents only.** An `as` other than `dialog` or `drawer`, and a screen whose catalog entry names a `host`
  screen, are refused with a `MountError` and show nothing, as is a refused mount. A host screen adopts no call, so a
  host opens it as a tab and settles its call.
- **What it shows.** The overlay's title follows the screen's `title()`. Its footer holds a button per visible head
  action (`overlay_action_<id>` in an action bar `overlay_actions`, hidden while there is none, so the buttons are the theme's `actions.gap` apart, as the head's are), each running the action by
  its id, as the head row's do. Its badges are not shown, nor its head menu or tools: the first time the head has
  either, the workspace reports it once to `WorkspaceOptions::diagnostics` (`a dialog or drawer does not show the
  head menu or tools of <screen>`).
- **Sheets.** A dialog is a sheet (`DialogWidget::setSheet`) while the backend's `widthClass()` is `compact` when it
  opens, and follows `setWidthClass(widthClass)`, which a host calls from its backend's width-class listener, while
  it is open. A drawer has no sheet. This is the host's own chrome, so it follows the class directly; a dialog node in
  a document is a sheet only where its `sheet` says.
- **Closing.** A user's dismissal closes the widget first (`DialogWidget`'s contract). The workspace opens it again
  at once, inside the dismissal, so the screen stays reachable, and calls `requestClose`; the overlay goes only when
  that answers `true`. So a host never destroys a handle whose close is pending, a dirty screen without a guard stays,
  and a close the screen refuses leaves the overlay as it was.
- **Answers.** A screen that `return`s or runs `close: self` reaches the host's `onScreenClosed(handle)`, which a host
  forwards to `screenClosed(handle)`: the overlay of that handle goes, or, for a tab's screen, its tab (the closed
  screen answers its close at once).
- **Lifetimes.** An overlay's handle is destroyed before its widget, as `mountInto` requires of any container. The
  destructor and `forceCloseAll` close the overlays without asking, newest first, before the tabs, so a callee goes
  before the opener its call answers. `closeAll`, `closeOthers` and `closeSaved` walk tabs only: a dialog is modal
  over them, so no user reaches those walks while one is open.
- **Not a tab.** An overlay adds no tab, no record entry and no route. `overlays()` lists the open overlays' screen
  ids, oldest first. Overlays stack: a screen in an overlay may open another, and each closes on its own.

## Host screens

A screen whose `WorkspaceScreen::host` names a host screen is mounted by the factory registered under that name
in `WorkspaceOptions::hosts` ([host.md](host.md#host-screens)), into the tab's page. Its tab is like any other:
- the caption follows the handle's `title` and `dirty`;
- closing runs the handle's `requestClose`;
- it takes part in the recent order and the record.

A name with no factory refuses the mount with `no host screen `<name>` is registered`.

## Navigator and pins

`ui::Navigator` (`include/morph/ui/navigator.hpp`) lists the catalog for a person to open screens from.
- **Grouping.** Entries are grouped by module, then group, in the order each first appears. The navigator's root is
  a column with a gap of step 3 holding the search, the pins and the groups, so a hidden pin row or group takes no
  gap. Each group is a column of its own, `navigator_group_<module>/<group>_section`, gap step 1, holding a heading in
  the `Overline` text role, `navigator_group_<module>/<group>`, and then its entries. Each entry is a row as wide as the
  navigator, `nav_row_<id>`, holding one list item (`ButtonStyle::Item`) that stretches, `nav_<id>`. The item's content
  is a row, `nav_content_<id>` (gap step 1, centred), of the title as a text that stretches and a badge,
  `nav_badge_<id>`, hidden until the entry has a count; the item's background, and so its selection, spans both. The
  search hides a row, and hides a group's column when no row of it shows.
- **Counts.** `setBadge(id, NavigatorBadge{text, tone})` shows a count at the end of a screen's entry, inside the item, and
  `setBadge(id, std::nullopt)` takes it away; `badgeOf(id)` answers it. The entry stays one button to assistive
  technology: its accessible name carries the count, "Review, 4", and is its title again without one. A screen the
  navigator does not list answers `false` and changes nothing. The client copies the app document's `navigation`
  onto the entries ([client.md](../client/client.md#the-shell)).
- **As a menu.** `menuEntries()` is the navigator as the entries of a menu, for a frame too narrow for it: the pins
  first, a separator, then each group as a submenu labelled by its heading (a group with no heading puts its entries
  at the top level). An entry's label is its title with its count after it, "Review · 4"; the current screen's entry
  is checked, and an unavailable one is disabled. `choose(path)` opens the entry at that path, separators counted, as
  choosing it in the navigator does, and answers whether it named an available entry. `setOnChanged(handler)` is
  called after anything the menu lists changed: a count, the current entry, a pin.
- **The current entry.** `setCurrent(id)` marks the entry of the screen that is open and clears the one marked
  before; an id the navigator does not list, or empty, leaves none marked, and a pin is never marked. `current()`
  answers the marked one. The client shell calls it whenever the active tab changes.
- **Unavailable entries** are disabled, with their reason as the tooltip, and neither open nor prefetch.
- **Custom screens.** `setCustom(entries)` lists the person's custom screens in a section of their own,
  `navigator_custom_section`, after the application's groups, under the heading `navigator_custom`
  (`NavigatorOptions::customHeading`, "Custom"). Each `NavigatorCustomEntry` is a row as a catalog entry's is
  (`nav_row_<id>`, `nav_<id>`), whose content holds the custom mark (`nav_mark_<id>`, `customMark`), the title, who
  saved it when it is not the person's own (`nav_author_<id>`, "by <savedBy>"), and for a broken screen a badge
  (`nav_broken_<id>`) with its reason as the tooltip, so a custom entry never passes for an application entry. The
  accessible name says the same. Titles and names are shown as written, never translated or read as a message key; an
  entry whose id lacks the `custom:` prefix or repeats an earlier id is skipped and logged at warn. The words "by ",
  "Broken" and "broken" are `customAuthor`, `customBrokenMark` and `customBrokenName`. A custom id given to
  `setCurrent` before `setCustom` lists it is remembered and marked on arrival. In the menu each entry's label leads
  with the mark ("Custom: Home") and its description names the author and the reason. Choosing one calls `onOpen` with
  its id, a broken one included; the search filters the section, `setCurrent` marks its entries, and `menuEntries`
  ends with a submenu of it. An empty list hides the section.
- **Search.** The search (`navigator_search`) shows the entries one of whose titles contains the text, ignoring
  ASCII case, and the headings of the groups that still show an entry.
  - `NavigatorOptions::titles` gives an entry's titles, one per locale (spec 6 §19), and the first one is shown;
    the client gives the active locale's first (`catalogTitlesIn`). The title text's test id is `nav_title_<id>`.
  - The heading is the group, or the module when the entry has no group, through `NavigatorOptions::label` when one
    is given and as written when not (there is no `module / group` join); the test ids
    `navigator_group_<module>/<group>` are unchanged.
  - `relabel()` re-reads every entry's titles and every heading, and so updates the entry buttons and their accessible
    names (with their badges, "Review, 4"), the pin buttons, the group headings and the search filter over the new
    titles; it keeps the pins, the current entry, the badges and the search text. It then calls the on-changed handler
    so `menuEntries()` follows. The client calls it on a locale
    change and after a reload that changed a catalogue.
  - Without it, the title is `catalogTitles(entry, nullptr)`: the entry's string, or a message reference's
    `fallback` formatted as `catalogTitle` formats it, else the entry's id.
  - `focusSearch()` is what the navigator's shortcut calls.
- **Pins** are the person's ordered shortcuts, the buttons `pin_<id>` in `navigator_pins`.
  - The stored list is read once, dropping unknown and repeated ids and those past `maxPins`.
  - `pin(id)` appends one; it is refused for an unknown or pinned id, or when the pins are full. `unpin(id)`
    removes one.
  - Each change sends the whole new list to `onPins`. The application stores it, under the app document's `pins`
    point.
- **Open and prefetch.** Choosing an available entry or pin calls `onOpen(id)`, which an application routes to
  `Workspace::open`. Hovering one calls `onPrefetch(id)`, which it routes to `DocumentScreenHost::prefetch`.
- **Built on first show.** The root (`navigator`) is made with the navigator; everything it holds is made by
  `build()`, which the constructor calls unless `NavigatorOptions::buildNow` is false. The navigator's state is the
  entries, the pins, the current entry, the counts (entry and module), the module form and open module, the module
  words, the search text and whether the search shows, and the custom screens. Every call reads and changes that state
  whether or not the navigator is built, and its answers (`menuEntries`, `choose`, `badgeOf`, `current`, `pins`,
  `custom`, `openModule`) never depend on it. Rules:
  - Before `build()` no widget but the root is made, and no call makes one, except `focusSearch()`, which builds
    first, since focus needs the field.
  - `build()` makes the widgets in the order and with the properties the constructor would have made them, then draws
    the state on them as the calls that set it would have: the current entry is selected, each entry's accessible
    name is its title, with its count after it while it has one, and a count shows on its badge, each module's count and error marker show, the pins are buttons,
    the custom screens are rows, the search holds its text and shows as `setSearchShown` last said, and the module
    form places and hides the sections. A navigator built late and one built at once, given the same calls, agree on
    every widget's properties, except a count that was set and cleared before the late build, whose hidden badge
    never held the cleared text.
  - `build()` is called once; a second call does nothing, and `built()` answers which.
  - Until it is built the navigator draws nothing, so a host that shows it builds it first: `ShellFrame` does when its
    sidebar first shows.

## Design decisions

- **The shell drives the `TabsWidget` itself**, as `Mounted` does for a `Tabs` node, rather than mounting a view
  tree: the view tree's `Tabs` fixes its pages at mount, and a workspace opens, closes and renames them. The
  `TabsWidget` contract already allows it: `setTabs` replaces the captions, and the owner keeps exactly the
  selected page slot visible.
- **Tabs are tracked by an id, not an index**, in the recent order, the walk and a close in progress, so a tab that
  closes or moves while a walk or a close is under way does not shift which tab the rest refers to.
- **In `morph::ui`, not the forms engine.** The shell needs only the host contract, the view backend and the
  catalog's facts.

- **A record is routes, and its debounce is the caller's clock.** A route reads back against the screen's declared
  params, so a recorded tab reopens as the instance it was. A host screen has no params, so its route is its id.
  Without a scheduler the record is written on every change; with one, once per burst.
- **A host screen factory mounts into a container, not a `QQuickItem`**, so one registry serves every backend
  ([host screens](host.md#host-screens)).
