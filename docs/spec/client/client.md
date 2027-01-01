# The generic client (`morph::client`)

`include/morph/client/{args,source,shell,transport,browser_files,mcp}.hpp`, `src/client/`. The generic client opens an application's
screens from a server or from the application linked in-process, mounts them in a shell of tabs, and answers the
commands a document cannot carry out alone. An application with a shell of its own uses the same source and
application host.

## Contents

- [Packaging](#packaging)
- [Arguments](#arguments)
- [Sources](#sources)
- [Transports](#transports)
- [The shell](#the-shell)
- [Sign-in mapping](#sign-in-mapping)
- [The application host](#the-application-host)
- [Files in the browser](#files-in-the-browser)
- [MCP on stdio](#mcp-on-stdio)
- [Tests](#tests)
- [Chat](#chat)
- [Custom screens](#custom-screens)
- [Tours](#tours)

## Packaging

- `morph::client` (`morph_client`) is a compiled STATIC library behind `MORPH_BUILD_CLIENT` (default `ON`: it needs
  only morph). Its headers name no toolkit. It is built after every optional component, so it links the transports
  that were built, PRIVATE: the Qt WebSocket transport when `morph_qt_impl` exists, the raw-socket one when
  `morph::net` does (`MORPH_CLIENT_TRANSPORT_QT`, `MORPH_CLIENT_TRANSPORT_NET`).
- It installs and exports as component `client` (`EXPORT_NAME client`, listed in `MORPH_INSTALLED_COMPONENTS`): its
  headers and its archive. `scripts/check_install_export.sh` requires it in the install, links a consumer against
  `morph::client` and calls into it; an install built without it fails the check.
- `MORPH_BUILD_EXAMPLES=ON` with `MORPH_BUILD_CLIENT=OFF` fails at configure: the examples' client and their screen
  tests run on it. The examples' remote-only client executable is `morph_remote_client`, so the library keeps the
  name `morph_client`.

## Arguments

`readArgs(args)` reads `client::Args` from the command line and removes what it read: `--server URL` or `--app NAME`
(exactly one), `--db`, `--user`, `--screen`, `--exit-after-mount`, `--dev` and `--mcp-stdio`. A value option is `--name value` or
`--name=value`, the last one given wins, and nothing after `--` is read. A refusal leaves the arguments as they were.

The examples' client takes one more option before `readArgs` sees the rest: `--grab FILE.png` sizes the Qt Quick
window 1280×900 (from `FrontendConfig::onEngine`), and once the first screen mounted lets the window lay out and draw
for a second, saves `QQuickWindow::grabWindow()` to the file and quits as `--exit-after-mount` does, with 1 when the
image is empty, cannot be written, or the frontend is not Qt Quick. A grab in the mount's own turn or the next shows
the items where they were made, before the scene is polished. `scripts/shoot_screens.sh OUT_DIR [CLIENT]` grabs the
sign-ins of lims and bookmarks and `bookmarks.main` on the offscreen platform, each over a fresh database.

## Sources

`client::Source` is a `ui::AppSource` that also hands the shell what it mounts with once it delivered a bundle: the
dispatcher over its bridge (behind the offline queue), the catalog facts, the screens the principal may open, the
file side channel, the watcher, and the schemas of every model the catalog names.

- `RemoteSource(url, timeout)` fetches the bundle from a server over the transport the frontend calls for; it sends
  `ui-hello` again on each reconnect and calls its `onConnected` listeners. A `ui-hello` the server refuses on a
  reconnect must be sent again while that connection lasts, first after 1 s, then after twice as long each time up to
  60 s, since a connection without it gets no events; the refusal is logged once for the connection. Once one is
  accepted the `onConnected` listeners are called again, so what they watch and hold is current.
- `LocalSource(LocalApp, LocalSetup)` runs a linked application in-process: its models over a `LocalBackend`, its
  bundle answered by a `UiService` in the same process and verified by the same client as a remote one.
- **An in-process application's models are scoped to its `LocalApp`.** `LocalApp::dispatcher` and `LocalApp::registry`,
  when set, are the only place a `LocalSource` over it, and `makeLocalServer`'s server, resolve a model or action by id:
  the bridge's raw calls and bindings, the schemas, `ui-evaluate`. A model registered on one application's pair is
  never reached by another source in the process, and two applications may register the same model id, each with its
  own. Unset, each is the process's (`model::detail::defaultDispatcher()`, `defaultRegistry()`), where
  `BRIDGE_REGISTER_ACTION` and `BRIDGE_REGISTER_MODEL` register, so an application that does not set them is unchanged.
  Not scoped: the record and effects declarations (`BRIDGE_REGISTER_RECORD`, `BRIDGE_REGISTER_EFFECTS`) and the result
  slots, which are process-wide and register at static initialisation. A custom `Source` gives its pair through
  `Transport::dispatcher` and `Transport::registry`.
- `makeSource(args, apps)` answers the one the arguments name; an `--app` that names no linked application is
  refused, naming the linked ones.
- `signIn(principal, token, done)` and `signOut(done)` install a session and reload the catalog for it; `poll`
  is one step of development reload.
- `setLocale(locale, loaded)` makes the locale the session's (`session::Context::locale`), carried by every later
  model call, UI-service request and chat turn, and asks the server for its texts in it when the texts the source
  holds are for another locale. `texts()` is the server's answer (`ui-texts`, [service.md](../ui/service.md#texts)),
  loaded after the schemas each time the source loads a bundle, in `textsLocale()`: the session's locale, `en` while
  it names none.
- `documents(onRefused)` answers the lookup `DocumentScreenHostOptions::documents` takes, over the loaded bundle:
  each screen the source lists, loaded against the current catalog facts the first time it is asked for after a
  bundle or catalog load, and kept until the next. A document that does not load is answered null and handed to
  `onRefused`. A shell of the application's own mounts with it and the same source.
- **An in-process source mounts its registry's load.** A source whose bundle a `UiService` in the same process serves
  (`inProcessBundle()`; `LocalSource`, which keeps the bundle it built) does not load a screen's text again when
  `ui::servedDocument` answers the registry's document for it: the text is the one the registry loaded and the
  source's catalog, schemas included, answers every question of that load the same way
  ([service.md](../ui/service.md#the-registry)). Otherwise it loads the text, so a changed text or a catalog that
  answers otherwise, a schema the client is answered differently included, is loaded and checked again, and a rule
  that refuses it reports it as before. A `RemoteSource` always loads.

## Transports

`makeTransport(context, url)` answers a `RemoteTransport` (the bridge's backend and its request verb, one object):
a `SocketBackend` on the context's I/O loop when it has one (the terminal frontend), a `QtWebSocketBackend`
otherwise (Qt Quick). A transport the frontend needs that is not built is refused, naming it.

## The shell

`mountShell(context, backend, opened, source, options)` mounts the library's `ShellFrame` with a `Workspace` of tabs
in its page for what the source delivered, or shows why it did not open. `ShellOptions` holds the start screen and
params, `onProblem`, `onMounted`, the downloads directory, the history, development mode, `onReloaded` and
`signIn`. Before the first mount the shell installs the bundle's
message catalogues (`Source::catalogues()`, each problem reported) behind the server's texts (`Source::texts()`,
`layeredProvider`, [catalogue.md](../ui/catalogue.md#texts-from-the-server)) as the session's translations, and again
each time it
loads a bundle: after the reload a sign-in or sign-out makes, and after a development poll that delivered a new bundle,
before and independently of the empty-documents check, so a catalogue-only change re-evaluates every `t`. It calls
`Session::setLocale` with `ShellOptions::locale` (empty is `en`), which installs the locale's number, money and date
facts ([`locale_table.md`](../ui/locale_table.md)); a locale with no facts is reported once per locale tag. It hands
the starting locale, and each later one (a document's `setLocale`, the person's menu), to `Source::setLocale`, and
installs the translations again when the server's texts for it arrive. The navigator's titles are
the catalogue's in the session's locale and its headings go through `catalogLabel`. A document's `setLocale` reaches
the shell's `ApplicationHost::setLocale`, which relabels the current frame's navigator, when there is one, and the active tab's title and then calls
`ShellOptions::onLocale`, for the client to store the choice. A sign-in or sign-out closes every tab and rebuilds the frame for the new catalog; a navigator choice
opens the screen as a tab from a task posted to the owner. An empty `signIn` is `std::invalid_argument`.

A document's `navigate` is handled from a task posted to the owner too, since the screen that asked is still
running its command:

- `as: dialog` and `as: drawer` show a document screen over the tabs (`Workspace::openOverlay`,
  [workspace.md](../ui/workspace.md#overlays)); a refused one is reported and shows nothing. Anything else opens it
  as a tab, or focuses the tab that shows it.
- A refused tab (`Cannot open <id>: <reason>`) is reported through the problem callback. While a tab is open it is
  shown as an error toast and every open tab stays; only a frame with no tab shows it in place of the page.
- A host screen asked for as a dialog or drawer opens as a tab, and the substitution is reported once per screen.
  `as: window` opens a tab, since the client has one window, and is reported once per session.
- A screen that closes itself by `return` or `close: self` loses its tab or overlay: the shell's host forwards
  `onScreenClosed` to `Workspace::screenClosed`.
- A navigation with a call that mounted no document screen (it focused an open tab, its mount was refused, or the
  screen is a host screen) settles the call (`DocumentScreenHost::settleCall`): the opener's `onCancel` runs, once,
  and no later mount answers it. A navigation that waits for a sign-in's catalog and is replaced by another, or
  dropped when the next session change starts, is settled the same way; one that waited while the frame was rebuilt
  had its call cancelled when the old workspace's tabs went (`WorkspaceModel`'s destructor).
- The width-class listener also tells the workspace (`Workspace::setWidthClass`), so an open dialog overlay is a
  sheet while the window is `compact`. Problems the workspace reports, such as a callee head's menu an overlay leaves
  out, go to `onProblem`.

The shell mounts the bundle's app document (`DocumentScreenHost::mountApp`), so `{"ref": "app.name"}` in any screen
reads the session's app state, lets and queries. The root lives as long as the frame it was mounted for, and is
destroyed after the screens and before the session changes hands, as the interpreter orders:

- building the frame destroys the old root after the old workspace's tabs, and mounts the current app document after
  the new frame and workspace are built, before the first tab;
- signing out destroys it after every tab closed, before the source signs out;
- the shell's destructor destroys it after the workspace and before the document host.

Once the root is mounted and the frame built, the shell copies the root's `navigation` counts
(`AppRoot::navigationBadges()`) onto the frame's navigator (`Navigator::setBadge`) with an effect, made after both and
destroyed before either goes, so it never writes into a navigator that is gone or reads a root that is. A screen's
first visible badge is its count; a count no longer given is taken away. A count for a screen the navigator does not
list is reported once per screen, while the navigator lists anything (a signed-out frame lists nothing).

When the app document declares [shell parts](../ui/shell_parts.md), the shell builds the workspace with
`HeadPlacement::InPageTitled` (the page's head draws the screen's title, its role, runs and inline lead, since the top
bar holds none; the page area is still the frame's: one effect draws it on the active screen's page
surface, `setPageSurface(activePageSurface())`, whose read tracks the active tab) and reads the parts from the app root's queries (`AppRoot::query`), each in an effect made
after the root and the frame and destroyed before either goes: the switcher's options, the module counts (onto
`Navigator::setModuleBadge`), the inbox sources, the principal's reply and the search hits (onto
`ShellFrame::setParts`). It writes the chosen context to the session (`Session::setContext`, the `env` name `context`)
and installs the frame's choices: the switcher, the search text (written to the app state `shellSearchText` on every edit; the search queries wait `kSearchPause`
before they ask), Ctrl K, a hit opening a tab from a task posted to the owner, and the principal menu's language and
format choices (`Session::setLocale`, `Session::setFormatLocale`, then `ShellOptions::onLocale`). It installs the session's
context handler (`Session::setContextHandler`, `setContextOffered`): it refuses a value not among the options, and asks once before discarding unsaved tabs
(`Workspace::dirtyTabs`, `closeDirtyTabs`). The start screen is opened only after the switcher answered or failed, and
the page shows a busy widget until then. Every reply that fails is reported through `onProblem`. A sign-in or sign-out
rebuilds the frame and the root and clears the context.

Every screen the source lists is loaded when the shell mounts and after each bundle load, through
`Source::documents`, so an in-process source's registry load stands for it when it would repeat; a screen that does
not load is reported through `onProblem` then, not when it is first opened, and is left out. An app document that
does not load, or that the interpreter refuses, is reported through `onProblem`, and the screens mount without it.
A development reload that changes the app document loads and reports it, and the new document takes effect at the
next frame build (a sign-in or sign-out); the root is not remounted in place.

The shell sets `{"env": "widthClass"}` from its view backend: before the first mount it writes
`backend.widthClass()` into the session (`Session::setEnvironmentValue`), then registers the backend's
`setOnWidthClass` listener, which writes each change, so every open tab re-evaluates it; the shell clears the
listener when it goes. The same goes for `heightClass` and `pointer`, through `setOnSurface`. The session belongs to the
shell, and every screen of the client shares the values.

Before the first mount the shell also writes `platform` (the platform the binary was built for), `backend`
(`Source::backendName`: `local` or `remote`) and `online` (`Source::online`), and registers a `Source::onOnline`
listener that writes each change of `online`. The source sets it from the backend's disconnect and connect hooks, on
the owner. `locale` is the session's own: it follows `Session::setLocale`.

The frame takes its compact form (`ShellFrame::setCompact`, [shell_frame.md](../ui/shell_frame.md#the-compact-form))
below `expanded`: on `compact` and `medium`, when it is built and on each change the listener hears. The class stays
the window's. Below `expanded` the sidebar is gone, so the page is nearly the window, and a document's class describes
the space it gets; with the sidebar, an 80-unit `medium` window, an 80-column terminal among them, would leave the
page 52 units, narrower than any `compact` window. On `expanded` the page is the window less the sidebar's 28 units,
at least 80 (`expanded` begins at `kExpandedWidthUnits`, 108, which is the compact bound plus the sidebar).

The frame shows its sidebar (with the principal and the sign-out button at its foot, or, compact, the navigation
menu's sign-out entry) and top bar while the shell is signed in, and the page alone otherwise
(`ShellFrame::showSignedIn`). The frame's sign-out is a document's `signOut`: the session's cache is cleared and the
application host signs out, releasing every browser file before the shell's own sign-out runs, so the two ways out
leave the same state. The shell is signed in after a sign-in, until a sign-out, and from the start
when its start screen is not public: an application without a public screen, or a `--screen` that is not public, is
used by the principal the source opened with. While it is signed out, opening a listed screen that is not public (a
route the history holds at start, a move back or forward) signs it in the same way. Whether a sign-in happened is the
shell's own fact, not read from the source: a local source's signed-out principal is its `--user` name and its
signed-out catalog lists the screens, so neither tells signed in from signed out. The navigator lists the catalog's
screens either way. The top bar's title and the navigator's current entry follow the active tab: each change of the
workspace sets the title to the tab's caption and `Navigator::setCurrent` to its screen. Unless the app document
declares shell parts or tours, the shell builds its `Workspace` with `HeadPlacement::External`, so a page holds only its screen and the head is shown once, in the top
bar's head slots (`headPartsForActive()`: the lead under the title, the inline lead on the title line, the trail at the
line's trailing edge, with an `end` lead inside it), which the shell shows through an effect beside those mounts
(`ShellFrame::setHeadShown(Workspace::activeHeadShown())`). A second effect lays the head and the page area out for
the active screen: `setLeadInline` from `activeLeadPlacement()`, `setTitleRole` from `activeTitleRole()`,
`setHeadOneLine` from `activeHeadOneLine()`, `setHeadJoined` from `activeHeadJoined()`, `setHeadSurface` from
`activeHeadSurface()` and `setPageSurface` from `activePageSurface()`. After mounting the app document the shell
moves the principal into the top bar when `AppRoot::principalPlacement()` is `Head`. The slots follow the active tab
the same way, but re-mount only on a genuine active-tab change (compared by the model's own tab id, not the bar's
index), since the mounted row is itself reactive to its own content.

## Sign-in mapping

- `SignedIn{principal, token}` is what a sign-in installs; `SignInMapper` maps a sign-in mutation's reply to one,
  or `std::nullopt` to refuse it. `defaultSignIn` reads `{ok, principal, token}`: refused when `ok` is `false` or
  there is no principal, and `token` may be absent.
- `ShellOptions::signIn` is the mapper, `defaultSignIn` by default; an application whose sign-in answers in a
  shape of its own (`{user, jwt}`) gives its own.
- A mapper that answers a `SignedIn` with an empty principal refuses the sign-in, which is reported through
  `onProblem` (`sign-in mapper answered no principal`): installing it would sign in an anonymous session.

## The application host

`ApplicationHost(source, signIn, downloads, signedIn, signedOut, onProblem)` is the `ui::InterpreterHost` the shell
passes as `DocumentScreenHostOptions::application`; a shell of the application's own constructs one and passes it
there itself. An empty mapper is `std::invalid_argument`.

- `signIn(reply)` maps the reply and hands the principal and token to `signedIn`; `signOut()` calls `signedOut`.
- `uploadFor` reads the picked file from disk and sends it through the source's file store; `download` fetches a file
  by reference and saves it in the downloads directory, beside a file already there and never over it (`report
  (1).csv`), with nothing left under the name when the write fails, under the suggested name, else its own, keeping
  only the name's last component so a file never lands outside the directory.
- `readFile` reads a picked file a document moves inline: its size first, refusing one over the cap without
  reading it. `saveFile` saves inline bytes in the downloads directory, as `download` saves a fetched file.
- **Paths and names are UTF-8.** A picked path and a suggested name are converted to a `std::filesystem::path`, and
  a path or file name back to a document's text, through `std::u8string`, never through the narrow `std::string`
  conversion, which uses the ANSI code page on Windows. A file name that is not valid UTF-8 (possible on Linux) is
  sent with each stray byte replaced by U+FFFD, since a request that is not valid UTF-8 is refused by the wire.
- **Only a whole regular file is read.** A folder, a device, or a file whose bytes read differ from its size is
  refused as `cannot read <path>`, never sent as an empty or cut file.
- **A save is reported only once its bytes are written.** The stream is closed before it is checked, so a write that
  fails at the flush (a full disk, a lost share) is `cannot write <path>`, not a saved path.
- A preview, by reference or inline, is not supported: the shell has no viewer.
- `setNotifySink(sink)` sets what `notify(text, role)` calls; empty falls through to `InterpreterHost::notify`'s
  base, safe no-op. The generic shell wires the sink to its `ShellFrame::showToast`
  ([shell_frame.md](../ui/shell_frame.md#toast)) inside
  `buildFrame()`, re-wired on every rebuild (sign-in, sign-out, a catalog reload all replace the frame), mapping
  `notify`'s role (`"info"`, `"success"`, `"warning"`, `"error"`; empty or unknown default to `Tone::Info`) to a
  `Tone`.

- `fetchFile(file, maxBytes, done)` reads a file's bytes by reference through the source's file store, a chunk at a
  time (`FileTransfer::download`), fails one larger than `maxBytes`, and answers the bytes with the file's media type:
  what an `image` shows.

## Files in the browser

A page has no file paths. The browser's file dialog, which a Qt for WebAssembly `FileDialog` shows, browses a file
system the page holds in memory, a `download` there lands where the user cannot see it, and a dropped file has no
path. In the WebAssembly build the client therefore moves a file's bytes, not its path.

- **A token stands for a picked file.** `BrowserFileTable` (an `IBrowserFiles`, behind an interface so the host is
  tested natively) holds the files the browser read, each under `browser-file:` and a number: `add` gives the token,
  `find` points at the file (no copy), `release` forgets it. A token names no path, and is never given twice. Where a
  path would be reported (a file picker's `onPick`) the widget reports the token.
- **The host reads a token where it reads a path, and never releases it.** `ApplicationHost::setBrowserFiles(table)`
  gives the host the table. `readFile` and `uploadFor` (the chunked upload) take the file from it when the picked file
  is a token the table knows, and fail a token it no longer holds ("the picked file is no longer available"). A read
  or an upload leaves the entry, so a preview read then an upload, a retried upload and a second upload all find the
  file. Without a table, a token is an ordinary text and reads as a path.
- **A token is released when nothing shows it.** The picker that shows a token tells the client when its value changes
  to another or is cleared, and when it is destroyed, which is when its screen closes
  (`qt_quick::Backend::setBrowserFileReleaser`; the generic client releases the table's entry); `signOut` releases
  every token. A pick only asks for a change, so the value it would replace stays held until the application answers:
  a refusal re-asserts that value and releases the refused pick; an accepted pick is not sent back to the picker, so
  the value before it is released when another value is set, at the next pick, or with the picker. A document that
  keeps a token in a state after its picker is gone keeps a token the client may have released, and an upload of it
  fails as above.
- **A save is the browser's own.** `ApplicationHost::setBrowserSaver(saver)` makes `download` and `saveFile` with
  `save: "dialog"` hand the file to `saver`, which offers it to the browser (`qt_quick::saveBrowserFile`: a `Blob` behind
  a temporary link with a `download` name), in place of writing into the downloads directory. A preview is not affected
  and stays unsupported.
- **Picking.** A `filePicker` that opens files, on WebAssembly, asks the backend for the browser's chooser from the
  press of its button: `qt_quick::Backend::setBrowserFilePicker(picker)` gives the function the client sets. The
  function opens `<input type="file">` (`qt_quick::pickBrowserFiles`, which the browser allows only inside the click),
  reads the files into the table and answers one token for each, queued to the Qt event loop and not from the page's
  script; the picker reports the first as its path. A file the browser cannot read, changed or removed since it was
  picked, or one too large for the page, is answered with a `failure` and no bytes, beside those that were read; the
  client names it in its log and gives it no token. The completion is called once however the reading ends. With no
  function set, and for a picker that saves, the toolkit's dialog opens.
- **Shell wiring.** `ShellOptions::browserFiles` and `browserSaver` are what the shell passes to its host; the
  generic client sets them in the WebAssembly build, with the page's chooser and save.
- **Tested in a browser.** `tests/browser/file_transfer.mjs` runs the WebAssembly build of the generic client in
  headless Chromium against `file_transfer_server`, a native server with a file store. It picks a file through the
  browser's chooser, uploads it in chunks and waits for the progress the screen shows to reach 1, then saves the report
  the server wrote about the upload through the browser's download, under the name the screen suggests. The report
  holds the bytes, the chunks and the hash the server received, so the saved file shows the bytes crossed intact both
  ways. The client draws onto a canvas, so the test finds widgets through Qt's accessibility layer, whose elements
  sit in the window's shadow root; a click on one is the user gesture the browser needs to open a chooser. Qt for
  WebAssembly does not place a mirrored item on every load (it logs a "null geometry" and keeps an element no click
  reaches), so the test loads the page again, up to three times, until every button it clicks is placed. The WASM
  workflow runs it on every change to the client.
- **Not covered.** A `filePicker` has no way to name the files it takes, so the browser's chooser takes any file, one
  at a time. A file dropped onto a `dropZone` reports whatever Qt for WebAssembly gives its `DropArea`: reading the
  event's `File`s into the table is not wired, so a drop reports no token.

## MCP on stdio

`--mcp-stdio` makes the client an MCP server (`ui::McpAdapter`, spec [`ui/agent.md`](../ui/agent.md)) on stdin and
stdout, which an agent such as Claude Code installs as a command. It mounts no frontend: the examples' `main`
handles it right after `readArgs`, before `MORPH_UI_DEV` is applied, and serves until stdin ends. `serveMcp`
returns 0 once input ended.

| Mode | Source | Reaches |
|---|---|---|
| Remote | `--server URL` | A running server, over a WebSocket. `morph_remote_client` links no application, so one binary serves every morph server, with its tools read from the server's `ui-catalog` at run time |
| Local | `--app NAME` | The application's database, in-process, on an application the binary links (`morph_examples_client`) |

```sh
claude mcp add lims -- ./build/examples/client/morph_examples_client --mcp-stdio --app lims --db "$PWD/lims.db" --user alice
claude mcp add lims-remote -e MORPH_MCP_TOKEN=... -- ./build/examples/client/morph_remote_client --mcp-stdio --server wss://lab:9000
```

### Remote

The transport follows the URL and what is built:

| URL | `morph::net` built | Qt built | Transport |
|---|---|---|---|
| `ws://` | yes | either | `SocketBackend`, on a loop of its own |
| `ws://` | no | yes | `QtWebSocketBackend` |
| `wss://` | either | yes | `QtWebSocketBackend`, verified against the system's certificate authorities |
| any | no transport fits | | Refused: exit code 2, naming what is missing |

`morph::net` is preferred for `ws://` because it needs no event loop on the main thread. With it, the main thread
pumps a `MainThreadExecutor` while `serveStdio` waits. With Qt, the main thread runs a `QCoreApplication` (made when
the process has none) that the backend lives on, stdin is read on a thread of its own, and `serveStdioOnOwner`
posts each message to the owner.

Both transports are built with `retryFirstConnect`, so an agent may start the process before its server. A call
made before the first connect is held across every failed attempt. A call in flight when an established connection
drops is rejected, and so is a call made during a reconnect, at the next failed attempt. `callTimeout` bounds
anything the server never answers, and the agent sees each rejection as a tool error. The transport's disconnect
handler is the adapter's `resetter()`, so a reconnect does not reuse released model ids.

### Local

Local MCP has the same semantics as the client's local GUI mode (`--app` without `--mcp-stdio`). It is not the
application's production server process: an application's own `main` may install more than `LocalApp` describes (a
token secret, a ledger port, an event relay), and what only such a `main` installs is absent from both local modes.
An agent that needs it uses remote mode against that server.

1. An application the binary does not link is refused with exit code 2, naming the linked ones.
2. The application's `setUp` runs with `LocalSetup{db, user}`, which opens the database.
3. `makeLocalServer(app, workers, config)` builds the in-process `RemoteServer`: its services hold a `ui::UiService`
   over the application's bundle, checked by the application's `serverAuthorizer()` when it has one and by
   allow-all otherwise. The test kit's `SimulatedAppSource` builds its server with the same helper. It does not
   run `setUp`.
4. The adapter opens a connection of that server, and stdio is served on the main thread over a
   `MainThreadExecutor`.
5. When stdin ends, the adapter is destroyed, then the server, then the worker pool.

The action's own validation, effects and model-level checks run as they do for any dispatch. No action journal is
installed, as in local GUI mode.

### Identity

`mcpSession` builds the session each call carries.

| Source | Principal | Token |
|---|---|---|
| Remote | `--user`, else `MORPH_MCP_PRINCIPAL` | `MORPH_MCP_TOKEN`, if set |
| Local | `--user` | none: a local server checks no token, and setting `MORPH_MCP_TOKEN` prints a diagnostic that it is ignored |

The token comes from the environment, never the command line, because process listings show arguments;
`claude mcp add -e` sets it. A remote server authenticates the session on every envelope, as it does a GUI's.

### Stdout

MCP's stdio transport requires stdout to carry nothing but JSON-RPC. `claimStdout()` runs first: it duplicates
descriptor 1 as the JSON-RPC stream and points descriptor 1 at stderr, so whatever else the process prints, such as
an application's `setUp` or Lightweight's SQL logger, reaches the agent's log and never corrupts the protocol.

### Refusals

A refused start writes one line to stderr and exits with code 2 before reading stdin; Claude Code shows the server
as failed, with that line in its log. A start is refused for bad arguments, an unknown application, a URL no built
transport reaches, or a bundle that does not build. Arguments meant for a frontend are refused, not ignored:
`checkMcpArgs` refuses `--screen`, `--exit-after-mount`, `--dev` and any argument `readArgs` left over, and `main`
refuses `--grab` (and its companions). `MORPH_UI_DEV` and `MORPH_UI` are environment-wide settings, not arguments
to this run, and are ignored.

## Tests

`tests/client/` (`morph_client_tests`, label `client`), headless over a `FakeAppContext` and `RecordingBackend`:
the arguments, both sources and the shell over a two-screen probe application (and the same behind a public login,
for when the frame shows its chrome), a navigation as a dialog and a callee that returns from a tab, a call to a
screen whose tab is open, the frame's compact form below `expanded`, the app document's navigation counts, the waits
the tests use, `--mcp-stdio` in both modes (local over the probe application, remote over a `SocketServer`, including a server that starts after the client), `claimStdout` in a forked child, and the sign-in mapping: a mapper reading `{user, jwt}` signs in, an empty principal is reported, and an `ApplicationHost`
passed to a hand-built `DocumentScreenHost` runs a document's `signIn` and inline `upload`, while the same host
without it reports both as not supported.

`examples/client/tests/test_mcp_pipe.cpp` (`morph_client_mcp_pipe_tests`, label `client`) launches `morph_examples_client --mcp-stdio` as a real process over a shell pipe, on POSIX: every stdout line of a `forms` run, and of a `lims` run on a scratch database where the ladder builds lims, parses as JSON-RPC, and a frontend option exits 2 with nothing on stdout.

## Chat

When the server offers a chat, the shell mounts its panel in the frame's chat slot and follows the active tab. See
[`../ui/chat.md`](../ui/chat.md#the-panel). A server with no chat answers the probe with an error, and the shell shows
nothing and reports nothing.

**Drafts from the assistant.** A turn is started from a tab, and the client names that tab with the turn
(`ChatClient::send`'s `origin`: the workspace's number in the high half, the tab in the low half, since tab ids restart
with each workspace). When the server accepts a draft in that turn, the `draft` event or the turn's state hands it back
once per distinct document (`ChatClient::onDraft`), and the shell passes it to `CustomScreenChrome::proposeDraft` for
that tab, as **Preview** would mount an edit: the same client load, the same draft bar and "Draft — not saved" text,
the same generation rules, so a second proposal replaces the first and **Discard** restores the screen. The server has
checked the document, so the chrome does not ask again. The draft is dropped without a word when the tab is closed, is
no longer the turn's tab (another workspace, another screen or identity), or the client does not offer custom screens;
a document the client cannot load is reported with a warning toast and the tab stays as it was. The draft goes to the
turn's tab even when the person has moved to another. The next turn's `TurnRequest::draft` is the text of the draft the
active tab holds (`CustomScreenChrome::draftOf`), or none, and none when it is over `ChatLimits::maxDraftBytes`
(256 KiB), which the server would refuse.

Dictation needs a recorder, which the client application hands the shell as `ShellOptions::dictation`, a factory the
shell calls once when it builds the chat; the generic Qt Quick client passes a `QtDictationRecorder` when
`MORPH_ENABLE_DICTATION` is on, and a client without one shows no Dictate button. The binding reads whether the panel is
in view from `ShellFrame::chatVisible()` (a chat, signed in, not compact), and the shell refreshes it when the frame turns
compact, when the sign-in state changes and when the frame is rebuilt, so a recording never runs without the panel in
view. Signing out sends `ui-chat-end` first, whatever the last probe answered, which answers a waiting transcription
with an error and forgets the offer until the next probe. A sign-in forgets the chat's conversations before the source
signs in: they are filed by screen and record, not by person, and belong to the session being replaced.

## Custom screens

The shell offers a person's custom screens when the server does ([`../ui/custom_screens.md`](../ui/custom_screens.md#the-client)).

- **Discovery.** Each frame (the first, and each one a sign-in or sign-out builds) resets a `CustomScreenSync` over
  the source's dispatcher and asks `list`. A server without the model refuses its registration with `unknown model
  type: morph.customScreens`, and the shell offers no custom screens; any other refusal is the same for the person and
  is logged at warn. The sync adds the record `morph.customScreens` to the session's watch, which the session sends
  through the source's watcher and sends again after each reconnect and resync, and relists on a `changes` event
  naming it. An in-process source has no events and no watcher, so its lists refresh at a frame, a reconnect and this
  client's own saves.
- **The chrome.** Every document screen's tab carries the `CustomScreenChrome` at the top of its page
  (`WorkspaceOptions::chrome`): **Source**, **Open as** for a screen with params, **Remove** for a custom screen of
  the person's own, and the draft bar. A host screen, such as the explorer, has none.
- **Opening.** The host's documents lookup answers a `custom:` id from the sync's cache. A navigator entry, **Open as**
  and a route to a custom screen fetch its document first; a route whose screen `get` does not answer is not restored,
  a toast says so, and the start screen opens (the one asked for at start until a session change, then the new
  session's). A route opened while signed out whose fetch is refused is kept, not reported, and tried again after the
  sign-in. A broken screen is never mounted, from the cache or not: its source view opens. A tab that holds a draft
  does not offer **Open as**; the person saves or discards first.
- **Closing a draft.** The shell's close guard asks before a tab with a draft closes (`ShellFrame::confirm`:
  "Discard the draft of …?", Discard or Keep), before the document's `onClose` runs, so Discard then closes as any
  close does. Every other dirty screen without `onClose` stays open.
- **Signing in or out.** The frame is rebuilt for the new session, so every open tab closes without asking and a
  draft is discarded with it, as an unsaved form is.
- **The navigator.** The chrome's `navigatorEntries` fill the navigator's Custom section after each list.

## Tours

The shell runs the app document's guided tours ([`../ui/tours.md`](../ui/tours.md)).

- **Per frame.** Each frame builds a `TourController` over the shell (its `TourShell`: `openScreen` is the shell's own
  tab opening, `shows` compares the active tab's identity, `activeScreen` maps a custom screen to the screen it is
  based on through the custom-screens list, `revealNavEntry` is `Navigator::reveal`, `spotlight` is the frame's with the
  card mounted the first time, `notify` the frame's toast, `afterCardUpdated` a post to the owner, which runs after the
  flush that updates the card). A sign-in or a sign-out builds a new frame, which ends a running tour; a reconnect keeps
  the frame, and the tour. A changed app document takes effect at the next frame, as every app-document member does.
- **The Tours menu.** An effect over `AppRoot::tours()` and the workspace's change callback keep `ShellFrame::setTours`
  current: the active screen's tours (a custom screen offers its base's) under the screen's navigator title, then the
  general ones under the built-in text `morph.shell.toursGeneral`; the button's caption and tooltip are
  `morph.shell.tours` and `morph.shell.toursName`, drawn again on a change of locale. With any tour declared, the
  screens' heads are in the page, as they are with a declared top-bar part. Choosing a tour starts it, posted.
- **Runtime tours.** One `TourSync` over the source's dispatcher outlives frames; each frame resets it and lists
  `morph.tours` again, and each list goes to the frame's app root (`AppRoot::setRuntimeTours`), so the Tours menu and
  the controller see the app document's tours and then the runtime ones. The source's connect listener and event
  listener reach it, so a `changes` event naming `morph.tours`, a `resync` and a reconnect list again. A running
  runtime tour that is replaced or removed ends with a toast. A server without the model offers the app document's
  tours alone.
- **The card.** `kTourCardDocument` is resolved from the client's own generated documents only (its id `morph.tour` is
  reserved, and a route or a navigation to it opens nothing) and mounted into the frame's spotlight. One
  `TourCardBinding`, made once on the shell's host vocabulary, connects it and `tour.start` to the frame's controller;
  its commands' work is posted, and a posted `tour.start` that finds no controller or one that refuses the id is
  reported through the shell's problem callback.
- **From client code.** `MountedShell::startTour(id)` starts a tour, or answers why not: an id the app document does
  not declare, or no frame with an app document.
- **Reports.** A step whose target is not shown is reported once per step and run through the shell's problem
  callback; a screen a step cannot open ends the tour with a toast naming it.
