# Design specs

These files are the **authoritative design reference** for morph. They carry
the reasoning, invariants, and rejected alternatives that the code itself does
not record. Per [`AGENTS.md`](../../AGENTS.md), read a subsystem's spec before
changing that subsystem — and when a change invalidates a spec, the spec is
what gets updated, not the other way round.

This page is a **map**, not a summary. It exists so that "read the spec first"
names a specific file. For the narrative walkthrough, see
[`docs/ARCHITECTURE.md`](../ARCHITECTURE.md); if you have not built anything on
morph yet, start further back, with the tutorial in
[`docs/GETTING-STARTED.md`](../GETTING-STARTED.md) — the three documents form a
path: tutorial → architecture narrative → these specs.

## How an action reaches a model

The client half is identical in both deployments. The two diverge at
`IBackend::executeInto`, and it is worth knowing which side you are looking at:
**`ActionDispatcher` is server-side only.** `LocalBackend` never consults it —
it posts the action's own `localOp` on the model's strand.

```mermaid
sequenceDiagram
    participant GUI as GUI / call site
    participant H as BridgeHandler&lt;Model&gt;
    participant B as Bridge
    participant BE as IBackend
    participant M as Model
    participant CB as cbExec

    GUI->>H: execute(action)
    H->>B: executeVia&lt;Model, Action&gt;(binding, action, cbExec)
    B->>BE: executeInto(ModelId, ActionCall, cbExec, sink)

    alt LocalBackend (in-process)
        BE->>M: post call.localOp on the model's strand,<br/>under ScopedContext
    else RemoteServer (over the wire)
        BE->>BE: serialise ActionCall, send "execute"
        BE->>M: dispatchEnvelope admits the call and looks the model up on the server strand,<br/>then ActionDispatcher::dispatch on the model's strand,<br/>under ScopedContext
        BE->>BE: reply resolves the pending callId
    end

    M-->>CB: the sink settles the call's Completion&lt;R&gt;
    CB-->>GUI: .then / .onError run on cbExec
```

Two things this diagram is making explicit, because both are easy to get
wrong:

- **`cbExec` is independent of everything above it.** Where the model ran has
  no bearing on where your `.then` runs; the callback executor you passed
  decides that. See [`core/executor.md`](core/executor.md).
- **The model's strand is what serialises access**, not a mutex in the model.
  See [`concurrency_and_lifetimes.md`](concurrency_and_lifetimes.md).

## Deployment topologies

```mermaid
flowchart LR
    subgraph local["In-process — LocalBackend"]
        direction LR
        A1[GUI] --> B1[Bridge] --> L[LocalBackend] --> M1[Model]
    end

    subgraph remote["Client/server — over a real socket"]
        direction LR
        A2[GUI] --> B2[Bridge] --> W[QtWebSocketBackend]
        W -. WebSocket .-> WS[QtWebSocketServer]
        WS --> RS[RemoteServer] --> AD[ActionDispatcher] --> M2[Model]
    end

    subgraph sim["Tests — no transport"]
        direction LR
        A3[Test] --> B3[Bridge] --> S[SimulatedRemoteBackend] --> RS2[RemoteServer] --> M3[Model]
    end
```

`SimulatedRemoteBackend` exercises the *same* serialise/dispatch path as the
socket transport without a socket, which is why a bug that only appears
remotely is usually reproducible in a plain unit test. Per-backend API details are in
[`core/backend.md`](core/backend.md); the
behavioural differences between the two, collected in one table, are in
[`core/locality.md`](core/locality.md).

## Start here — specs by the question they answer

**How a call flows**
[`core/bridge.md`](core/bridge.md) ·
[`core/backend.md`](core/backend.md) ·
[`core/registry.md`](core/registry.md) ·
[`core/completion.md`](core/completion.md) ·
[`core/coroutines.md`](core/coroutines.md) ·
[`core/wire.md`](core/wire.md) ·
[`core/confirmations.md`](core/confirmations.md) — an action that asks the user before it finishes ·
[`core/release.md`](core/release.md) — which releases of an application's client and server may talk ·
[`core/locality.md`](core/locality.md) ·
[`core/procedures.md`](core/procedures.md) — one operation over several models ·
[`core/jobs.md`](core/jobs.md) — scheduled and user-started work that outlives its call

**Threading and lifetime**
[`core/executor.md`](core/executor.md) ·
[`concurrency_and_lifetimes.md`](concurrency_and_lifetimes.md) ·
[`core/callback_scope.md`](core/callback_scope.md) ·
[`core/host_call.md`](core/host_call.md) ·
[`core/shared_instances.md`](core/shared_instances.md)

