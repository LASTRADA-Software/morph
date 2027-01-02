# Authoring UI documents on the server — design

Design spec for the server-side builders of the UI document and their registration
(`include/morph/ui/author.hpp`). A server writes its screens in C++ (spec 5 §11,
`docs/superpowers/specs/2026-10-07-ui-document-design.md`); the builders produce the JSON document of
[`document.md`](document.md), and registration validates it once, with the load-time rules of
`ui::loadDocument` and then the accessibility rules, so a screen that breaks a rule is a failing
server test and never reaches a client.

Documents have no `invalidates`, `patch` or `refreshOn`, because an action declares what it changes beside the
action (its effects) and every query holding a changed record refreshes, so the builders offer no option for them
and setting one does not compile. A screen that must refetch for a reason no action
declares runs `refetch(query)`; data that changes with time rather than through actions polls with `.refreshEvery`.

Read this before changing what a builder writes. What the JSON means is [`document.md`](document.md)
and [`expressions.md`](expressions.md); the builders add no meaning of their own.

## Contents

- [The namespace](#the-namespace)
- [Expression handles](#expression-handles)
- [Scopes and declarations](#scopes-and-declarations)
- [Commands](#commands)
- [Width class](#width-class)
- [View nodes](#view-nodes)
- [Registration](#registration)
- [The catalog](#the-catalog)
- [Accessibility rules](#accessibility-rules)
- [Goldens](#goldens)
- [Design decisions](#design-decisions)
- [Out of scope](#out-of-scope)

## The namespace

The builders live in `morph::ui::author`. `morph::ui` already holds the view-tree builders of
`view.hpp` under the same names (`text`, `button`, `column`, …) with other argument types, so a
screen's source writes

```cpp
namespace ui = morph::ui::author;
```

and reads as spec 5 §11 writes it. The header includes `document.hpp`, `core/registry.hpp` (for
`ModelTraits` and `ActionTraits`) and `core/model_key.hpp`; it is a server header, and nothing on a
client includes it.

## Expression handles

`Handle<T>` is an expression: a JSON tree, typed by the C++ value it evaluates to. `T` is `Any`
(`AnyHandle`) where a screen cannot know the type — an element value, an event payload, a field read
by name.

| Builder | Writes |
|---|---|
| A C++ `bool`, integer, string, `math::Rational`, `ui::Decimal`, `ui::Quantity`, `time::DateTime`, `nullptr`, `ui::Value` or `std::vector` of scalars | The constant: a scalar as itself, a `time::DateTime` as `{"lit": "…", "as": "timestamp"}` and a list of them as `list<timestamp>`, anything else as `{"lit": v}`. A document integer is 64-bit signed: an integer outside `std::int64_t` (an unsigned one past its maximum) throws `AuthoringError` (`documentInteger`) rather than being written wrapped |
| `a + b`, `a - b`, `a * b`, `a / b`, `-a` | `add`, `sub`, `mul`, `div`, `neg` |
| `a < b`, `a <= b`, `a > b`, `a >= b`, `eq(a, b)`, `ne(a, b)` | `lt`, `le`, `gt`, `ge`, `eq`, `ne` |
| `a && b`, `a \|\| b`, `!a` | `and`, `or`, `not` (both operands are written: a document has no short circuit) |
| `x.orElse(y)` | `coalesce(x, y)` |
| `x.at(&T::member)`, `x.at("name")` | A field read: `{"ref": "x.member"}`, `{"row": "member"}`, and below a computed value `{"get": e, "path": "member"}` |
| `ref<T>("name.path")`, `row(&T::member)`, `row("path")`, `row<T>()` | `{"ref": ...}`, `{"row": ...}` |
| `cond(c, a, b)`, `cond<T>({{c1, a1}, {c2, a2}}, b)`, `obj({{"k", e}})`, `list({...})` | `{"if": [...]}` (the second with several conditions in one list), `{"obj": ...}`, `{"list": ...}` |
| `map(list, "x", fn)`, `filter(list, "x", fn)`, `filter(list, &T::flag)` | The comprehensions; `fn` receives the element's handle |
| `sorted(list, "x", by, order?)` | The `sort` form: `by` receives the element's handle and gives the value to order by; `order` is absent for ascending |
| `runs(list, "x", by)` | The `runs` form: `by` receives the element's handle and gives the value a run shares |
| `sortKey(column, SortOrder)` | One key of a table's `sort`, `{"column", "direction"}`; a `list` of them is a sort |
| `call<R>(name, {...})` and `engaged`, `coalesce`, `concat`, `concatLists`, `slice(list, start, count?)`, `format`, `count`, `sum`, `includes`, `isEmpty`, `round(x, dp, Rounding)`, `decimal(x, dp, Rounding)`, `abs`, `sqrt(x, dp, Rounding)`, `stdev(list, dp, Rounding)`, `rsd(list, dp, Rounding)`, `parseDecimal`, `quantity`, `t(key, fallback, {{"n", e}})` | Library calls, and `{"t": ...}`; a `Rounding` of `HalfUp` writes the mode `"halfUp"`, and the default `HalfEven` writes none, so documents written before the mode are unchanged |
| `env(name)`, `session(name)`, `hostValue(name)`, `prop(name)`, `event()` | `{"env"}`, `{"session"}`, `{"host"}`, `{"ref": "props.name"}`, `{"ref": "event"}` |
| `element("id")` and its `value()`, `draft()`, `checked()`, `selected()`, `selection()`, `open()`, `valid()`, `ready()`, `get(path)` | An element's values (spec 5 §6) |
| A query handle's `value()`, `at(&Result::m)`, `pending()`, `error()`, `errorKind()`, `can()`; a mutation handle's `result()`, `pending()`, `error()`, `errorKind()`, `can()` | `{"ref": q}`, `{"pending": q}`, `{"result": m}`, … |
| `Point::pref(path)` | `{"pref": "point.path"}` |

- **Types.** A constant converts to a handle when it can stand for the handle's type, and a handle
  converts to another when its value can: the same type, `Any` on either side, a `std::optional`
  of a type for the type (an expression propagates `null`), a C++ conversion, or a list of such
  elements. A wrong body type is therefore a compile error, as spec 5 §11 asks.
- **Field reads.** `at` reads on any handle. Below a name it extends the `ref` or `row` path; below
  a `get` it extends the `get`'s path, so `first(xs).at("lot").at("stock")` is one node; below any
  other expression (a call, a mutation's `result()`, a constant) it writes `{"get": e, "path": ...}`.
  A member's JSON name is glaze's, found by its address in a value-initialised object of its class:
  a member a `glz::meta` leaves out has no name and throws `AuthoringError`. A renamed member is a
  compile error.
- **Absent handles.** A default-constructed handle is absent: an option left unset writes no key.
  Using an absent handle as an operand throws `AuthoringError`.
- **`concatLists`** takes a list of `AnyHandle`s, or of `Handle<std::vector<T>>` for one element
  type, which answers a `Handle<std::vector<T>>`.
- **No `==`.** Equality is `eq` and `ne`. A `==` returning an expression rather than a `bool` breaks
  the comparisons C++20 rewrites from it.

## Scopes and declarations

`DeclScope` holds one scope's declarations; `Scope`, the screen's, adds params, the lifecycle keys,
components and customization points. A node that creates a scope — a dialog, a drawer, a `switch`
case, the rows of a `forEach` or `table` — takes a builder function that receives its `DeclScope`
(`RowScope` is the same type) and returns its nodes; what it declares is written under the node's
`"scope"`.

| Builder | Writes |
|---|---|
| `param<T>(name)` | `params.name`: the document type of `T` (`int`, `int?`, `list<string>`, `decimal`, `quantity`, `timestamp`, `record`, …) |
| `model<M>(alias, {.instance = ...})` | `models.alias`: `type` is `ModelTraits<M>::typeId()`; `instance` is `Instance::Private`, `Instance::Shared`, a key handle, `Borrow{"alias"}`, or left out |
| `state<T>(name)`, `state(name, constant)`, `state(name, handle)` | `state.name` with its type and `init`; `state<Any>` leaves the type to the init |
| `let(name, handle)` | `let.name` |
| `query<A>(name, model, body, {.when, .debounce, .refreshEvery, .staleTime})` | `queries.name` with `action` |
| `evaluate<A>(name, model, body, options)` | `queries.name` with `evaluate` (spec 5 §7); its handle's value is typed as `A`, since the reply is the body with its computed fields filled |
| `mutation<A>(name, model, {.body, .concurrency, .serialKey, .optimistic, .onSuccess, .onError, .offlineQueue})` | `mutations.name`; `.optimistic` is an `Optimistic{.query, .at, .key, .with}`, read against the run's body bound as `body` |
| `watch(on, commands, Source::User)`, `check({.name, .assertion, .message, .targets, .blocking})` | `watch`, `checks` |
| `title`, `identity`, `dirty`, `onMount`, `onUnmount`, `onClose`, `onSave`, `onBackendChange`, `key(chord, commands)`, `showErrors`, `prefetch(query)` | The screen's own keys |
| `leadPlacement(expr)`, `titleRole(expr)`, `headSurface(expr)`, `pageSurface(expr)` | Where the head's lead sits (`"below"`, `"inline"` or `"end"`; a literal is checked at load), the text role of the head's title (`"heading"`, or `"headline"`; a literal is checked at load), the surface the shell draws its top bar on while the screen is shown (a surface name, `null` for none), and the surface it draws the page area on (a surface name, `null` for `page`) |
| `subtitle(expr)`, `status(HeadBadgeOptions)`, `action(ActionButtonOptions)`, `menu(MenuItem)`, `menuLabel(expr)`, `tool(HeadSearchOptions)`, `tool(HeadSelectOptions)` | The screen's head: its subtitle, and a status badge, an action, an entry of its own menu or a tool appended in order; the menu trigger's accessible name. `ActionButtonOptions{id, label, icon, iconOnly, emphasis, enabled, visible, onClick}` draws `icon` alone while its `iconOnly` condition holds (it needs an `icon`), `HeadSearchOptions{id, label, value, placeholder, onChange, onSubmit, width, visible, enabled}` and `HeadSelectOptions{id, label, options, selected, onChoose, width, visible, enabled}` write a `headTool` of their kind; a `width` of 0 writes none |
| `component(name, {.qml \| .host + .version, .props, .events, .fallback})` | `components.name`, returning the `ComponentRef` `custom` names; a prop's type is a `PropType` (`String`, `Bool`, `Int`, `Exact`, `Number`, `Json`, `Data`, `File`) |
| `part(name, {{param, type}, ...}, body)` | `parts.name`, returning the `PartRef` `place(part, {{param, value}, ...})` names; `body` declares on the part's own scope and returns its view, which reads a param with `arg<T>(param)` |
| `movingPart(name, body)` | `parts.name` with `"moves": true`, returning the `PartRef` that `placeWhen(part, condition)` names |
| `columnsPoint`, `arrangePoint`, `choicePoint`, `valuePoint<T>`, `point(name, "layout" \| "saved")` | `customize.name`, returning the `Point` `customize`, `resetPrefs` and `pref` name; a `valuePoint` with a null fallback writes no `default` |

- **Actions are types.** A query, evaluation, mutation, `form`, `dataTable`, `collection` or
  `wizard` names its action as a template argument and its model through a `ModelHandle<M>`; the
  model must `execute` the action (`Runs<M, A>`), or the screen does not compile.
- **Bodies** are the action's own members: `{{&ListResults::sampleId, sampleId}, ...}`, a list of
  member pointer and value pairs (`Body<A>`). The member pointer must be the action's, and the
  value's type must be able to stand for the member's.
- **A plain `std::string` member never receives `null`.** It cannot decode one, so a handle bound to
  a `std::string` member is written `coalesce(value, "")`: a text input the user never touched,
  whose `value` is `null`, sends `""`, and the action's own `validate()` decides whether empty is
  allowed. A `std::optional<std::string>` or `forms::Blankable<std::string>` member takes the handle
  as it is, so an untouched input sends `null` (`std::nullopt`, or `Blankable`'s cleared state). An
  input the user typed into and emptied sends `""` to every member type. A constant is written as
  it is.
- **Names are given.** A query or mutation is named by its first argument; the builders invent no
  names.

## Commands

Each builder returns a `Command`; `Commands` is a list, built from one command or a braced list.

| Builder | JSON |
|---|---|
| `set(target, value)`, `reset(target)` | `set`, `reset`; the target is a named read |
| `run(mutation, body, {.each, .as})` | `run` |
| `refetch(query)`, `open(element)`, `close(element)`, `close(self)`, `focus(element)`, `focus(element, rowKey)` | `refetch`, `open`, `close`, `focus` |
| `navigate(screen, {.params, .as, .onResult, .onCancel})`, `navigateRoute(route, options)` | `navigate` |
| `returnWith(value)` | `return` |
| `host(name, args)`, `switchBackend(name)`, `resetPrefs(point)`, `resetAllPrefs()`, `setLocale(locale)`, `notify(message, Role)` | `host`, `switchBackend`, `resetPrefs`, `setLocale`, `notify` |
| `seq({...})`, `all({...})`, `ifThen(condition, then, otherwise)` | `seq`, `all`, `if` |
| `cancelClose()`, `retry()`, `signIn(mutation)`, `signOut()` | `cancelClose`, `retry`, `signIn`, `signOut` |
| `upload(file, mutation, {.as, .transfer})`, `downloadToFile(file, name)`, `downloadToPreview(file, state)` | `upload`, `download` |

`Command{json}` wraps a command no builder spells.

## Width class

`widthClass(scope)` is the width class a screen lays out for: the client's `{"env": "widthClass"}`, and `expanded`
where no client sets it, declared as a `let` named `widthClass` (so a screen calls it once and reads the handle).
`byWidth(width, compact, expanded)` is a `switchOn` over that handle with one case, `compact`, and the expanded layout
as its fallback. A client reports `compact` below 80 units of width; `medium` therefore takes the expanded layout:
the designs draw two layouts, and a screen that wants a third switches on the handle itself. Both live in the
library because every screen of a design-led application reads the width the same way; an application that copied
them would copy the fallback with them.

## View nodes

Every kind of the kind table has a builder whose options struct holds the kind's own keys:
`text`, `button`, `textInput`, `checkbox`, `select`, `menu`, `column`, `row`, `grid`, `spacer`,
`panel`, `scroll`, `switchOn` with `Case`, `tabs`, `dialog`, `drawer`, `busy`, `forEach`, `table`,
`dataTable`, `group`, `dateTimeInput`, `slider`, `filePicker`, `colorInput`, `image`, `tree`, `banner`, `badge`, `progress`, `steps`,
`keyValue`, `emptyState`, `chart`, `splitter`, `collapsible`, `dropZone`, `actionBar`, `customize`, `boundary`, `form`,
`collection`, `wizard` and `custom`. `chart(ChartOptions{summary, series, lines, yMin, yMax, yPlaces, yLabel, xScale, yScale, xTicks, yTicks, bands, xLines, stacked})`
takes its series as `ChartSeries{label, points, y, x, xLabel, tone, note, xTo, low, q1, q3, high, joined, style}`, `style` a `SeriesStyle{Line, Bars, Scatter, Histogram, Box}` written as `bars`, `scatter`, `histogram` or `box` and not at all for `Line` (`Line` by default; only a `Line` series is joined, and the builder writes `joined` only when it is false, which the loader accepts beside every style; `xTo`, `low`, `q1`, `q3` and `high` are per-point keys written when given, which the loader takes on a `histogram` or `box` series alone; `stacked` is written only when `true`; `SeriesStyle` names the document's `style`, which the lowering maps to the view's `ChartStyle`, `Scatter` to `Line`), where each per-point key is a
`PointExpression`, a function from the point's element (`row()`) to an expression, and its lines as
`ReferenceLine{value, label, tone, style}` with a `LineStyle`; `xLines` takes the same `ReferenceLine`s. `xScale` and `yScale` are an `AxisScale{Linear, Log}`, which pairs with the interpreter's `ChartScale` and is written only when `Log`; `xTicks` and `yTicks` take `AxisTick{value, label}`, `bands` takes `ChartBandOptions{from, to, label, tone}`, and each of the three is written only when not empty, so a chart that uses none of them is written without these keys. Children come first, as a `Nodes` list (`{a, b}`, or one node),
options second. `tabs(tabs, TabsOptions{.selected, .onChoose, .moreLabel, .inset, .pageInset, .stripSurface})` takes `Tab{id, label, children}` pages; `inset` (a spacing step, written as a literal), `pageInset` (the same for the pages, which `inset` pads when it is absent; a page pads its own content inside its scroll, so a bleeding child reaches the node's edges) and `stripSurface` (a surface name) let a tabs node be a page's edge-to-edge root, its strip on that surface across the width.
`pinned(content, PinnedOptions{.top, .bottom, .surface, .inset})` writes the bar-that-stays-in-view idiom: a `divided`
column with `pageEdge: true`, sized to stretch both ways, holding the top bar, a vertical `scroll` sized to stretch both
ways around `content`, and the bottom bar. `inset` is a spacing step, default 4 (the shell's page inset): `content`
sits in a `column` padded by it on every side, and a bar is a `column` of its list padded `{"lit": [2, inset]}` on
`surface` (default the built-in `bar`; an empty `surface` writes the column with none), so a bar's surface and rule span
the column while its content lines up with the body's. `.inset = 0` writes the content as it is, a bar padded by 2 on
every side and no `pageEdge`, and the shell insets the page. An empty list leaves its bar out, and a bar whose nodes all
have a `visible` condition is visible while any of them is (a list with an unconditioned node always shows). A page with a top bar, an inset and no `visible` condition on any of the top bar's nodes also writes `headJoined: true`: the bar continues the head's block, so the shell draws no rule between them. A bar that can hide would leave the head with no rule under it while hidden, so such a page writes none, and a screen that wants it writes the key itself (`ContainerOptions::headJoined`). `padding(
vertical, horizontal)` writes a stack's two-step padding, the constant `{"lit": [vertical, horizontal]}`.
`stepper(StepperOptions{.step, .steps, .backLabel, .continueLabel, .finishLabel, .onFinish, .extra, .labelled,
.continueStretches, .testIdPrefix})` writes a wizard over screen state, with no node of its own: a column of a `steps`
indicator built from the steps' labels and `step`, a `switch` on `step` with one case per step, and a footer `actionBar` of
Back, a spacer, `extra` and Continue. `labelled` is a condition (absent: labelled); unlabelled, the steps keep their
labels and the indicator draws only the marks. `continueStretches` drops the spacer and lets Continue take the
footer's spare width. `stepperParts(options)` returns the same three nodes as `StepperParts{indicator, body, footer}`,
for a screen that places them itself, such as in `pinned`'s bars; `stepper` is the column of them. Each
`StepperStep{label, children, canContinue, blocking, onBlocked, continueLabel}` (`continueLabel`: Continue's text
while that step is current, else `continueLabel` of the options, or `finishLabel` on the last) gives what Continue does there:
while `canContinue` holds (absent: always), it sets `step` one on, or runs `onFinish` on the last step; otherwise it
runs `onBlocked` and focuses `blocking`, which may be declared in the step's own case. On a step that cannot
continue and names no `blocking` element, Continue is disabled, since a click would do nothing. Continue's commands are one
`if` chain on `step`, so a step's own `set` never satisfies the next step's test. Back sets `step` one back and is
disabled on the first. The three labels are plain text and default to English (`Back`, `Continue`, `Finish`). A given
`testIdPrefix`, empty included, names the indicator, Back and Continue `<prefix>steps`, `<prefix>back` and
`<prefix>continue`.
`DialogOptions::actions` (a `dialog`'s or `drawer`'s) lists its footer buttons as
`ActionButtonOptions`, run in its scope, and `DialogOptions::description` writes its head's description line.
`DialogOptions::sheet` is a dialog's: the condition for drawing it as a sheet. `dismissLabel` labels the dismiss control of a sheet or of `closeButton`; `headNote` and `footerNote` are the notes on the title's row and in the footer's row, and `closeButton` is the condition for a dismiss control on the title's row.

The keys every node takes are member functions of `Node`, each returning a copy with the key set:
`id(element)`, `visible`, `enabled`, `tooltip`, `sizing`, `span`, `autofocus`, `testId`, `surface` (a name, or an
expression of one),
`a11y(name, role)`, `drag(payload)`, `drop(accepts, commands)` (or `drop(accepts, positions, commands)`, whose `event` is `{key, position}`), `key(chord, commands)`, the bounds `minWidth(n)`,
`maxWidth(n)`, `minHeight(n)`, `maxHeight(n)`, `alignSelf(Align)`, `bleed()` (the node's sides lie at its parent's edges, past the parent's horizontal padding; the parent is a column, a panel or a tab page), and the input decorations `readonly`, `required`, `errors`, `stale`.
`sizing(width, height)` writes both dimensions as a record, a literal one when both are literal. The free helpers
`content()`, `fixed(n)`, `stretch(w = 1)` and `percent(n)` answer literal sizings (`"content"`, `{"lit": {"fixed": n}}`,
`{"lit": {"stretch": w}}`, `{"lit": {"percent": n}}`; a percent sizes a width along a row or as a horizontal splitter's pane, usually with a `maxWidth`), which the loader checks; a record built with `obj` is evaluated at mount. `with(key, handle)` and
`withText(key, text)` set any other key, and `Node{json}` wraps a node no builder spells.

- **`badge`** takes its text, tone and icon, or `BadgeOptions{text, tone, icon, onRemove, removeLabel, style, shape,
  mono}` for one the user can remove, or one drawn outlined, round or in the mono face; `shape` and `mono` are written
  only when not the default.
- **`menu`** takes `MenuItem{id, label, icon, keys, checked, enabled, onClick, items, separator, description,
  visible}` entries, each key written only when given (`id` names an entry of a screen head's own menu, `Scope::menu`;
  a `menu` node's entries give none); `menuSeparator()` is an entry with `separator`, which writes nothing else;
  `menuHeading(label, visible)` is one with `heading`, which writes its `label` and `visible` only.
  `menuButton(MenuButtonOptions{label, icon, emphasis}, items)` writes a `style: button` menu; an icon-only one names
  itself with `.a11y(...)`.
- **`banner`** also takes `BannerOptions{actionStyle (BannerActionStyle: Ghost, Button, Link), actionStretch}`; `actionRun(text)` is the run of its `spans` that is a `Link` action's text, at its place in the sentence.
- **`text` and `banner`** take `spans` beside `text` (declared right after it, so a call names `.spans` before
  `.role`). The free helpers build the runs: `strong(text)`, `mono(text)`, `toned(text, tone)` and
  `styled(text, SpanStyle{.strong, .mono, .tone})` each a record run, and `spans({…})` the list (`list` under a name
  that reads at the call): `text({.spans = spans({"Lot ", mono(lot)}), .role = "muted"})`. `styled` is not `span`,
  which a node's `span` already means. A `text` also takes `tone`, its colour whatever its role:
  `text({.text = "7", .role = "display", .tone = "err"})`. `TextOptions::align` (a `std::optional<TextAlign>`, from
  `text_align.hpp`) writes the `align` name and places each line within the text's width; it shows on a text that
  stretches or fills a table column. A dialog or drawer takes `descriptionSpans` beside
  `description`, and `Scope::subtitleSpans(runs)` gives a screen's head its subtitle as runs beside `subtitle`, `Scope::titleSpans(runs)`
  its title as runs beside `title`, and `Scope::eyebrow(line)` and `eyebrowSpans(runs)` its line above the title.
- **`group`** takes its children and `GroupOptions{label, required, description, errors, gap}`.
- **`button`** takes `ButtonOptions{label, icon, emphasis, onClick, onActivate, style, selected, children, shape,
  size, mono, weight}`: an absent `style` writes no key, and `selected`, a condition, is written as given: an item's current
  entry, a push button pressed in. `shape` (`ControlShape::Round`), `size` (`ButtonSize::Small`) and `mono` are
  written only when not the default; `weight` is a DTCG weight name (`"semi-bold"`), written only when not empty.
- **`textInput`** takes `TextInputOptions{value, label, placeholder, mode, icon, unit, decimals, emphasis, prefix, mono, wrap, align,
  commitOn, onChange, onCommit, onSubmit}`; `prefix` is an expression, and `mono`, `wrap` (`false` writes `wrap: false`)
  and `align` (`Align::Start`, `Center`, `End`; absent writes no key) are written only when given.
- **`select`** takes `SelectOptions{options, selected, label, style, onStale, onChoose, onChange, multiple, search,
  selectedLabel, onSearch}`: `search` is a `SelectSearch`, and its `None` and a false `multiple` write no key.
- **`column`, `row` and `grid`** take their children and `ContainerOptions{gap, padding (a column or row; a step, or `padding(vertical, horizontal)`), pageEdge (a column or row), selected (a column or row: a condition), columns, tracks, minColumnWidth (a grid: a literal number of units, the least width of a column), align, justify, wrap, divided}`; an
  absent `align` or `justify` is left out, and a present one is written by name (`"center"`). A `grid` given an option
  only a row or column has (`padding`, `wrap`, `divided`, `pageEdge`, `headJoined`) throws `AuthoringError`: the loader
  ignores a key a node does not have, so written it would be lost silently. Its `justify` and `selected` are written,
  and the loader refuses them. `columns` and `tracks`
  (`GridTrack{width, align}`, each key written only when given) are the grid's, and
  a grid's `justify` is written so the loader refuses it rather than dropped. `wrap` is a row's: the children
  continue on the next line when they do not fit; written on a column or a grid, the loader refuses it. `divided` draws a rule between the children of a column, or of a row that does not wrap; the loader refuses it on a wrapping row. `forEach`
  takes the same `wrap`, for a horizontal `axis`, and `divided`, for a vertical one, in its `ForEachOptions`.
- **`actionBar`** takes its buttons and `ActionBarOptions{align, justify, wrap}`: an absent `align` or `justify` is left out and `wrap` is written only when true. It takes no `gap`: its buttons are the theme's `actions.gap` apart, and so are the rows of a horizontal `forEach` that is a direct child. `wrap` continues the buttons on the next line when they do not fit; the mount refuses it in an overlay's footer.
- **`table`** takes its rows, its options (`key`, `columns` (each `TableColumn{name, label, width, role, align,
  valign, cell, sortable, sortBy, wrap, shrink, filterable}`; an absent `align` or `valign` is left out and a present
  one is written by name, `sortable` and `shrink` only when `true`, `wrap` and `filterable` only when `false`),
  `showHeader` (written only when `false`), `virtualizeThreshold` and `virtualizeOverscan` (written only when not the
  defaults, 2000 and 10), `selectionMode` (a
  `Selection`, written as `selectionMode`), `selection` (the selected keys, controlled when given), `onSelectionChange`
  (with `event` the new keys), `sort` (a list of `sortKey`s, controlled when given), `onSortChange` (with `event` the
  new sort), `pageSize` and `page`, `group` (a `TableGroup{by, heading}`: a heading row before each run of rows
  sharing `by`, read in a row scope whose row is the run record), `filters` and `highlightKey` (which the loader takes on a `dataTable` only),
  `rowTone` (each row's tone, which the client draws), `rowSpans` (each row's spans, in the row scope: a list of `{column, rows}`), `selectColumn` (written only when `true`), `selectAllLabel`,
  `rowLabel` (each row's name, in the row scope), `onActivate`, `empty` (the nodes shown in
  its place while its rows are an empty list), `valign`), and optionally a row-scope builder that returns the
  columns; `cells({...})` makes columns from cells alone. **`dataTable<A>(model, body, options)`**
  is the table of spec 7 declared from a list action, with `mode` (`TableMode::Server` or
  `Client`).
- **`form<A>(model, {.prefill, .key, .submit, .showErrors, .fields, .onSubmit, .onSuccess, .onError,
  .presentation})`**: the `fields` overlay is keyed by member pointer, `{&A::member, {.hidden, .label, .unit,
  ...}}`. `FormPresentation{title, submitLabel, showStatus, columns, fieldLayout, captionWidth}` writes the presentation keys a form, a
  collection and a wizard share; an absent one is left out.
- **`collection<View>(model, presentation)` and `wizard<Wizard>(model, presentation)`** (`ui/author_forms.hpp`),
  like `collection<A>` and `wizard<A>`, take a `FormPresentation` (default none) and a view
  descriptor or a `flows::Wizard` instead of an action. The node names the view's `v-query` or the
  wizard's first step, and the node's facts carry `views::viewSchemaJson<View>()` or
  `flows::wizardSchemaJson<Wizard>()` under that action. The bundle serves the document with the
  `ui-catalog` reply, so a client builds the node without knowing the types. The header is separate
  so the other builders do not pull in the forms headers. `collection<A>` and `wizard<A>` over an
  action carry no document, and the client's catalog must supply one.
- **`jobsList(screen, {.name, .everyones, .pageSize})`** (`ui/author_jobs.hpp`) is a list of jobs composed of the
  builders above, and declares on `screen` what it needs
  ([`../core/jobs.md`](../core/jobs.md#on-screen-and-accessibility)). The header is separate so that the other builders
  do not pull in the jobs headers.
- **`custom(component, {.props = {{"name", e}}, .on = {{"event", commands}}})`** names a declared
  component; props and events are keyed by name, since a component's props are declared as data.

`page(regions, PageOptions{width, height, margins})`, `pageRegion(children, RegionOptions{anchor, x, y, width, height})` and
`localeScope(children, locale)` write a fixed-size sheet, a region of it and a subtree formatted in another locale
([`document_page.md`](document_page.md)); the options hold only millimetre geometry, and the common properties are the
node modifiers. `checkAccessibility` requires an `a11y.name` on a `page`.

## Registration

`Screen` is an id and a builder function from `Scope&` to the view; `screen<"id">(fn)` and
`screen("id", fn)` make one. `Screen::write()` runs the builder and writes the document; a builder
that throws — `AuthoringError` or anything else — is a refusal at the document's root with the
exception's text.

`ScreenRegistry::add(screen)`:

1. refuses a second screen with the same id (`/id`);
2. emits the JSON once, as compact text — the text that is served;
3. loads that text with `loadDocumentText` and the registry's catalog (below), so the depth bound
   of 64 and every load-time rule of `document.md` apply to exactly what a client receives;
4. runs `checkAccessibility` on the loaded document;
5. keeps the text, the loaded `Document` and the record of its load (`recordingCatalog`: what the load asked
   of the catalog and what it was answered), and adds the screen's catalog facts to the registry's.

The first failure is returned and nothing is kept. `enroll(screen)` does the same and keeps the
refusal in `refusals()`; `MORPH_REGISTER_SCREEN(screen)` enrols into the process's
`screenRegistry()`, where nothing could report a refusal, so a server's test asserts that
`refusals()` is empty and `lost()` is zero. At static initialisation the macro only keeps the
screen's factory (`defer`); the screen is made, and enrolled, at the registry's first read — `find`,
`size`, `refusals`, `lost`, `catalog` or `add` — in the order the factories were kept. Making a
screen that names an action resolves the process's effects registry, which must not happen before
every model, action and effect of every translation unit has registered; the order of static
initialisers across translation units is unspecified, so the registry must never make a screen
during it. An exception at static initialisation cannot be caught, so `defer` and `enroll` never
throw: the macro's argument is an expression that `enroll` evaluates inside its own `try`, through a
lambda, so making the screen is covered too, and anything thrown outside the builder (an allocation
failure) is counted by `lost()`. The registry is filled during static initialisation and read
afterwards; it is not synchronised, so its first read happens before a second thread reads it.
`catalog()` answers `ui::Catalog` from every registered screen's facts, for a local-mode client.

## The catalog

Registration answers `ui::Catalog` from the types the builders saw, not from the core registry,
which holds neither the UI facts nor which model an action belongs to:

| Fact | From |
|---|---|
| A model type id | `ModelTraits<M>::typeId()` of each `model<M>` |
| `keyed` | `model::KeyedModel<M>` |
| `stateless` | `ModelFacts<M>::stateless`, `false` unless the application specialises it |
| An action id and its model type | `ActionTraits<A>::typeId()`, and the model of the handle the action runs through (a query, mutation, form or table) |
| `calculatedFields`, `secretFields` | `ActionFacts<A>`, empty unless the application specialises it |
| `credential` | `ActionFacts<A>`: `true` for an action that can hold a `morph::Secret`, unless the application specialises it |
| `listFields` | The members glaze writes as a JSON array, when glaze writes the result type of the model's `execute(A)` as a record; absent for any other result |
| An action's schema | `model::detail::actionDescription<A>().schema`, the text the model's `schemas` document lists for `A` (`{}` when empty), read through `ui::actionSchemas`; absent when the description cannot be produced (an action whose `formRules` no submission could satisfy) |

The `schema` lookup is always present, as a client's is, and answers absent for an action the facts do not hold. Its
answer for an action is the one a client of the same process is answered for it, byte for byte, so a client can take
the registration's load instead of loading the screen again ([service.md](service.md#the-registry)); a test asks both
for the same action and compares them. Because it is present, registration runs the schema rules a client's load runs
(a table over an action needs one query member marked `x-table`, a form's grid names members of its schema), and a
screen they refuse is refused at registration rather than at its first mount. The schema is read from the action's
type, not from the process registry, so a screen registered at static initialisation, before the models, is answered
the same.

Facts gathered by a screen take precedence over the registry's, and the first fact recorded for an
id is kept. Because the builders check model and action types at compile time, the catalog's
unknown-model, unknown-action and wrong-model rules cannot fire on builder output;
the keyed-instance, optimistic, optimistic `at` and offline rules can, and registration refuses them with
their paths. An `Optimistic`'s `at` names the list member of a record result, and is written only when set; one
without a query is refused at registration.

Two actions whose types give one schema name different facts are refused at registration with both named
(`CatalogFacts`), instead of the later one replacing the earlier. The type of a member is named as the wire carries it:
an enumeration as its string, a `double` as `number`, and a `Blankable<T>` as an optional `T`.

## Accessibility rules

`checkAccessibility(document)` runs the rules of spec 5 §11 on a loaded document, after the
load-time validation:

| Node | Must have |
|---|---|
| `textInput`, `dateTimeInput`, `slider`, `select`, `checkbox`, `filePicker`, `colorInput` | A `label` or an `a11y.name` |
| `button` | A `label` or an `a11y.name`; an `icon` never names it |
| `dialog`, `drawer` | A `title` or an `a11y.name` |
| `group` | A `label` or an `a11y.name` |
| `table` (including one declared from an action), `custom`, `page` | An `a11y.name` |

- A label, title or name written as the constant `""` or `null` does not count; any other
  expression does, since its value is not known until the client evaluates it.
- An item with content is named by its label, not by its content: a screen reader reads the label, so whatever a
  listener needs from the content (an out-of-specification tag) belongs in the label too.
- A `form` is not checked: each field takes its label from the schema or the `fields` overlay.
- The view is walked through every node list and every part's nodes (tab pages, `switch` cases,
  table cells, a boundary's `loading` and `error`), and so is each component's fallback.
- The refusal names the document, the node's JSON Pointer and the rule.
- The client does not run these rules: they guard authoring, and a client must not refuse a
  document an older server registered.

## Goldens

`tests/ui/golden/*.json` hold builder output, pretty-printed, for the reference screen of spec 5
§11 (`results`), every declaration, lifecycle key, component and customization point
(`declarations`), every node kind and common property (`palette`), and every command (`commands`).
`tests/test_ui_author.cpp` compares each screen's output with its file and registers it, so each
golden is also a document that passes the load-time and accessibility rules. With
`MORPH_UPDATE_GOLDENS` set in the environment, the test rewrites the files instead; a changed golden
is reviewed like code.

## Design decisions

- **A namespace of its own.** `morph::ui::author`, because `morph::ui` already names the view-tree
  builders; overloading them on option types would make every call site depend on which header
  was included.
- **Bodies are member and value pairs.** C++23 cannot synthesise the action's struct with its
  members retyped as handles, which `{.sampleId = id}` would need. A member pointer keeps both
  guarantees of spec 5 §11 — a renamed or foreign field and a value of the wrong type are compile
  errors — at the cost of naming the action in each pair.
- **No refresh options.** The refresh keys restate, per document, what an action's effects already say once for
  every client, and a restatement can drift from the action.
- **Facts from the types.** `keyed` is a property of the C++ type, and the model of an action is
  the model it runs through. The facts a type cannot show are traits an application specialises
  beside the action, which keeps them next to the code they describe.
- **The rules on the loaded document.** The accessibility rules read `ui::Document`, not the
  builders' state, so a hand-written document is checked the same way and the rules see exactly
  what a client renders.
- **Text once.** Registration loads the text it serves rather than the JSON tree, so the depth
  bound and the parser's own refusals apply to the served bytes.
- **Spelling.** `if_` and `return_` break the project's naming rule and `switch` is a keyword: the
  expression `if` is `cond`, the command is `ifThen`, `return` is `returnWith`, the node is
  `switchOn`; the `host` value is `hostValue`, beside the `host` command.

## Out of scope

- **The app document** (spec 6 §5): `Scope` writes a screen with a view, and the app document, which has none, is
  written as JSON; `withTours(text, tours)` writes `author::Tour`s (`id`, `screen`, `title`, `summary`, `steps` of
  `author::TourStep`) into it as its `tours` member. Its `principalPlacement`
  (`"sidebar"`, the default, or `"head"`) puts the principal in the top bar.
- **Bundles**: the `restyle` map, the manifest and message catalogues are the UI service's.
- **Spec 6 §11's reference screen** (`lims.sample`): the lims example does not carry it or the
  model additions it needs, so its golden waits for that example work. The `results` golden is
  spec 5 §11's screen.
