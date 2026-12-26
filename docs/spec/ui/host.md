# The host contract — design

How a host mounts UI documents and closes them. A host that owns its own shell and the framework's workspace shell
use the same contract, so a document does not know which one shows it. It implements spec 6 §3's close protocol,
§4's host contract and §20's routes (`docs/superpowers/specs/2026-10-08-app-hosting-design.md`).

| Header | What it holds |
|---|---|
| `include/morph/ui/host.hpp` | `ParamMap`, `MountError`, `ScreenHandle`, `ScreenHost`, `CloseGuard`, `CloseChoice`, `DocumentScreenHost` |
| `include/morph/ui/route.hpp` | `Route`, `routeOf`, `parseRoute` |
| `include/morph/ui/route_history.hpp` | `IHistory`, `RouteHistory`, `fragmentOf`, `routeOfFragment` |
| `include/morph/ui/testing/memory_history.hpp` | `MemoryHistory`, the tests' `IHistory` |

It sits on the interpreter ([interpreter.md](interpreter.md)): `DocumentScreenHost` mounts through an `Interpreter`
and is its `InterpreterHost` for `navigate`.

## Contents

- [The contract](#the-contract)
- [DocumentScreenHost](#documentscreenhost)
- [The close protocol](#the-close-protocol)
- [Routes](#routes)
- [Route history](#route-history)
- [A shell of its own](#a-shell-of-its-own)
- [Design decisions](#design-decisions)
- [Host screens](#host-screens)
- [Not yet](#not-yet)

## The contract

| Type | Role |
|---|---|
| `ParamMap` | A screen's params by name: `ValueRecord`, what `Interpreter::mount` takes. |
| `MountError` | `{screenId, reason, pointer}`: an unknown screen, a refused param, a refused mount. `pointer` is the JSON Pointer of the refused part of the document when the refusal is about one, and empty otherwise. |
| `ScreenHandle` | One mounted screen: `title()`, `dirty()` and `identity()` as `reactive::Computed`, `requestClose(done)`, `forceClose()`, the save seam `canSave()` and `save(done)`, and `head()`. |
| `ScreenHead` | A screen's head beside its title: `pageEdge()` (whether the shown root lays itself at the page's edges), `headJoined()` (whether the shown root continues the head's block), `leadPlacement()` (a nullable `reactive::Computed<LeadPlacement>`: where the lead sits), `titleRole()` (a nullable `reactive::Computed<TextRole>`: `Heading` or `Headline`), `headSurface()` and `pageSurface()` (nullable `reactive::Computed<std::string>`s: the surfaces the screen asks the top bar and the page area to be drawn on), `eyebrow()`, `eyebrowSpans()` and `titleSpans()`, nullable `reactive::Computed` pointers to the line above the title and the title's runs, `subtitle()`, `subtitleSpans()` (a nullable `reactive::Computed` pointer to the subtitle's runs), `status()` (the visible `HeadBadge{text, tone, icon}`s) and `actions()` (the visible `HeadAction{id, label, icon, iconOnly, emphasis, enabled}`s) as `reactive::Computed`, and `run(actionId)`; the head's own menu, `menu()` (the visible `HeadMenuEntry`s) and `menuLabel()`, nullable `reactive::Computed` pointers, and `choose(entryId)`; `tools()` (the visible `HeadTool`s), a nullable `reactive::Computed` pointer, and `edit(toolId, value)` and `submit(toolId)`; the menu and tool members have defaults for a head without them. |
| `ScreenHost` | `mount(screenId, params)`, `identityOf(screenId, params)`, and `onNavigate(screenId, params)`, which the host implements. |

`identity()` is beside spec 6 §4's `title` and `dirty` because a host re-keys a tab when a screen's identity
changes (§15). Spec 6 §4 lists it.

A host never destroys a handle whose close is pending, except after `forceClose`. Destroying a handle closes its
screen as `forceClose` does.

## DocumentScreenHost

The framework's `ScreenHost` over UI documents. An application's shell derives from it and implements `onNavigate`.
It is built over the interpreter's `Session` and `Dispatcher`, and `DocumentScreenHostOptions`:

| Option | Meaning |
|---|---|
| `documents` | The loaded document of a screen id, or null. A loaded bundle answers it. |
| `backend` | The `IViewBackend` screens mount on. |
| `guard` | The `CloseGuard` for a dirty screen without `onClose`. Empty keeps every such screen open. |
| `saveFailed` | Called when the guard's *save and close* left the screen dirty, so the host shows the failure. Optional. |
| `application` | The application's `InterpreterHost`, for every command but `navigate`. |
| `diagnostics` | Called with each diagnostic the screens report. |

- **`mount`** looks the document up and mounts it. An unknown id is `MountError{…, "unknown screen"}`; the
  interpreter's refusal (a missing or mistyped param, a document without a view) is `MountError` with its path and
  reason. `rootOf(handle)` gives the mounted root widget, which the host places in its layout; on Qt Quick,
  `qt_quick::Backend::itemOf(*rootOf(handle))` is the screen's root `QQuickItem`.
- **`mountInto(screenId, params, parent)`** mounts as `mount` does, with the screen's root widget appended to the
  host's own container instead of made a backend root: a tab's page, a pane. The container outlives the handle. A
  refused mount leaves the container as it was.
- **`mountApp(document)`** mounts the app document as the session's root scope (`Interpreter::mountApp`,
  [interpreter.md](interpreter.md#the-app-root-scope)) through the host's own interpreter, so the app document's
  commands reach the same hosts as the screens' (its `navigate` is this host's) and its diagnostics the same
  `diagnostics` callback. A missing document, one whose id is not `app`, and a second root on the session are
  `MountError`. The `AppRoot` is destroyed after the screens that read `app.*` and before the host.
- **`remount(handle, document)`** mounts another document of a screen it mounted, with the same params in the same
  place, and replaces the screen behind the same handle. Two things use it: a development reload (spec 5 §12;
  [`service.md`](service.md#development-reload)) and a draft (below).
  - Each state of the new screen's own scope declared under the same name and type starts from the old screen's
    value; every other state starts from its init.
  - The old screen is destroyed after the new one mounted, so its `onUnmount` runs and the root widget is never
    missing. `title`, `dirty` and `identity` then follow the new screen, and a call the screen answers stays tied
    to it.
  - A foreign or closed handle, a close or save in progress, and the interpreter's refusal of the new document are
    `MountError`, and the old screen stays.
- **Drafts.** `mountDraft(handle, draft)` remounts a draft in place of the screen and marks the handle as showing
  one; `drafted(handle)` is a tracked read of the mark.
  - A draft keeps the screen's id: one whose `id` differs is refused, so the handle's identity, its route and a
    shell's record of the tab name the screen, never the draft. `screenIdOf(handle)` and `paramsOf(handle)` answer
    the screen's id and params.
  - While a draft is up the handle is `dirty`, so a close asks the close guard, as a screen with unsaved edits does.
  - The handle's identity is pinned while a draft is up: it answers the identity the screen had when the draft began,
    whatever the draft's own `identity` says, so tab dedupe, the record and a chat conversation's key stay with the
    screen. It stays pinned even when the screen's own data would change it. `discardDraft` hands it back to the screen's own
    expression, and `endDraft` to the expression of the document that is mounted then, the saved one. The title follows
    the draft's.
  - The refusal of a draft whose id differs is a `MountError` whose `pointer` is `/id`, for a source view to put its
    cursor there.
  - A second draft replaces the first and starts from the first draft's state, as any remount does.
  - A save never answers clean while a draft is up, since the draft is still unsaved: the close guard's *Save* on a
    drafted screen whose draft declares `onSave` runs it and keeps the window open. `endDraft` is what the shell
    calls once the draft is stored.
  - `discardDraft(handle)` remounts the document `documents` answers for the screen's id now, so a reload since the
    draft began is seen, and clears the mark. `endDraft(handle)` clears the mark and keeps what is mounted: what a
    shell does once the draft is saved; `resumeDraft(handle)` sets the mark again, for a shell whose replacement of
    the tab did not happen.
  - A development reload (`reloadDocuments`) leaves a drafted screen as it is.
  - Mounting a draft and setting the mark are one batch, so no frame shows one without the other.
  - The custom screens client is what makes drafts ([`custom_screens.md`](custom_screens.md#the-client)).
- **`inspector(handle)`** is the `Inspector` over a screen it mounted ([`inspector.md`](inspector.md)), or nothing
  for a closed or foreign handle or for a screen whose session is not in development mode. It is the only way a host hands out its
  screen, and it gives a read-only view and a `refetch` command, not the `Screen`.
- **`identityOf`** evaluates the document's `identity` over the params alone, without mounting, and answers its
  canonical JSON text. A screen with no `identity`, one whose `identity` reads anything but params (state, a query,
  the session), and one whose identity is `null` answer `std::nullopt`: their identity is known only once mounted,
  through the handle. A declared optional param the params lack reads as `null`, as the mount binds it, so the
  answer agrees with the mounted screen's whether that param is given, `null` or absent; a required param they lack
  makes the identity unknown (`std::nullopt`). A `prefetch` reads an absent param as unknown either way.
- **`identityKey(identity)`** is that canonical text for a value (`std::nullopt` for `null`), so
  `identityOf(id, params) == identityKey(handle.identity().peek())` is how a shell of its own decides whether a
  mounted screen is the one those params would open. `sameIdentity(a, b)` compares two identities by their keys;
  `null` equals nothing, itself included.
- **`prefetch(screenId, params)`** starts the screen's `prefetch` queries before it mounts (spec 5 §5).
  - Each named query's body is evaluated over the params alone, and its cache entry is warmed under the token the
    mounted screen's alias will have: `shared:<key>` for a keyed alias, `shared` for a stateless model's.
  - A private alias's token is made fresh at mount, so nothing could read what a prefetch warmed: its queries are
    skipped.
  - Also skipped: evaluations, a key or body that reads more than the params, and an entry already fresh or in
    flight.
- **`routeOf(screenId, params)` and `parseRoute(route)`** are `routeOf` and `parseRoute` of [Routes](#routes) over
  this host's documents.
- **`navigate`.** A document's `navigate` to a screen reaches `onNavigate(NavigateRequest)`, which by default
  calls `onNavigate(screenId, params)`; a host that shows dialogs, drawers or windows overrides the first to read
  `as`. The framework's workspace is such a host: `Workspace::openOverlay` shows a document screen as a dialog or a
  drawer over the tabs ([workspace.md](workspace.md#overlays)), and the generic client routes `as: dialog` and
  `as: drawer` there. A `navigate` that names no screen (a route) goes to the application's host.
- **Call and return** (§16). A `navigate` with `onResult` or `onCancel` files a call, and its `NavigateRequest`
  says so (`call`); one with neither files none, so the screen it opens answers nobody. The next `mount` of that
  screen with equal params adopts the oldest such call, so the host decides how to show the callee and the framework
  still ties the answer to the opener. The callee answers exactly once: `{"return": e}` runs `onResult` with `e`;
  `close: self` outside any dialog or drawer, and any other close (the platform's, `forceClose`, a destroyed handle),
  run `onCancel`. After `return` or such a `close: self` the host closes the callee (posted, since the command is
  still running in it) and calls `onScreenClosed(handle)`, so the host drops its tab or dialog; the workspace does
  this in `Workspace::screenClosed`. A `return` from a screen that answers no call goes to the application's host.
- **A navigation that mounts nothing.** A host that handles a navigation whose `call` is set without mounting that
  document screen (it focused an open tab, the mount was refused, the screen is a host screen, or it dropped the
  navigation) calls the protected `settleCall(screenId, params)`: the oldest unclaimed call of that screen and params,
  the one a mount would have adopted, is answered with `onCancel`, and the cancel is reported to `diagnostics`
  (`navigate to <screen> mounted no screen; its call was cancelled`). One call per such navigation, oldest first as
  adoption is, so a second navigation filed before the first was handled keeps its own call for its own mount. Left
  unclaimed, the call would never be answered, and the next mount of that screen with those params, opened for any
  reason, would answer an opener that never opened it, and close itself as a callee does. A focused tab never adopts
  the call: a screen the user opened for their own purpose would otherwise answer, and close itself, for an opener
  it never saw. `cancelUnclaimedCalls()` cancels every call no mount has adopted, oldest first; the workspace calls
  it when it closes every tab, so no call outlives the screens it was filed among.
- `title()` is the document's `title` as text: a string as is, `null` as empty, anything else as its canonical JSON.
  `dirty()` is whether `dirty` is `true`. `title()` and `identity()` keep their last values once the screen has
  closed, and `dirty()` is then `false`.
- `head()` of a document screen is its head: the document's `eyebrow` and `eyebrowSpans`, its `titleSpans` as runs, its `subtitle` as text, its visible `status` badges and its
  visible `actions`, empty when the document declares none. A host screen's `head()` is null unless its handle
  overrides it. `run(id)` runs the action's `onClick` as a user event in the screen scope, in one batch, and answers
  `true`; for an id the head does not hold, or holds hidden or disabled, it answers `false` and reports a diagnostic
  (`head action <id> is unknown`, `… is hidden`, `… is disabled`). `subtitle()` keeps its last value once the screen
  has closed, `status()` and `actions()` are then empty, and after a `remount` the head follows the new screen.
  `HeadBadge` and `HeadAction` are declared in `interpreter.hpp`, since `Screen` answers them.
- The head's own menu is data too. `menu()` of a document screen is never null: its visible entries, each a
  `HeadMenuEntry{id, label, icon, keys, checked, enabled, items, separator, description}`, with a separator that
  hidden entries leave first, last or beside another left out, as a `menu` node's mount leaves it out; empty when
  the document declares no `menu`, and once the screen has closed. `menuLabel()` is the document's `menuLabel` as
  text, `More actions` by default, and keeps its last value once the screen has closed. `choose(id)` runs the entry's
  `onClick` as a user event in the screen scope, in one batch, and answers `true`; for an id the menu does not hold,
  or holds hidden or disabled (itself or a submenu it is in), it answers `false` and reports `head menu entry <id> is
  unknown`, `… is hidden` or `… is disabled`. Choosing by id rather than by place is what keeps an entry hidden
  between drawing and choosing from running its neighbour. A host screen's head answers null for both, and `false`
  from `choose`, unless it overrides them.
- The head's tools are data as well. `tools()` of a document screen is never null: its visible tools, each a
  `HeadTool{id, kind, label, value, placeholder, options, selected, width, enabled}` (`kind` a `HeadToolKind`,
  `Search` or `Select`; `width` 0 for the content's), empty when the document declares none and once the screen has
  closed. `edit(id, value)` reports a user's edit: a search's text runs its `onChange`, a select's key (as a value)
  its `onChoose`, with `event` the edit, as a user event in the screen scope in one batch; `submit(id)` runs a
  search's `onSubmit` with `event` its text. Both answer `true` when they ran; `false`, reporting `head tool <id> is
  unknown`, `… is hidden` or `… is disabled`, for an id the head does not hold enabled and visible, and for a search
  edited with anything but text or a select submitted. A tool's value changes only when the document's binding does.
  A host screen's head answers null and `false` unless it overrides them.

## The close protocol

`requestClose(done)` follows spec 6 §3:

1. **With `onClose`**, the handle runs it (`Screen::beginClose`). The screen closes once `onClose`'s batch has
   ended and `Screen::pending()` is `false`, unless `cancelClose` ran. The flag `cancelClose` sets is shared with
   every command list `onClose` starts, such as the `onResult` of a confirm dialog it opened, so the decision is read
   when the pending work ends, not when `onClose` returns.
2. **Without `onClose`**, a screen whose `dirty` is not `true` closes at once. A dirty one is put to the
   `CloseGuard`, which answers once with a `CloseChoice` (below). Without a guard it stays open.
3. `done(closed)` is called exactly once per request, **posted** to the runtime's owner, never inside the document's
   handler. A request made while one is pending joins it and gets the same answer. A request on a closed screen is
   answered `true`.
4. **`forceClose()`** skips `onClose` and the guard, destroys the screen (which runs `onUnmount`), and answers a
   pending request with `true`.

**Saving.** `canSave()` is `true` for a document screen that declares `onSave`; a host screen's handle overrides it
with `save`. `save(done)` runs `onSave`, waits until `Screen::pending()` is `false`, and answers whether `dirty` is
then not `true`. The answer is read in a task posted after the work settles, so a mutation's `onSuccess` has cleared
`dirty` first. A save while one waits joins it. A screen that cannot save answers `false` at once, and a save whose
screen closes first is never answered, so nothing calls back into a closed screen. A save never closes the screen. A host screen's handle implements `requestClose` itself, so its own close decides
whether to offer saving; its `canSave` and `save` let a shell save any tab the same way, a document screen or not.

**The three-choice guard** (spec 6 §15). The `CloseGuard` is the host's drawing, typically a dialog. It is called
with the screen and a `choose` callback, and answers once with a `CloseChoice`:

- It offers *save and close* only when `screen.canSave()`.
- `Discard` closes the screen without running `onSave`, and `Cancel` keeps it.
- `Save` runs `save`, then closes the screen if it is clean. Otherwise it calls the options' `saveFailed(screen)` and
  keeps the screen open. `Save` on a screen that cannot save keeps it open.

The handle carries the choice out from its own state, which it holds weakly, so a dialog that answers after its tab's
handle was destroyed does nothing.

**What a save waits for** is `Screen::pending()`, as `onClose` does: dialogs, mutation runs and transfers. An
`onSave` that uploads a file waits for the upload and then for the mutation it hands the reference to, and a mutation
queued offline stays pending until its replay, so a *save and close* made offline waits for it.

The workspace's close-others, close-all and close-saved walks go through `requestClose`, so they stop at a kept
screen as at any other veto.

**What counts as pending.** `Screen::pending()` is a tracked read of the screen's `pendingWork` counter: an open
dialog or drawer, a mutation run in flight, and an upload or download in flight, in any of the screen's scopes. A
dialog's content scope counts from its creation to its destruction, which is from opening to closing. A mutation
counts from `run` to its settle, and a mutation destroyed with a run in flight gives its count back. A transfer counts
from the host accepting it to its settle, because its completion carries on the command list that started it: a
download's `preview` write and the commands after it, an upload's mutation. A transfer the host refuses never counts;
one that settles after its scope is gone gives its count back; an upload's mutation takes its own count before the
transfer gives back its own, so `pending()` does not read `false` in between. The handle watches `pending()` with an
Effect, so it waits without polling.

**Which of several screens ends.** `InterpreterHost::closeInstance(instance,
screen, result)` ends the one mounted screen that ran `return` or `close: self`,
told apart by its `Screen::instance()`; two opened instances of one screen id
are different screens. The default forwards to `closeSelf`, which knows the id
alone. The opener's `onResult` runs before the screen that answered is closed,
and may open another or replace it.

**What a guard throws** is logged and the screen stays open, as it does for a guard that answers no: closing on an
error could lose what the person typed.

**A `return` from `onMount`** ends the screen as soon as it is mounted, with its result, and the opener hears it once.

**A result from a screen that shows a draft of itself** (a custom screen's unpublished version) asks the guard first,
as a close does. The opener hears the result once the person discards the draft, and not at all while they stay.

## Routes

A route is the string form of a screen instance (spec 6 §20): `<screen id>?<param>=<value>&…`, the params in their
declaration order.

| Type | Canonical text |
|---|---|
| `int` | decimal |
| `bool` | `true` / `false` |
| `decimal` | `num/den@dp`: the canonical fraction and the places; an `int`, which the type admits, as `n/1@0` |
| `key` | `i:<int64>` or `s:<text>` |
| `string` | percent-encoded: every byte but RFC 3986's unreserved characters |

- **`routeOf(document, params)`** writes it. A null optional is left out. A required param that is missing, a
  value not of its declared type, and a param of a type with no route form (`quantity`, `timestamp`, a list, a
  record) give no route, with the reason. Spec 6 §20 names no form for those types, and a route never invents one.
- **`parseRoute(text, lookup)`** reads one back against the screen's declared `params`. Refused, as
  `route <text>: <reason>`: an unknown screen, a param the screen does not declare or gives twice, a value that does
  not parse as its type (including a truncated or non-hexadecimal escape, a zero denominator, places past
  `kMaxDecimalPlaces`), and a missing required param.
- Every value a param's declared type admits has a route; only a type with no route form refuses one.
- `parseRoute(routeOf(id, p)) == p` for every representable instance, except that an `int` in a `decimal` param reads
  back as the `decimal` that holds it exactly. `routeOf` of what `parseRoute` read is always the route it read.

## Route history

A shell keeps the route of the screen it shows in a history the user moves through with back and forward (spec 3 §10):
the browser's on WebAssembly, where the route is the page's fragment, `#/<route>` (`fragmentOf`, `routeOfFragment`).

- **`IHistory`** is the seam: `current()`, `push(route)`, `replace(route)`, and `onPop(callback)`, which reports a
  move back or forward, or an address the user edited. A history reports no move for the address it is already at.
- **`RouteHistory(history, open)`** follows one. `initial()` is the route the history held when it was made: a
  reloaded page's, or a shared link's. The shell opens it first, when the session lists its screen, and otherwise
  opens its start screen and tries `initial()` again after a sign-in.
- **`shown(route)`**, called after each mount, records the shown screen. The first call replaces the entry the history
  started on, so the first screen adds no step back to an empty page. A later one adds an entry, unless the route is
  the current entry's. A screen with no route (a param with no route form) leaves the history as it is.
- **A move back or forward** calls `open(route)`, which shows the route's screen, or the start screen for a route the
  session cannot open, before it returns or later, once what the screen needs (a fetched custom screen) has arrived.
  The first screen with a route shown after the move, inside `open` or after it returns, replaces the moved-to entry,
  so a refused route does not stay in the history. A screen shown after that, such as a redirect, adds an entry.
  `open` may destroy the `RouteHistory`.
- **A screen with no route** (`shown("")`) leaves the history as it is. After a move back or forward, the next screen
  with a route then replaces the moved-to entry.
- **Destroying a `RouteHistory`** leaves its callback in the history, where it does nothing. It does not clear it,
  because that could clear the callback of a newer `RouteHistory` over the same history.

A refused route the user typed leaves two equal entries, the start screen's twice, because a browser cannot remove an
entry. The first back then reopens the same screen.

`MemoryHistory` holds the entries in memory, with `back()`, `forward()` and `follow(route)` for a typed address.

**`qt_quick::BrowserHistory`**, built on WebAssembly only, is the page's history. `push` and `replace` call
`history.pushState` and `history.replaceState` with the route's fragment, which change the fragment without a
`hashchange`. A move back or forward, or an edited address, is found by reading `location.hash` on a 100 ms `QTimer`.
The callback therefore runs on the Qt event loop, never inside a JavaScript handler, and no JavaScript function is
bound to C++. `push` and `replace` are skipped while the address holds a move the timer has not reported yet. The user's move wins,
and the next tick reports it. The generic client passes one in its WebAssembly build. An explicit `--screen` there
wins over the route the history holds. A move made while a sign-in reloads the catalog, and the link the page was
opened with, are opened once the reload ends, before any navigation the sign-in asked for.

## A shell of its own

An application that keeps its own shell (its tab strip, page header and status bar) mounts each page's screen through
a `DocumentScreenHost` of its own over that page's view backend: on Qt Quick, one `qt_quick::Backend` per page item,
as [`../qt_quick/backend.md`](../qt_quick/backend.md#several-mounts) states.

- The hosts share one `Session` and one `Dispatcher`, so the pages share the cache, the locale and the translations,
  and a mutation's effects on one page refresh the queries another shows.
- Each host has its own interpreter, close guard, application host and `diagnostics` callback, which hears only the
  screens that host mounted.
- Every host is destroyed before the `Session`, and every screen handle before its host. Destroying one page's host
  and screens leaves the other pages working.
- The shell compares a mounted screen with the one some params would open by `identityKey`, and titles its tabs with
  `catalogTitle` (see `DocumentScreenHost` above, and [`catalogue.md`](catalogue.md#catalog-titles)).

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| Where the pending count lives | A counter signal on the screen's core, moved by dialog scopes, mutation runs and transfers | A scope knows only its parent, so a screen cannot walk down to its dialogs; the places that start and end work can count it. |
| When `cancelClose` is read | When the pending work has ended | A confirm dialog opened by `onClose` answers later; reading the flag when `onClose` returns would close under the user. |
| Answers | Posted to the owner, joined while pending | A host's callback may destroy the handle; it must not run inside the handler that is still using it. |
| Who decides a dirty screen without `onClose` | The host, through `CloseGuard` | The choice (save, discard, cancel) is the shell's UI (spec 6 §15), not the document's. |
| `identityOf` | Evaluated over params only | Opening a second instance must be decided before mounting one; an identity that reads more cannot be. |

## Host screens

A catalog entry may name a `host` screen instead of a document (spec 6 §15).
- The application registers a `HostScreenFactory` under that name in a `ScreenHostRegistry` (`add(name, factory)`,
  `find(name)`).
- A factory takes the params and the shell's page container, mounts the native screen into the page, and returns
  its `ScreenHandle`, or a `MountError`. The shell reads that handle's `title`, `dirty`, `identity` and close
  protocol as it reads a document screen's.
- A host screen has no `identity` before it mounts, so opening one is never matched to an open tab by identity.
  Its route is its catalog id.
- Spec 6 §15 has the factory return a `QQuickItem`. A factory here mounts into a backend container instead, so one
  registry serves every backend, the recording backend's tests included.

## Not yet

- **The guard's dialog** (§15) is the host's drawing, given as `guard`. The generic client's asks only about a tab that
  holds a draft, so any other dirty screen without `onClose` stays open there.
- **The Qt Quick renderer as a `ScreenHost`** (§4), exposing each screen's root item.