**When things go wrong**
[`error_handling.md`](error_handling.md) ·
[`core/post_commit_tail.md`](core/post_commit_tail.md) ·
[`core/logger.md`](core/logger.md) ·
[`core/observability.md`](core/observability.md) ·
[`core/profiler.md`](core/profiler.md)

**Working offline**
[`offline/offline.md`](offline/offline.md) ·
[`journal/journal.md`](journal/journal.md) ·
[`core/file_io_ops.md`](core/file_io_ops.md) — the injectable file-I/O seam
both the journal and the offline queue write through, and the one to read
before writing a durability test

**Identity**
[`session/session.md`](session/session.md) ·
[`security.md`](security.md) ·
[`core/action_guards.md`](core/action_guards.md) — the per-action check the
framework runs on the decoded action, on every dispatch path, before
`Model::execute`

**Schema-driven UI**
[`forms/forms.md`](forms/forms.md) ·
[`forms/views.md`](forms/views.md) ·
[`forms/choice.md`](forms/choice.md) ·
[`forms/widget_hints.md`](forms/widget_hints.md) ·
[`forms/workflows_navigation.md`](forms/workflows_navigation.md) ·
[`forms/sections.md`](forms/sections.md) — independently editable action drafts on one screen ·
[`forms/instance_constraints.md`](forms/instance_constraints.md) — per-instance values in framework schema keys, for
form definitions that are data ·
[`forms/definition_values.md`](forms/definition_values.md) — fields defined at run time, carried by one compiled
action and checked against the definition version they name ·
[`forms/engine.md`](forms/engine.md) — the C++ forms engine: a form's model,
rules, exact values and reactive session, headless ·
[`table/engine.md`](table/engine.md) — sorting, filtering and view
mapping for a table, on and off the owner thread, and `table::apply` for a
server ·
[`table/table.md`](table/table.md) — the one table every surface
uses: a table as a description any model can offer, the single pipeline,
unloaded cells and levels, the caches, configuration, acting on rows, and the budgets ·
[`table/editing.md`](table/editing.md) — typing into a table: a grid of a form, cells of a model's table, the
cell editor, walking, paste, header bands, spans, summary rows and fixed grids

**Reactive state and control**
[`reactive/signals.md`](reactive/signals.md) ·
[`reactive/store.md`](reactive/store.md) ·
[`reactive/control.md`](reactive/control.md) — signals, view state, and server
interaction a controller declares instead of sequencing

**Declarative UI**
[`ui/document.md`](ui/document.md) ·
[`ui/expressions.md`](ui/expressions.md) — the UI document a server serves, its
load-time validation, and the `expr/1` language its properties are written in ·
[`ui/interpreter.md`](ui/interpreter.md) — how a loaded document mounts: its scopes, queries and the
session's cache, mutations, relations and commands ·
[`ui/author.md`](ui/author.md) — the server-side builders that write it, and the
registration that validates it once, with the accessibility rules ·
[`ui/service.md`](ui/service.md) — the UI service: `ui-hello`, `ui-catalog` and `ui-fetch`, the catalog
filtered for the principal, and content-addressed bundles verified into the client's cache ·
[`ui/preferences.md`](ui/preferences.md) — customization choices stored per person by the server's
preferences model, keyed by the verified session, and loaded back into a mounted screen ·
[`ui/custom_screens.md`](ui/custom_screens.md) — a person's own screens: the store seam the application implements,
the checks and the base rule every custom document passes, the model that serves them, and the client's drafts,
source view, Open as and navigator section ·
[`ui/agent.md`](ui/agent.md) — an AI agent acting on the application over MCP, as one more server connection ·
[`ui/chat.md`](ui/chat.md) — a chat built into a client whose assistant runs on the server: its protocol, turn loop,
providers and limits ·
[`ui/host_vocabulary.md`](ui/host_vocabulary.md) — the commands and values a client application registers
(`host/1`): checked arguments, the trust gate, `can` and the handshake ·
[`ui/catalogue.md`](ui/catalogue.md) — a bundle's message catalogues, the provider `t` resolves through, locale
switching and search in every locale ·
[`ui/locale_table.md`](ui/locale_table.md) — the table of number, money and date facts per locale, how `Session::setLocale`
installs them, and the forms `money` writes ·
[`ui/refusals.md`](ui/refusals.md) — a refused action's code and arguments on the wire, `refusal()` on a mutation or query,
and `refusalText`: the sentence in the user's locale from the catalogue, by a key known at run time ·
[`ui/theme.md`](ui/theme.md) — theme tokens: DTCG 2025.10 files, aliases and layering, the checks at registration,
the closed `ui-theme/1` set and its defaults, and applying it on Qt Quick ·
[`ui/host.md`](ui/host.md) — the host contract: `ScreenHost`, `ScreenHandle`, the close protocol, call and return,
and `DocumentScreenHost` mounting screens as roots or into a host's container ·
[`ui/workspace.md`](ui/workspace.md) — the workspace shell: tabs over screens, focus by identity, singleton and
placeholder tabs, closing tab by tab until a veto, and the most-recently-used walk ·
[`ui/shell_frame.md`](ui/shell_frame.md) — the frame screens are shown in: sidebar with the navigator, top bar, page ·
[`ui/shell_parts.md`](ui/shell_parts.md) — the shell's declared parts: a scope switcher, module counts, one search,
an inbox button and the principal's menu, each a model action an application names, and the `context` every screen reads ·
[`ui/tours.md`](ui/tours.md) — guided tours: the app document's `tours`, tours registered at runtime (`morph.tours`), the
controller that runs one at a time, the card and its `tour.*` host vocabulary, the spotlight each backend draws, and the
Tours menu ·
[`ui/document_page.md`](ui/document_page.md) — a fixed-size document page laid out in millimetres and scaled to the width,
its regions pinned to the margins or placed at an offset, and `localeScope`: a subtree formatted in another locale ·
[`ui/explorer.md`](ui/explorer.md) — the app explorer: an application's screens, models and actions, with a live form
for each action ·
[`ui/inspector.md`](ui/inspector.md) — the development inspector: a mounted screen's nodes, queries, mutations and
commands ·
[`ui/view_tree.md`](ui/view_tree.md) ·
[`ui/backend_contract.md`](ui/backend_contract.md) ·
[`ui/chords.md`](ui/chords.md) ·
[`ui/frontend.md`](ui/frontend.md) ·
[`tui/frontend.md`](tui/frontend.md) — the view tree a screen mounts into,
the widgets every renderer implements, the seam that picks a renderer at
runtime, and the terminal renderer

