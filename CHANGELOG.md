# Changelog

Notable changes to morph, in [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)
format. morph is pre-1.0 and has no tagged releases yet: `master` is the only
supported line, this file tracks notable changes going forward, and history
predating it lives in `git log`. From 1.0 on, versioning follows the policy
published in `docs/spec/VERSIONING.md` (SemVer for the public, non-`detail`
API surface).

## [Unreleased]

### Changed

- **A `select` can be searched, grouped and choose several options.** `search` is
  `client` or `server` (with `onSearch` and `selectedLabel`), an option may have a
  `group` and a `detail`, and `multiple` makes `selected` and `event` the list of
  chosen keys in order. A backend draws the list from `SelectList`; one without
  these overrides refuses them.
- **An image's regions are one Tab stop.** The arrows, Home and End move between
  them, where each region was a stop of its own. `onRegionHover` reports the region
  the pointer or the keyboard is on; an `ImageWidget` must implement
  `setOnRegionHover`.
- **A `custom` component can take a file and plain numbers, and fills its box.** A
  prop of type `file` gets the fetched picture with its state, one of type `data` is
  JSON with decimals as plain numbers, and a component whose node has a `sizing`
  fills it; before, only the column around it did.
- **A document may nest 80 levels**, where 64 was the bound (`kMaxJsonDepth`). A
  client or server of an earlier version refuses a document deeper than 64.
- **Esc commits nothing.** A chord declared as `Esc`, as documents and the
  `cancel` of a dialog or drawer do, no longer commits the focused field before
  its handler runs; only `Escape` was left out before. Nor does a field commit
  that the handler, or Esc closing a dialog, hides or takes the focus from.
- **Several entries in a row read once.** While runs that declare
  `changesInstance` on one instance are on their way, their replies only mark
  the instance's queries, which are read after the last answer, or
  `SessionOptions::queryHold` (600 ms) after the first run. Each reply used to
  read them all. A query is `pending` from the mark until the newest value is
  there, as before. A single run, a `refetch`, and the rows a reply carries are
  not held back. A screen that counts on a read after each of several replies
  says `refetch` in its `onSuccess`.
- **`ProcedureContext::acquire` returns references** to handles the context keeps,
  as a `std::tuple<Acquired<Models>&...>`. `auto [a, b] = ...` and `std::get` work
  as before; a handle that is to outlive the context must be copied.
- **A form checks the bounds of a unit.** The schema of a `Quantity` states
  `UnitTraits::bounds`, so a form marks a value outside them instead of
  sending one the server refuses; a field's own bounds can only narrow them.
- **A table page is bounded in bytes too.** A page of long texts comes back
  with fewer rows instead of failing at the envelope limit.
- **A dialog or drawer taller than the terminal scrolls its content**, and the
  focused control is always in view.
- **A Qt Quick table with a height of its own scrolls its rows inside it**, and
  a scroll that holds only text is a Tab stop the keys move.
- **A waiting table edit is sent to the record it was made on** when the table
  goes to another record or its screen closes, instead of being dropped.
- **A table's focus mark stays on its row.** When a filter, an insert or a
  removal moves the focused row, a table over a list now marks the row at its
  new place, as a table over a server does; in a table left with no rows the
  focus is at the start in both.
- **Text a date or colour field cannot read is unsaved work.** The input's
  `dirty` is true while it holds such text, so closing its tab asks first. A
  view hears of it through `DateTimeInput::onUnreadable` and
  `ColorInput::onUnreadable`.
- **The assistant's tools outlive a preview.** A draft previewed or discarded
  while a chat turn runs mounts the screen on new model instances; the server
  now asks the client for them (`ui-chat-models`) and the turn goes on, where
  its calls failed as "model not found".
- **`pickBrowserFiles` always answers.** A file the browser cannot read or hold
  comes back with a `PickFailure` instead of ending the request without a word.
- **A `ui/1` dialog refuses `side`.** It is a drawer's key; on a dialog it was
  accepted and changed nothing. A form's `showErrors`, which a client does not
  follow yet, is now reported at its path.
- **morph requires core-cpp 0.22** (was 0.21). An installed core-cpp must be
  0.22, because the package bound is minor-exact while core-cpp is 0.x.
- **morph requires core-cpp 0.21** (was 0.7). The package bound is minor-exact
  while core-cpp is 0.x, so an installed core-cpp must be 0.21. morph builds
  core-cpp without its logind power monitor (`CORE_CPP_WITH_SYSTEMD=OFF`), so
  the bump adds no libsystemd or pkg-config requirement.
- **A `gap` or `padding` is a spacing step.** It names a step from 0 to 5,
  which the mount clamps and each frontend maps: the theme's `space.0` …
  `space.5` (0, 4, 8, 12, 16, 24 px by default) on Qt Quick, and rows and
  columns on the terminal (vertically 0, 0, 0, 1, 1, 2; horizontally 0, 1, 1,
  2, 2, 3). It used to be a number of units, a line height on Qt Quick, so a
  `gap = 8` put fields 136 px apart. Every example and the forms engine are
  rewritten to steps.
- **A content-sized child fills its container across the axis on Qt Quick**,
  as it already did on the terminal: a form's fields are as wide as the form.
  A button, badge or checkbox keeps its natural width at the start of its
  line, and a stack packs its children at the start rather than spreading
  them. A content-sized splitter is as large as its panes.
- **The development tools are in every build.** The inspector and document
  reload are compiled into every client, release builds included, and turned
  on by development mode (`--dev`, `MORPH_UI_DEV=1`).
  `SessionOptions::developmentTools` (`DevelopmentTools::Off` or `On`) decides
  whether a session's screens record what the inspector reads;
  `Inspector::over(screen)` gives no inspector for an `Off` screen;
  `qt_quick::FrontendConfig::devTools` is a `DevelopmentTools`.
- **The application ladder is two rungs:** bookmarks (small) and lims
  (large). Bank, pastebin, polls, kanban, ledger and crm are removed with their
  scenario corpora and CI jobs, and so are the `MORPH_BUILD_BANK_EXAMPLE`
  option and the published browser demo, which ran bank.

### Added

- **The height of the window and the pointer, for documents.** `{"env":
  "heightClass"}` is `compact`, `medium` or `expanded` as `widthClass` is, and
  `{"env": "pointer"}` is `fine` or `coarse` by the last press
  (`IViewBackend::heightClass`, `pointer`, `setOnSurface`, all with defaults).
- **A part that moves.** With `"moves": true` a part is built once and goes to
  the first of its places whose `when` holds, with what is typed in it, the
  focus and the selection. A back end must implement the new
  `ContainerWidget::takeChild`. `Scope::movingPart` and `placeWhen` write it.
- **How large a document is.** `documentSize` answers a document's bytes, its
  nesting and its largest expression, with their paths, also for one the loader
  refuses.
- **Several conditions in one `if`.** `{"if": [c1, a1, c2, a2, b]}` nests no
  deeper with each condition; the builder's `cond` takes a list.
- **Parts: a piece of a screen written once and placed several times.** A
  screen's `parts` declare them, a `place` node shows one, and `args` passes
  values. Each place has its own scope. A document keeps its parts as parts, so
  it nests less and each is checked once. `Scope::part`, `arg` and `place` write
  them. A reader without parts refuses such a document.
- **Headings in a document's menus.** A menu entry with `"heading": true` and a
  `label` names the entries after it (`ui::menuHeading`, `ui::MenuItem::heading`).
- **`morph::Secret<T>` keeps a password out of the journal.** The handler and the
  client get the value of such a member; the journal entry holds `"[secret]"`, a
  parse error does not quote it, a stored job refuses the action at compile time,
  and a screen treats the action as sending a credential. `replay()` throws
  `RedactedEntryError` for a succeeded entry recorded this way.
- **An action can ask the user before it finishes.** `model::askUser(question)`
  returns the caller's answer or refuses with the question. The client's shell
  asks in a dialog on Qt Quick and the terminal and sends the same call again
  with the answer beside the payload; `BridgeHandler::executeConfirmed` does it
  for C++ callers, and an MCP tool takes `confirmationAnswers`. The journal
  keeps the answers, so a replay takes the same branch.
