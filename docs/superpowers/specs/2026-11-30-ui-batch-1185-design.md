# Feature batch #1185–#1196 — design

Twelve requests filed together by one consumer, a document-template editor and report engine built as a morph
application. Each request says it is generic. This document decides, request by request, whether morph should carry
it, and designs the ones it should. One branch, one PR, one commit per ticket, ordered cheap-first. The last two
commits are droppable.

## Verdicts

| # | Request | Verdict | Why, in one line |
|---|---|---|---|
| 1188 | `x-key` / `x-ref` in `schemaJson<T>()` | **Build**, inferred from the registered record | morph already knows a record's key (`BRIDGE_REGISTER_RECORD`); the schema just does not say it |
| 1196 | Expression registry and allow-list | **Build the allow-list; decline extra functions** | Extra functions make a vendored copy something other than `expr/1`, which then cannot use the corpus as its conformance test |
| 1189 | Classify a schema change as additive or breaking | **Build the function, directional; no CLI** | The classification needs morph's own keywords and the schema's direction. The CI gate is an application test |
| 1195 | `colorInput` | **Build** | Small, generic, cannot be built from today's palette |
| 1185 | `image` node | **Build**, with #1192 folded in | Images are out of scope today; a server-rendered picture has no node |
| 1192 | Paged viewer: zoom, fit width, clickable regions | **Build as properties of `image`**; no viewer node | A paged viewer is `scroll` + `forEach` + `image`. Only `scale` and `regions` are missing |
| 1190 | Browser file picker and save in the WebAssembly build | **Build** (a defect) | `ApplicationHost::readFile`/`saveFile` and `dropZone` use filesystem paths, and the browser has none |
| 1191 | `tree` node; a drop that reports before, after or into | **Build**, in two commits (drop position, then tree) | Generic. A drop position also helps a flat list reorder |
| 1186 | Batched collection query shape | **Decline, close** | `TableQuery` covers it, except a per-parent limit |
| 1187 | A read scope shared by several calls | **Decline, close (wrong layer)** | A transaction across calls is the application store's policy. One action that reads every level already gives a consistent read |
| 1193 | `canvas` in millimetres, with move, resize and snapping | **Decline, close (wrong layer)** | An interactive layout editor is an application's `custom` component, delivered in its bundle with a fallback |
| 1194 | `richText` input with atomic chips | **Decline, close (wrong layer)** | Same as `canvas`; chips carry application meaning |

Each decline is commented on its issue with the evidence below and a re-open condition.

### Why the declines

**#1186.** The request asks for parent keys, a closed `where` vocabulary, ordering, a limit, counts, fields, paging, a
schema-discoverable declaration, a reference evaluator and a conformance kit. `morph::table` has all of these except
a per-parent limit:

- `TableQuery { sort, filters, page }`. Filters are a closed operator set (`filter.hpp`, `Op`), including `OneOf`, so
  "these parents" is a filter on the parent-key column.
- Columns (fields), `total` with `totalKind`, `distinct` on the parent column (each parent with its row `count`),
  keyed queries (`table.md`, "Keyed queries") and `PageRequest` (offset and limit, at most 1,000 per page).
- `TableQuery::schemaMarker()` is `"x-table"`, so a tool finds every list action that takes one from its schema.
- `apply(rows, key, query, …)` answers a query from plain rows. That is the reference evaluator and the conformance
  oracle the request wants.

**Re-open if** a consumer cannot afford trimming per-parent limits itself: measured rows transferred against rows
used.

**#1187.** Each call reaches one model on its strand (`concurrency_and_lifetimes.md`). A scope across calls is
either a cross-model transaction, which the declarative-UI direction excludes, or a per-model transaction left open
between calls. The second ties a database connection to a client's token, with expiry and close-on-disconnect
bookkeeping, and holds back SQLite's WAL checkpoint for the scope's lifetime. A report that must not mix states
reads through one action that returns every level, in one transaction inside that model. A table's view cache does
not help here, because a client cannot pin a revision across calls. **Re-open if** a consumer shows a consistent
read that one action cannot give: for example, data owned by several models that must be read together.