**The generic client**
[`client/client.md`](client/client.md) — `morph::client`: the sources a client opens an application's screens from,
the shell it mounts them in, the sign-in mapping and the application host a shell of an application's own uses

**Qt Quick renderer**
[`qt_quick/backend.md`](qt_quick/backend.md) ·
[`qt_quick/frontend.md`](qt_quick/frontend.md) — the view tree's widgets as
Qt Quick items, the application's own components and restyling, and the
window a client runs in

**Exact values on the wire**
[`util/rational.md`](util/rational.md) ·
[`util/quantity_type.md`](util/quantity_type.md) ·
[`util/datetime.md`](util/datetime.md) ·
[`util/tagged.md`](util/tagged.md) — the newtype wrapper that stops two
unrelated protocol scalars sharing one underlying type from being
interchangeable ·
[`util/secret.md`](util/secret.md) — a value a handler reads and the journal
never stores

**JSON text**
[`util/json_write.md`](util/json_write.md) — the one escaping writer every
glaze write of a value that can hold text goes through

**Process**
[`VERSIONING.md`](VERSIONING.md) ·
[`testing_strategy.md`](testing_strategy.md) ·
[`benchmarks.md`](benchmarks.md)

## Reading order

**Adding a model and its actions.** [`core/bridge.md`](core/bridge.md) for how
a handler binds and dispatches → [`core/registry.md`](core/registry.md) for
what registration macros actually do →
[`core/completion.md`](core/completion.md) for the result type you return →
[`core/wire.md`](core/wire.md) if the action must cross a socket, which
constrains the field types you may use. Then
[`ARCHITECTURE.md`'s "Adding a new model and actions"](../ARCHITECTURE.md#adding-a-new-model-and-actions)
for the concrete steps.

**Debugging a dispatch that misbehaves.** Establish which side ran the action
([`core/locality.md`](core/locality.md) tabulates the behaviour differences
that produce most of these bugs; [`core/backend.md`](core/backend.md) has the
per-backend detail) → then
[`core/executor.md`](core/executor.md) and
[`concurrency_and_lifetimes.md`](concurrency_and_lifetimes.md) if the symptom
is a race, a use-after-free, or a callback on an unexpected thread →
[`error_handling.md`](error_handling.md) if an error arrived in the wrong shape
or not at all.

## `pinned_facts.toml`

[`pinned_facts.toml`](pinned_facts.toml) is not prose. It is the spec↔code
drift guard: each entry pins a mechanical fact some spec states in words (a
buffer size, a limit, a default) to the real symbol, and
`tests/test_pinned_facts.cpp` fails if they diverge. Nothing checks that the
citing spec still states the value, so change a pinned value only in the same
commit that changes both the code and the prose. See [`CONTRIBUTING.md`](../../CONTRIBUTING.md) under "Quality
gates".

## Keeping this file cheap

A new spec adds one line to the map above. The diagrams change only when the
call path itself changes — if you find yourself restating what a spec says,
that belongs in the spec.