- **Client and server can agree on the application's release.** Each states
  `{application, version}` at connect, and a `release::Policy` (exact, same
  minor, a minimum, or a rule of the application's) on either side refuses a
  pair that does not fit, with a code the client words. `testing::connectReleases`
  connects two given releases in a test.
- **A front end can be walked as a person walks it.**
  `morph/ui/testing/keyboard_walk.hpp` holds `walkCases()`, 17 screens gone
  through with the keys and the wheel alone, for a `WalkProbe`: every control is
  reached, operated and in view. A front end states what it cannot do yet as
  `WalkGap`s, and `walkProblems` fails once a gap is closed.
- **`ConformanceProbe::highlightedRow`** and four more conformance cases: a
  highlighted row, a unit in a header, a range without an anchor and read-only
  controls.
- **Qt Quick follows the platform's high-contrast preference.** While the
  system asks for more contrast (Qt 6.10 and later), every screen is drawn in
  one of two shipped themes, light or dark as the platform is, with text at
  7:1 or more; only colours change, and the host's colours return when the
  preference ends. `ui::highContrastTheme` gives the two themes, and
  `qt_quick::setPlatformContrast(engine, PlatformContrast::Ignore)` opts an
  engine out.
- **Guided tours.** An application declares tours in its app document's `tours` member — general ones, and any number
  per screen, one per workflow — with steps that open a screen, ring a part by its `testId`, and can wait for the
  person to open a screen. The shell's **Tours** button lists the active screen's tours before the general ones; a
  document starts one with the host command `tour.start`; client code with `MountedShell::startTour`. Qt Quick dims the
  window around the target and rings it; the terminal places the card beside the target and draws it in reverse video.
  `UiRegistry::build` refuses a tour that names a screen, a target or a tour the bundle does not have. A server adds,
  replaces and removes tours while it runs with `TourRegistry`, checked the same way and served as the model
  `morph.tours` (`registerTours`, `publishTourChanges`); the client's `TourSync` keeps them current through a record
  watch. The backend contract gains `SpotlightWidget` (`createSpotlight`), and the id `morph.tour` is reserved for the
  client's card.
- **Custom screens in the generic client.** A server that registers `morph.customScreens` gets, in the generic client:
  **Source** on each document screen (its `ui/1` JSON, pretty-printed), **Preview** through the client's load and the
  server's check into a draft mounted in place, a draft bar with Save, Save as…, Source and Discard, the navigator's
  Custom section, **Open as** on screens with params, and custom screens in routes. A server without the model shows
  the source read only. New framework pieces: `CustomScreenSync`, `CustomScreenChrome`,
  `DocumentScreenHost::mountDraft`, `WorkspaceModel::openInPlace`, `WorkspaceOptions::chrome`,
  `Navigator::setCustom`, and `TextInputWidget::setCursor` on every backend.

- **The generic client serves MCP (`--mcp-stdio`).** An agent such as Claude Code can install the client as an MCP
  server, in one of two modes. `morph_remote_client --mcp-stdio --server ws://…|wss://…` reaches any running morph
  server, with its tools read from that server's catalog. `morph_examples_client --mcp-stdio --app NAME --db PATH
  --user NAME` runs a linked application in-process over its database. Each permitted action is a tool, and a call
  is an ordinary execute under the agent's session. Stdout carries only JSON-RPC. `ui::McpAdapter` gains a
  constructor over a `backend::IEnvelopeTransport`, with a per-call timeout (`McpOptions::callTimeout`) and a reset
  for disconnects (`resetter()`). Both WebSocket backends gain `retryFirstConnect`, and `morph::client` gains
  `makeLocalServer` and `serveMcp`. See the "MCP on stdio" section of `docs/spec/client/client.md`.

- **A chat built into the client, with its assistant on the server.** A server given a `morph::ui::chat::ChatService`
  offers a chat, and the client's shell shows a panel for it. What a person types runs on the server: the assistant
  calls the open screen's actions under their session, with every check the screen's own calls get, and the screen
  updates by push. Changes apply at once, destructive ones included, bounded by configurable limits. Each is journaled
  with the origin `assistant` and the words that led to it, in new `LogEntry` fields no client can set. The model sits
  behind one interface, `IProvider`, and `morph::qt::makeQtChatProvider` is the one place that names a provider. See
  `docs/spec/ui/chat.md`, and LIMS's ignition tests screen for a worked example.

- **The app explorer** (`ui/explorer.hpp`). `ui::Explorer` is a host screen
  listing an application's screens and every model its catalog names with
  every action of it; for one action it shows the catalog's facts, the fields
  as the forms engine reads them, every place a loaded document names it, and
  "Try it": the `form`, `collection` or `wizard` the framework builds for it,
  mounted live through the document host, so submitting runs the action under
  the principal's session. `actionUses`, `actionFields`, `tryItDocument` and
  `tryItCatalog` are the queries it is built from. The generic client opens
  it from the navigator's Tools module, or with `--screen explorer`, in every
  build and mode.
- **The shell frame** (`ui/shell_frame.hpp`). `ui::ShellFrame` is the frame a
  client shows its screens in: a sidebar with the application's name and the
  navigator, a top bar with the shown screen's title, the principal and
  sign-out, and the page the workspace's tabs sit on. The generic client uses
  it. `Workspace::handleOf`, `activeHandle`, `forceCloseAll` and
  `WorkspaceOptions::onChanged` are what a frame needs of the workspace.
- **Surfaces and button emphasis.** `ui-theme/1` gains dimensions, shadows and
  the `page`, `card`, `sidebar` and `toolbar` surfaces, which Qt Quick draws as
  schemes and the terminal draws inverse for a sidebar and a toolbar. A
  `button`'s `emphasis` is `normal`, `primary` or `danger`. A bundle's theme
  reaches the window (`Bundle::themes`, `qt_quick::applyBundleTheme`).

### Removed

- The `MORPH_UI_DEV_TOOLS` CMake option and macro.

- **A Qt Quick input is one accessible node, found by its name and role.**
  Every input kind showed as two nodes: the widget's item carried the name
  and the test id but read as a plain item with no text or value, and the
  control inside it carried the role and the text but no name. A driver
  looking an input up by name and role found nothing, and on Qt 6.8 with no
  accessibility bridge most controls were no node at all. The control of a
  text input, text area, date input, select, check box, slider and file
  picker is now the node: it carries the widget's name, role, messages and
  test id, and the item around it is ignored. A radio select is a named group
  whose options are radio buttons named by their labels.

- **An upload or download in flight holds a close open.** `Screen::pending()`
  counted dialogs and mutation runs only, so an `onClose` whose work was an
  upload closed the screen at once and its mutation never ran, and a *save and
  close* whose `onSave` uploaded judged `dirty` before the upload had ended. A
  transfer now counts as pending from the host accepting it to its settle; an
  upload's mutation takes its own count before the transfer gives its count
  back. A transfer the host refuses never counts.

- **A `patch` or `optimistic` write reaches the list inside a record value.**
  A list action that answers a record holding its rows
  (`{"results": [...]}`) could never be patched: the interpreter patched only
  a query value that was itself a list, and dropped every other patch without
  a word. A patch now takes an optional `"at": "<member>"` naming the record
  member that holds the list (`ui::Patch::at` in the C++ builders). A patch
  whose query has a value but finds no list there is reported through the
  screen's `diagnostics()`. `ActionInfo::listFields` carries a record result's
  list members, which the builders reflect from the action's result type, and
  with it the loader refuses a patch of a record result without `at`, or with
  an `at` that is not one of them.

- **A Qt Quick widget is one accessible node with the role the document
  names.** The roles of spec 6 §6 `group`, `text`, `edit` and `chart` mapped to
  no Qt role, so such a node fell back to a plain item; a button's and a text's
  role and name sat on the control inside the widget rather than on the item
  that carries the test id, which itself read as an unnamed plain item; and a
  key-value list exposed its captions and values as separate nodes. Each of
  those four roles now maps to Qt's; a button's item is a Button named by its
  label, with the press action, and a text's is StaticText named by its text,
  with the control inside not a second node; a key-value pair is one node named
  `"<caption>: <value>"`; and the test id is also written to `Accessible.id`
  on a Qt that has it.

- **An `evaluate` query's handle reads the action it evaluates.**
  `Scope::evaluate<A>` returned a `QueryHandle<A>` whose value was typed as
  `A`'s result, while the reply is `A`'s own body with its computed fields
  filled, so `at(&A::computed)` did not compile and `at` on a result member
  read a field that is not there. It now returns `QueryHandle<A, A>`;
  `QueryHandle` takes the value's type as a second, defaulted parameter.

- **An `arrange` customize point belongs to a screen.** The loader accepted it
  only in the app document, which has no view, so its `of` named a node of no
  document. It is now a screen-scope point whose `of` must name an element of
  the same screen that declares children; the app document refuses one.

- **A model or action id registered for a second type is refused.** The model
  factory and both action registries stored registrations with
  `insert_or_assign`, so a second type under a taken id silently replaced the
  first, in link order. They now throw `morph::model::DuplicateRegistrationError`,
  and the static-init helpers print it and abort; the same type registered
  again stays harmless. The examples that shared ids in the one-process examples
  client now namespace them: `AuthModel` is `Bank_AuthModel`,
  `Bookmarks_AuthModel`, `Kanban_AuthModel` and `Ledger_AuthModel`, and
  `BudgetModel` is `Bank_BudgetModel` and `Ledger_BudgetModel`.

- **Opening a Choice whose options fetch failed fetches them again.** A
  Choice's options were fetched once, when its form was built; a fetch that
  failed (an action needing the screen's setup first) left the select empty for
  the screen's life. `ui::Select` gains `onOpen` and `ui::SelectWidget`
  `setOnOpen`, an optional hint Qt Quick and the TUI report when the user opens a
  dropdown, also an empty one; `formView` runs `FieldState::retryOptions()` from
  it.

- **A form's prefill keeps what the user typed into the record being edited.**
  Every non-null prefill reloaded every field, so a query's first value arriving
  after the user started typing discarded the edit. The `form` node gains an
  optional `key`: a value under the same key, and the first value, keep the
  fields the user changed (`forms::FormSession::refill`); a new key, or a later
  value of a form without one, reloads every field.

- **A serial mutation's `serialKey` reads the run's body as `body`.** The key
  could read nothing a run carries, so per-item serialization (one queue per
  task) could not be declared. `{"ref": "body.taskId"}` now keys each run by its
  body, the same whichever command started it; `event` stays out of scope.

- **`morph::ui::author::Screen::emit()` is `write()`.** Qt defines `emit` as a
  keyword macro, so a Qt server — which is where screens are written — could not
  include the builders after a Qt header. `tests/qt/test_qt_keywords.cpp`
  includes `<QObject>` first and keeps it so. Pre-1.0, per
  `docs/spec/VERSIONING.md`.

- **`ui::Workspace`, the workspace shell** (spec 6 §7, §15): tabs over screens mounted through
  `DocumentScreenHost::mountInto`. Opening an identity that is open focuses its tab, a singleton screen has one tab,
  and a `reuseEmpty` placeholder is replaced in place. `close`, `closeOthers`, `closeAll` and `closeSaved` run each
  screen's close protocol one tab at a time and stop at the first veto. Ctrl+Tab and Ctrl+Shift+Tab walk the tabs
  most recently used first, and Ctrl+W closes the active one. A tab's caption is its title, with ` •` while it has
  unsaved changes.

- **The workspace starts, records and lists screens** (spec 6 §7, §15).
  - `Workspace::start` reopens the person's recorded tabs with `resume`, skipping a route that no longer reads back
    or names an unavailable screen, and opens the fallback when none opened.
  - `WorkspaceOptions::onRecord` receives the open tabs' routes as tabs open and close. It is debounced with a
    scheduler, and `flushRecord()` writes it at once for sign-out.
  - A catalog entry that names a `host` screen mounts from a `ScreenHostRegistry` factory into its tab.
  - `ui::Navigator` (`morph/ui/navigator.hpp`) lists the catalog by module and group, disables an unavailable entry
    with its reason, searches every locale's title, and keeps the person's pins, ordered and capped.
  - Hovering an entry or a pin calls `onPrefetch`, which `DocumentScreenHost::prefetch` answers by starting the
    screen's `prefetch` queries, so the screen mounts on requests already in flight. `DocumentScreenHost::routeOf`
    and `parseRoute` give a screen instance's route.
  - The view backend gains `Widget::setOnHover`, whose default does nothing. The recording backend's `hover(id)` and
    Qt Quick's `HoverHandler` report it.

- **`DocumentScreenHost::mountInto(screenId, params, parent)`** mounts a screen with its root widget appended to the
  host's own container, such as a tab's page, instead of as a backend root. On Qt Quick a host places a screen
  through `Backend::itemOf(*DocumentScreenHost::rootOf(handle))`, which a test now drives end to end.

- **A document's `custom` node shows its component when the backend can load it.** `ui::Custom` carries the props
  its component declares (`CustomProp`, a `Prop` of text, `bool` or `double`), the host component's `minVersion` and
  an `onEvent` handler. `IViewBackend::createCustom` is a non-pure factory that returns null for "not loaded", so
  `Mounted` shows the fallback only then; `qt_quick::Backend` implements it, and `RecordingBackend` loads the
  components `loadsComponents` names. The interpreter binds every declared prop in its type's form (`int` and
  `exact` as plain decimal text) and runs the node's `on` commands with each event's typed payload.
  `qt_quick::CustomWidget` and `qt_quick::CustomRequest` are now aliases of `ui::CustomWidget` and
  `ui::CustomRequest`.

- **`InterpreterHost::switchBackend` is asynchronous** (`switchBackend(name, done)`): it answers whether the
  backend is listed and calls `done` when the switch committed or failed. On commit, `Session::backendChanged(name)`
  runs every mounted screen's `onBackendChange` before the queries refetch, in one batch, and sets
  `{"env": "backend"}`; a failure is reported as `backendSwitchFailed` and fails the command.
- **`InterpreterHost::focus` is gone**: the interpreter carries out `{"focus": id}` itself, through the mounted
  tree.

- **`{"can": "host:name"}` answers from the client's host commands**, set with `Session::setHostCommands`, and no
  longer from the server's permitted set: a `host:` name passed to `setPermitted` no longer counts.

- **`morph::net::SocketBackend` queues a private bind made before its socket
  connects**, as `QtWebSocketBackend` does, and sends the queued binds in order
  once it connects. A single-threaded client can bind right after constructing
  the backend instead of failing with `DisconnectedError`. Keyed binds, and binds
  made once no further connect will be attempted, are still rejected.

- **Action-log and offline-queue timestamps come from an injected wall clock.**
  `IModelHolder::attachActionLog` takes an optional third parameter, a
  `core::platform::WallClockRef`, and `LogEntry::timestampMs` is read from it.
  `SqliteOfflineQueue`'s constructor takes one as its last parameter for the
  `enqueued_at` column. Both default to the system clock, so existing callers
  are unchanged; a test passes a `core::platform::ManualWallClock` to pin the
  time.

- **morph's per-model strands are core-cpp's `KeyedStrands`.**
  `morph::exec::detail::StrandExecutor` is gone: a backend's strands are
  `morph::exec::detail::ModelStrands`, over core-cpp 0.4.0's
  `core::async::KeyedStrands<ModelId>`, and morph keeps only the adapter to its
  `IExecutor`, the log of a throwing task and a Task handler's session. What a
  consumer can see:
  - A Task handler that awaits `core::async::AsyncQueue::pop` comes back to its
    model's strand, with its session, a stop included.
  - An ordinary execute allocates less: `bench.alloc_budget` measures the local
    round trip.
  - Under single-threaded WebAssembly, `~LocalBackend` and
    `~SynchronousBackendAdapter` no longer wait for their strands, which only
    that thread could run. `~LocalBackend` seals its strands before it stops
    its Task handlers, so each one unwinds inline; other work still queued is
    dropped.
  - A strand queues itself on the backend's `IExecutor` once per turn and runs
    up to 32 tasks there, where it used to post each task.

- **`LocalBackend` no longer runs an action whose call was already failed.**
  An action still waiting for its model when `Bridge::switchBackend` or
  `~Bridge` fails its call (`BackendChangedError`, `BridgeDestroyedError`) is
  now skipped when its turn comes: its handler does not run, and it used to.
  A skipped action still counts as a failed execute in the
  `executeErrors` metric and ends its span as failed.
  `~LocalBackend` also stops the Task handlers it started, then waits for its
  strand to drain before it returns. See `docs/spec/core/coroutines.md`,
  "Teardown".

- **morph depends on core-cpp v0.7.0.** It is fetched through CPM, and
  `morph::morph` links its `core::base`, `core::async`, `core::net` and, natively,
  `core::platform`. morph stays header-only, but those are static libraries, so
  a project that links morph now builds them. `TimeoutScheduler` runs on
  core-cpp's event-loop timers: natively on a thread of its own, and under
  single-threaded WebAssembly on a loop the browser's timer pumps, where
  `cancel()` now also retires the timer. An install of morph installs
  core-cpp's package next to it, and `find_package(morph)` finds it through
  `find_dependency(core-cpp 0.7)`.

- **Dependencies are fetched through CPM, and cached by CPM.** glaze, Catch2,
  doxygen-awesome-css and Lightweight come through `CPMAddPackage` when no
  installed copy is found, and CPM keeps their sources in `CPM_SOURCE_CACHE`,
  which defaults to `.cache/cpm` inside the checkout. A second configure of the
  checkout clones nothing. `cmake/DepCache.cmake` and its `MORPH_DEP_CACHE`
  environment variable are gone: set `CPM_SOURCE_CACHE` instead.

- **`LocalBackend::execute` no longer rescans the pending-completion list on
  every dispatch.** `trackPending` used to `std::erase_if` the whole `_pending`
  vector before each append, so admitting one call with *n* already in flight
  cost *n* atomic `weak_ptr::expired()` loads under `_pendingMtx`, and a burst of
  *n* cost O(n²) — before any model work started. Measured against one parked
  model (clang 22.1.8, `-O2`, 8-core Linux), timing only the `execute()` calls:
  32,000 queued executes spent **362 ms** in admission alone, at **24.1 µs** per
  admission over the last tenth; 16,000 spent 77.8 ms. The sweep is now
  amortised — it runs only when the list reaches a threshold re-armed at twice
  the surviving entry count after each sweep — which brings the same case to
  **7.6 ms** total and **0.31 µs** per admission, flat in *n*, and within noise of
  the 7.6 ms measured with the sweep deleted outright.

  The list is now bounded at twice the live count rather than exactly it, which
  is the whole price; a new `LocalBackend::trackedPendingCount()` makes that
  observable. `cancelPending` is unaffected and still fails every live
  completion on a backend swap or `~Bridge`: it never saw dead entries in the
  first place, because `weak.lock()` has always skipped them. See
  `docs/spec/core/backend.md`, "The pending list and its amortised compaction",
  and morph#528.

- **`Quantity::equation()` writes out at most 100 derivation steps by default,
  and takes the limit as an argument.** A derivation has no bound — a
  data-driven `total = total + row` loop records one step per iteration — and
  `equation()` used to render every one of them: 100,000 steps produced a
  **500,001-character** first line in **58.8 s** (clang 22.1.8, `-O1` under
  ASan+UBSan). It now produces **502 characters in 0.057 s**, with the deep end
  of the derivation collapsed to an `e1` whose value carries a legend line:
  `e1 = 99900 (elided at the 100-step limit)`. The result line is unaffected —
  eliding changes the account of how a value was reached, never the value.

  **Public signature change**:
  `equation(std::size_t maxSteps = kDefaultEquationSteps)`. Source-compatible
  (every existing call site compiles and keeps working), but the *output* of an
  existing call changes once a derivation passes 100 steps. Callers that want
  the old rendering pass `kEquationStepsUnlimited`; `0` returns the formatted
  value alone. The limit is a parameter rather than a constant because how much
  of a derivation is worth reading is the reading layer's decision, not the
  value type's — an audit log and a tooltip do not want the same answer. The
  default sits at the human end of the range because the two errors are not
  symmetric: too low costs a caller one argument, too high costs everyone a
  half-megabyte line they never knew was unbounded. Pre-1.0, per
  `docs/spec/VERSIONING.md`. See `docs/spec/util/quantity_type.md`, "The
  rendering is bounded; the derivation is not", and morph#582.

  Rendering a derivation **in full** also got cheap, which is a separate half of
  the same issue: `combine` appends to its left operand instead of copying it
  into a fresh string, so the left-leaning chain an accumulate loop records is
  linear rather than quadratic in its depth — 70,000 steps rendered whole went
  from 27.7 s to 0.11 s under ASan+UBSan, and from over ctest's 120 s timeout to
  1.3 s at `-O0` under TSan. The `[slow]` tag and 600 s timeout exception added
  for that test in morph#590 are gone again; every test is back under one 120 s
  cap. A right-leaning chain and a chain of unary negations still copy the big
  operand per level and are still quadratic — the step limit is what bounds
  those.

- **`Completion<T>` has a stated value-handling contract, and `T` no longer has
  to be copyable.** `std::move_constructible<T>` is now the whole type
  requirement; copyability became a *per-handler* obligation, diagnosed where
  the handler is written. A handler taking `const T&` costs **zero** copies, one
  taking `T` by value costs **exactly one**, and neither number depends on how
  many handlers are attached or on which side of the settle they attached.
  Measured with a copy-counting `T`, the budget was **N + 2M** (N handlers
  attached before settling, M after) and is now **one per by-value handler**:
  three `const T&` handlers before a settle plus three after went from 9 copies
  to 0. Mechanically, `onOk` is erased as
  `std::vector<std::function<void(const T&)>>` and `CompletionState<T>` derives
  from `std::enable_shared_from_this`, so both dispatch closures read the stored
  value in place instead of carrying a copy. `Completion<std::unique_ptr<int>>`
  now instantiates and fans out; `IExecutor::post` is unchanged, because the
  closure captures a `shared_ptr` rather than the value.

  **Public signature change**: `then()`, `thenDetached()` and their gated
  overloads take `std::function<void(const T&)>` rather than
  `std::function<void(T)>`. Source-compatible for lambdas taking `const T&`,
  `T` by value or `auto` by value, and for existing `std::function<void(T)>`
  objects — all 312 `.then(` call sites in the tree compile unchanged. A handler
  taking `T&` or `T&&` would not; none exists. Pre-1.0, per
  `docs/spec/VERSIONING.md`. See `docs/spec/core/completion.md`,
  "Value-handling contract", and morph#553.

- **`morph::log` no longer takes over a consumer's `stderr` by default.**
  `LogState::minLevel` defaults to `LogLevel::warn` instead of
  `LogLevel::debug`, so linking morph no longer emits its dispatch tracing
  unasked — a plain `morph_tests` run wrote 2,949 such lines against 23 lines of
  actual test output. `setLogLevel(LogLevel::debug)` restores the previous
  behaviour in one line. The new default is deliberately the same in every build
  configuration rather than keyed on `NDEBUG`: `minLevel` is a default member
  initializer in a header, so a configuration-dependent one would give
  translation units compiled with different settings two definitions of
  `LogState` and of the inline `logState()`, an ODR violation the linker
  resolves silently. Pre-1.0, so no deprecation window; see
  `docs/spec/core/logger.md`, "The default level".
- **Every Catch2 test binary takes `--log-level` and is silent by default.**
  The suites exercise error paths on purpose, so even `warn` left 54
  `[ERROR]`/`[WARN ]` records that read as failures but are not; test binaries
  now default to `LogLevel::off` and accept
  `--log-level=debug|info|warn|error|off`, falling back to
  `$MORPH_TEST_LOG_LEVEL` when the switch is absent (CI sets it to `debug`,
  because `ctest` gives no place to thread an argument through). A default
  `morph_tests` run is down from 2,972 lines to 24. Implemented by replacing
  `Catch2::Catch2WithMain` with `morph_test_main` — a Catch2 event listener
  cannot add a command-line option, since listeners are constructed after the
  parser is built. The four Qt-owning mains keep their own `main` and call the
  same `morph::testkit::configureSession()`.

### Added

- **The development inspector** (spec 6 §21). In a build with
  `MORPH_UI_DEV_TOOLS`, `ui::Inspector` is a read-only view of a mounted
  screen: `nodes()` lists every mounted node with its kind, `id`, `testId`
  and evaluated properties; `queries()` every query and mutation with its
  cache key, state (`idle`, `pending`, `fresh`, `stale`, `error`), age, last
  error and action; `commandLog()` the latest command lists the screen ran,
  with their batch; `counters()` the reactive runtime's counters. Its one
  action, `refetch(query)`, runs the document's `refetch` command as a user
  event. `DocumentScreenHost::inspector(handle)` hands it out instead of the
  screen, and `MountedShell::inspectFocused(visit)` reaches the focused
  screen. On Qt Quick, `qt_quick::InspectorWindow` shows it, and Ctrl+Shift+I
  opens it when `FrontendConfig::devTools` is set (the generic client's
  `--dev`). A build without the switch contains none of it.
  `reactive::Runtime::stats()` (`RuntimeStats`) counts flushes, Effects per
  flush, batches and misuses in every build.

- **Development reload** (spec 5 §12, spec 6 §21). The generic client started
  with `--dev`, or `MORPH_UI_DEV=1`, re-sends `ui-hello` every second and, when
  the manifest digest changed, remounts the shown screen on its changed
  document; a client without it reads the digest once per connection. The
  library pieces a downstream client would otherwise copy:
  `UiClient::poll(session, knownDigest, done)` is the poll step, which sends
  only `ui-hello` while the digest is unchanged; `changedDocuments(before,
  after)` names the documents two manifests differ in; `reloadDocuments(...)`
  loads them and remounts the mounted screens that show them;
  `DocumentScreenHost::remount(handle, document)` remounts one screen in
  place, keeping its handle, params and identity. A remount keeps each state
  of the screen's own scope that the new document declares under the same
  name and type (`MountOptions::keepStateOf`); a new document that does not
  load, or that the interpreter refuses, keeps the old one and is reported.
  The CMake option `MORPH_UI_DEV_TOOLS`, off by default in release build
  types, decides whether the client's poll is built at all.

- **The close guard's three choices** (spec 6 §15). A `CloseGuard` now
  answers with a `CloseChoice` instead of a bool: *save and close* runs the
  screen's `onSave`, waits for the work it started, and closes only a screen it
  left clean, calling `DocumentScreenHostOptions::saveFailed` otherwise;
  *discard and close* does not save; *cancel* keeps the screen. `ScreenHandle`
  gains `canSave()` and `save(done)`, which a host screen's handle overrides to
  offer saving. A guard written as `decide(true)`/`decide(false)` becomes
  `choose(CloseChoice::Discard)`/`choose(CloseChoice::Cancel)`.

- **Route history** (spec 3 §10). `ui::RouteHistory` keeps the route of the
  screen a shell shows in an `ui::IHistory`, such as the browser's: the first
  screen replaces the starting entry, later ones push, and a move back or
  forward reopens the entry's route, or the start screen for one the session
  cannot open. `initial()` is the route a reloaded page or a shared link holds.
  `fragmentOf`/`routeOfFragment` write and read the `#/<route>` fragment, and
  `ui::testing::MemoryHistory` is the tests' history, and on WebAssembly
  `qt_quick::BrowserHistory` is the page's, which the generic client uses.

- **An `arrange` point orders and hides a column's or row's children.** The
  container a screen's `arrange` point names now lowers to a keyed list over its
  children's ids: the stored `[{"id", "hidden"}]` choice orders them, hides some,
  and leaves a child it does not name at its declared place after them, and a
  new choice moves the widgets rather than rebuilding them. The loader requires
  the container to be a `column` or `row` whose children all have ids, named by
  one point only. The author builder is `Scope::arrangePoint`. A `customize`
  node of the point is its editor: every child, hidden ones included, with a
  checkbox that shows or hides it and buttons that move it a place; an edit
  stores the whole arrangement and calls `preferenceChanged`.

- **A bare `math::Rational` member can declare its places and be entered as one
  decimal.** Its schema was the `{num, den, dp}` object, so a form rendered three
  integer inputs and 12.34 was typed as 1234, 2 and 100. `FieldMeta::decimals`
  on a `Rational` (or `std::optional<Rational>`) member is now emitted as
  `x-decimalPlaces`, which makes the field a `Decimal`; an undeclared member is
  unchanged.

- **`parseDecimal(text, dp?)` turns typed text into a number.** A text input's
  `event` is text, and no expression turned it into a number a body could
  carry, so a cell feeding a calculation could not be written. `parseDecimal`
  reads the text in the client's locale as an exact decimal through
  `render::parseDecimal`, at `dp` places when given; text that does not spell a
  number yet is `null`, not an error. The author builder is
  `ui::author::parseDecimal`.

- **A wire transport sends an envelope of any kind and reads its reply.**
  `morph::backend::IEnvelopeTransport::request(envelope, cbExec)`, implemented by
  `SocketBackend` and `QtWebSocketBackend`, sends the envelope with the session it
  carries and resolves with the reply, `ok` or `err`; a request made before the
  socket connects is held until it does. `ui::exchangeOver(transport, cbExec)`
  turns it into the `ui::Exchange` a `UiClient` opens a bundle through, so a
  client can fetch an application's screens over a real connection.
- **Focus after mount**: `ui::Common::focusId` and `ui::Mounted::focus(name)` move
  keyboard focus to a mounted widget by name; the interpreter names each element by its `id`, so a document's
  `{"focus": id}` moves focus in the view tree.
- **The app root scope**: `ui::Interpreter::mountApp` mounts the app document once per session as an
  `ui::AppRoot`; screens read its names as `app.name` and write its state with `set`.

- **Theme tokens (`ui-theme/1`).** Header-only in the base `morph` target (`ui/theme.hpp`), and
  `qt_quick::applyTheme` in `morph::qt_quick`.
  - DTCG 2025.10 token files are parsed (`parseTokens`), layered and alias-resolved (`resolveTokens`,
    `resolveTheme`), refusing a cycle, a missing reference and a chain longer than 64.
  - A theme index (`{"vocab": "ui-theme/1", "base": …}`) lists the files of each variant, density and surface;
    `UiRegistry` refuses a theme file that does not parse, and a bundle any combination of whose theme does not
    resolve.
  - `themeValues` fills the closed `ui-theme/1` set, a missing token taking its `MorphUi` default; `applyTheme`
    sets it on the `Theme` singleton, whose colour properties are now writable, and adds `accent` and `focus`.

- **Message catalogues from the bundle.** Header-only, in the base `morph` target (`ui/catalogue.hpp`).
  - A `messages` file is `i18n/<locale>.json`, a flat map of key to a MessageFormat 2 pattern.
    `UiRegistry::addFile` refuses one with another id, a refused shape or a pattern outside the `ui/1` subset.
  - `ui::loadCatalogues` reads a verified bundle's catalogues into `ui::MessageCatalogues`, leaving out and
    noting what it cannot use; its `provider()` tries the exact locale, then the language.
    `ui::Session::setTranslations` installs it, and `{"setLocale": …}` re-resolves every `t` through it.
  - `ui::textInEveryLocale` and `ui::matchesInAnyLocale` find a title in every locale the bundle has.

- **Preferences: customization choices stored per person on the server.** Header-only, in the base `morph`
  target (`ui/preferences.hpp`, `ui/preference_sync.hpp`).
  - `ui::IPreferencesStore` keeps a choice's JSON text by `PrefKey{person, app, scope, point}`;
    `ui::MemoryPreferencesStore` is the framework's store, on its own strand.
  - `ui::registerPreferences(store, dispatcher, registry)` registers the preferences model
    (`morph.preferences`, actions `load`, `set`, `remove`) with a factory that injects the store. The model
    keys every entry by the verified session's principal, never by the request; without a verified principal
    it reads nothing and refuses writes. A value is at most 16 KiB of JSON by default.
  - `ui::PreferenceSync` loads a mounted screen's stored choices in one call, ignoring any that no longer fit
    the point, and writes what `preferenceChanged` and `resetPrefs` report. `ui::Screen::document()` returns
    the mounted document.

- **`ui-file`, the file side channel (spec 6 §18).** `ui/file_store.hpp`:
  `IFileStore` and `MemoryFileStore`, chunked uploads, and files read by a
  principal-bound, unguessable reference. `UiService` serves `ui-file` when given
  a store: an upload is authorised as the mutation that will reference it, a
  download by its reference. `ui::FileTransfer` uploads and downloads from the
  client with progress, and `InterpreterHost::uploadFor` tells a host which
  mutation an upload is for.

- **`ui-evaluate`: an action body evaluated on the server without running it**
  (spec 5 §7). `ActionDispatcher::evaluate` decodes, reconciles, recomputes and
  checks a body and returns it with its field errors (`forms::fieldErrors`) and
  whether an `execute` of it would reach the model. `UiService` answers
  `ui-evaluate` with it, authorised as the action itself.
  `ui::evaluatorOver` sends one from the client, and `BridgeDispatcher` takes it
  for a document's `evaluate` queries.
- **The host vocabulary (`host/1`): commands and values a client application registers.** Header-only, in the
  base `morph` target (`ui/host_vocabulary.hpp`).
  - `ui::HostVocabulary` registers commands (name, version, typed arguments, `safeForUntrusted`, `run`) and values
    (name, version, type), checks a command's arguments against their types before it runs, refuses an unsafe
    command until `setConnectionVerified(true)`, pushes values into the session reactively, and fills
    `HelloRequest::hostCommands`/`hostValues` with `describe`.
  - `ui::Session::setHostCommands` installs the client's runnable command names and the runner; a missing or
    refused command is reported and does not run.

- **The host contract (spec 6 §3, §4, §20).** `ui/host.hpp`: `ScreenHandle`
  (`title`, `dirty`, `identity`, `requestClose`, `forceClose`) and `ScreenHost`
  (`mount`, `identityOf`, `onNavigate`). `DocumentScreenHost`, the framework's
  host over documents, closes a screen by the spec's protocol: it waits for
  `onClose`'s work, posts `done` once, joins a second request, and puts a dirty
  screen without `onClose` to the host's `CloseGuard`. `ui/route.hpp`:
  `routeOf` and `parseRoute`, the string form of a screen instance.
  `Screen::pending()` and `Screen::beginClose()` are what the protocol reads.

- **The forms engine, headless: `include/morph/forms/engine/`.** Header-only, in the base `morph` target; it
  depends on `morph::reactive` and the UI document's values and expressions, never on a renderer. See
  `docs/spec/forms/engine.md`.
  - `FormModel::fromSchema` reads the schema JSON the emitters write into a form's model; `forAction<A>()` reads
    `schemaJson<A>()` through the same reader. Nested objects and collections of objects are fields, and the
    `epochSeconds` / `epochDays` widgets are date-time and date kinds over an integer.
  - `x-rules` are translated into `expr/1` and evaluated by `ui::evaluate`, three-valued and exactly; a
    presentation rule applies to every field it names.
  - `FormSession`: per-field drafts, exact encodings, readiness, the body in `x-order`, automatic and explicit
    submission as an `Exclusive` mutation, prefill, reset, and Choice options as a query keyed on the parents.
  - `handlerSubmitter` / `handlerChoiceFetcher` route a form to the application's own `BridgeHandler`s;
    `Form<A, M, S>` adds typed `set<>`, `value()` and `lastResult()` and joins `A`'s `validate()` to readiness.
  - `formView` (`form_view.hpp`) renders a session through the view tree, so one form draws on every frontend;
    `Overrides` (`overrides.hpp`) replace a field's control by path, widget, unit or kind. `FieldOverlay` applies
    a document's `fields` (omit, hidden, label, unit, decimals, widget, blankAs) to the model.
  - The interpreter lowers `form` nodes: the schema from the new `Catalog::schema`, submissions through the
    node's model alias, the prefill followed, `onSubmit`/`onSuccess`/`onError`, and the form's values as elements
    (`{"ref": "<form>.<field>.value"}`). A form document renders on Qt Quick and on the terminal.
  - `CollectionSession` (`collection.hpp`) lists a `v-*` view's rows through a query, keeps them as a
    `table::VectorSource` for the table engine, runs row and collection actions with exact bound bodies, holds a
    `confirm` action until answered, and edits a row in a prefilled `FormSession`.
  - `WizardSession` (`wizard.hpp`) runs a `w-*` wizard as one `FormSession` per step: a step is done while its
    body is the one that succeeded, Next waits for that, and entering a step applies its prefill from what earlier
    steps resolved.
  - `collectionView` and `wizardView` (`collection_view.hpp`, `wizard_view.hpp`) render the two sessions through
    the view tree: a table of exact cells with the row actions, the confirm and editor dialogs or a master-detail
    side form, and a wizard's header, current step and Back/Next. `CollectionChrome` and `WizardChrome` let a host
    draw those parts from its own kit, driving the same session calls.
  - The interpreter lowers `collection` and `wizard` nodes to them, from the new `Catalog::view` and
    `Catalog::wizard` lookups, every call through the node's model alias. A collection and a wizard document
    render on Qt Quick and on the terminal.
  - Parity with the QML renderer is measured: the 46-row rule corpus and a body corpus written by the QML
    renderer itself (`tests/data/body_corpus.json`), byte for byte, with the deliberate differences named.
- **`render::parseDecimal`**: locale entry text to an exact `math::Rational`, refusing more places than declared
  rather than rounding.
- **`forms/blank_as.hpp`** holds `BlankAs`, which `forms.hpp` includes, so code naming it need not include the
  schema emitters.

- **The UI service: `ui-hello`, `ui-catalog`, `ui-fetch` and content-addressed bundles.** Header-only, in the
  base `morph` target (`ui/bundle.hpp`, `ui/service.hpp`, `ui/service_client.hpp`). `hello` and
  `kProtocolVersion` are unchanged; a server without the service answers `unknown envelope kind: ui-hello`.
  - `backend::IEnvelopeService` and `ServerConfig::services`: `RemoteServer` hands a kind it does not answer
    itself to the first service that serves it, with the verified principal already stamped. Built-in kinds
    cannot be taken over; a null service is refused at construction.
  - `ui::UiRegistry` validates an application's screens, app document, themes, message catalogues and
    components at registration and builds a `ServedBundle` whose manifest lists every file by SHA-256.
    `ui::UiService` serves it. Every request calls the authoriser (`ui`/`hello`, `ui`/`catalog`, `ui`/`fetch`);
    the catalog lists a screen only when the principal may run every query it declares at its top level,
    hiding or disabling it by `whenDenied`, and carries the permitted action ids and the load-time facts.
  - `ui::UiClient` opens a bundle over a caller-supplied transport, verifies the manifest against the
    `ui-hello` digest and every file against the manifest, and keeps what it verified in a `VerifiedCache`:
    an unchanged manifest fetches nothing, a changed byte refuses the bundle, and `openOffline` starts from
    the last verified bundle.
  - Every body is bounded (64 KiB requests, 4 MiB files, 4096 files, 64 levels of JSON), and a
    must-understand (`!`) key is refused.

- **`morph::qt_quick`: the Qt Quick renderer and frontend** (`MORPH_BUILD_QT_QUICK`, default off; needs
  `MORPH_BUILD_QT` and Qt 6.5+ Quick). A compiled STATIC library with the private QML module `MorphUi`, one
  component per node kind. See `docs/spec/qt_quick/`.
  - `qt_quick::Backend` implements every `ui::IViewBackend` factory with Qt Quick items and passes every case of
    `ui::testing::conformanceCases()` on the real engine, driven by mouse and key events sent to an offscreen
    window. Keys cross into QML as text, so an id above 2^53 is exact; a list change is the mount's fewest moves,
    each one stacking-order change that keeps the moved item.
  - `qt_quick::Components`: bundle components verified by SHA-256 and compiled in a contained engine, host
    components by version, and a restyle map checked against each kind's `MorphUi` API; a component that cannot be
    loaded leaves the fallback and is reported once. `Backend::createCustom` loads one; the view tree does not yet
    carry a `custom` node's props and events to it (#923).
  - `qt_quick::Frontend` (`qt_quick::frontendOption`, named `"qt"`) runs an `AppSource` in a window through
    `ui::runApp`; `FrontendConfig::mountShell` mounts the shell on the backend. `qt_quick::QtScheduler` is the
    runtime's `Scheduler` on `QTimer`s.
  - Every `MorphUi` component passes `qmllint` without a warning, checked by a ctest case. The WebAssembly build
    comes separately.

- **`morph::ui`: the UI document and `expr/1`.** Header-only, in the base `morph` target. A screen
  defined as JSON on the server loads into a C++ model and is checked before anything mounts it.
  - `ui::Value` and `ui::Type` (`value.hpp`): the document's typed values — exact `int`, `decimal`
    and `quantity` over `math::Rational`, timestamps, lists and records — and their JSON form, which
    refuses a number with a fraction.
  - `ui::loadDocument` (`document.hpp`) parses a screen or the app document into `ui::Document` and
    refuses it, with a JSON Pointer and the reason, when it breaks a rule of `ui/1`: a name that
    does not resolve in its scope, a type that does not check, a cycle among `let` entries, state
    inits or watches, an expression above 256 nodes, an unknown kind, command or function, an
    unknown must-understand key, or a placement, target, component or customization rule. With the
    application's catalog facts (`ui::Catalog`) it also refuses unknown models and actions, an
    `instance` key on a model that is not keyed, an optimistic write to a server-calculated field
    and an offline-queued credential.
  - The `expr/1` evaluator (`expression.hpp`): every expression form of the document, the function
    library — three-valued logic, exact arithmetic with unit conversion, strings, lists and the
    display functions over `render/locale_format.hpp` — and a total `evaluate` whose runtime errors
    are `null` values reported on the environment's diagnostic channel.
  - `t` reads messages in a subset of MessageFormat 2 (`message.hpp`): placeholders, `:number`,
    `:string`, and `.match` on CLDR plural categories, exact numbers and strings.
  - Shared JSON corpora of documents, expressions and messages under `tests/ui/corpus/`.

- **`morph::tui`: the terminal renderer and frontend** (`MORPH_BUILD_TUI`, default off). A compiled STATIC library
  over core-cpp's `core::tui`, linking libunicode 0.9.3 (found, else fetched).
  - `tui::Backend` implements every `ui::IViewBackend` factory with terminal widgets laid out in cells, and passes
    all 34 cases of `ui::testing::conformanceCases()` with a probe that drives it through `core::tui` input events.
  - `tui::Frontend` (`tui::frontendOption`, named `"tui"`, usable when stdin is a terminal) runs an `AppSource` on one
    caller-driven `IoLoop`; `FrontendConfig::mountShell` mounts the shell on the terminal backend. Ctrl+C and SIGINT
    quit with exit code 130 after restoring the terminal.
  - `tui::LoopExecutor` runs tasks in later turns of the loop, as the runtime's owner and every handler's callback
    executor.
  - A terminal's pasted paths are a drop zone's file drop. See `docs/spec/tui/frontend.md`.

- **`morph::ui`: the document interpreter.** `ui::Interpreter::mount` (`interpreter.hpp`) turns a
  loaded document into reactive state and a view tree mounted through `ui::Mounted`, on any backend.
  - Queries share a per-session cache (`ui::Session`) keyed by model type, instance, action and
    canonical body: the latest key wins, `debounce`, `refreshEvery`, `staleTime` and `refreshOn`
    across screens; mutations run `exclusive`, `serial`, `latest` or `parallel`, with `patch`,
    optimistic writes that roll back in any order, and invalidation in the success batch.
  - Relations: controlled inputs that never overwrite the user's edit, checks, `ready`, the
    `showErrors` policies, watches with `source: "user"`, dependent options with `onStale`.
  - Every command of `ui/1`; those only the application can carry out (`navigate`, `focus`, `host`,
    `switchBackend`, transfers, `signIn`, …) go through `ui::InterpreterHost`.
  - Model calls go through `ui::Dispatcher`; `ui::BridgeDispatcher` sends them over the bridge's
    model-free seams (`bindByType`, `executeRaw`, `attach`).
  - A model-backed `table` is reported and not yet lowered.
- **`morph::ui::author`: screens written in C++ on the server** (`author.hpp`). Typed builders write
  the UI document: expression handles with operators (`a + b`, `a < b`, `a && b`, `!a`,
  `x.orElse(y)`) and member-pointer field reads; queries, evaluations and mutations named by their
  action type, whose bodies are `{&Action::member, handle}` pairs checked at compile time; every
  node kind and command, the lifecycle keys, `refreshOn` through the model handle, `form` with its
  `fields` overlay, `dataTable`, `custom` and host components, and customization points.
  `ScreenRegistry` and `MORPH_REGISTER_SCREEN` emit a screen's JSON once and register it only when
  `loadDocument`, with catalog facts taken from the builders' model and action types, and the
  accessibility rules of spec 5 §11 (`checkAccessibility`) both accept it; a refusal names the
  path and the rule. Goldens of builder output are under `tests/ui/golden/`.

- **`morph::ui`: the view tree, its mount and the frontend seam.** Header-only, in the base `morph`
  target.
  - An immutable view tree of the UI document's palette (`view.hpp`): every property a constant or a
    slot, a reactive value with an optional stable id (`ui::slot`), and every event a command sink;
    keyed `forEach` and `table` over any row type. Besides the base kinds it carries banner, badge,
    progress, steps, key-value, empty state, drawer, splitter, collapsible, drop zone and `custom`
    (mounted as its fallback); the common properties `a11y`, `testId`, `tooltip`, `surface`, `keys`
    (keyboard chords, the innermost declaring widget takes one) and `autofocus`; a field state
    (`readonly`, `required`, `errors`, `stale`) on text and inputs, and a text input's `onCommit`;
    and menus with icons, shown chords, check marks, enablement and submenus.
  - The backend contract (`backend.hpp`): one widget interface per kind and an `IViewBackend` with a
    typed factory each. No setter calls a handler, a setter with the value a widget shows changes
    nothing, and a widget the user cannot reach takes no input.
  - `Mounted` (`mount.hpp`) builds a tree's widgets once and keeps them current through
    equality-gated bindings. Switch cases, Tabs pages, Dialog content and ForEach/Table rows mount
    all or nothing into child scopes, torn down child-first, with owners' bindings running first;
    rows keep their identity per key and reorder with the fewest moves. Input widgets are
    controlled by their slots, as are a drawer's `open`, a splitter's `sizes` and a collapsible
    section's `open`: a refused request snaps back, an accepted one costs no setter call.
  - The frontend seam (`frontend.hpp`): `AppContext`, `AppSource` (`open`, `switchBackend`,
    `close`), `Bundle`, `ConnectError`, `Backend`, `Frontend`, and `selectFrontend`, which picks a
    frontend from `--ui`, `MORPH_UI` or the first usable one and returns a `FrontendError` naming the
    built ones; `runApp` fixes the order a frontend opens a source, mounts its shell and tears both
    down.
  - `testing::RecordingBackend`, a headless reference backend with an operation log, a golden dump
    and user-interaction helpers, and the conformance cases every renderer runs through its own
    `ConformanceProbe`.

  See `docs/spec/ui/view_tree.md`, `backend_contract.md` and `frontend.md`.
- **Model-free dispatch.** `RawHandler` binds a model by its registered type
  id and dispatches actions by id with a JSON body, for a client compiled
  without the model's type. Calls carry the default session, the execute
  deadline, `pendingCalls()` accounting, cancellation and `switchBackend`
  re-binding exactly as typed calls do. A shared handler attaches by a string
  key, and `RawHandler::executeOn` runs a keyed action on the instance it
  names or rejects it. The underlying `Bridge::bindByType`,
  `Bridge::executeRaw`, `Bridge::executeRawOn` and `Bridge::attach` are public
  for callers that manage bindings themselves; `Bridge::attach` refuses an
  empty key and a private binding.

- **`morph::reactive`: a signal graph, view state and declarative control.** Header-only, in the
  base `morph` target.
  - `Signal<T>`, `Computed<T>`, `Effect` and `Scope` over a `Runtime` bound to a serial owner
    executor: glitch-free, batched, one posted flush per change, owners' Effects before those of the
    scopes they own, a flush deferred while a widget event runs, a bounded re-post after a throwing
    Effect, an equality skip that looks through element types (`kEqualityUsable`,
    `EqualityPolicy`), a `RuntimeOptions::afterFlush` hook for a frontend's redraw, and misuse
    reported through the owner probe and then refused in every build.
  - `Store<ViewState, Msg>` with a compile-time exhaustive update (`ExhaustiveUpdate`), and
    `request()`.
  - `Query` (a latest-wins async resource keyed on tracked state, with a timed refresh and a
    debounce through `QueryOptions`), `Mutation` (a tracked command with an `Exclusive`, `Serial`,
    `Latest` or `Parallel` concurrency mode, `successCount()`, and the queries it invalidates
    through `InvalidationLink`s refetched in one batch) and `Subscription`, over a `BridgeHandler`
    (whose callback executor is checked against the owner) or any `Completion`-returning fetcher;
    `errorMessage`.
  - `Scheduler` and `TimerHandle`, the timer seam a frontend implements on its event loop, and
    `testing::ManualScheduler` for deterministic tests.

  See `docs/spec/reactive/signals.md`, `store.md` and `control.md`.
- **The owner test kit is installed.** `morph::testing::StepExecutor`
  (`<morph/testing/step_executor.hpp>`) and `morph::testing::OwnerProbeRecorder`
  (`<morph/testing/owner_probe_recorder.hpp>`) ship in the `morph` target, so a test kit built on
  them depends on nothing outside the installed headers.

- **Coroutines on `core::async`.**
  - `Completion<T>` is awaitable: `co_await std::move(completion)` yields `T`
    or rethrows, resumes on the executor the coroutine suspended on (core-cpp's
    current-executor context), and honours a stop request on the awaiting
    coroutine's token.
  - `morph::async::spawn(executor, task)` starts a coroutine from ordinary
    code, with every step on that executor.
  - `morph::async::delay(scheduler, duration)` is a stop-aware timer.
  - A model's `execute` may return `core::async::Task<R>`. The bridge drives it
    on the model's strand, and the model's next action waits until the Task has
    completed. `ActionTraits<A>::Result` is `R`.
  - `ActionDispatcher::dispatchAsync` runs Task handlers remotely;
    `ActionDispatcher::dispatch` throws `std::logic_error` for one, and
    `ActionDispatcher::dispatchesAsync` says which of the two an action needs.
  - `RemoteServer` now replies `err "unknown exception"` to a handler that
    throws something other than a `std::exception`, where it used to send no
    reply.
  - `LimitPolicy::executeTimeout` also stops a suspended Task handler, so the
    model's next action is not held behind it.
  - A Task handler follows `ActionRecordingError` as an ordinary handler does:
    once its Task has completed, a result that will not serialise or a journal
    append that throws reaches the caller as `ActionRecordingError`, and is
    never journalled as `Outcome::Failed`.

  See `docs/spec/core/coroutines.md`.

- **`SlotRegistry.byKind(kind, component)` — one host control per kind of
  control.** The JSON type `byType` keys on does not identify a control: a
  `Quantity` and a nested object are both `"object"`, a `Choice` is
  `"integer"`, an enum and a `Timestamp` are `"string"`. Field descriptors now
  carry `kind` (`quantity`, `choice`, `enum`, `datetime`, `date`, `boolean`,
  `integer`, `number`, `string`, `array`, `objectArray`, `object`), and
  `resolve()` takes it as an optional sixth argument, consulted after unit and
  before type. See `docs/spec/forms/forms.md`, "Theming / component-override
  registry" (fixes #812).
- **CollectionView and WizardView chrome goes through `SlotRegistry.byChrome`,
  and both hand their registry to the forms they embed.** Their title, column
  headers, row cells and buttons, confirm and editor dialogs, and Back/Next were
  hard-coded, and the editor/step `DynamicForm`s got no `slotRegistry` at all, so
  a host's field slots and form chrome stopped at the view's edge. New
  `slotRegistry` properties and roles `collectionHeader`, `collectionRow`,
  `confirmDialog`, `editorDialog` (a `contentItem` the editor is reparented
  into), `wizardHeader` and `wizardNav`; the chrome's `fire()`/`accept()`/
  `next()` make exactly the built-in buttons' calls, gates included. See
  `docs/spec/forms/views.md` and `workflows_navigation.md`, "Chrome slots"
  (fixes #813).

- **Chrome slots: a host replaces DynamicForm's labels, containers and buttons,
  not only its controls.** `SlotRegistry.byChrome(role, component)` /
  `resolveChrome(role)` register one Component per role — `fieldLabel`,
  `fieldHelp`, `section`, `accordion` (falls back to `section`), `tabset`,
  `header`, `status`, `submitButton`, `preview`, `result` — each loaded in place
  of the built-in, which is hidden. Container chrome declares a `contentItem`
  the form creates its field grid inside, so every field still exists once and
  keeps its `field_<name>` objectName. A label chrome gets live `required` and
  `invalid` states (`DynamicForm.fieldInvalid(name)`); the status line's text is
  now `DynamicForm.statusText`. With nothing registered, every form renders as
  before. See `docs/spec/forms/forms.md`, "Chrome slots".
- **`DynamicForm.prefill(values)` / `prefillFromJson(text)` — load a stored
  record for editing.** Every prefill path wrote *control text*, so an editing
  flow had to turn each wire value into the text its control holds by hand —
  a `{num,den,dp}` into locale digits, an ISO instant into the display zone, a
  row of a `std::vector<Row>` into cell texts. `decodeFieldValue(field, value)`
  is now the inverse of the encoders, and `prefill` replaces the draft from a
  payload, re-seeds every control and slot (`fieldText`, `rows`), re-selects
  fetched `Choice`s and never submits. Prefilling and editing nothing
  assembles the same payload. See `docs/spec/forms/forms.md`, "Prefill"
  (fixes #814).

- **A host slot can draw a `std::vector<Row>` member, and the form encodes it.**
  A collection of objects had no built-in control and was reported
  unrepresentable, so a form carrying one could not be submitted whatever the
  host drew. When a `SlotRegistry` slot claims such a (top-level) member,
  `DynamicForm` now describes the row type as `field.itemFields` (the grid's
  columns: label, unit, decimals, read-only, required, kind flags), accepts the
  rows as `{member: cellText}` objects, and encodes every cell with the encoder
  the same member gets at the top level (`encodeFieldText`) — a `Quantity` cell
  is exact, an over-precise one is refused, a blank required cell keeps the form
  unready. Slots gain four optional members, assigned only when declared:
  `fieldText` (the retained value, kept current through prefill, reset and tab
  rebuilds), `rows`, `setRows(rows)` and `form`. Without a slot nothing changes.
  See `docs/spec/forms/forms.md`, "Collections of objects — a host slot draws
  them".

- **`FieldMeta::unit` / `FieldMeta::decimals` — a display unit and precision
  for a plain `double`/`float`/integral member.** A DTO holding lab readings as
  plain `double`s had no way to tell a renderer "kg/m³, three decimals": that
  knowledge lived only in `Quantity`'s type. `unit` is emitted as the
  property's `ExtUnits` (the key a `Quantity` already carries, so the shipped
  renderer's unit suffix, `SlotRegistry.byUnit` and view columns all see it
  unchanged); `decimals` is emitted as the new `x-displayDecimals`, **not**
  `x-decimalPlaces`, because the latter switches a property to the exact
  `{num,den,dp}` encoding a `double` cannot decode. `DynamicForm` keeps the
  JSON-number encoding, refuses an entry with more fraction digits than
  declared (as it does for a `Quantity`), spells the placeholder from it, and
  hands slots `field.decimals` / `field.decimalsDeclared`. Both keys are
  ignored on a `Quantity` member and apply at any nesting depth. See
  `docs/spec/forms/forms.md`, "Display unit and decimals for a plain member".

- **The MorphForms QML module installs, as the `forms_qml` component.**
  `cmake --install` of a `MORPH_BUILD_FORMS_QML=ON` build installed the
  controller-core header and nothing of the QML module, so a packaged morph
  (e.g. a vcpkg port) could not be used to render a form. It now installs and
  exports `morph::forms_qml` / `morph::forms_qmlplugin` together with the
  object libraries a static QML module needs (compiled resources, the plugin's
  static initialiser), and `qmldir`/`.qmltypes`/sources under
  `MORPH_INSTALL_QMLDIR` (exported as `morph_QML_IMPORT_PATH`). A consumer
  links `morph::forms_qmlplugin` and imports `MorphForms`;
  `scripts/check_forms_qml_install.sh` (CI `install-export-forms-qml`) builds
  and runs one against an install.

- **A locale numeric entry accepts an explicit `+`.**
  `morph::render::normalizeLocaleNumber` had no notion of a positive sign: a
  leading `+` fell through to the "any other character is malformed" arm, so
  `"+5"` was rejected in every locale, `"C"` included. It now takes a fifth
  `std::string_view positiveSign = "+"`, matched exactly as `negativeSign` is —
  the locale's own spelling as a whole string, plus a bare ASCII `'+'`
  everywhere. Measured over `QLocale::positiveSign` for the 711 locales Qt
  6.11.2 knows, 54 spell it with a bidi control mark before the `+` (U+061C,
  U+200E or U+200F; e.g. `ar_EG`, `ar_DZ`, `az_IR`, `ckb_IQ`) and the other 657
  use the bare `+`. Unlike the negative side there is no U+2212 analogue, so
  *every* non-ASCII spelling here is multi-code-point and whole-string matching
  is the only thing that can match any of them. **The sign is dropped, not
  carried**: canonical text is `-?[0-9]+(\.[0-9]+)?` and has no `+` in it, so
  `"+5"` yields `"5"`. **`formatCanonicalNumber` deliberately takes no
  `positiveSign` and never emits one** — `+` is the positive sign in 657 of 711
  locales, so emitting it would turn every positive number in every form from
  `5` into `+5`. The pair is therefore not a strict inverse across a positive
  sign, which is stated in `docs/spec/forms/forms.md`, "Locale data formatting",
  rather than left to be inferred from a missing parameter. The JavaScript
  mirror in `src/qt/forms/qml/DynamicForm.qml` carries the identical change and
  the renderer forwards `qtLocale.positiveSign` at the two entry call sites. The
  parameter is defaulted, so no existing call site changes behaviour. See
  morph#596.

- **Every form in the ladder's showcase GUI now renders through
  `morph::forms`.** `examples/kanban` gains schema-driven `CreateProject`,
  `CreateColumn`, `CreateSwimlane`, `CreateTask` and `AddComment` forms
  alongside the `Login` form it already had — six in total, none with a
  hand-written field or submit button. `BoardBridge` grows the same
  `schemasJson`/`submitIfValid`/`replyReceived` controller contract
  `ProjectAdminBridge` has, both serving one schema document
  (`gui_lib/kanban_schemas.hpp`); the five demoted `Q_INVOKABLE`s stay as plain
  C++ methods. `CreateTask`'s column/swimlane ids and `AddComment`'s task id are
  declared `hidden` in their DTOs' `fieldMetadata` and supplied by the view that
  owns the form, so "type a title in the column you want" survives the
  conversion with no row id on screen, and `CreateColumn::wipLimit` joins
  `optionalFields` so a blank WIP limit still means unlimited.
  `tests/test_gui_forms_render.cpp` drives each form in a real QML engine over a
  real backend and asserts the controls drawn, the body assembled and the row
  written.

- **An out-of-process scenario corpus covering every ladder rung.**
  `scripts/scenario/scenarios/` grows from 4 files to 72, and
  `scripts/scenario/scenario_coverage.py` now exits `0` on both of its axes:
  all 71 registered actions across the five server rungs are dispatched, every
  rung meets its workflow floor (pastebin 8, polls 10, bookmarks 12, ledger 15,
  kanban 20), all 8 envelope kinds are sent, and every refusal is either
  asserted or exempt with a written reason. Each file is a named journey
  sourced from its rung's own README, verified against a real
  `ladder_<rung>_server`, re-run against the database the first pass left
  behind, and mutation-tested.

- **`scripts/scenario/run_scenarios.py`**, the server lifecycle
  `morph_scenario.py` deliberately does not own: it starts one server per rung
  on a fresh SQLite database in its own working directory with the port bound
  to `0`, runs that rung's whole directory against it, and tears the process
  group down. `--twice` proves every file is re-runnable, `--mutate` proves its
  assertions are load-bearing, `--rung` and `--build-dir` narrow the run.

- **A replay outcome that distinguishes undelivered from rejected.**
  `morph::offline::ReplayOutcome` (`Succeeded`/`Rejected`/`Undelivered`) and a
  `SyncWorker::DetailedReplayFunction` overload taking it. Only `Rejected`
  spends an attempt against the 5-attempt retry budget, so a run of reconnect
  flaps no longer dead-letters queued work the server never saw — previously a
  transport failure and a server-side rejection were charged identically, and
  the budget is durable, so five flaps dropped every queued item through the
  same `DeadLetterSink` call and the same user-facing "could not be synced"
  state a genuine rejection produces. `SyncResult` gains `undelivered`. The
  boolean `ReplayFunction` is unchanged and keeps its exact previous meaning
  (`false` → `Rejected`); a throw is still charged, from either form.

- Root project docs: `CHANGELOG.md`, `SECURITY.md`, `CONTRIBUTING.md`.
- Planned specs: connection-scoped model cleanup
  (`docs/planned/connection_scoped_cleanup.md`), graceful shutdown & drain
  (`docs/planned/graceful_shutdown.md`), journal format versioning & retention
  (`docs/planned/journal_evolution.md`), GUI localisation
  (`docs/planned/gui_i18n.md`), with matching roadmap entries in
  `docs/todo.md` (A7, C5, B4, E-G10).
- GUI program: presentation rules (`visibleWhen`/`readonlyWhen`) in
  `docs/planned/gui_cross_field_rules.md`; accessibility assertions in
  `docs/planned/gui_renderer_toolkit.md`'s conformance kit; a
  banned-terminology check in `docs/planned/drift_guard.md`'s prose lint.
- API stability & versioning policy (`docs/spec/VERSIONING.md`, folded in
  from `docs/planned/api_stability.md`): the semantic-versioning rules, the
  stable (non-`detail`) surface definition, and the deprecation-window
  discipline morph commits to starting at 1.0. Backed by two new mechanical
  checks: the `include/morph/version.hpp` version constants (cross-checked
  against `CMakeLists.txt`'s `project(VERSION ...)` by
  `tests/test_version.cpp`), and the `deprecation-lint` CI job
  (`scripts/check_deprecated_markers.sh`) enforcing that every
  `[[deprecated("...")]]` marker names a replacement and a target removal
  version.
- **Keyed, shareable model instances.** One `BRIDGE_MODEL_KEY(Model, Action,
  &Action::field)` beside the existing registrations designates the action that
  defines a model's key and deduces the key type from that field, so the model's
  own class body says nothing about keys; further actions carrying the same key
  use `BRIDGE_KEY_FROM`, and creating actions use the `…_FROM_RESULT` variants.
  `BridgeHandler<M, AllowShared>` joins a server-side directory keyed on
  `(typeId, primary)`, so handlers in one process — or in two clients over one
  `RemoteServer` — reach the same instance. Adds `attach()`, `primary()` and
  `instances()` to the handler, the `primary`/`shared` envelope fields and the
  `attach`/`assign`/`instances` wire kinds, all additive. See
  `docs/spec/core/shared_instances.md`.
- **Instance subscriptions.** `BridgeHandler::subscribe<R>(cb)`, keyed on the
  result/state type, fires whenever an `R` is produced on the instance the
  handler is attached to — by any handler attached to it. Fan-out is per
  `Bridge`; there is no server-initiated push. See
  `docs/spec/core/bridge.md#subscription-semantics`.
- **`morph::table`, the table engine** (`include/morph/table/`, header-only).
  - `table::Engine` sorts, filters and maps a table's view over a
    `DataSource`, with exact keys (no double unless the column is a `Number`),
    invalid cells last in either direction, a stable multi-key sort, and the
    filter semantics of spec 7 §6. It emits `ViewChange` list operations
    (removed, moved, inserted, changed, or one reset) that replay the old view
    into the new one with minimal moves.
  - Large tables compute off the owner: on a worker executor, or in
    frame-budgeted steps on the owner when there is none. `pending()` brackets
    the work, and a superseded request is stopped and its result dropped,
    keeping the updates and `Changed` operations it had taken. Updates wait
    for a running job rather than stop it. A throwing collator or comparator
    is a `ServiceFailed` error (`onError` off the call). Handlers may call
    back in or destroy the engine, a source or `CellEdits`. Tables under
    2,000 rows compute in one step.
  - Updated rows are repaired once per owner turn without re-sorting;
    `ReorderPolicy::Deferred` keeps an updated or edited row in place until
    the view settles.
  - `TableQuery`, `Page<Row>`, `validate` and `table::apply` give a
    server-mode list action its body, reply, untrusted-input limits and
    reference implementation; `RowsSource<Row>` adapts typed rows;
    `PageWindow<Row>` holds a server-mode client's pages, ignoring replies to
    a query `reset()` replaced and fetching the rest of a page a server cut
    short.
  - `Selection` and `CellEdits` keep keyed selection and ordered per-row cell
    commits.
  - A forms schema marks a `TableQuery` member `x-table`, and
    `morph::views` derived columns now carry `kind`, `title`,
    `x-unitAlternatives`, `x-comparator` and `enum`, and leave out `x-hidden`
    members.

  Measured numbers are in `docs/spec/table/engine.md`. `QueryRowsSource`
  follows with `morph::reactive`.

- **`exec::IoLoopDriver::Caller`: an I/O loop turned by the thread that built it.**
  `IoLoop(IoLoopDriver::Caller)` starts no thread; the constructing thread turns
  the loop (`loop().runOnce()`, `runUntilIdle()`, a `blockOn()`), and
  `runningHere()` holds there between turns too, so `runAndWait` and a
  component's close run inline, inside a scope naming the loop. Other threads
  still `post()`. A debug build asserts when a task posted through the
  `IoLoop` runs on another thread. `TimeoutScheduler` and `SocketBackend` work
  on such a loop. `IoLoop()` keeps its own thread (`IoLoopDriver::OwnThread`),
  unchanged. `IoLoop::runAndWait` now rethrows a task's exception to the
  waiter and ends the wait, rather than hanging, when the loop drops the task
  unrun. The destructors that close through it (`SocketBackend`, `SocketServer`,
  `TimeoutScheduler`, `NetworkMonitor`) are `noexcept`, so a close that throws
  terminates the process; from another thread that used to hang. Specified in
  `docs/spec/core/executor.md`, "The I/O loop".

### Changed

- **`RemoteServer::closeConnection` now releases one reference per attachment
  rather than erasing every model in the scope.** Required by cross-client
  instance sharing: otherwise one client's disconnect destroys an instance
  another client is still attached to. A connection scope records an
  attachment *count* per instance for the same reason. Unshared instances have
  exactly one attacher, so their lifetime is unchanged.
- `examples/bank` is reshaped onto stateful, keyed models: `AccountModel` holds
  one account in memory keyed by account id, and the new `CustomerModel` takes
  the per-owner half (`ListAccounts`/`OpenAccount`).
- The ladder rungs that hand-wrote `ModelKeyTraits`/`ActionKeyTraits` because
  `ModelKey` rejected their strong ids — kanban, ledger, lims — now use
  `BRIDGE_MODEL_KEY`/`BRIDGE_KEY_FROM`/`BRIDGE_KEY_FROM_RESULT` instead.
  `BoardModel`, `SampleModel` and `RuleModel` key on their strong id itself
  (`ProjectId`, `SampleId`, `LedgerId`), so `primary()`/`instances()` return
  it; `LedgerModel` and `BudgetModel` keep `std::int64_t` as a nested
  `PrimaryKey` alias, because each is named by actions carrying two different
  strong id types.

### Removed

- **The Qt/QML forms renderer and the Qt client stack.** The `MorphForms` QML
  module (`src/qt/forms`: `DynamicForm`, `SlotRegistry`, `CollectionView`,
  `WizardView`, `I18nCatalog`), the `morph::qt_forms` component
  (`include/morph/qt/forms`, `FormsControllerCore`,
  `MultiModelFormsControllerCore`) with the bridge cores it shipped
  (`include/morph/qt/bridge`), the `forms_qml`/`forms_qmlplugin` install
  components and `morph_QML_IMPORT_PATH`, the `MORPH_BUILD_FORMS_QML` and
  `MORPH_BUILD_BANK_GUI` options, and `scripts/check_forms_qml_install.sh`.
  Their replacement is the forms engine (`morph/forms/engine/`) rendered by the
  Qt Quick and terminal frontends from server-defined screens; every example
  now serves its screens to the generic client (`examples/client`) instead of
  shipping a QML client of its own. Pre-1.0, per `docs/spec/VERSIONING.md`.

- **`morph/net/detail/base64.hpp`.** The WebSocket handshake uses core-cpp's
  `core::base64::encode` (`<core/Base64.hpp>`), and `SocketServer`'s accept loop
  waits on `core::platform::Wakeup` instead of a self-pipe of its own.

- **The reactive-draft mechanism** — `BridgeHandler::set<&A::field>`,
  `reset<A>`, the action-keyed `subscribe<A>`, and their in-flight coalescing.
  Its job is done better by a stateful model holding the draft itself, and
  `subscribe` now means instance subscriptions (above). `morph::flows::FlowSession`
  already owned its own draft tuple and now gates on `ActionValidator` and
  dispatches directly; its public API and the `w-*`/`app-*` schema are
  unchanged. `ActionValidator` keeps its server-side
  validation role and loses only its draft-readiness one. Pre-1.0, per
  `docs/spec/VERSIONING.md`.

### Fixed

- **`auto [a, b] = co_await context.acquire<A, B>(...)` no longer crashes with gcc
  15** when `acquire` throws; the caller gets the error.
- **Work one person started is not finished as another.** When someone signs in
  or out while a screen still waits for an answer, the runs, uploads and edits
  that had not been sent are dropped instead of going out under the new
  person's name, and the commands after the awaited answer do not run.
- **A form's list refuses what the server refuses**, instead of sending it: a
  number its type cannot hold (`above-maximum`, `below-minimum`), a value that
  is not one of an enumeration (`not-an-option`), and more items than the list
  may have (`too-long`).
- **A table's values list whose own filter does not apply** loads its levels and
  its order, as the list without that filter does, instead of staying marked
  incomplete.
- **Select all over a view the server changed** selects the rows of the view it
  counted, not of an older one.
- **A grid that became read-only** takes no Undo of a removed row. Escape from a
  cell keeps the server's refusal of its last commit when the refusal came while
  the cell was open again.
- **Reverting a form field after the display zone or format changed** writes the
  loaded value in the new format, and the change alone does not mark the field
  edited.
- **JSON text that ends inside an object or array** is refused by a document
  value and by the schema comparison, instead of being read up to where it ends.
- **An update of a custom screen** lists a new panel once, without listing a part
  of it again when the copy holds an element between the two.
- **A watch given up after its request failed** is not asked for again.
- **A wide Qt Quick table over a source** measures each cell a few times as it
  opens, not once for each width its columns are given.
- **A Qt Quick application that closes** deletes what its last screen left before
  its theme goes, so nothing is reported about colours that are no longer there.
- **A key that is no key of its type is refused.** `attach`, `assign` and a
  procedure's `acquire` answer `invalid primary key for <type>` for a text that
  does not decode to the model's key and encode back to the same text, and an
  empty key is refused there too. `BridgeHandler::instances()` leaves out a key
  it cannot read instead of failing.
- **Calls around a reconnect.** `Bridge` re-binds before a call made between the
  reconnect and its posted handler, repeats an `attach` the drop interrupted,
  and asks again for a bind the server refused as full or throttled
  (`IBackend::reconnectCount`). An instance a late `attach` or `register` reply
  names is released. A request over the envelope limit fails alone, with
  `std::length_error`, instead of ending the connection.
- **An `execute` the server never ran** (`server busy`, `rate limited`,
  `server shutting down`) settles with `wire::NotRunError`, and a queueing
  dispatcher queues it.
- **A server's reply always comes.** A result too large to send, an undecodable
  message and a throwing metric sink or transport no longer leave a call
  waiting or hold its instance.
- **An action that ran and could not be journaled** still announces its changes
  and counts as its instance's first success.
- **A local procedure announces what it changed**, as one on a server does, and
  `RemoteServer::stopTimers()` ends the timers of procedures too.
- **Qt transports:** `QtWebSocketBackendConfig::handshakeTimeout` (10 s) ends an
  attempt whose server never answers the upgrade; a failed accept is retried;
  `sendTimeout` counts time without progress, so a slow reader of a large frame
  keeps its connection, and covers unread pongs.
- **`ws://[::1]:port`** connects: the brackets of an IPv6 address are not part of
  the address dialled.
- **The journal:** `replay()` and `undoLast()` tell a model its own key through
  a new `primary` argument, replay a payload recorded in process without the
  wire gates (`LogEntry::inProcess`), and coalesce consecutive occurrences only.
  A write that fails names the entries it lost.
- **Queues on disk:** an unreadable file is never truncated, file names outside
  the Windows code page work, and an item whose attempts are spent is not
  replayed again after a failed removal.
- **Forms** save an unedited amount exactly as it was loaded, keep an edit of an
  automatic form for the record it was made on, load a record that lands during
  a submission, and ask for a Choice's options again for each row opened.
- **Screens:** a mutation, an upload and a form go to the instance they were
  started on; a collection and a wizard start over when their alias names
  another instance; `retry` works after a mutation; a `cellMenu` command
  reaches its row's cells; an input follows a language change.
- **Editable tables** keep a draft's unit, their unsent edits across a new
  description, and every row's state when a reply moves several keys at once.
  On the terminal, keys and the wheel reach every row of a windowed table.
- **Forms agree with the server** on an `equals` against a plain optional
  member's default (`blankEquals` in the schema), on derived members, on a list
  of numbers, an instant with a fraction and an amount of fewer places than
  declared, and on what a computed field may hold. An epoch field checks its
  number's bounds, and a definition's form the length of a value.
- **A form keeps what the person typed:** a refusal marks the value that was
  sent and not one typed since, a unit switch and a new number format keep the
  draft, a wizard's Next and a collection's editor stay on an edit made while
  the save ran, and a `prefill` loads again only when its value changed.
- **A wizard's later steps and a collection's editor** send nothing and ask for
  no options before they are opened (`FormSessionOptions::held`,
  `FormSession::release`).
- **Choices** in a list's row panels get their options, a radio group offers
  "Try again" after a failed fetch, and a read-only list's rows can no longer
  be added or removed.
- **An internal failure's text is no longer shown** by a form or a collection:
  a general sentence stands in and the text goes to the log.
- **Filters:** Apply no longer deletes or widens a filter the menu cannot show;
  a view of more than 100,000 rows shows its rows; copying a whole view works
  with a small server `maxLimit`.
- **The terminal** acts only on a press on what a control draws, takes the
  keypad, `Ctrl+Shift+=` and chords on dialogs, keeps marks beside the value,
  scrolls long text sideways, commits a field before it is hidden, moves the
  focus with the shown page, and moves a splitter's handles from the keyboard
  (`MenuEntry::place` keeps an open menu's highlight on its entry).
- **Qt Quick** scrolls a page, a dialog and a drawer to the focused control and
  a tall table's focused cell, keeps a pinned cell's marks in place, and takes
  the first character typed with AltGr.
- **Documents** with a chain of more than 64 names, a dialog whose `ready` reads
  itself through its content, a form deriving through an action with effects, or
  names declared on a grid of a form are refused when they load.
- **A download never overwrites a file**, and leaves nothing behind when it fails.
- **The client** recovers a sign-in or sign-out whose reload failed on the next
  reconnect, ends the session at once when the connection is down, asks again
  for schemas and permitted actions it could not get, and opens the screen
  chosen last when an earlier one's document arrives late. A sign-out empties
  the query cache, the tables' stored arrangements and the texts of the person
  who left.
- **Exception texts** of a failed upload, save, chat message or custom screen
  are logged and replaced by a sentence on the screen.
- **Custom screens:** the source view asks before it throws edited text away,
  the version panel takes additions that name each other and keeps what the
  base moved out of a dropped container, a list longer than `maxListed` says so,
  and the base rule and the permission check see a form's `derive` action, a
  grid's `onSelectionChange` and nested commands.
- **Chat:** a turn survives a reconnect, a lost end event and a retried hello; a
  message that was refused stays in the input; an answer cut off by the token
  limit or the context window is an error; a draft's own actions get their
  tools, and an action that is only previewed gets none that runs it.
- **Stored table arrangements** are saved again after a reconnect, keep filters
  on absent columns, are kept apart per dialog and component, and are not
  replaced by the defaults when they cannot be loaded.
- **Uploads:** `abort` and a throwing host settle the transfer, an upload named
  only in a submenu, a watch or a handler gets its own, and its body is read
  when the upload starts. `filePicker` no longer takes `accept` and `multiple`,
  which nothing read.
- **Screens that open screens:** `close: self` and `return` act on the instance
  that ran them, a screen may return from its `onMount`, a close waits for a
  mutation a `watch` started, and a `CloseGuard`, `saveFailed` or `onRecord`
  that throws no longer leaves a tab that cannot be closed.
- **The shell** shows a module's and the inbox's counts through a refresh, keeps
  the chosen scope over a failed read, counts dialogs and drawers when the scope
  changes, and answers a confirmation another one replaces.
- **Watches and inputs:** `source: "user"` sees every write of the person, a
  text taken back or a `set` leaves an input clean, `focus` runs after the
  commands around it have shown its target, and a component's fallback reads its
  `props`.
- **Tours** list what was added between the first read and the watch, and refuse
  a text that names a missing message inside an expression.
- **Charts** place a box's whiskers outside the box, draw boxes on a logarithmic
  axis, and keep reference lines and end labels inside the plot.
- **`ui::testing::RecordingBackend`** refuses what a person cannot do: a region
  of a picture still loading, a tab that is not drawn, a slider value outside
  its range or equal to the one shown.
- **Stretch children share by weight in every container.** A panel, collapsible,
  scroll, slot, tab page, dialog and drawer now give stretch-height children a
  share of their height by weight from zero on Qt Quick, as a stack does, and a
  content-sized one is tall enough for each child's content on both frontends.
- **`{"env": ...}` values are set under `morph::client`.** `locale`, `platform`,
  `online` and `backend` no longer read `null`. `net::SocketBackend` now calls
  the disconnect handler, which `online` relies on.
- **A state declared `"any"` with an `init` stays `any`**, so a `set` of another
  type loads.
- **A grid's tracks sit on whole pixels on Qt Quick**, so a clipping ancestor no
  longer cuts off the border of a control in a grid's last column.
- **The default `sidebar` surface has its own tone colours**, each at least
  3:1 on it. A theme that recolours a tone for the sidebar now declares it in a
  `sidebar` surface.
- **A field's `label` is its accessible name.** A document's `textInput`,
  `select`, `slider`, `dateTimeInput` and `filePicker` accepted a `label`, and
  registration counted it as naming the field, but the interpreter dropped it,
  so the field reached assistive technology unnamed. The label now binds
  `Common::a11y.name`; an `a11y` part's own `name` still wins over it. On Qt
  Quick, a labelled drop-down still exposes the option it shows, as the value
  of its display child.

- **A form's, collection's or wizard's submit triggers `refreshOn`.** Only a
  `mutation`'s success refetched the queries whose `refreshOn` named its action;
  the same action submitted through a `form` node refetched nothing, so a screen
  had to `refetch` by hand in every form's `onSuccess`. A collection's own list
  query and a form's choice options are reads and still refetch nothing.

- **An installed `qt_forms` component compiles.** `forms_controller_core.hpp`
  includes `morph/qt/qt_executor.hpp`, which was installed only by the `qt`
  component (`MORPH_BUILD_QT`, which needs Qt WebSockets), so an install built
  with `MORPH_BUILD_FORMS_QML` alone shipped a header that could not be
  included: `fatal error C1083: Cannot open include file:
  'morph/qt/qt_executor.hpp'`. In-tree builds and the header-set verification
  both read the source tree and could not see it. `qt_forms` now ships the
  header too; it needs only QtCore.

- **The QML renderer's numeric-entry mirror matched the decimal and group
  separators as one UTF-16 code unit while the C++ edge matched whole
  strings.** `src/qt/forms/qml/DynamicForm.qml`'s `normalizeLocaleNumber` tested
  `ch === groupSeparator` and `ch === decimalSeparator`, where `ch` is
  `text[i]` — a single code unit — while
  `include/morph/render/locale_format.hpp` has always used
  `rest.starts_with(...)`. Both now use `text.startsWith(sep, i)`.

  **No locale reaches this, and no user is affected.** Measured on `91515ae5`
  with `QLocale::matchingLocales` under Qt 6.11.2, over all 711 locales:
  `decimalPoint` and `groupSeparator` are **one UTF-16 code unit in every
  single one** (0 multi-unit each), against 54 multi-unit for `negativeSign`
  and 54 for `positiveSign` — the control that shows the measurement is not
  trivially zero for any locale field. What is live is the *mixed idiom*:
  morph#583 and morph#596 converted the signs in that same function to
  whole-string matching and left the separators on a code-unit comparison a few
  lines away, with nothing saying why. `docs/spec/forms/forms.md`, "Both edges,
  or neither": a divergence between the mirror and the C++ edge is a divergence
  in what the product accepts, whether or not a locale can currently express
  it. Behaviour for every locale Qt knows is byte-identical before and after.

  Because no real locale can drive the difference, the tests pass **synthetic**
  multi-unit separators straight to the function; a test built on
  `Qt.locale(...)` would pass against the unfixed code and be evidence of
  nothing. The same corpus is pinned on both edges — `[morph599]` in
  `tests/test_render_locale_format.cpp` and three `test_aMultiUnitSeparator*`
  functions in `src/qt/forms/tests/tst_i18n.qml` — and each half of the fix was
  confirmed by mutation: restoring `ch === groupSeparator`, restoring
  `ch === decimalSeparator`, or dropping the index advance each takes the QML
  suite to `28 passed, 2 failed`. morph#599.

- **`bank_gui_qml_tests` did not compile.** The target compiles
  `examples/common/testkit/testkit_main.cpp`, whose `#include
  <testkit/log_level.hpp>` resolves only against the repository's `tests/`
  directory, and it reached that directory through nothing: it links
  `Catch2::Catch2` directly, where its sibling `bank_gui_tests` links
  `morph_test_main` (which carries the include path publicly, via
  `morph_test_log_level`). Reproduced on `26bfdb8f` with the `linux-everything`
  preset, the only configuration that switches `MORPH_BUILD_BANK_GUI` on:
  `fatal error: 'testkit/log_level.hpp' file not found`. The target now also
  links `morph_test_log_level` — the same split, for the same reason, that
  `morph_qt_tests` already uses for a suite that owns its own `main`. It
  builds, its 32 assertions pass offscreen, and `--log-level` (the helper that
  header declares) is live on it. No CI job configures
  `MORPH_BUILD_BANK_GUI`, so this fix is not yet gated by anything; morph#605
  covers that separately. morph#604.

- **The compiler-cache module told you to throw away your build directory, and
  for a preset it did not even work.** When a launcher is already pinned in the
  CMake cache, `cmake/CompileCache.cmake` advised "reconfigure with `--fresh`
  to let this module choose instead". Reconfiguring the *same* directory with
  `-UCMAKE_C_COMPILER_LAUNCHER -UCMAKE_CXX_COMPILER_LAUNCHER` removes exactly
  the two entries the module's guard reads, reaches the same selection, and
  leaves the build directory standing; `--fresh` deletes `CMakeFiles/` and,
  unless the generator is re-passed, drops `CMAKE_GENERATOR` back to the
  platform default (measured: a `-G Ninja` tree came back `Unix Makefiles`
  with a stale `build.ninja` beside the new `Makefile`). And where the pin
  comes from a **preset** — one of the three sources the message itself
  names — `--fresh` clears nothing at all, because the preset re-applies its
  `cacheVariables` on the very reconfigure `--fresh` triggers: the tree is
  gone and the launcher is still pinned. The message now names `-U` first and
  keeps `--fresh` with its actual cost and its actual limits. Behaviour is
  unchanged; only the advice is. Measured on an isolated harness that does
  nothing but `include()` the module. morph#592.

- **`equation()` no longer walks a shared derivation once per path.**
  `EquationRenderer::assignLabels` was the one traversal without a visited set,
  so a node reachable by *k* displayed paths was walked *k* times. Since the
  derivation is a DAG, that is exponential in the node count: 31 nodes built by
  repeated `q = q + q` have 2³⁰ root-to-leaf paths and took **10.3 s** to render
  33 short lines. With the set, the same call is instant and its output is
  byte-identical, and 61 nodes (2⁶⁰ paths) render instantly too. morph#602.

- **A model registered privately over `morph::net` was not journalled at all.**
  `morph::net::SocketBackend` left `IBackend::registerModelWithContext`
  unoverridden, so its default dropped the `contextKey`, and the native
  `bindModel` path added in morph#586 dropped it again by omission at the
  `wire::makeRegister` call site. Because `RemoteServer::attachLogIfConfigured`
  returns *without consulting its `LogProvider`* when the envelope's
  `contextKey` is empty, the effect was not a log entry missing its entity
  key — no log was attached, so the instance produced no audit record at all,
  while the same registration over `SimulatedRemoteBackend` produced one. It
  failed open. `SocketBackend` now overrides `registerModelWithContext` and
  passes `request.contextKey` to `makeRegister` on the `bindModel` private
  branch, so both edges carry the key; the empty-`primary` degrades of
  `registerModelShared`/`attachModel`, which route through
  `registerModelWithContext`, are fixed with them. The shared and attach shapes
  already carried it and are unchanged. Reproduced end-to-end over a real
  socket in `tests/net/test_socket_backend.cpp`, which asserts the provider was
  consulted with the key and that the attached log records the action under it.
  See morph#587.

- **`formatCanonicalNumber`'s doc comment described the behaviour morph#574
  removed.** It told the reader that grouping is "never accepted back on entry"
  and that `normalizeLocaleNumber` "strips it unconditionally" — both false, and
  in opposite directions. Measured on `be64026a`:
  `normalizeLocaleNumber("1.050,25", ",", ".")` is `"1050.25"` (grouping *is*
  accepted back) and `normalizeLocaleNumber("1.5", ",", ".")` is `std::nullopt`
  (it is *not* stripped unconditionally — stripping is what used to turn that
  entry into `15`). No behaviour changed: the spec and the code already agreed,
  and only the comment was stale, dating to `d2cb3ae1` and never updated when
  morph#574 deliberately reversed what it describes. It matters because it is
  the comment a reader consults when deciding whether a grouped display can be
  fed back through the entry edge, and it told them the round trip does not
  hold when it does. See morph#597.
- **77 of the 711 locales Qt knows could not enter a negative number.**
  `morph::render::normalizeLocaleNumber` matched the minus sign as the literal
  byte `'-'`, and `formatCanonicalNumber` emitted one whatever the locale, so
  the pair was not inverse wherever the locale spells the sign differently.
  Measured over `QLocale::matchingLocales` under Qt 6.11.2: 23 locales use
  U+2212 (e.g. `eu_ES`) and 54 more prefix the sign with a bidi control mark,
  making it two or three code points (e.g. `fa_IR`, `az_IR`, `ar_EG`) —
  including `ar_DZ`, which failed although its sign *is* the ASCII hyphen,
  because of the U+200E in front of it. Both functions now take a fourth
  `std::string_view negativeSign = "-"`, matched and emitted as a whole string
  the way the separators already were, and the JavaScript mirror in
  `src/qt/forms/qml/DynamicForm.qml` does the same with
  `text.startsWith(sign, i)` — a one-code-unit comparison could not match the
  multi-unit forms. The renderer forwards `qtLocale.negativeSign` alongside the
  decimal point and group separator it already forwarded. A bare `'-'` stays
  accepted in every locale, since U+2212 and the bidi marks are on no keyboard,
  and an empty `negativeSign` reads as `"-"` rather than as "no sign" — a sign
  formatted to nothing would turn `-5` into `5`. The parameter is defaulted, so
  no existing call site changes behaviour. See `docs/spec/forms/forms.md`,
  "Locale data formatting"; morph#583.
- **A locale-formatted entry could submit ten times what the user typed.**
  `morph::render::normalizeLocaleNumber` dropped every occurrence of the group
  separator unconditionally, with no check on placement, so a de-DE user typing
  the US form `"1.5"` into a price field submitted `15` — a perfectly valid
  number that nothing downstream could recognise as wrong. `"1.50"` gave `150`,
  `"1.2.3.4"` gave `1234`, the en-US mirror image `"1,5"` gave `15`, and two
  equal separators silently ate the decimal. A group separator is now dropped
  only where one can legally be — preceded by one to three digits, followed by
  exactly three, never after the decimal separator — and everything else is
  reported as malformed; equal separators are rejected outright. Every
  well-formed entry (`"1.050,25"`, `"1.000.000,25"`, an ungrouped `"1050,25"`,
  fr-FR's U+202F grouping) normalises exactly as before. The JavaScript mirror
  in `src/qt/forms/qml/DynamicForm.qml` produced byte-identical wrong answers
  and carries the identical validation now. See `docs/spec/forms/forms.md`,
  "Locale data formatting"; morph#574.
- **A deep `Quantity` derivation overflowed the stack.** A running total
  (`total = total + one` in a loop) records one `ASTNode` per iteration chained
  through `left`, and every walk over that chain was recursive: destroying a
  21,000-node chain segfaulted at `-O0` while surviving 200,000 at `-O2`, where
  clang rewrites the release into a loop, and `equation()` segfaulted at 25,000
  nodes at every optimisation level. `~ASTNode` now releases the chain through
  a local worklist and all four `equation()` traversals run over an explicit
  stack, with the symbolic and substituted renderings unified into one stack
  machine; `equation()` output is unchanged. `MORPH_QUANTITY_PROVENANCE` keeps
  its default of `1` — the measured cost is real (54,056 KB and 0.034 s against
  12,236 KB and 0.006 s for a 200,000-iteration total) but the toggle changes
  observable behaviour, not just cost, so a bulk path that never calls
  `equation()` should set it to `0` rather than have it flipped underneath every
  build that did not. See `docs/spec/util/quantity_type.md`, *Provenance* and
  *Limitations*; morph#574.
- **The `RemoteServer` throughput benchmark wrote into a destroyed stack
  frame.** `tests/test_server_limits.cpp`'s reply counter was a stack local of
  the `BENCHMARK` body captured by reference into callbacks that run on pool
  workers; the body's 1 s deadline let it return with replies still in flight,
  and Catch2's next sample then constructed a fresh counter over the same stack
  slot. ThreadSanitizer reported two data races, both frames in this test — a
  false signal that reads as a race inside `RemoteServer`. The counter is now a
  `shared_ptr<std::atomic<int>>` the callbacks co-own; the deadline stays as a
  benchmark timeout rather than a correctness device. Test-only. See morph#565.
- **Both of the cross-field rule vocabulary's safety checks were bypassed by
  wrapping a rule in one combinator.** Unsatisfiability detection stopped at
  the first compound node, because it skipped any node without a `fields` key
  and `and`/`or`/`not` emit `conditions`/`condition` instead — so
  `ruleList(exactlyOneOf(&A::a, &A::b))` was a hard build failure while the
  identical contradiction inside `andOf(…)` shipped as a form nobody can
  submit. It now descends through `and` at any depth, and deliberately not
  through `or` or `not`, neither of which preserves a contradiction (a capping
  rule under `not` is satisfied by engaging every field, which is exactly what
  `required` demands). Separately, `andOf`/`orOf`/`notOf` and the `when` clause
  of `requiredWhen`/`visibleWhen`/`readonlyWhen` admitted any node exposing
  `test()`, which every rule node does — including `visibleWhen` and
  `readonlyWhen`, whose `test()` returns `true` unconditionally by design, so
  nesting one contributed a constant and silently vanished from the
  conjunction. Condition operands are now constrained on a new
  `morph::forms::Condition` concept that those three rules do not declare. The
  same constraints turn two deep-template failures into call-site errors:
  `andOf` over two different action types (153 lines → 24), and `equals`
  against a literal the field cannot be compared to (83 → 54). See
  `docs/spec/forms/forms.md`, "Unsatisfiable declarations" and "What may be a
  condition".
- **Two `Choice` (or `Ranged`) fields of different payload types in one action
  collapsed into a single `$defs` entry, and the renderer drew the wrong
  control.** Every `Choice<...>` instantiation was named `"Choice"` and every
  `Ranged<...>` `"Ranged"`, and glaze populates a `$defs` entry only once — so
  the second distinct instantiation was skipped and `$ref`ed the first one's
  definition. An `int64_t` picklist beside a `bool` one was described as a
  boolean, and `DynamicForm.qml` resolves the `$ref` and draws a checkbox for
  `"boolean"`; a `Ranged<0.0, 1.0, 0.1>` beside a `Ranged<0, 100>` was served
  as an integer, so every legal value of the double slider failed the type it
  was handed under. Both names are now composed per instantiation from
  arguments spelled in morph's own sources — never from `glz::name_v`, whose
  compiler-derived fallback would make the key differ between builds. **This
  changes `$defs` keys**, so it is a wire-shape change for any client that
  resolves `$ref` targets by name; the previous shape was a wrong schema rather
  than a compatible one. See `docs/spec/forms/choice.md` and
  `docs/spec/forms/widget_hints.md`, "Schema representation".
- **A shared instance whose first action failed could still be handed to a
  second attacher.** `docs/spec/core/shared_instances.md` promises it cannot be:
  a keyed instance created by an `AllowShared` handler whose hydrating first
  action fails must be evicted rather than shared. Both backends recorded that
  outcome too late to keep the promise. `LocalBackend` moved two independent
  atomics, so an attacher landing between them saw a not-poisoned instance whose
  first action had already failed; and both backends recorded it only *after*
  the trace sink's `endSpan`, the metric sink and the reply or `Completion`
  callback had run — every one of which is host code free to attach to the same
  key. Hydration now settles the instant the outcome is known, ahead of all of
  them, as a single compare-exchange on one atomic cell. Both backends also now
  keep their live instances in one `detail::InstanceDirectory` — one record per
  instance instead of the six and eight parallel `ModelId`-keyed maps they kept
  in lockstep by convention — so the register-or-attach logic, the eviction and
  the promotion exist once rather than once per backend.

- **`assignPrimary` could re-key an instance evicted from a key as poisoned.**
  Eviction unfiles the instance but does not make it anonymous: it was created
  for its original key and told so once, permanently, through
  `IModelHolder::attachIdentity`, and the action log is attached under that key
  too. Promoting it onto a second key therefore handed every later attacher a
  model that still identified itself as the first entity — and, since the
  poison came with it, the very next attach to the new key evicted it again and
  silently created a duplicate under a key the host had just assigned by hand.
  Promotion now applies only to an instance that has *never* held a key; the
  rest is a silent no-op like `assignPrimary`'s other declined cases, so the
  poisoned instance stays unshareable and the key stays free for a healthy one,
  exactly as `docs/spec/core/shared_instances.md`'s Failure modes section
  describes.

- **Sockets `morph::net::SocketServer` accepted were left non-blocking on
  macOS/BSD, failing every WebSocket handshake.** A regression from the
  accept-loop wakeup work below: since that change `listen()` puts the
  *listening* socket into `O_NONBLOCK`, and macOS/BSD propagate a listener's
  `O_NONBLOCK` onto the sockets `accept(2)` returns (POSIX permits this; Linux
  does not do it). `TcpSocket::tryAccept()` did nothing to the descriptor it
  handed back, so on those platforms every accepted connection was non-blocking
  too — and `recvSome()` treats `EAGAIN` as a fatal error, having cases only for
  `EINTR` and `ECONNRESET`. `SocketServer::clientLoop()`'s first act on a new
  connection is `performServerHandshake()`, a read issued before the client's
  `Upgrade` request has necessarily arrived, so it threw, `clientLoop()`
  swallowed the exception and closed the connection, and *every* connection
  failed its handshake. Linux-only CI could not see any of it. `TcpSocket`'s
  fd-adopting constructor now clears `O_NONBLOCK` on every descriptor it takes
  ownership of, which fixes `accept()` and `tryAccept()` by the same rule and
  leaves one place where a socket's blocking mode is decided; `setNonBlocking()`
  remains the explicit opt-out, applied after construction, as `listen()` does
  to its listener. `recvSome()` is deliberately unchanged: with the accepted
  socket blocking there is no correct answer for it to give on `EAGAIN` —
  returning `0` would be indistinguishable from a peer close and would truncate
  the handshake, looping would busy-wait — and swallowing it there would have
  hidden this bug rather than surfaced it. Because Linux never propagates the
  flag, an accept-side assertion cannot fail on CI's platform; the regression
  test asserts the constructor's reset directly, on a descriptor it makes
  non-blocking itself, and fails on Linux with the fix removed (verified both
  ways). The macOS half of the diagnosis rests on the probe in morph#478, not on
  a measurement made here. (morph#478)

- **`morph::net::SocketServer` teardown relied on Linux-only kernel behaviour
  and hung forever on macOS/BSD.** The accept thread parked in a blocking
  `accept(2)` and had no wakeup of its own: `close()` called
  `shutdownBoth()` on the *listening* socket and then joined the thread,
  which works only because Linux chooses to kick a parked `accept()` when its
  listener is shut down. That is not a POSIX guarantee, and macOS/BSD do not
  do it — the accept thread stayed parked, `join()` never returned, and
  `~SocketServer()` hung with no timeout, so no `tests/net` suite could run to
  completion on a Mac. The wakeup is now the server's own: `listen()` makes the
  listening socket non-blocking and creates a self-pipe, `acceptLoop()` waits in
  one `poll()` over the listener and that pipe and takes connections with the
  new `TcpSocket::tryAccept()` (which yields `std::nullopt` instead of parking
  on a stale readiness report), and `close()` writes one byte to the pipe before
  `join()`. Unconditionally compiled — there is no `#ifdef` on platform
  anywhere in the change — and it *replaces* the old mechanism rather than
  supplementing it: `close()` no longer touches the listening socket's
  `shutdown(2)` at all, so the pipe is the only thing that ends the loop on
  every platform, and deleting the wakeup `write()` hangs the Linux build as
  well. Two follow-on contract changes: `listen()` now returns `false` (and
  spawns no thread) if the pipe cannot be created, and `close()` releases the
  listening descriptor after the join, so `port()` reads `0` afterwards —
  the same post-close observation `QtWebSocketServer` already makes.
  `docs/spec/core/backend.md` records all of it. (morph#437)

- **`TcpSocket::accept()`'s `ECONNABORTED` comment named the wrong errno for
  the mechanism it was guarding.** It justified not retrying `ECONNABORTED` on
  the grounds that `shutdownBoth()` was "the documented way to break out of
  this call" — but `shutdown(listenfd, SHUT_RDWR)` unblocks a parked `accept()`
  with `EINVAL` (measured: `rc=-1 errno=22` on Linux 7.1.11), not
  `ECONNABORTED`, so the sentence was inaccurate from the day it was written
  and morph#437 makes it doubly so. Corrected in place, and the doc comment
  above it now states that `accept()` has no portable interruption mechanism at
  all. No `ECONNABORTED` retry was added: a reset-race repro over six shapes
  produced zero `ECONNABORTED` in 8,000 `accept()` calls on Linux (the kernel
  queues the reset connection and the abort surfaces as `ECONNRESET` on the
  next `recv`, which `recvSome` already absorbs), so a retry would be behaviour
  no test on this project's only CI platform could make fail. (morph#465)

- **A loaded machine could turn the `StrandExecutor` serialisation test into no
  serialisation check at all.** `tests/test_strand_race.cpp` drained 3200
  strand-serialised tasks against a fixed budget of 2000 x 1 ms sleeps, twenty
  times over, and asserted the drain with a `REQUIRE` placed *before* the
  `maxInFlight == 1` invariant the file exists for. When the budget expired,
  Catch2 aborted the case on the drain and the invariant was never evaluated —
  a scheduling outcome reported as a strand-serialisation failure. The drain is
  now `~StrandExecutor`'s own blocking wait rather than a deadline, which
  `docs/spec/concurrency_and_lifetimes.md` now documents as an exact
  complete-drain barrier: `_inFlight` never dips to zero across a re-arm, so
  once posting has stopped, `_inFlight == 0` means every queued task has run.
  The deficit is a `CHECK` carrying its numbers and the invariant stays a
  `REQUIRE`, so the two diagnoses are independent.

- **`scripts/scenario/mutate_scenario.py` never flipped `!=` back to `==`.**
  The pair list read `(" == ", " != "), (" !~ ", " ~ "), (" ~ ", " !~ ")`, so
  ` != ` was a *destination* of a flip and the source of none. Every `!=`
  assertion in the corpus was therefore mutated only at its `expect ok`/`expect
  err` kind — which the reply's own kind catches — while the comparison that
  carries the claim went unmeasured. Eleven assertions across four files were
  affected, five of them the `status != 2` lines whose file header explains
  they were written that way *because* `status == 0` raced the report runner's
  timer: the operator was the whole claim, and it was the one thing nothing
  checked. The mutator's own docstring already promised both directions
  (`==`↔`!=`, `~`↔`!~`). With the pair added, every one of the eleven now
  produces an `op !=->==` mutant and every one is caught.

- **`DynamicForm` rendered a C++ `enum class` as a free-text field, and its
  submit gate accepted values outside the set.** `schemaJson<A>()` describes a
  `glz::enumerate`d enum member completely — glaze emits a closed `oneOf` of
  `const` alternatives, each with its own `title` — but the renderer read none
  of it: `resolveProp` collapsed the `oneOf` to its first non-null branch (the
  nullable-`$ref` path added for morph#189, where branches differ only in
  nullability) and no field flag ever looked at `const`. A three-value set drew
  a `TextField`, and `ready` was `true` for `role = "Emperor"`. The renderer
  now recognises "every branch bar `null` carries a `const`" as a closed set,
  distinct from the nullability shape, draws it with the combo box a `Choice`
  already uses (no options action, no fetch — the values and their labels are
  already in the schema), and refuses a value outside the set so the gate means
  what it says. The bare JSON-Schema `enum` keyword is read the same way. Two
  shipped rungs were rendering free-text boxes for fully enumerated members
  today: `pastebin::CreatePaste`'s `visibility`/`editability` and
  `bookmarks::CreateBookmark`'s `visibility`. `docs/spec/forms/forms.md` gains
  a "Closed sets" section, and loses the false claim — the stated reason
  `oneOf` was treated as nullability-only — that glaze does not emit `oneOf`.

- **`docs/spec/error_handling.md`'s remote-error table was a subset presenting
  itself as an enumeration.** It listed 8 refusals where `RemoteServer` emits
  17, and told a client implementer that `unknown envelope kind` fires for
  anything that is not `register`/`deregister`/`execute` — where
  `dispatchMessage` compares `env.kind` against eight values, five of which
  (`attach`, `assign`, `instances`, `schemas`, `hello`) reach real branches. The
  section now names all eight kinds, groups every refusal by what a client
  should do about it (malformed request / refused on the merits / server
  condition), records which are reachable only under a non-default
  `LimitPolicy`, and separates the one message no transport can reach.

- **A scenario's `client` step sent `$capture` references literally.**
  `scripts/scenario/morph_scenario.py`'s `client` directive read its
  `principal=`/`token=`/`contextKey=` options raw while `session` ran the same
  values through the capture table, so `client books token=$token` — sign in,
  then work, the most natural shape there is — put the six characters `$token`
  on the wire as the bearer token. Nothing rejected the option and nothing
  warned; the run failed several steps later with a bare `unauthorized`, which
  reads as a broken authorizer rather than an unsubstituted variable. The two
  directives now agree: the three credential options expand captures, and a
  capture written in `url`, `model` or `protocol` — which are not expanded —
  is refused by name at the step that wrote it rather than sent literally.

- **`ladder_kanban_server` refused every client, including at login.**
  `kanban::auth::KanbanAuthorizer` inherited `SigningAuthorizer` without the
  anonymous carve-out `bookmarks::auth::BookmarksAuthorizer` carries, so
  `authorize()` demanded a bearer token for `AuthModel`/`Login` — the one
  action that mints one. Every action a fresh remote client could send was
  answered `err "unauthorized"`, login included, leaving the server usable only
  to a client already holding a token minted out of band (which is why
  `ladder_kanban_headless` takes one on its command line). It now admits that
  single model/action pair without a token, compared exactly, exactly as
  bookmarks does; `Login` still refuses the reserved `system:` principal
  namespace, so an anonymous caller can mint a token for a name it chooses and
  nothing more. Found by driving the real server from an out-of-process client
  — the rung's own tests call `AuthModel::execute()` directly, which never
  consults an authorizer.

- A throw out of `RemoteServer::dispatchExecute` stranded the same per-model
  execute-ordering ticket the shutdown gate did, by a different route.
  `dispatchExecute` has no `try`/`catch` of its own and its `rejectAndRelease`
  helper covers only the explicit early returns, so an exception unwound past
  all of them into `dispatchMessage`'s outer catch, which replied but released
  nothing — leaving a later same-model `execute` parked in `awaitExecuteTurn`
  forever, a pool worker blocked for the rest of the process's life, and
  `drainedWithin()` unable to succeed. Reachable through documented extension
  points: `IAuthorizer::authorize`/`authenticate`/`authorizeInstance` are
  non-`noexcept` virtuals a host implements, and `missingRequiredFields` parses
  the payload under `PayloadCompleteness::RequireDeclaredFields`. The ticket is
  now owned by an RAII holder that releases it on every exit path — return,
  throw, or a branch added later — rather than by a release written out at each
  call site, which is the convention that had now been missed twice.
- An `execute` refused by `RemoteServer`'s shutdown gate took a per-model
  execute-ordering ticket and never released it, stranding a same-model
  `execute` that had already passed the gate. Tickets are taken in send order
  on the transport thread, but the pool may run the two posted tasks in either
  order, so the later ticket can be parked in `awaitExecuteTurn` — a wait with
  no deadline — by the time the earlier one is refused. That caller then never
  received a reply (or a spurious `err "timeout"` where `executeTimeout` was
  configured), a pool worker was blocked for the rest of the process's life,
  and `drainedWithin()` could never succeed — so the defect broke the very
  graceful-shutdown sequence during which it fired. The gate now releases the
  ticket before replying.
- `Completion<T>` could be settled into a state that never resolved: rejecting
  with a **null** `std::exception_ptr` set `ready` while leaving `error` falsy,
  and neither `then()` nor `onError()` can act on that — so a handler attached
  afterwards was neither fired nor queued, and the orphan logger was suppressed
  too. A handler attached *before* such a rejection did fire, but with a null
  `exception_ptr`, which is undefined behaviour to `std::rethrow_exception`.
  `CompletionState::setException` now substitutes a real exception rather than
  storing a null, so `ready` always implies exactly one of `value`/`error`.
  `Bridge`'s registration resolver — which reached this through
  `whenBound()` when a registration reply's id was discarded — supplies a
  message naming the binding instead of relying on the generic substitute.

- `CustomerModel::execute(ListAccounts)` dereferenced `QuerySingle`'s optional
  unchecked (inherited verbatim from the old `AccountModel`); it now throws
  `NotFound`.
- Key extraction for an action carrying an *empty* strong id was undefined
  behaviour in the ledger and lims rungs: their hand-written `key()` bodies
  did `*action.id` on a disengaged `std::optional`, which handed back whatever
  the union held and attached the caller to an arbitrary shared instance.
  Routing through `morph::model::keyToString` refuses the empty id, and
  `BridgeHandler::execute` turns the refusal into a rejected `Completion`.
- A flaky assertion in `tests/test_concurrency_invariants.cpp`: `succeeded > 0`
  during backend churn is a scheduling race, not an invariant — under a
  thread-serialising tool the switcher can cancel every in-flight call. The
  same structural property is now asserted against the quiesced bridge.
- Stale pre-JSON "5-part"/"6-part protocol" wording in `docs/ARCHITECTURE.md`
  and a test comment — the wire has been a JSON `Envelope` since it superseded
  the pipe-delimited protocol.