**#1193, #1194.** `ui/1` has a `custom` node: a named component the bundle delivers, with declared props, events as
command lists, and a fallback lowered for a backend that loads nothing (`interpreter.md`, "custom"). A free-layout
canvas and a chip-bearing rich text editor are that kind of component. Their heavy interaction (hit testing,
snapping, a caret across atomic runs) is shaped by one application today. A terminal draws the fallback: items
with numeric position fields, or a list of runs. **Re-open if** a second application ships the same component. The
same guarantee hand-built twice is the signal to promote it (AGENTS.md).

## #1188 — `x-key` and `x-ref`

The key is already declared. `BRIDGE_REGISTER_RECORD` records `RecordInfo::keyField` (`id` by default, or
`record::key<&Row::code>`), and tables read the same field (`table/description.hpp`). Key types are what
`model::ModelKey` admits: integers other than bool, `std::string`, and strong-id wrappers (`WrappedModelKey`). Rule 3
of `examples/IMPLEMENTATION.md` makes strong ids the normal identity type.

- **`x-key`.** When `T` is a registered record with a `keyField`, `schemaJson<T>()` writes `"x-key": "<keyField>"`
  on the object schema, and on a nested aggregate that is itself a registered record. A keyless or unregistered
  type gets none. The lookup runs when the schema is generated, by `std::type_index`, through the record registry.
  `RecordInfo` and the registry move to a header of their own, `core/record_info.hpp`, because `forms.hpp` cannot
  include `records.hpp` (which includes the action registry, which includes `forms.hpp`).
- **`x-ref`, inferred.** `RecordInfo` gains `std::optional<std::type_index> keyType`, the key member's type as
  declared. A member whose type is a strong-id wrapper that is the `keyType` of exactly one registered record (counted by
  record type, since each translation unit that includes a registration registers its own copy) gets
  `"x-ref": "<that record's name>"`, except the key member of that record itself. The keyword is always on the property itself, for a scalar and a list alike (glaze moves an array to `$defs` and
  wraps an optional in `anyOf`); on a list-typed property it applies to the elements. A raw
  integer or string is never inferred: too many records share them.
- **Declared.** `FieldMeta` gains, appended at the end with `withRef()` beside the existing `with…` helpers:

  ```cpp
  /// @brief The record type this member refers to, by its wire name; overrides the inferred `x-ref`, and gives one
  ///        to a raw-typed member. "-" suppresses an inferred one.
  std::string_view ref{};
  ```

  A `ref` that names no registered record is refused with a new `UnknownRecordRefError : std::logic_error`, on the
  same path that throws `ConflictingOptionsError` and `InvalidSinceError`. There is no `FieldMeta::key`: the key has
  one declaration, the record's.
- **Client-only builds.** `BRIDGE_REGISTER_RECORD` expands to nothing there, so there is no registry: nothing is inferred,
  no `x-key` is written, and a declared `ref` is emitted unchecked (nothing throws).
- Neither keyword changes validation, defaults or the payload fingerprint.

Tests: a registered record shows `x-key`; a member typed with another record's strong id shows `x-ref`, and a vector
of them shows it on the property, also when glaze moves the array to `$defs` or wraps it in `anyOf`; a raw `int` member shows none until `withRef` declares one; `"-"` suppresses; an unknown
name throws; an unregistered type shows neither.

Spec: `docs/spec/forms/forms.md` ("Emitted keys", whose count changes) and `docs/spec/core/records.md` or wherever
`RecordInfo` is specified.

## #1196 — an expression profile (allow-list)

```cpp
/// @brief Which forms and functions an expression may use.
struct ExpressionProfile {
    std::bitset<kExprKindCount> forms;
    std::bitset<kFunctionIdCount> functions;
    [[nodiscard]] static ExpressionProfile full() noexcept;
    [[nodiscard]] static ExpressionProfile sessionFree() noexcept;
};
```

- `sessionFree()` excludes the forms `query`, `pending`, `error`, `errorKind`, `refusal`, `result`, `can`, `pref`,
  `env`, `session` and `host`, and the functions `t` and `refusalText`.
- `checkExpression(expr, resolver, profile)` is an overload; the two-argument form means `full()`. A node outside the
  profile is a check error at its path: ``the form `query` is not available here`` or ``the function `t` is not
  available here``. The evaluator is unchanged, because a checked expression never reaches a refused node.
- **The counts are computed from exhaustive name switches.** `exprKindName` and `functionIdName` are `constexpr`
  `switch`es over every enumerator with no `default`, so a missing name is a `-Wswitch` error. `kExprKindCount` and
  `kFunctionIdCount` are the number of leading values (of 256) that have a name, so an enumerator added with a name
  extends the bitsets by itself. The private function table is checked against `functionIdName` and the count with
  `static_assert`. `exprKindFromName` is the inverse, and a test walks every form through its name and back.
- **The loader takes the profile.** `LoadOptions` gains `ExpressionProfile profile` (default `full()`); the loader
  passes it to every `checkExpression` call, so a document using a refused form is refused at load with its path.
- The corpus gains cases in its `check` section with a new optional `profile` field (`"sessionFree"`), each with the
  `reason` and `at` the runner already compares. The corpus runner reads `profile`.

**Extra functions are declined.** An embedder's own functions make its copy a dialect that the shared corpus no
longer tests, and a morph document using one fails on every generic client (`expressions.md`: an unknown form or
function is a load error). The request's example, aggregates over a collection, is already `expr/1`: `count`, `sum`,
`mean`, `min`, `max`, `stdev` and `rsd`. An embedder supplies anything else as values: names its `NameResolver`
resolves and its `Environment` reads, which every profile allows.

Spec: `docs/spec/ui/expressions.md`, "Static checking".

## #1189 — `forms::compareSchemas`

```cpp
enum class SchemaDirection : std::uint8_t { Input, Output };
enum class SchemaChangeKind : std::uint8_t {
    Added, Removed, Retyped, NowRequired, NowOptional, Narrowed, Widened, Unclassified };
struct SchemaChange {
    SchemaChangeKind kind;
    std::string pointer;  // the path of property names from the root, e.g. "/results/items/value"
    std::string detail;   // "enum value \"draft\" removed", "x-decimalPlaces 3 -> 2"
    bool breaking;
};
[[nodiscard]] std::expected<std::vector<SchemaChange>, std::string>
compareSchemas(std::string_view oldSchema, std::string_view newSchema, SchemaDirection direction);
```

**Direction decides what breaks.** An `Input` schema describes what callers send (an action's payload), so a change
breaks callers that send old payloads. An `Output` schema describes what consumers read and keep (a result row, a
saved template's field ids), so a change breaks those readers. That is the request's case.

| Change | Kind | Breaks `Input` | Breaks `Output` |
|---|---|---|---|
| Property added, optional | `Added` | no | no |
| Property added, required | `NowRequired` | yes | no |
| Existing property became required | `NowRequired` | yes | no |
| Required property became optional, or gained `null` | `NowOptional` / `Widened` | no | yes |
| Property removed | `Removed` | no | yes |
| Type changed (resolved), unit dimension changed (`ExtUnits`), item type changed | `Retyped` | yes | yes |
| Enum (`oneOf` of `const`) value added | `Widened` | no | yes |
| Enum value removed | `Narrowed` | yes | no |
| `x-decimalPlaces` raised | `Widened` | no | yes |
| `x-decimalPlaces` lowered | `Narrowed` | yes | no |
| A bound loosened (`minimum`, `maximum`, `x-exactMinimum`, `x-exactMaximum`, `minItems`, `maxItems`, `multipleOf` removed) | `Widened` | no | yes |
| A bound tightened | `Narrowed` | yes | no |
| `format` changed, `x-unitAlternatives` lost a unit | `Narrowed` | yes | yes |
| `oneOf`/`anyOf` alternative (not "T or null") added / removed | `Widened` / `Narrowed` | no / yes | yes / no |
| `x-rules` rule added or strengthened; member became `x-derived` (`Input` only) | `Narrowed` | yes | not compared |
| `x-rules` rule removed; member no longer `x-derived` (`Input` only) | `Widened` | no | not compared |
| `x-unitAlternatives` entry added | `Widened` | no | yes |
| A keyword in no table changed | `Unclassified` | yes | yes |

**Shape.** The walk follows what `schemaJson` emits: `properties`, `required`, `items`, `anyOf` with
`{"type":"null"}` for an optional, `oneOf` of `{const, title}` for an enum, and `$ref` into `$defs`. Every `$ref` is
resolved, and the resolved nodes are compared. A `$ref`'s text and `$defs` keys never count, because glaze inlines a
type used once and moves it to `$defs` when it is used twice. Each `$ref` is followed once per path, so a recursive
type terminates.

**Keywords that never count**, in one table in the source:

- Presentation: `title`, `description`, `examples`, `default`, `x-order`, `x-placeholder`, `x-widget`, `x-hidden`,
  `x-i18n*`, `x-since`, `x-key`, `x-ref`, `x-layout`, `x-group`, `x-section`, `x-colspan`, `x-step`,
  `x-displayDecimals`, `x-comparator`, `x-level`, `x-blankAs`, `x-submitMode`, `x-measure`, `x-min`, `x-max`.
- Behaviour that does not change the data's shape: `x-readonly`, `x-computed`, `x-instanceConstraints`,
  `x-optionsAction`, `x-optionValue`, `x-optionLabel`, `x-optionsDependsOn`, `x-table`; also the structural `$defs`, `$schema`, `$id`, `$comment`, `definitions`, and the annotations
  `readOnly`, `writeOnly`, `deprecated`.
- `x-rules` and `x-derived` are compared for an `Input` schema (a rule added or strengthened, or a member that became
  derived, narrows what a caller may send) and ignored for an `Output` schema; a derived member's effect on `required`
  is counted through `required`.

**An unknown keyword is `Unclassified` and breaking**, and its `detail` names the keyword. A keyword nobody listed is
then a failing test with a one-line fix, rather than a rename that passes. The list was checked against every keyword
`schemaJson` and the table headers write (grep `"x-`): it adds `x-column-group`, `x-minimum`, `x-maximum`,
`x-selectionOf`, `x-rowOf`, `x-rowEditOf`, `x-cellEditOf`, `x-payloadFingerprint` and `x-payloadShape` to the ignored
set, and `x-min` and `x-max` (a `Ranged` type's declared bounds, display-only) too. `isClassifiedSchemaKeyword` exposes
the table, and a test generates the schema of a type that exercises `FieldMeta`, layout, spans, rules, quantities,
enums, optionals and nested types, asserts every keyword in it is classified, changes each ignored keyword and expects
no report, and changes each shape keyword and expects one.

- Input that is not JSON, or not an object schema, is an `unexpected` with the reason.
- **No CLI.** morph ships no executables to application CI. The application's own test reads its checked-in schema
  and calls `compareSchemas` against `schemaJson<Row>()`. That test is the gate, wherever the application's tests
  run.

Tests: each table row in both directions; a nested object; an array of objects; a type moved between inline and
`$defs` reports nothing; a presentation-only change reports nothing; an unknown keyword is `Unclassified`; malformed
input is an error.

Spec: `docs/spec/forms/forms.md`, new section "Comparing schemas".

## #1195 — `colorInput`

Document kind `colorInput`, an input: it takes the inputs' common keys and element values, as `textInput` does.

| Key | Meaning |
|---|---|
| `value` | `#rrggbb` (written lower-case), or `null`/`""` for none |
| `swatches` | a list of `#rrggbb` strings, or of `{color, label}` records for a named swatch |
| `onChange`, `onCommit` | as on `textInput`; `event` is the new value |

- Swatches are literal colours, not theme tokens. The interpreter and the terminal hold no resolved theme, a token
  with alpha has no `#rrggbb` form, and a value that followed the light or dark theme would not be data. An
  application that wants theme colours as swatches reads them from its theme on the server.
- The hex field accepts `#rrggbb` or `rrggbb`, in either case. Anything else shows the field's error ("not a colour:
  `#12`") and posts nothing.
- The loader refuses a literal `value` or swatch that is not `#rrggbb`. A computed one is reported once and left out.
- View tree `ui::ColorInput` (`colorInput`): `value`, `swatches`, `onChange`, `onCommit`, and a `ColorInputWidget`
  backend contract. Qt Quick draws a preview square, the hex field and a row of swatch buttons, each named by its
  label or hex. The terminal draws the hex field, names the swatch the colour matches after the text, and steps through the
  swatches with Up and Down as a `select` steps through its options: a field that draws a second widget for the
  swatches would take a focus stop of its own. The recording and echoing backends record them.
- Custom-screen checks: `colorInput.onChange` and `onCommit` are `EventClass::Press`.

Spec: `document.md` (kind table; "the six inputs" becomes seven), `view_tree.md`, `interpreter.md`,
`backend_contract.md`, `qt_quick/backend.md`, `tui/frontend.md`.

## #1185 and #1192 — `image`

Document kind `image`. Its source is named the way a `download` names its file:

| Key | Meaning |
|---|---|
| `file` | required: an expression of the file. A file-store reference by default; inline bytes under `from: "bytes"` |
| `from` | `ref` (default) or `bytes`: base64 text or a list of 0–255, under the session's inline cap |
| `type` | the media type for `bytes` (`image/png`, `image/jpeg`, `image/svg+xml`). A reference carries its own |
| `alt` | required: the text alternative. The literal `""` marks the image decorative, hidden from assistive technology |
| `fit` | `contain` (default), `cover`, `width` (fill the width, height from the aspect ratio), `none` (natural size) |
| `scale` | a number, default 1. It multiplies the size that `width` or `none` gives |
| `regions` | a list of `{id, x, y, width, height, label}`, in image pixels |
| `selectedRegion` | the `id` drawn highlighted, or `null` |
| `onRegion` | commands; `event` is the region's `id` |
| `onClick` | commands, for a click that hits no region; `event` is `null` |

- The loader refuses: no `file`; no `alt`; a literal `scale` with a `fit` of `contain` or `cover`, or with no `fit`,
  which is `contain`; a literal region with a non-positive size. A computed counterpart of each is reported once and
  left out. `fit` is a literal name, so only `scale` and `regions` can be computed.
- **Who fetches.** The interpreter does, through a new `InterpreterHost::fetchFile(reference, done)`, which the client's
  `ApplicationHost` answers with `FileTransfer::download` (chunked `ui-file read`). A `download` to `preview` is not
  that path: the client does not support it, and it writes a local file where an image needs bytes. The backend is
  given a state: `Loading`, `Ready` (with the bytes and media type), or `Failed` (with the reason). The state carries
  no size while loading, because the transfer reports a fraction and not a size. Backends never see a reference, and
  gain no fetch seam. While loading, and after a failure, the node shows its alternative text muted. A failure is
  reported once.
- **References are immutable.** `IFileStore` has no operation that changes a filed reference. The spec says so in
  the `IFileStore` contract, and the interpreter caches fetched bytes by reference per screen. References are random
  per issue, so only a server that reuses a reference for unchanged bytes gets a transfer saved. The spec says
  that too.
- **Every image in a `forEach` is fetched when mounted.** There is no load-on-scroll. At most 4 image transfers per
  screen run at once, and the rest queue in document order. The paged-viewer composition in the spec states this
  cost.
- **Bounds.** An image of more than 64 megapixels is not decoded. It shows its alternative text and reports the
  size. Qt Quick decodes asynchronously; single-threaded WebAssembly decodes on the main thread, and the spec says
  so.
- **Regions.** They are transparent hit areas over the scaled image, and the `selectedRegion` gets the theme's
  focus-ring outline. Each region is focusable in list order with its `label` as accessible name; Enter or Space
  runs `onRegion`. The terminal draws `[image: alt]`, then, once the picture is ready, the regions as a list of buttons
  inside the one widget, which has a cursor, so `onRegion` is reachable there.
- **A paged viewer is composition**, shown in the spec: a `column` with a zoom `slider` bound to a state, over a
  `scroll` holding a `forEach` of `image`s with `fit: width` and `scale: {"ref": "zoom"}`.
- View tree `ui::Image`: `source` (the state above), `alt`, `fit`, `scale`, `regions`, `selectedRegion`, `onRegion`,
  `onClick`, and an `ImageWidget` backend contract. Qt Quick, terminal, recording and echoing backends implement it.
- Custom-screen checks: `image.onRegion` and `onClick` are `EventClass::Press`.

**A separate defect, filed, not fixed here:** `MemoryFileStore` never frees an issued file. It has no delete, and
`expire()` touches only uploads, so a live preview that issues new page images on each edit reaches the per-principal
quota and stays at `OverQuota`.

Spec: `document.md`, `view_tree.md` (images leave "Out of scope"), `interpreter.md`, `backend_contract.md`
("Images"), `ui/file_store` contract, `qt_quick/backend.md`, `tui/frontend.md`.

## #1190 — files in the browser build

`ApplicationHost::readFile`/`saveFile` (`src/client/shell.cpp`) read and write `std::filesystem` paths. The Qt Quick
`MorphFilePicker.qml` returns a `FileDialog` URL, and `dropZone` delivers paths (`view_tree.md`). In the browser, the
dialog browses Emscripten's in-memory file system, a "download" lands there unseen, and a dropped file has no path.
This is inferred from the code; the commit's first step confirms it in a browser where one is available.

- **Picked files become tokens.** Under `__EMSCRIPTEN__`, picking calls the browser's file input through `EM_JS`
  (`<input type=file>`). The bytes go into a client-side table keyed by an opaque token, and the widget reports
  `browser-file:<token>` where it reports a path elsewhere. Reading the `File`s of a drop onto a `dropZone` into the
  table is not built.
- `readFile` and the chunked `upload` read the token's entry from the table and leave it, so a preview read followed
  by an upload, and a retried upload, find the file. An entry is released when the picker that shows its token changes
  to another value, is cleared or is destroyed with its screen, and on `signOut`.
- `saveFile`/`download` build a `Blob` and click a temporary `<a download="name">`, which gives the browser's own save.
  `preview` keeps writing to the in-memory file system, since the client reads it back.
- `MorphFilePicker.qml` asks the host to pick when `Qt.platform.os === "wasm"`: a relay question the widget answers
  through `Backend::setBrowserFilePicker`, a hook the client sets, so `qt_quick` names no client type; the picker tells
  the client when a value it showed is gone through `Backend::setBrowserFileReleaser`.
- **Why `EM_JS` rather than `QFileDialog::getOpenFileContent`:** `qt_quick` does not link QtWidgets, and adding it to
  the browser build for two calls is a large dependency.
- The token table and its lifetime sit behind an interface, unit-tested natively with a fake. The browser leg is
  `.github/workflows/wasm-demo.yml` (`morph_examples_client`), which must build. A click-through in a browser is not
  automated, and the PR says whether it was done by hand. The issue's close condition is a browser test, so the
  commit says `refs #1190` unless one ran.

## #1191 — drop position, then `tree`

Commands see one value, `event` (`document.md`, "Scopes and names"). Each new event below defines `event`'s shape.

### Drop position (commit 7)

- A node's `drop` gains `positions`: a literal list drawn from `before`, `after` and `into`. Absent, it is `["into"]`
  and `event` is the dropped key, exactly as today. When `positions` is given, `event` is `{key, position}`. An
  existing document is unchanged, and one that opts in reads `{"ref": "event.key"}`.
- `accepts` stays a list of keys; position is controlled only by `positions`.
- The backend splits the target along the axis of the list it is in, or vertically when there is none. With `into`
  allowed, the leading quarter is `before`, the trailing quarter `after` and the middle `into`; without it, the halves.
  `before`/`after` draw an insertion line, and `into` the existing highlight.
- View tree: `onDrop` becomes `std::function<void(Key, DropPosition)>`, plus a `dropPositions` set. The backend
  contract's "Drag and drop" says how the target is split.

### `tree` (commit 8)

| Key | Meaning |
|---|---|
| `rows` | the top-level list |
| `nested` ⓘ | per row, the list of its child rows: an expression in the row's scope (`{"row": "children"}`) |
| `key` ⓘ | per row. Unique across the tree; a duplicate is reported and its subtree skipped |
| `children` ⓘ | the nodes that draw one row, as `forEach`'s `children` |
| `expanded`, `onToggle` | the open keys (a list), a controlled slot as `view_tree.md` describes; `event` is `{key, open}` |
| `selected`, `onSelect` | the selected key; `event` is the key |
| `onMove` | when present, rows can be dragged and moved by keyboard; `event` is `{key, target, position}` |

- **Its own view node.** `ui::Tree` with a `TreeWidget` backend contract. It is not a lowered `forEach`, because a
  tree needs one tab stop with roving focus, and `tree`/`treeitem` roles with level, expanded state and position in
  set. The interpreter flattens the visible rows depth-first over the expanded keys and hands the widget
  `{key, depth, hasChildren, expanded}` per row plus the row's mounted content, keyed so rows keep identity across
  updates. More than 20,000 visible rows is reported once, as a table over rows is.
- **Keyboard** (WAI-ARIA tree pattern), on every frontend: Up/Down; Right opens or goes to the first child; Left
  closes or goes to the parent; Home/End; `*` opens the siblings; Enter selects. With `onMove`: Ctrl+Up/Down moves
  before the previous or after the next sibling; Ctrl+Right moves into the previous sibling as its last child;
  Ctrl+Left moves after the parent. Each runs `onMove`, and nothing moves until the data does.
- **Drag** uses all three drop positions. A drop on the row itself or into its own subtree is refused before
  `onMove`.
- In a tree `after` means after the target's whole subtree: a drop in the lower zone of an open row reports its first
  child as `target` with `before`, which matches where the insertion line is drawn; Ctrl+Down keeps meaning after the
  next sibling.
- `onToggle` needs `expanded`: rows open only as `expanded` lists them, so the loader refuses a tree that reports a toggle
  and has none. A row's content widget is the drag source and drop target of a move (the mount sets both on each row it
  mounts), so every frontend's own drag reports it; a terminal row is a cell high, so a drag there lands `into` and the
  keyboard reaches the rest. The key logic and the move rule are `treeStep` and `treeMoveAllowed` in
  `include/morph/ui/tree.hpp`, which the terminal, Qt Quick and the recording backend share.
- Qt Quick draws the indent (depth × spacing step 3) and a disclosure control. The terminal draws `▸`/`▾` and
  indentation. Recording and echoing backends record the rows.
- Custom-screen checks: `tree.onToggle`, `onSelect` and `onMove` are `EventClass::Press`. `drop.onDrop` stays
  `Press`.

## Order and verification

| Commit | Ticket | Size | Droppable |
|---|---|---|---|
| 1 | #1188 `x-key`/`x-ref` | S | |
| 2 | #1196 expression profile | S | |
| 3 | #1189 `compareSchemas` | M | |
| 4 | #1195 `colorInput` | M | |
| 5 | #1185 + #1192 `image` | L | |
| 6 | #1190 browser files | M | |
| 7 | #1191 drop position | M | yes |
| 8 | #1191 `tree` | L | yes |

- Every commit updates its specs under `docs/spec/` in the same commit, stating current behaviour only, with no
  issue numbers. New public symbols carry complete Doxygen (`WARN_AS_ERROR`).
- **Each new document kind** touches:
  - the loader's kind table (`kKinds`), the interpreter's lowering, and the author API where neighbouring kinds have
    one;
  - `custom_screen_checks.cpp`'s event classes;
  - the backend conformance suite (`include/morph/ui/testing/backend_conformance.hpp`) and
    `tests/ui_echoing_backend.hpp`;
  - Qt Quick, terminal and recording backends;
  - `tests/ui/golden/palette.json` and the `tests/ui/corpus/documents.json` corpus;
  - a load test, a lowering test on the recording backend, and a Qt Quick test.
- Before the push, every leg that can run locally passes: GCC and clang builds of the touched targets, Qt Quick
  tests, Doxygen, and header-as-TU clang-tidy over changed headers. Test names are ASCII; a name in `include/morph`
  is not `slots`, `signals` or `emit`.
- **Mutation check per feature** (AGENTS.md, "would it pass if the feature did nothing"): for each of these, mutate
  it, confirm a test fails, then restore and touch:
  - the `x-key` emit and the `x-ref` inference;
  - the profile check;
  - `compareSchemas`' direction and its `$ref` resolution;
  - the `colorInput` hex refusal;
  - the region hit test;
  - the drop position split;
  - the tree's move refusal into its own subtree.

## Not decided here

- A per-parent limit in `TableQuery` (#1186's re-open condition).
- Load-on-scroll for images in a long `forEach`.
