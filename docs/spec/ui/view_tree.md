# View tree and mount — design

Design spec for `morph::ui`'s view tree (`include/morph/ui/view.hpp`) and its mount
(`include/morph/ui/mount.hpp`): a screen is described once, as immutable nodes whose properties are
constants or slots — reactive values with a stable id — and `Mounted` turns that description into
retained widgets on any backend and keeps them current. The document interpreter builds the tree from
a UI document, one node per document node; C++ code that uses the reactive core directly (the forms
engine, tests, local tools) builds it with the same builders. Every renderer — the terminal and Qt Quick
ones included — drives widgets through `Mounted`; a slot's id is there for a renderer that generates
code, which names the value it reads after it.

Read this before writing a view, and before changing what the mount does with a node. The widgets
the mount drives are [`backend_contract.md`](backend_contract.md); the frontend around a mount is
[`frontend.md`](frontend.md); the reactive graph underneath is
[`../reactive/signals.md`](../reactive/signals.md).

## Contents

- [Nodes](#nodes)
- [Props](#props)
- [The palette](#the-palette)
- [Keyed collections](#keyed-collections)
- [Mount](#mount)
- [Controlled inputs](#controlled-inputs)
- [Failures and misuse](#failures-and-misuse)
- [Design decisions](#design-decisions)
- [Out of scope](#out-of-scope)

## Nodes

- A node is an aggregate (`ui::Text`, `ui::Column`, …) wrapped by its builder (`ui::text`,
  `ui::column`, …) into `ui::Node`, a `std::shared_ptr<NodeData const>`. `NodeData::kind` is a
  `std::variant` over every node type. Nodes are immutable and shared: a subtree may appear in
  several places, and mounting never changes it.
- Nodes are not templated on a message type. Events are command sinks: `ui::Action`
  (`std::function<void()>`) or typed callbacks — `onChange(std::string)`, `onToggle(bool)`,
  `onSelect(Key)` and the like. The interpreter makes each one run a command list.
- Strings are UTF-8; a backend converts.
- `ui::Key` is `std::variant<std::int64_t, std::string>`. It identifies Switch cases, Select
  options, ForEach and Table rows and drag payloads. It is never a floating-point number: morph ids
  can exceed 2^53. The integer `7` and the string `"7"` are different keys.
- Every node carries `Common`:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `visible` | `Prop<bool>` | `true` | Shown |
| `enabled` | `Prop<bool>` | `true` | Accepts input |
| `layout` | `LayoutHints{width, height, minWidth, maxWidth, minHeight, maxHeight, alignSelf, bleed}` | content × content, unbounded, the container's alignment | Set once. `Sizing::content()`, `fixed(units)`, `stretch(weight)` or `percent(n)` per dimension, in backend units (a character cell on the TUI); a `percent` (n from 1 to 100) is that share of the container's width inside its padding, gaps and a splitter's handles not taken off first, and sizes a width only, along a row that does not wrap or as a horizontal splitter's pane (the mount refuses it anywhere else, and as a height, a grid track or a table column, with `std::logic_error`; the bounds clamp it as they do every sizing, so a pane is usually a percent with a `maxWidth`); each bound an optional number of units the extent is clamped into, whatever the sizing; `alignSelf`, an optional `Align` that places the widget across its stack's or grid row's axis in place of the container's. The mount refuses (`std::logic_error`, naming the node's test id) a negative bound, a minimum above its maximum, a fixed amount outside its bounds, and an `alignSelf` on a node whose parent is not a stack or a grid. `bleed` (a `bool`, default false) lays the node's sides at its direct parent's edges, past the parent's horizontal padding: a column's, a panel's (its inner edges) or a tabs node's pages' (their `pageInset`); a backend gives the parent's padding to the child through its own layout, and the node's natural width ignores the bleed |
| `dragKey` | `Prop<std::optional<Key>>` | `nullopt` | Engaged: the widget can be dragged, and a drop delivers this key |
| `accepts` | `std::function<bool(Key const&)>` | empty | Which keys a drop target takes; empty takes every key. Used only when `onDrop` is set |
| `onDrop` | `std::function<void(Key, DropPosition)>` | empty | Set: the widget is a drop target, called with the dropped key and where on the widget it landed |
| `dropPositions` | `DropPositions{before, after, into}` | `into` alone | The positions a drop may land at; a target that takes `into` alone is always called with `DropPosition::Into` |

A `gap` (Column, Row, Grid, ForEach) or `padding` (Column, Row, Panel) is a **spacing step**, 0 to `kMaxSpacingStep` (5), not a
size: how far apart two things sit is a coarser question than how wide one is, and a step means the same on both
frontends. The mount clamps a value outside the range with `spacingStep` and passes only the step to the backend,
which maps it (the theme's `space.<step>` on Qt Quick, rows and columns on the terminal;
[`backend_contract.md`](backend_contract.md#containers)).

## Props

`Prop<T>` holds a constant or a slot:

| Constructed from | Is | At mount |
|---|---|---|
| nothing | the value-initialised constant | as any constant |
| a non-callable value `U` with `detail::ConstantConvertible<U, T>` | a constant | the setter is called once; no reactive node is made |
| a callable taking no arguments and returning something convertible to `T` — a lambda, a function pointer, a `std::function` | a slot without an id | an equality-gated `Computed<T>` plus an `Effect` that calls one setter; a Tabs index and a Dialog's `open` are an `Effect` alone ([why](#switch-tabs-dialog)) |
| `ui::slot(id, read)`, a `SlotBinding{id, read}` | a slot with that id | as a slot without an id |

- **A slot is a reactive value with a stable id.** `ui::SlotId` is a `std::uint32_t`; whoever builds
  the tree assigns it. The interpreter numbers every bound property of a document, and a renderer that
  generates code names the value it reads after it (`v.s17`). `slotId()` returns the id, or `nullopt`
  for a constant and for a slot made from a bare callable. `Mounted` does not read ids.

- **A callable is never a constant**, even when it converts to `T`: a captureless lambda converts
  to a function pointer and that to `bool`, so without the rule `Prop<bool>{[] { return false; }}`
  would be the constant `true`.
- **A constant may not silently change the kind of value.** `detail::ConstantConvertible` admits an
  implicit conversion except two that compile and then show something else: a pointer, a string
  literal included, to `bool` (`Prop<bool>{"false"}` would be `true`), and a floating-point value
  to an integral type (`Prop<std::int64_t>{2.9}` would be `2`). Other narrowing is kept:
  `Prop<std::size_t> count = 0` is the ordinary way to write a count.
- **An empty binding is refused where it is written**: an empty `std::function` or a null function
  pointer throws `std::invalid_argument` from the constructor, not when a mount first calls it.
- **A braced list cannot initialise a `Prop`**, because the constant constructor deduces its
  argument's type. Name the type: `.options = std::vector<ui::SelectOption>{{…}, {…}}`.
- `isBound()`, `constant()`, `binding()` (the slot's read) and `slotId()` read the prop;
  `evaluate()` returns the constant or reads the slot once.

## The palette

The node kinds are the palette of the UI document design (§9): its base kinds (text, button, text
input, checkbox, select, menu, column, row, grid, spacer, panel, scroll, switch, tabs, dialog, busy,
forEach, table, date-time input, slider, file picker and color input) and its further kinds (banner, badge,
progress, steps, key-value, empty state, drawer, action bar, splitter, collapsible, drop zone, tree, image, chart, page, page region), with `custom`,
which this mount shows as its fallback. Every other node carries the common properties, inputs and text
carry the field state, and menu items nest. `boundary`, `customize` and `localeScope` are not view-tree kinds: a
boundary decides what to show from the state of the queries its children read, a customization
point's editor from the application's customization store, and a locale scope formats its children in another
locale ([`document_page.md`](document_page.md#the-locale-scope)), so the interpreter that owns those
lowers them to the kinds below.

| Node | Builder | Props and callbacks |
|---|---|---|
| `Text` | `text` | `text`, `spans` (`std::vector<TextSpan>`, each `{text, strong, mono, tone, action}`, `action` marking the run a banner draws as its link, which only a banner reads: while bound or not empty, shown in place of `text`, which is then not applied), `align` (a `std::optional<TextAlign>` of `TextAlign{Start, Center, End}`, set once; the mount calls `TextWidget::setAlign` only for a text whose document gives one, `Start` included, so that a text in a table keeps an alignment of its own over its column's; it places each line within the text's width), `role` (`TextRole{Normal, Muted, Heading, Error, Success, Section, Mono, Display, Small, Overline, Caption, Label, Headline}`; `Headline` is a record's identity (`font.size.headline`, strong, the text colour; between `Heading` and `Display`; the terminal draws it as `Heading`); `Label` is a field's or a group's caption (`font.size.caption`, regular, the text colour; the terminal draws it as `Normal`); `Caption` is a note under a control or a figure (`font.size.caption`, muted; the terminal draws it as `Muted`); `Overline` is a short label over a group: `Section`'s look unless the theme's `font.overline.case` is `uppercase`, which draws it at the small size, strong, muted, in capitals, letter-spaced by 0.05 times the small size; the terminal draws it as `Section`, whatever the theme; `Section` heads a group within a list: body size, bold and muted, a step below `Heading`; `Mono` is an identifier, in the theme's fixed-pitch family; `Display` is a figure that stands out, at the theme's display size and strong weight; `Small` is a footnote at the theme's small size. A terminal draws `Display` bold and `Small` as `Normal`: a cell has one size) |
| `Button` | `button` | `child` (an item's content, mounted into `content()` and drawn in place of the label, which then names it; the mount refuses a child on a push button), `label`, `onClick`, `emphasis` and `icon` (set once; the mount tells the widget only a non-`Normal` emphasis and a non-empty icon), `style` (a `ButtonStyle`, `Push` or `Item`, set once; the mount tells the widget only `Item`) and `selected` (a `Prop<bool>`, default `false`: whether an item is the current entry or a push button is pressed in, told to the widget for either style, only when bound or `true`), `shape` (a `ControlShape`, `Default` or `Round`, set once; the mount tells the widget only `Round`), `size` (a `ButtonSize`, `Normal` or `Small`, set once; only `Small` is told), `mono` (a `bool`, set once; only `true` is told) and `weight` (an `int`, 0 the theme's, set once; only a nonzero one is told) |
| `TextInput` | `textInput` | `value`, `onChange` (the whole text after each user edit), `onSubmit`, `onCommit` (Enter, before `onSubmit`, or focus leaving after an edit), `placeholder`, `mode` (`TextInputMode{SingleLine, Multiline, Password}`, set once), `unit` (the unit the input shows; empty: none), `decimals` (a number's entry places, a `Prop<int>`: it follows its binding, as `unit` does, and the mount tells the widget again on each change; −1: not a number), `icon` (an icon of the theme's icon set, drawn at the leading edge; empty: none; set once — the mount refuses a multiline input with one, as it does `unit`/`decimals`), `label` and `showLabel` (below); `emphasis` (`InputEmphasis{Normal, Prominent}`, set once; the mount tells the widget only `Prominent` and refuses it on a multiline input), `prefix` (the text the input shows muted at its leading edge; empty: none; the mount refuses a multiline input with one), `mono` (set once; only `true` is told) and `align` (`Align{Start, Center, End}`, set once; only `Center` and `End` are told, and the mount refuses them on a multiline input) |
| `Checkbox` | `checkbox` | `label`, `checked`, `onToggle` |
| `Select` | `select` | `options` (`std::vector<SelectOption{key, label, group, detail}>`), `selected` (`std::optional<Key>`; a key outside the options marks none), `onSelect`, `onOpen` (the user opened the dropdown, also with no options; a hint a backend may not report), `style` (`SelectStyle{Dropdown, Radio, Segmented}`, set once), `multiple` (set once; `chosen`, a list of keys, and `onChosen` then take the place of `selected` and `onSelect`), `search` (`SelectSearch{None, Client, Server}`, set once), `onSearch`, `chosenLabels` (`std::vector<std::string>`; mounting a `search` or `multiple` of another style than a dropdown throws), `label` and `showLabel` (below) |
| `Menu` | `menu` | `items` (`MenuItem{label, onSelect, icon, keys, checked, enabled, items, separator, description, visible}`: each label beside its handler, so there are no parallel lists. `icon` and `keys` are set once, and `keys` only shows a chord; `checked` engaged makes the entry checkable, and its mark follows the binding alone; an entry with `items` opens a submenu and is not itself chosen; a `separator` is a line between entries; a hidden entry is not sent. The tree is set once; each entry's `label`, `description`, `checked`, `enabled` and `visible` may be bound), `style` (`MenuStyle::Bar`, or `Button`: one button that opens the entries), and a button-style menu's trigger: `label` (may be bound), `icon` and `emphasis` (set once) |
| `Column`, `Row` | `column`, `row` | `children` (a null child is skipped), `gap`, `padding` (a `Padding`, set once: a spacing step on every side, or the vertical and the horizontal step apart; it converts implicitly from an `int` and compares with `==`, so `.padding = 3` writes every side; `selected` (`std::optional<Prop<bool>>`, disengaged when none was given: when engaged the mount calls `StackWidget::setSelected` at mount, possibly with false, and on every change; the mount refuses (`std::logic_error`) a Row whose `selected` is engaged inside a table, where the selection is the table's); the mount calls `StackWidget::setPadding` before any child, only for a stack with padding), `align` (an `Align`: `Stretch`, the default, `Start`, `Center`, `End`) and `justify` (a `Justify`: `Start`, the default, `Center`, `End`, `Between`), all set once; a Column's or a Row's `divided` (a `bool`, set once; the mount calls `StackWidget::setDivided(true)` before any child, only for a divided stack; a wrapping row is never divided); a Row's `wrap` (a `bool`, set once; the mount calls `StackWidget::setWrap(true)` right after `createStack`, before any child, only for a wrapping row); a Column's `holder` (a `bool`, set once; the interpreter sets it on the column it inserts around a list of nodes, and the mount then calls `StackWidget::setPassesBleed(true)` before any child, only for a holder; a column the document wrote is never one); a Row's `tone` (`std::optional<Prop<std::optional<Tone>>>`), which only `table`'s row view sets: disengaged when no tone was given, an engaged `Prop` whose value is `nullopt` for no tone at the moment. The mount refuses (`std::logic_error`) a Row whose `tone` is engaged outside a table |
| `Grid` | `grid` | `columns`, `tracks` (`GridTrack{width, align}`: a `Sizing` and where a text's text or a label-width cell sits across the column; given, the column count is their number and `columns` is ignored), `cells` (`GridCell{node, span}`; a null node leaves no cell), `gap`, `align` (each cell's content in its row), `minColumnWidth` (units; while above 0 the mount calls `setMinColumnWidth` once, before any child, and only for a grid without tracks) — all set once |
| `Spacer` | `spacer` | none |
| `Panel` | `panel` | `title`, `header` (shown beside the title, usable while collapsed), `padding` (set once), `child`, `collapsible` (set once), `collapsed`, `onToggle` — a collapsible panel is an accordion section |
| `Scroll` | `scroll` | `child`, `axis` (`Axis{Vertical, Horizontal}`, set once) |
| `Switch` | `switchOf`, `switchOn<E>` | `selector` (`Prop<Key>`), `cases` (`SwitchCase{key, node}`; the first case with the key wins), `fallback` |
| `Tabs` | `tabs` | `inset` (an `int` spacing step, set once; the mount calls `TabsWidget::setInset` only for a nonzero step), `pageInset` (a `std::optional<int>` spacing step, set once; engaged, the mount calls `TabsWidget::setPageInset`, even with 0, and the pages are padded by it in place of `inset`) and `stripSurface` (a surface name, set once; `TabsWidget::setStripSurface` only for a nonempty one), `tabs` (`Tab{label, node}`; the list is set once, each `label` is a `Prop<std::string>` the bar follows: the mount sends every caption again when one changes), `selected` (`Prop<std::size_t>`), `onSelect`, `moreLabel` (`Prop<std::string>`, default `More`; the mount tells the widget only when it is bound or not the default) |
| `Dialog` | `dialog` | `open`, `title`, `description` (applied only when bound or not empty), `descriptionSpans` (the description as runs; while bound or not empty, `setDescriptionSpans` is called in place of `setDescription`), `child`, `onDismiss`, `sheet` (default `false`), `dismissLabel` (default `Close`; labels a sheet's control and the one `closeButton` draws), `headNote` and `footerNote` (muted text on the title's row, against its trailing edge, and leading in the footer's row; empty shows none), `closeButton` (default `false`: a dismiss control on the title's row, dismissing as Escape does; a sheet's head holds one already, so it adds nothing there): the mount calls `setSheet`, `setDismissLabel`, `setHeadNote`, `setFooterNote` and `setCloseButton` only when they are bound or not the default. A `Drawer` takes `headNote`, `footerNote`, `closeButton` and `dismissLabel` as a dialog does |
| `Busy` | `busy` | `active`, `label` |
| `ForEach` | `forEach<RowT>` | rows, key function, row view, `axis`, `gap`, `common` (the row container's, as on every kind), `wrap` (a `bool`; honoured on a horizontal `axis` only, as a Row's), `divided` (a `bool`; honoured on a vertical `axis` only, as a Column's) ([below](#keyed-collections)) |
| `Table` | `table<RowT>` | `columns` (`TableColumn{id, label, width, role, align, valign, sortable, unit, filterable, wrap, shrink}`, set once; a `Stretch` `width` starts from the column's content and its weight shares only the width the content leaves (the contract's four steps), and `shrink` also makes the column give up width before the other stretch columns; `sortable` makes a click on the header ask to sort by the column; `role` styles a column's default cell and has no effect on the style of one with its own `.cell`, and a `Mono` role makes a fixed width count monospace characters; `wrap`, default `true`, with `false` keeps the column's text cells to one line, cut at the column's width with an ellipsis; `align`, default `Start`, places a text's or a text input's text, a label-width cell and the header label across the column, and `valign`, default `Center`, places every cell down its row, `Stretch` filling it), rows, key function, cells — or a row view answering `TableRowView{cells, tone, label, heading, spans}`, whose tone, label and `spans` bind in the row's own scope and whose `heading` makes the row a heading of exactly one cell (`ui::table` refuses any other count, as it refuses a data row of the wrong count); a row's `spans` let its cells cover the rows below it ([Row spans](#row-spans)), and a sorted or virtualized table draws no spans, and a bad span is refused alone — and `TableOptions{selectionMode, selection, onSelectionChange (the keys and a `SelectionChange`: `Replace`, the whole selection, or `Extend`, which keeps the keys the backend does not hold), onActivate, selectColumn (set once: a leading column of check boxes drawing the selection), selectAllLabel (the header box's name, default `Select all`), sort (a `Prop<std::vector<TableSort{column, direction}>>`: the sort chain the headers mark, most significant key first, each header with its direction and, with two or more keys, its place; the table never reorders its rows, which arrive sorted), onSort (a sortable column's index when the user asks to sort by it, and a `HeaderClick`: `Shift` while Shift is held), menu and onMenu (a header's menu entries by its column, the table's by none, and the choice as that column and the entry's path), onColumnMove (a column and its new visible place), onColumnResize (a column and its width in units, or none to restore the declared one), onFilter, filtered (the columns whose filter buttons are filled and whose headers are named `{label}, filtered`), columnGroups (`TableColumnGroup{label, first, count, filtered}`, a header row over the groups' visible places), onGroupFilter, onCopy (`Ctrl+C`), onSelectAll (called in place of `onSelectionChange` for `Ctrl+A`), cellMenu and cellMenuKeys (a cell's menu entries, and the chords they may declare), headerEntries and headerEnabled (the caller's entries of a header's menu, and whether `menu`'s are enabled), selectionView (engaged: the selection is the whole view less these keys), showHeader, virtualize, common, source, status, onRetry}`; the mount tells the widget `sort` and `onSort` only when a column is sortable ([below](#keyed-collections)). Every member of `TableOptions` is a member of `Table` too, and `table` copies each across. A `column` is always an index into `columns`, which hold every column, hidden ones included; only a move's position and a group's `first` count visible places. `table(columns, TableSource, options)` takes its rows by view index instead: `TableSource{rows (a `TableRows`), cellView(column, rowSignal) (a cell's view, built once per cell from a signal of its own that the mount sets to the row's record), rowView(rowSignal) (the row's `TableRowLook{tone, marks, label, modified, spans, heading, summary, keep}`), alwaysFetched, levels, details, alwaysWindowed, rowScopedCells}`; the mount realizes the rows the backend reports in view and `overscan` rows either side, except a source whose `alwaysWindowed` is `false` (a document's rows), which realizes every row while `windowingOf` windows no row of it (fewer rows than `Virtualization::threshold`, and no more than `cellThreshold` cells) and alone draws `TableRowLook::spans` then (`SpanTable::windowed`; the backend is still told the realized window after each pass, as every source table's is, `(0, count, count)` here, since a backend takes the view's count from it), tells `rows` which rows and columns (`alwaysFetched`, then the columns' `TableColumn::id`) are in view, applies each `ViewChange` to the realized rows by key, so a moved row keeps its widget, and sets a row's signals again only for the rows the change names, a set of an equal record changing nothing (`Mounted::stats()` counts `cellBinds`, `rowBinds`, `cellsCreated`); a cell of a column whose level (`levels`) the row lacks is `CellLoad::Unloaded`, or `Failed`, told through `setCellLoad`; a cell of a column with a detail (`details`, a column id per column) whose own tooltip is empty and whose value is valid is told with `CellAccent::detail` set, and when the backend asks for it (`setOnCellDetail`) the mount fetches that one row's detail column (`TableRows::fetchRows`), once per record the row holds, and tells the accent again with the detail as its tooltip, or "The detail could not be loaded"; a detail is forgotten when its row's record changes or the row leaves the realized rows. `status` (`TableStatus{counts, state, retry, message, entries, standing, standingEntries, shown}`) is the status line, `onRetry` its Retry and `onStatusEntry(id)` the choice of one of its entries (`StatusEntry{id, label}`). A source table also takes `arrangement` (`TableArrangement{visible, pinned, widths}`: the visible columns in layout order, the pinned count, the user's widths), `highlight` (`TableHighlight{key, row}`: scrolled to, marked, followed by key; never selection or focus), `focus` and `onFocusCell` (`CellRef{key, column}`: focus is a row key and a column id, held by the mount, whose row and column stay realized), `onSelectRange(anchorRow, focusRow, change)` (a range the backend reports as view rows), and `keyMoves` (`KeyMoves{generation, moves}`: rows an action gave new keys, each `(from, to)`; for each generation it has not applied, the mount moves what it holds by key: a highlight on `from` follows `to`, and focus on `from` goes to `to`, as does focus on the row that took `from`'s place when `from` left the view before the moves came (only the first generation after it left acts on that); focus is told to the backend at once when a realized row holds `to`, and else the rows are asked where `to` is (`locateRow`), as after a reset: an answer that the view lacks it hands focus to the row now at the old row's index, and an index the answer gives is told only while no realized row there holds another key, since the answer is of the view after the change and the rows may still be before it, and is followed by `to`'s key until a realized row holds it; nothing is sent to the backend for the move itself, since the selection's mark follows the lowering's `selection`). Its columns are windowed once the backend reports its horizontal viewport and `windowingOf` says so (`Virtualization::columnThreshold`, `cellThreshold`): the pinned columns, those under the viewport and `columnOverscan` each side, their widths in `ColumnExtents` (only growing; a user's width stays). A cell (its scope, its row signal and its widget) is pooled per row when its column leaves the window or its row goes to another key, except a cell of a column `rowScopedCells` marks: its view shares state its row declares, so when its row goes to another key it is destroyed and built for that key, a build (`cellsCreated`) where a rebind would do; a source marks only the columns whose cells read such state. A pooled cell waits in its row: the default cell (`defaultCellView(columnSignal, rowSignal)`, for every column whose `ownCell` is false) in a pool per `TextRole`, a column's own cell in a pool per column; one entering takes a pooled cell and is rebound by its signals (`cellsRebound`), and only an empty pool builds one (`cellsCreated`); a row with nothing left to realize drops its pooled cells, so the cells alive are those in the window. A reset of the rows (a new sort or filter) finds the focused and highlighted rows again by key among the rows realized; a highlight not found is cleared until the lowering locates it again, and focus not found stays on its key without being reported, and the mount asks the rows where the key is (`TableRows::locateRow`, a keyed fetch naming no columns for a server's rows): a key in the view takes focus at the index the answer gives, its row kept realized wherever it is and, when the rows do not hold it, scrolled to so the window fetches it, and only an answer that the view lacks the key moves focus to the row now at its index, or the last, as for a removed row; either is told to the backend once the view's count is known, which a server's rows learn from the first page after the reset; a realized row found with the key first ends the search, and an answer the rows could not give leaves focus looking among the realized rows. A pass that realizes nothing, because every build it tried threw, posts no further pass. The mount's extents, the window it gives the backend and the scroll and widths the backend reports are in the backend's measure (`TableWidget::tableMeasure`); a column's `Sizing::fixed` amount and a width in `TableArrangement::widths` are in `Sizing` units, which the mount scales into that measure. Pools last only while a row has cells left to realize: a column hidden then shown, or scrolled away and back, builds its cells again. One pass binds or builds at most `realizePerFrame` cells, nearest the centre first, the rest blank (`placeholders`) until later turns. `cellReads` names what each column's cell reads, fetched while the column is in the window |
| `DateTimeInput` | `dateTimeInput` | `value` (`std::optional<time::Timestamp>`; `nullopt` or an empty `Timestamp` shows an empty field), `onChange` (`nullopt` for a cleared field; the change is the commit, since both backends report one only when an edit is finished), `onCommit` (the same value, after `onChange`), `onUnreadable` (`true` when an edit ended in text that names no instant, which `onChange` does not report; `false` when a later one ended with the value held before), `mode` (`DateMode{Date, DateTime}`), `offsetMinutes` (the display zone's offset from UTC), `pattern` (a `Prop<std::string>`: the pattern it shows and reads its value in; empty is ISO) — `mode` and `offsetMinutes` set once; `label` and `showLabel` (below) |
| `Slider` | `slider` | `value` (`std::int64_t`), `minimum`, `maximum`, `step` (the three set once), `valueText` (what the value means, for a track whose integers are not what the user chooses; bound to what `value` is bound to; empty, the number is the value), `onChange` (each step while a drag lasts), `onCommit` (a finished move: a release after a drag, a key step, or a wheel step) |
| `FilePicker` | `filePicker` | `path`, `mode` (`FilePickerMode{Open, Save}`, set once), `onPicked` |
| `ColorInput` | `colorInput` | `value` (`std::string`: `#rrggbb`, or empty for none), `swatches` (`std::vector<ColorSwatch{color, label}>`, in order; `color` is `#rrggbb` in lower case, `label` names the swatch for assistive technology, empty names it by its colour), `onChange` (the colour the user typed or chose, `#rrggbb` in lower case; text that is not a colour reports nothing), `onCommit` (the same colour, after `onChange`: Enter or focus leaving the hex field after an edit, or a swatch's press), `onUnreadable` (as the date input's, for text that names no colour), `label` and `showLabel` (below). `parseHexColor` is the one reader of what the hex field accepts (`#rrggbb` or `rrggbb`, either case); the mount calls `setSwatches` only when they are bound or not empty |
| `Tree` | `tree` | `model` (a `ForEach` model of the visible rows' content, one widget per row, keyed by the row's key), `rows` (`std::vector<TreeRow{key, depth, hasChildren, expanded}>`, the same rows in the same order as `model`'s), `selected` (`std::optional<Key>`), `label` (accessible name), `onToggle(key, open)`, `onSelect(key)`, `onMove(key, target, position)` (set: rows can be dragged and moved from the keyboard; the mount makes each row's widget the drag source and drop target of the move, taking all three positions, and refuses a drop on the row itself or in its own subtree before `onMove`) |
| `Image` | `image` | `source` (`ImageSource{state, bytes, mediaType, reason}`: `Loading`, `Ready` or `Failed`; `bytes` is a `shared_ptr<std::string const>`, made by `imageBytes`, so the picture is shared and not copied where the source crosses a slot, a signal or a widget), `alt` (empty marks the picture decorative; it is also what shows while the picture loads and after it fails), `fit` (`ImageFit{Contain, Cover, Width, None}`, set once; the mount tells the widget only a fit other than `Contain`), `scale` (multiplies the size `Width` and `None` give; told only when bound or not 1), `regions` (`ImageRegion{id, x, y, width, height, label}` in the picture's pixels, in list order), `selectedRegion` (a region's id, empty for none), `onRegion` (the id of the region pressed or activated), `onClick` (a press that hits no region). It is not an input: it has no `FieldState`. `imageRegionAt` is the one hit test; a picture over `kMaxImagePixels` is not decoded |
| `Banner` | `banner` | `tone` (`Tone{Neutral, Info, Ok, Warn, Err}`), `text`, `spans` (as a `Text`'s), `action` (`ActionButton{label, onClick}`; an empty label shows no button), `dismissible` (set once), `actionStyle` (`BannerActionStyle{Ghost, Button, Link}`, set once) and `actionStretch` (a `bool`, set once; the mount calls `BannerWidget::setActionStyle` only when the style is not `Ghost` or the action stretches), `onDismiss` — a dismissal leaves the banner shown: the application hides it |
| `Badge` | `badge` | `tone`, `text`, `icon` (set once), `style` (`BadgeStyle{Filled, Outline, Quiet}`, set once; the mount tells the widget only `Outline` or `Quiet`), `onRemove` (set once; given, the badge is removable and takes the focus), `removeLabel` (the remove control's accessible name; empty: `Remove ` and the text), `shape` (a `ControlShape`, set once; only `Round` is told) and `mono` (a `bool`, set once; only `true` is told) |
| `Progress` | `progress` | `value` (`std::optional<double>`, 0 to 1; `nullopt` is indeterminate), `label` |
| `Steps` | `steps` | `items` (`Step{label, state, detail}`, `StepState{Pending, Active, Done, Failed}`; `detail` is a step's muted second line, who and when, and is bound like `label`: it is a field of the step, so it follows the `items` binding and a change of either re-sends the list. Qt Quick draws it under the label, in the muted text colour at the small size, on one line; the circle and the connectors stay centred on the label's line, and the indicator is as tall as its tallest step. The terminal draws it after the label, one space then the detail in brackets, in the muted style (`Received [A. Weber, 09:14]`). An empty `detail` shows nothing: no second line, no brackets. A step's width comes from its label alone: on Qt Quick the detail is cut at that width with an ellipsis at its end and never widens the step; on the terminal a row too narrow for the label and the whole bracketed detail drops the detail, before the label is cut. Unlabelled, a steps indicator draws no detail either. A step's accessible name, labelled or not, is its label, then its detail when there is one, then its state when it has one (`current`, `done` or `failed`), joined by `, ` (`Received, A. Weber, 09:14, done`)), `current` (`std::optional<std::size_t>`), `labelled` (`bool`, default true) |
| `KeyValue` | `keyValue` | `items` (`KeyValueItem{label, value, spans, tone}`: `spans` not empty is shown in place of `value`; `tone` `Neutral` is none), `captions` (`CaptionPlacement{Beside, Above}`, set once), `captionWidth` (`optional<int>`, units 1 to 64, set once; the mount throws `std::invalid_argument` for a value below 1 or one given with `Above`) |
| `EmptyState` | `emptyState` | `title`, `text`, `icon` (set once), `action` |
| `Drawer` | `drawer` | A `Dialog`'s fields and rules, plus `side` (`Side{Start, End}`, set once) |
| `ActionBar` | `actionBar` | `children` (a null child is skipped), `align` and `justify` (as a Row's), `wrap` (a `bool`, set once; as a Row's: actions that do not fit on one line continue on the next, and a part with no width takes no gap; a wrapping bar registers no `ShareParent`). It holds the actions of what holds it and mounts as a horizontal stack, spacing step 2, marked with `StackWidget::setActionRow` once before its first child: in the footer of the Dialog or Drawer whose content holds it, at any depth, including content a Switch, Tabs, row or stack hidden until then mounts later; anywhere else in place, in its parent. The footer is asked for only when an `ActionBar` mounts. A horizontal `ForEach` that is a direct child of the bar is part of its row: the mount marks its stack with `setActionRow` and gives it spacing step 2, whatever `ForEach::gap` says (a C++ `ForEach`'s `gap` is not read there; a document that sets one is refused). Only a direct child counts: a `ForEach` inside a Row inside the bar keeps its gap. A wrapping bar whose content is in a Dialog's or Drawer's content is refused at mount ("an overlay's footer is one row of actions; `wrap` is for an action bar in place"): the footer sizes its row to its one-line width, so it would never wrap |
| `Splitter` | `splitter` | `children` (a null child is skipped), `orientation` (`Axis`, set once), `sizes` (`std::vector<int>`; empty, or of a length other than the pane count, places each pane of a horizontal splitter by its own width sizing: fixed in units, percent as a share of the splitter's width, stretch by weight, content as a stretch of weight 1, so equal panes share equally; a vertical splitter shares its height equally; every pane's `minWidth`/`maxWidth` (`minHeight`/`maxHeight` for a vertical splitter) bound it, a user's drag included; matching `sizes` place the panes and the bounds still apply), `onResize` (every pane's size after the user dragged a handle) |
| `Collapsible` | `collapsible` | `title`, `open`, `onToggle` (the state the user asked for), `header` (shown beside the title, usable while closed), `child` (mounted once, hidden while closed) |
| `DropZone` | `dropZone` | `accept` (extensions such as `".csv"`, without regard to case; empty takes every file), `multiple` (both set once), `onDrop` (the paths of a drop it took; a drop with a refused file, or several files when not `multiple`, is refused whole), `child` |
| `Chart` | `chart` | `data` (`ChartData`, below): points, joined or as bars side by side or stacked, histograms and box plots, against linear or logarithmic axes, with horizontal and vertical reference lines and bands. It takes no focus and calls no handler |
| `Page` | `page` | `geometry` (`PageGeometry{width, height, margins}`, millimetres, set once), `children` (`PageRegion` nodes only; the mount refuses any other). A sheet of fixed physical size, drawn on the `paper` surface and displayed scaled down to the width its container offers, never up; its `layout` hints are refused, its `alignSelf` places it. [`document_page.md`](document_page.md) |
| `PageRegion` | `pageRegion` | `geometry` (`RegionGeometry{anchor, x, y, width, height}`, millimetres, set once; `anchor` a `PageAnchor` of `Top`, `Bottom` or `Offset`), `children` (laid out as a vertical stack whose width is definite and whose height is when given). A rectangle of a page, anchored to its margin box or placed at an offset from the sheet's edges; regions draw in node order. Only inside a `Page`; its `layout` hints are refused. [`document_page.md`](document_page.md) |
| `Custom` | `custom` | `name`, `fallback` (never null: `custom` throws `std::invalid_argument`), `props` (`CustomProp`: a name and a `Prop` of text, `bool`, `double` or `ImageSource`), `minVersion`, `layout` (the room a loaded component fills, each axis that is not content), `onEvent(event, payload)`. `Mounted` asks `IViewBackend::createCustom` for the component and mounts the fallback only when it returns null; `Custom` has no `Common` of its own |
| `Moving` | `moving` | `content` (a shared `MovingContent`; `moving` throws `std::invalid_argument` without one), `order`, `when`. A column that holds the content while it is the first of the content's mounted places, by `order`, whose `when` holds, and is hidden otherwise. The content is mounted when a place first shows it and unmounted with its last place; between places it goes by `ContainerWidget::takeChild`, with its bindings untouched. One binding reads every place's `when`, so a flush moves it at most once. A place that goes while it holds the content hands it to the one that holds now, else to another that is mounted, where it stays hidden. A back end that throws from `takeChild` is reported as any exception a binding throws (`kEffectThrew`); the content stays shown where it was, and the next change of a `when` tries again. `common.visible` is not read |

Every node but `Custom` also carries `Common`:

| Field | Meaning |
|---|---|
| `visible`, `enabled` | Whether the widget is shown and accepts input; both apply to everything inside it |
| `layout` | The size request (`LayoutHints{width, height}` of `Sizing` content, fixed, stretch or percent, the optional bounds `minWidth`, `maxWidth`, `minHeight`, `maxHeight`, `alignSelf` and `bleed`), set once |
| `dragKey`, `accepts`, `onDrop`, `dropPositions` | Drag and drop ([backend contract](backend_contract.md#drag-and-drop)) |
| `a11y` | `Accessibility{name, role}`: what assistive technology announces; `role` is set once |
| `testId` | The stable identifier an automated test finds the widget by, set once |
| `tooltip` | Text shown while the pointer rests on the widget |
| `surface` | The named token set of the theme that styles the node and everything inside it, a `Prop<std::string>`; the mount sets it again on each change |
| `keys` | `KeyBinding{chord, onPress}`s: chords handled while focus is inside the node; the innermost node declaring a chord takes it, and for a chord listed twice the first entry is called. A focused widget's own chords come before its own keys, and its own keys before its ancestors' chords ([`backend_contract.md`](backend_contract.md), Chords) |
| `autofocus` | The widget takes keyboard focus when the content it is part of mounts ([below](#focus)) |
| `focusId` | The name `Mounted::focus` finds the widget by after mount ([below](#focus)); bound, it is the name it has now: an element of a pooled table cell takes the key of the row the cell shows. The interpreter makes it a key unique per declaration, row and component use (its node's pointer, the component use's key and the row keys) |

Text and the seven inputs (TextInput, Checkbox, Select, DateTimeInput, Slider, FilePicker, ColorInput) also carry
`field`, a `FieldState`:

| Field | Meaning |
|---|---|
| `readonly` | The user may not change the value: the widget shows it, takes focus and lets its text be selected, and reports no edit, submit or commit. Changes nothing on text |
| `required` | A mark that the field must be given, after its caption when the field draws one, else beside its control; a text's follows its last line. Whether a value is missing is the application's to decide, and to show through `errors` |
| `errors` | The messages shown with the field, in order. Which errors show, and when (spec 5's `shownErrors`), is decided before they reach this property |
| `stale` | The value shown is the last known one while a newer one is computed |
| `description` | A line that describes the field, drawn under its control after its messages, and announced as its accessible description after them. Not on a text: the mount refuses a `Text` that has one. A text's `tone` is its colour |
| `labelHint` | A hint drawn after the field's caption and its required mark, such as the range a value must lie in; applied only when bound or not empty, and drawn only while the input shows a caption. Not on a text: the mount refuses a `Text` that has one |
| `tone` | An evaluation of the value that does not make it invalid (`Tone`; `Neutral` is none): the control is outlined in the tone and the description drawn in its colour. A field with errors is drawn as `Err` whatever its tone. Not on a text |

**Field chrome.** A TextInput, Select, DateTimeInput and ColorInput carry the field's `label` and `showLabel` (set once;
default `false`). With `showLabel` the input draws the label as a visible caption above its control; without
it the caption is drawn elsewhere or not at all. Inside a form the field's cell (the column `formView` draws per
field, or a row with the caption beside the control under `FieldLayout::Inline`) owns the caption, and the input owns the required mark and the unit: `formView` sets `label` to the field's
label and leaves `showLabel` false, so a kit never draws the caption twice.

The `Prop` fields — the ones a binding may drive — are `Common`'s `visible`, `enabled`, `dragKey`, `focusId`,
`a11y.name`, `tooltip` and `surface`, every `FieldState` field, and: Text `text`, `spans` and `role`; Button `label` and `selected`; TextInput `value`, `placeholder`, `unit`, `decimals`, `prefix` and `label`; Checkbox
`label` and `checked`; Select `options`, `selected` and `label`; DateTimeInput `value`, `pattern` and `label`; ColorInput `value`, `swatches` and `label`; Menu `label`, and a MenuItem's `label`, `description`, `checked`, `enabled` and `visible`; Column and Row `selected`; Row `tone`, `label` and `spans`; Panel `title` and
`collapsed`; Switch `selector`; Tabs `selected`, `moreLabel` and a Tab's `label`; Dialog and Drawer `open`, `title`, `description`, `descriptionSpans`, `headNote`, `footerNote`, `closeButton` and `dismissLabel`, and Dialog `sheet`; Busy `active` and
`label`; Table `selection`, `selectionView`, `selectAllLabel`, `sort`, `filtered`, `columnGroups`, `status`, `arrangement`, `highlight`, `focus`, `headerEnabled`, `keyMoves`, `gridFocus`, `editing`, `keyChords` and `cellSelection`; Slider `value` and `valueText`; FilePicker `path`; Image `source`, `alt`, `scale`, `regions` and `selectedRegion`; Tree `rows`, `selected` and `label`; Banner `tone`,
`text`, `spans` and the action's `label`; Badge `tone`, `text` and `removeLabel`; Progress `value` and `label`; Steps `items`,
`current` and `labelled`; KeyValue `items`; EmptyState `title`, `text` and the action's `label`;
Splitter `sizes`; Collapsible `title` and `open`; Chart `data`; a Custom's `props`. Every other
field is fixed when the node is built.

**Chart data.** A `Chart` has one property, `ChartData`, rather than a setter per part: its range depends on every
point and line, so the parts change together, and one equality check keeps an unchanged chart from drawing again.
Everything in it is computed before the backend sees it ([`interpreter.md`](interpreter.md#charts)): positions are
`double`s and every text is formatted, so a backend draws and never derives a label from a position.

| Field | Meaning |
|---|---|
| `xMin`, `xMax`, `yMin`, `yMax` | The plotted range of each axis, padding included, as positions: on a logarithmic axis every position of that axis in `ChartData` is the decimal logarithm of its value ([`interpreter.md`](interpreter.md#charts)), so a backend maps every position linearly and never applies a scale; with a `Bars` series, `xMin`/`xMax` also hold half a bar slot beyond the outermost position, and `yMin`/`yMax` hold the baseline, which is the end itself when nothing lies beyond it |
| `barSlot` | The width, in `x` units, of the room one position gives its bars or its box (the smallest distance between two positions of `Bars` or `Box` series, gaps included, or 1 for one position); 0 when no series is `Bars` or `Box` or none has a point |
| `stacked` | Whether the `Bars` series stand on one another at each position (Stacked bars, below) rather than side by side |
| `yLabel` | The value axis's unit or name; empty for none |
| `yTicks` | `ChartTick{value, text}`s labelling the value axis, ascending; empty when three or more reference lines label it. A backend labels the axis by the lines exactly when `yTicks` is empty and there are three or more lines |
| `xTicks` | `ChartTick{value, text}`s labelling the horizontal axis, ascending, drawn in the row of the points' `xLabel`s; when it is not empty, every point's `xLabel` is |
| `bands` | `ChartBand{from, to, label, tone}`: the value axis shaded from `from` to `to` across the plot, `from` below `to`, in its `Tone`'s colour made translucent so what lies under it shows; its label inside the band at the plot's left |
| `xLines` | `ChartLine{value, label, tone, style}`: a vertical reference line at the position `value`, from the plot's top to its bottom, as a line is stroked; its label beside it at the plot's top |
| `lines` | `ChartLine{value, label, tone, style}`: a horizontal reference line in its `Tone`'s colour, `ChartLineStyle{Solid, Dashed, Dotted}` |
| `series` | `ChartSeries{label, joined, style, points}`, at most four, in drawing order; `label` names it in the legend; `style` is `ChartStyle{Line, Bars, Histogram, Box}`, `Line` by default; `joined` is false for every style but `Line` and a backend reads it for a `Line` series only |
| `series[].points` | At most 1000, beside the marked points and gap starts a long line keeps (`interpreter.md`, Large series); each a `ChartPoint{x, y, clip, xLabel, tone, note, xTo, base, box}`: `x` is an index, a number or an instant's milliseconds since the epoch; `y` empty is a gap no line joins across; `clip` (`ChartClip{None, Below, Above}`) marks a value beyond an axis end the document fixed, and `y` is then that end; `tone` engaged marks the point; `note` is text beside it; `xTo` is engaged for a `Histogram` bin alone, its upper edge (`x` its lower); `base` is engaged for a stacked bar alone, its start (`y` its end); `box` is engaged for a `Box` point alone, `ChartBox{low, q1, q3, high}` as positions (`y` its median) |
| `summary` | The text alternative: the accessible description, and what a probe reads as the chart's text |

A series is told apart by its shape as well as its colour (`color.chart.1` to `.4`, [`theme.md`](theme.md)), a
marked point by a shape no series uses, and a clipped point by an open triangle at the edge, so nothing a chart
says rests on colour alone.

**Bands and x lines.** Every backend draws, in this order, so a later part is never hidden by an earlier one: the
bands, then the bars, the histogram's bins and the boxes, then the horizontal and vertical reference lines, then the
`Line` series, then the clipped and marked points. A band is told apart from the plot by its edge as well as by its translucent fill where the backend
can draw both, and always by its label when it has one; it is never the only way a value is told (the summary and
the points carry the values). A chart takes no focus and calls no handler whatever it draws: bands, x lines and
ticks are not interactive. The accessible description stays the summary alone.

**Bars.** A `Bars` series draws, at each position that has a value, a rectangle from the baseline to the value
instead of a point and a joining line. The baseline is 0 clamped into the value axis, so a document that fixes
`yMin` above 0 grows its bars from the bottom edge and one that fixes `yMax` below 0 hangs them from the top edge.
A negative value hangs below the baseline. A value beyond a fixed end is clipped as a point is: the bar reaches the
end and the open triangle is drawn there, as for a clipped point; a bar clipped on the baseline's own side has no
extent and draws only the triangle. A `tone` marks its bar in that tone's colour with the cross centred half a unit
(one cell in the terminal) beyond its tip; clip wins over tone, as for points. A bar's `note` is drawn beside the
marker's place, or the tip's where there is no marker, as a point's note is beside the point.

- **A group.** The `Bars` series of a chart, *n* of them in series order, stand side by side at every position, each
  `0.8 × barSlot / n` wide, touching one another, left to right in series order, the group centred on the position
  and a gap of `0.2 × barSlot` between two groups at the nearest positions. A position at which a series has no
  value (a gap, which is a `null` `y`, or no point at all) leaves that series' place in the group empty, so a
  series' bars keep their place from one position to the next and the other series' bars do not widen to fill it. A
  `Line` series takes no place in a group. A frontend draws a bar at least one pixel (in the terminal, one column)
  wide; bars that then share room overlap, the one whose tip is nearer the baseline in front, the later series in
  front on a tie.
- **Mixing.** `Line` and `Bars` series share the axes. The bars are drawn first, then the reference lines over them
  where the frontend can draw two things in one place (a terminal cell holds one glyph, so a line leaves the cells
  of a bar alone), then the lines and points of the `Line` series, then the clipped and marked points, so a point is
  never hidden by a bar. Only positions of `Bars` series, gaps included, set the bar slot, and only `Bars` series
  count towards *n*. A `Line` series' points keep their exact positions, never moved to a group's centre or a bar's
  place.
- **Telling bars apart.** A series' bar is told apart from the others by its place in the group, which is the order
  of the legend, as well as by `color.chart.1` to `.4`. The legend marks a `Bars` series with a bar-shaped swatch, a
  shape no point marker has.
- **Axis labels.** A point's `xLabel` is drawn under the centre of its group, as under a point.

**Stacked bars.** When `stacked` is set, every `Bars` bar has `base` engaged and runs from `base` to `y` instead of
from the baseline; the bars at one position are one stack, each `0.8 × barSlot` wide and centred on the position, in
series order from the baseline outward (above it for values at or above 0, below it for values below 0). A bar of
the later series is drawn over an earlier one where they meet. A stacked bar is told apart from the one under it by
the legend's order, which is the stack's order from the baseline, as well as by colour; a marked one is in its tone
with the cross at its middle, and a clipped one has its open triangle at the axis end.

**Histogram.** A `Histogram` series draws, for each bin with a value, a bar from the baseline to `y` spanning `x`
to `xTo` on the horizontal axis, in the series' colour (a marked bin's in its tone). On Qt Quick a 1 px seam is
left between two bins that touch, so each is told apart; in the terminal they touch, each told by its height, and a
bin narrower than a column still takes one. A bin's `xLabel` is drawn under its middle, `(x + xTo) ÷ 2`; a bin's cross and note are placed as a
bar's, over the bin's middle. A bin has no group and no slot. The legend marks it with a bar-shaped swatch.

**Box.** A `Box` series draws, for each point with a value and a `box`, a box from `q1` to `q3`, `0.8 × barSlot`
wide and centred on `x`, its median `y` a heavier line across it, and whiskers from the box out to `low` and to
`high`, each ending in a cap; in the series' colour, a marked box's in its tone, with the cross on the median. A
clipped box (a whisker beyond a fixed end) has its open triangle at the end that whisker reaches. A box is told
apart from a bar by its outline and its median line, and the legend marks a `Box` series with an outlined swatch, a
shape no other series has. Outliers are not part of the box: the document draws them as a series of points.

**Accessibility of every kind.** No series kind takes focus or calls a handler, and none adds to the accessible
description, which stays the `summary`; every kind is told apart without colour (by shape, place or outline, as
above), and every kind has a terminal form (`tui/frontend.md`), or, smaller than the terminal's minimum, the summary.

A client older than this vocabulary ignores the `style` key and draws the series as a joined line, so a document that
may reach one gives the chart a `summary` that carries the values; a client older than the histogram and box keys
refuses `xTo`, `low`, `q1`, `q3`, `high` and `stacked` as unknown keys.

The builder for a Switch is `switchOf` because `switch` is a keyword. `switchOn<E>(selector, cases,
fallback)` is the enumeration form: `selector` is a `std::function<E()>`, `cases` pairs enumerators
with nodes, and each enumerator becomes the `int64` key of its case. An unsigned enumerator above
`INT64_MAX` wraps to a negative key; distinct enumerators still give distinct keys. An empty
selector throws `std::invalid_argument` from `switchOn`.

## Keyed collections

`forEach<RowT>(rows, keyOf, rowView, axis, gap, common)` mounts one widget per row and keeps it while its
key stays:

- `rows` is a binding, `std::function<std::vector<RowT>()>`, so a `Query`'s `value()` works; every
  signal it reads is a dependency of the ForEach. The overload taking a
  `Signal<std::vector<RowT>> const&` reads that signal; it must outlive every mount of the node.
- `keyOf` gives a row's `Key`. `rowView` builds a row's view **once**, from a
  `Signal<RowT> const&` that the mount keeps equal to the row. The view reads that signal inside
  bindings: what it reads directly while it is built is read once, and is a dependency of nothing.
  A null view mounts no widget for its row; the other rows keep their order.
- `RowT` is copyable. With an `operator==`, a kept row whose new entry is equal notifies nobody;
  without one, every new snapshot notifies every kept row, and only the row's own equality-gated
  bindings keep the setters quiet.
- An empty `rows`, `keyOf` or `rowView` throws `std::invalid_argument` from `forEach`.

`table<RowT>(columns, rows, keyOf, cells, options)` is the same machinery. `rows` is a binding;
`cells` builds a row's cells once, from the row's signal. The row view is a `Row` whose children
are those cells, so each row is a horizontal stack of exactly one cell per column. A row whose
cells are not one non-null node per column would shift every column after it, so it is refused as
a row that fails to mount is ([below](#failures-and-misuse)). An empty `rows`, `keyOf` or `cells`
throws `std::invalid_argument` from `table`.

A Table's selection is by key. `TableOptions::selection` is the requested keys; a key whose row is
not there yet selects nothing until such a row appears. `onSelectionChange` reports the keys of the
rows the user selected, and `onActivate` the key of a row the user activated (Enter or a double
click). How the widget keeps and shows the selection is
[`backend_contract.md`, "Selection by key"](backend_contract.md#selection-by-key).

The row type is erased behind `detail::ForEachModel`. Each mount opens a `detail::ForEachSession`
from it, which keeps the latest snapshot of the rows (`pull()`, which returns their keys) and makes
one `detail::RowSlot` per mounted row (`makeRow(index)`). A slot owns the row's `Signal<RowT>` and
the view built from it; `assign(index)` sets the signal to an entry of the latest snapshot. A
`ForEach` or `Table` whose model is null shows no rows.

## Mount

`ui::Mounted(runtime, backend, root, parent = nullptr, depth = 0)` builds the tree once into a
`reactive::Scope` it owns, at scope depth `depth`, appending the root widget to `parent`, or making a
backend root when `parent` is null. It holds `root` as long as it lives; a null root throws `std::invalid_argument`.
`root()` is the root node's widget, valid as long as the `Mounted`. It is neither copyable nor
movable: bindings point into it.

The build is untracked, so a `Mounted` constructed inside an Effect does not subscribe that Effect
to anything the mount reads.

The runtime, the backend and every signal a binding reads outlive the `Mounted`, and the runtime's
owner constructs and destroys it. A mount must run to completion: nothing it calls — a backend
factory or setter, a binding's evaluation — may destroy the `Mounted`, its runtime or its backend.
Widget callbacks are events, not part of a mount, and may ([below](#callbacks)).

### Per node

1. The widget is made by its factory, under its parent, with the node's fixed parameters (a
   TextInput's mode, a Select's style, a stack's, scroll area's or splitter's axis, a DateTimeInput's
   mode and zone, a FilePicker's mode, a Drawer's side), and adopted into the scope **first**.
2. `Common`, in this order. `visible` and `enabled` only when bound or `false`; `layout` only when
   it is not content × content and unbounded; `dragKey` only when bound or engaged; the drop handler only when
   `onDrop` is set, with an accept-everything predicate when `accepts` is empty; `a11y.name` and
   `tooltip` and `surface` only when bound or not empty; `a11y.role` and `testId` only when not empty;
   the chords only when `keys` is not empty, as one `setKeys` whose handler runs the first binding
   of the chord pressed as a widget callback. A new widget is already visible, enabled,
   content-sized, neither draggable nor a drop target, and has none of the rest, so a node that
   says nothing more costs no call. Then, for text and the inputs, `FieldState` the same way:
   `readonly`, `required` and `stale` only when bound or `true`, `errors` and `description` only when bound or not
   empty, `tone` only when bound or not `Neutral`. A new field is editable, not required, without errors, not
   stale, undescribed and untoned.
3. The kind's own props and callbacks. Every `Prop` is applied, even one that holds its default: a
   constant calls its setter once; a binding makes a `Computed` (equality-gated, so an unchanged
   result calls nothing) and an `Effect` that calls one setter — except a Tabs index and a
   Dialog's `open`, whose `Effect` reads the binding itself ([below](#switch-tabs-dialog)). Fields
   set once (a stack's gap, a grid's columns and gap, a panel's padding and collapsibility, a
   slider's range, a Table's columns and selection mode) are passed to their
   setters once. A TextInput's `unit` and `prefix` are applied only when bound or not empty, and its `decimals`
   only when bound or 0 or more, so an input that holds no number is told neither (a bound `decimals` is told as it reads;
   the interpreter's binding gives -1 for no places, so an input whose places go away is told so); a multiline input with
   either is refused (`std::logic_error`). A TextInput's, Select's and DateTimeInput's `label` is
   applied, as `setCaption(label, showLabel)`, only when bound, not empty, or `showLabel` is set. Each callback is handed over once, as an empty function when the node has none —
   except a Menu's `setOnActivate`, which always gets the mount's dispatcher over its items. Then
   the exceptions:
   - a Grid child's span is set only when it is not 1;
   - a Panel's `collapsed` and `onToggle` are applied only when it is collapsible;
   - a Drawer follows a Dialog ([below](#switch-tabs-dialog)) in every respect;
   - a Splitter mounts its panes before it binds `sizes`, so the first `setSizes` already has its
     panes;
   - a Collapsible mounts its `header` first, as its first child, and names it with `setHeader`;
     then its `child`;
   - a Custom node asks `createCustom(parent, {name, props, minVersion, sized})` first, `sized`
     telling whether `layout` is given. A loaded component gets its `layout` through `setLayout`, has each prop bound
     to `setTextProp`, `setBoolProp`, `setNumberProp` or `setFileProp` and gets `onEvent` through `setOnEvent`; when the backend loads nothing, the fallback is mounted under the parent
     and its widget returned;
   - a Menu sends its whole tree through one `setItems`, as `MenuEntry` values, its visible entries
     only: a separator that hidden entries leave first or last in a level, or next to another
     separator, is not sent either. When any entry at any depth has a bound `label`, `description`,
     `checked`, `enabled` or `visible`, one binding over all of them sends the tree again whenever
     one changes. A button-style menu's trigger is sent through `setTrigger` at mount and whenever
     its label changes. The backend reports a choice as the entry's path, its index at each level
     from the top among the entries last sent, and the dispatcher maps it back through them and
     runs that entry's `onSelect`; a path that names no entry, or a separator, runs nothing. Which entries can be chosen — enabled ones without a submenu,
     inside enabled entries — is the backend's to enforce, as it is for a disabled widget.
4. Its children, appended in order. A Column or Row whose `visible` is false as it mounts (not a table's row) mounts
   no children yet: its own widget exists and is hidden, and its children mount, into a scope one level
   deeper than the stack's, the first time `visible` reads true. They stay mounted after that;
   hiding the stack again only hides it. A `visible` that is a constant `false` never mounts them. A hidden
   stack's content therefore costs nothing until shown, its `testId`s and `focusId`s resolve only after
   that, and a refusal one of its children would raise (a misplaced `alignSelf`) is raised then. Other
   containers mount their children whether or not they are visible; content that is optional for another kind
   of node belongs under a conditional node.

Destroying the scope destroys in reverse creation order: every binding before the widget it
drives, every child before its parent.

### Owner order

The reactive runtime runs queued Effects shallowest scope first. The tree's own bindings are at the
depth the `Mounted` was given; a Switch case, a Tabs page, a Dialog's content and every ForEach or
Table row are in a scope one level deeper than the binding that mounts them, and their nested
content one level deeper again. So an Effect that takes content away runs before that content's own
bindings in the same flush, whichever was made first, and a binding never evaluates against state
its owner is removing. A mount placed under another scope — a screen's, a row's — passes that
scope's depth plus one, so the outer scope's Effects run first too.

### Focus

A widget whose node sets `autofocus` takes keyboard focus when the content it is part of mounts.
**The first such widget in document order wins**, and it is focused once **after** the whole mount
has completed, through `Widget::focus()`, so a later sibling is already in place.

A mount is the root, or content a binding mounts later: a Switch case, a Tabs page, a Dialog's
content, a row. Content a binding mounts while the root is mounting (a bound selector's first case,
a dialog that starts open) is part of the root's mount, so document order decides between it and
the rest of the root. Content mounted later — a new case, a dialog opened, a row inserted — is a
mount of its own, and its first `autofocus` widget takes focus. Content that fails to mount gives
up its candidate together with its widgets, and the mount around it finds the next one. A backend
that cannot move focus leaves it where it was.

**After mount**, `Mounted::focus(name)` moves focus to the widget whose `Common::focusId` is `name`,
at any depth: the content of a Switch case, a Tabs page or a Dialog, and every row mounted now. Of
several widgets with one name (rows), the one mounted first is taken. Each name is held by the
widget's own scope, after the widget, so content that unmounts is no longer found. It answers whether
a mounted widget had the name; the move itself is `Widget::focus()`, a request a backend may decline.

`Mounted::placeCursor(name, offset)` does the same for a text input: it moves the input's cursor to the byte
offset (`TextInputWidget::setCursor`; an offset inside a UTF-8 sequence moves back to the start of that code
point), focuses it, and asks it to reveal the cursor's line (`TextInputWidget::revealCursor`, best effort). Of
several inputs with one name, the one mounted first is taken. It answers whether a mounted text input had the
name; a widget of another kind with that name answers false and is left alone.

### The focus chain

The **focus chain** is the mounted widgets that take focus — a text input, a button, a check box, a select, a menu,
a date-time input, a slider, a file picker, a color input, a table, a tabs, a tree, a badge with `onRemove`, and an
image with `onRegion` or `onClick` — that are shown and enabled
with every container around them, in document order: a walk of the mounted tree in child order, which the mount
keeps through every reorder it makes, computed when asked. A table is one stop: what a source table mounts in its
rows (its cells, an open cell editor) is not on the chain. `Mounted::focusNext(name)` and `focusPrevious(name)` move
focus to the control after or before the widget whose `focusId` is `name`, through `Widget::focus()`, and answer
whether one took it. A table's key handler moves focus the same way when it answers `KeyOutcome::FocusNext` or
`FocusPrevious` ([Editable tables](#editable-tables)).

### Editable tables

A table over a `TableSource` takes what a grid needs (`ui/grid.hpp`, [`../table/editing.md`](../table/editing.md)),
each on `Table` and `TableOptions` alike:

- **`gridFocus`** (`std::optional<Prop<std::optional<GridFocus>>>`): engaged, the table's focus is a grid's.
  `GridFocus{key, viewRow, column}` names a row by key, or by view position while the row there is not fetched yet
  (`key` empty), and a column by id. The mount shows it with `setFocusCell` at the key's view position, found among
  the realized rows when the given position holds another key, or at `viewRow` while it names no key, and keeps that
  row realized, so the window fetches a placeholder. A click or a `FocusMove` is resolved to a cell and handed to
  **`onGridFocus`** (its key empty when that row is not fetched), and does not move the mount's own focus; the
  focused cell's menu opening does the same. `GridController::node` passes the cell its focus then names to the
  table's `onFocusCell`, so what a table's focus feeds (a copy of the focused cell) follows a grid's.
- **`onActivateCell(CellRef)`**: a double click on a cell. **`onClickCell(CellRef)`**: a single click on a fetched
  row's cell, after the click moved focus (a grid toggles a Boolean cell with it). **`onFocusOut()`**: focus left
  the table and everything inside it, an open popup of a widget inside it (an editor's list) included. **`onText(text)`**: printable text typed while a cell has focus and no editor is open.
- **`onKey(chord) -> KeyOutcome`** with **`keyChords`**: the chords are declared to the backend with `setKeys`, after
  the node's own `keys`, on every change of `keyChords`; a chord of `keyChords` goes to `onKey`, any other declared one
  to its key binding. `Handled` and `Ignored` end there; `FocusNext` and `FocusPrevious` move focus along the chain
  from the table.
- **`editing`** (`std::optional<Prop<std::optional<CellRef>>>`) with **`editor(CellRef) -> Node`**: while `editing`
  names a cell whose row is realized, the mount builds `editor(cell)` once, mounts it as a child of that row's widget
  in a scope of its own, calls `setCellEditor(row, column, &widget)` (`column` an index into `columns`) and
  `widget.focus()`; when `editing` changes, the row is given another key, or the row goes, it calls
  `setCellEditor(row, column, nullptr)` and unmounts the editor. A focused cell's row stays realized, so an open
  editor's row is never pooled.
- **A row's look is its own.** A row's widget may pass to another row of the table. The mount then gives the backend
  the new row's tone, label, marks and modified mark, and resets each the new row does not have: a group's heading
  never shows the tone or the name of the row whose widget it took.
- **Marks are a cell's.** `markedCell(content, marks)` gives `MarkedCell{content, marks}` (`CellMarks{readOnly,
  modified, error, stale, muted}`), a node a `TableSource::cellView` returns, whose content may be an `accentedCell`.
  The mount mounts the content as the cell and binds the marks in the cell's own scope, as an accent is: it calls
  `setCellMarks(row, column, marks)` on every change and whenever the cell is attached to a row at a column, whether
  or not the marks changed. The binding reads the cell's own row signal, so a cell rebound to another row (its
  signal set) evaluates its marks again with its content, and nothing per row holds them. Anywhere but a table cell a
  `MarkedCell` mounts its content and its marks are not read. A row's own mark is `TableRowLook::modified`
  (`std::optional<Prop<bool>>`), bound in the row's scope and told with `setRowModified`.
- **`bands`** (`std::vector<table::BandInfo>`, set once): header bands over a table over a `TableSource`. The mount
  computes the runs with `bandRuns` over the visible column ids in layout order and the pinned count, cuts each run to
  the column window's places, and tells the backend `setBands` at mount and whenever the runs change (a move, a hide,
  a pin, a scroll of the column window). A run never covers a column that is not its band's, and a band with no
  visible column gives none. A column under a band whose unit equals its own is given to `setColumns` without its unit
  (`columnUnitShown`); `bandedHeaderName` is a column header's accessible name under its bands.
- **`TableRowLook::summary`** (`bool`): a summary row. The mount calls `TableWidget::setRowSummary(row)` once, right
  after `setRowKey`; its cells are built by `cellView` as any row's. The mount positions rows by
  `TableRows::mountedTotal()`, which a decorator such as `SummaryRows` makes larger than `total()` with rows outside
  the count and the selection.
- **`cellSelection`** (`std::optional<Prop<std::optional<CellRange>>>`) with **`onCellSelect(optional<CellRange>)`**:
  engaged, the table selects cells, not rows. `CellRange{anchor, focus}` is two `CellRef` corners; the rectangle is the
  rows between the corners' keys' view positions and the columns between their ids' places in the layout. The mount
  tells the backend `setSelectionMode(None)` and `setCellSelection` with the rectangle at the corners' view positions
  (found by scanning the view, which is whole on the client) and visible places now, again after every change of the
  rows and of the arrangement, so a sort or a column move redraws the rectangle the same corners span; a corner whose
  row is not in the view, or whose column is hidden, shows no rectangle and the range is kept. A rectangle the backend
  reports (`setOnCellSelect`, by view rows and visible places) is turned into a `CellRange` through the rows' keys and
  the visible columns' ids and handed to `onCellSelect`; a corner outside the view or the visible columns reports
  nothing. A grid binds it to `GridController::selection` and `select`.

**A field that reports when it is left.** A date input reports what was typed
only when focus leaves it. The mount therefore settles the date inputs of a
table's open editor before a key or a loss of focus of the table acts on the
cell's value (`Widget::settleEdit(keep)`): `Enter`, `Tab` and leaving the table
report the text, `Escape` drops it.

**Rows a table realizes on demand.** On the terminal, a table without a source
that realizes only the rows in view asks for the rows a key or the wheel leads
to before it moves onto them, so `End`, `PageDown` and several keys between two
frames reach rows that were not realized.

**`autofocus` in a row** made outside a mount pass is dropped with the pass that
made it: it never moves focus when something else mounts later.

### Callbacks

Every callback the mount hands a widget, a drop's `accepts` predicate included, runs:

- **inside `Runtime::widgetEvent`**: one batch, and a flush that falls due while it runs — from a
  nested event loop pumping the owner inside the callback — waits until the outermost widget event
  returns and is posted then ([`../reactive/signals.md`](../reactive/signals.md)). Flushes are always
  posted, so a write inside a handler never destroys the handler's own widget while it runs, even
  from a handler that pumps the loop itself.
- **untracked**: should a backend call a handler from inside a setter, and so from inside the
  binding Effect that called the setter, that Effect does not subscribe to what the handler reads.
- **with its exceptions contained**: one the callback throws is reported
  (`ui::detail::site::kCallbackThrew`) and goes no further. The backend's call returns normally, a
  predicate that threw refuses the drop, and what the callback wrote before throwing still flushes
  when the batch closes.

A callback may destroy what holds its own widget — remove its row, switch its case away, close
its dialog, or destroy the whole `Mounted`. The write only queues a flush, which runs after the
callback has returned; a callback that destroys the `Mounted` directly is safe as long as the
backend keeps the running handler alive, which
[the backend contract requires](backend_contract.md#handlers).

### Switch, Tabs, Dialog

Content a binding mounts — a Switch's case, a Tabs page, a Dialog's content — is built untracked,
in a `Scope` of its own, and the kind takes that scope only once the content is complete. Content
is therefore all or nothing ([below](#failures-and-misuse)), the binding's Effect depends on its own
prop alone, and destroying the content destroys its bindings before its widgets.

- **Switch** is a slot widget. A new key first tears the old case down, newest first, and then
  mounts the case with that key, or the fallback when no case has it. A key with neither shows
  nothing. The selector's `Computed` is equality-gated, so an unchanged key never remounts, and
  neither does a key that changes and changes back before the flush runs.
- **Tabs** passes its labels to the tab bar, and all of them again when one changes. It mounts a page the first time its tab is
  selected, in a page slot under the bar, and keeps it: selecting another tab hides the old page's
  slot and shows the new one, so a page's widgets keep their focus, scroll position and half-typed
  text. A new page is complete before the old one is hidden. An index past the last tab hides the
  shown page and shows none; a null page is an empty slot. `setSelected` follows the index every
  time. The pages are destroyed newest-shown first, after the binding that shows them and before
  the tab bar.
- **Dialog** mounts its content when `open` becomes true and then opens the overlay; when `open`
  becomes false it destroys the content and then closes the overlay. A closed dialog holds no
  content.

A bound Tabs index and a bound Dialog `open` are not equality-gated: their `Effect` reads the
binding itself rather than a `Computed`. When content fails to mount, these two kinds tell the
application through a callback — `onSelect`, `onDismiss` ([below](#content-that-fails)) — whose
write lands inside the binding's own Effect run. An Effect's own write never re-runs it, and it
stays subscribed to the signals the binding read, so the application's next change — picking the
failed tab, opening the dialog — is seen as the change it is. A `Computed` in between would have
cached the failed value without seeing the write, and would find that next change equal to it.
The cost: when something the binding reads changes but its result does not, the Effect runs
anyway. While the value names mounted content, a Tabs only re-sends `setSelected` for the page
already shown, and a Dialog only re-sends `setOpen`; the backend contract allows a setter with an
unchanged value. While it names content that failed — a Tabs index on a page that failed, a
Dialog `open` still true over content that failed — that run tries the mount again
([below](#content-that-fails)).

### ForEach and Table rows

The container is a stack along the ForEach's `axis` with its `gap`, or the Table widget, which
gets its columns and selection mode first. The mount then adopts the model, opens a session,
makes the row list and makes one `Effect`, in that order, so they are destroyed in reverse: the
Effect stops first, then the rows go — last first, as a container's children are — and the
session outlives every slot that points into its snapshot. The Effect pulls the keys, tracked (the
rows binding is its only source), and reconciles untracked, so what a row view reads while it is
built, or what a kept row's update touches, is not a dependency of the whole list:

1. The first occurrence of each key is kept; every later duplicate is reported
   (`ui::detail::site::kDuplicateKey`) and refused. The first occurrence decides the row's value
   and place.
2. A row whose key is gone is unmounted, last first. A row whose key stays is updated in place: its slot's
   signal is set to the new snapshot entry, and the row's own bindings run later in the same
   flush. Its widget, focus and selection survive.
3. A new key gets a row `Scope` — the slot adopted first, then the row's widgets — and its widget
   is appended to the container. A Table then calls `setRowKey(rowWidget, key)`.
4. The container is brought into snapshot order with `ContainerWidget::moveChild`. The widgets on
   one longest run already in order stay; every other widget moves once, directly before its
   successor in the target order, which is n minus the length of a longest increasing run: the
   fewest moves possible. An append or a removal moves nothing; an insert at the front, or moving
   one row, is one move; reversing three rows is two. Finding the moves and their indices must take
   O(n log n) steps for n rows, however many rows move, and bringing the focus chain into the new
   order O(n): a reorder of one row never costs a search through the others per row.

**Configuring a table.** The mount binds `filtered` and `columnGroups` as it binds `sort`, telling the widget only a
value that is bound or not empty, wires each handler with `event(...)`, calls `setMenu` only when `menu` is set (the
entries are read untracked, as a handler runs, each time a menu opens) and `setOnColumnResize` only when
`onColumnResize` is, so a table that configures nothing is told nothing. A table over a `TableSource` also tells the
widget its visible columns (`setVisibleColumns`) once mounted and whenever the arrangement changes them. A sort
chain counts as sorted for the row spans while it is not empty.

**Virtualized rows.** A Table whose `Virtualization::threshold` the row count has crossed realizes a
widget only for rows at or near the visible range a backend reports (`TableWidget::
setOnVisibleRangeChanged`), not for every row regardless of scroll position. This narrows point 2's
"its widget, focus and selection survive" to the rows actually realized: a row's *state* (its slot
and the signal it reads, kept alive in its own scope for as long as the key exists) survives
unconditionally, exactly as above, but its *widget* does not — a row outside the realized range has
no widget at all, and one that scrolls back in is mounted fresh against its already-existing state,
not resumed. On Qt Quick the spacers standing in for unrealized rows are the sum of each row's measured height, the average of the rows measured so far for a row never realized, and the viewport is kept on the row it looked at while a measurement changes the content above it, so rows of different heights do not move under a scroll. The table reports its visible range at its first layout and whenever its viewport's height changes, not only on a scroll, counting at most the window's height. A change of the rows or of their order applies the current window again, so the realized rows are always the ones at the window's view positions in the new order, with `setRealizedWindow` told the result; a count that falls back below the threshold realizes every row again and tells the backend `setRealizedWindow(0, n, n)`, once. This is a deliberate narrowing, not an unstated exception: a row's widget and its state
are two separately-owned scopes once virtualization applies, so that releasing the (expensive)
widget never risks the (cheap) state the row's own signal depends on. A backend that never calls
`setOnVisibleRangeChanged` (every implementer but a virtualized Qt Quick table) sees no change at
all — every row it realizes keeps exactly the guarantee point 2 states, with both scopes made and
torn down together, as if virtualization did not exist. See `docs/superpowers/specs/2026-10-22-table
-row-virtualization-design.md` for the full design, including the threshold/overscan defaults, the
column-width and selection consequences specific to the Qt Quick backend, and why a row below
threshold is completely unaffected.

A Table over a document's rows (a `TableSource` whose `alwaysWindowed` is `false`) is windowed by the same rule
as any other, `windowingOf`: from `threshold` rows on, or above `cellThreshold` rows × visible columns. The
bounds, their exact edges and what spans, focus, selection and find do on each side of them are
[table.md](../table/table.md)'s ("When a table is windowed"). When such a table's rows are all realized again, the
mount tells the backend `setExistingKeys` with no key: each key has a row, and the ones told before would outlive
theirs.

A Table's `selection` binding is made after its rows. The widget marks a requested key whenever
its row arrives, so the order only shapes the log: the first `setSelection` already finds the
rows.

### Row spans

A table row may give `spans`, a `std::vector<RowSpan{column, rows, columns}>`: `TableRowView::spans` and `Row::spans` are
`std::optional<Prop<std::vector<RowSpan>>>`, bound in the row's own scope as the tone is, and disengaged when the row
gives none (the mount refuses an engaged one on a row outside a table, and binds nothing for a row without one). Each
`RowSpan` names a column by its index in the table's `columns` (the select column is not one) and a `rows` count that
includes the row itself: `{.column = 0, .rows = 2}` on a row makes its column-0 cell cover that row and the one after
it. The cell is the row's own, built in the row's scope; the cells in that column of the rows it covers (*covered
cells*) are mounted and bound as every cell is, so a row keeps exactly one non-null cell per column, but they are not
shown: not drawn, not placed, not focusable, absent from the accessibility tree, and they widen no column. Their values
are ignored, not required to be empty; a document leaves them empty anyway, because a client that does not know spans
draws them. A spanning cell whose own `visible` is false is hidden, and its covered cells stay covered and blank: the
span is a property of the row, not of the cell.

**The mount resolves the requested spans.** Three pieces of the mount do it:

- `mountRows` takes an *after-reconcile* callback, which the rows Effect runs, untracked, after `reconcile` has brought
  the rows into the snapshot's order. It receives the realized rows in order. The per-row `RowHook` is not used for
  this: it fires in the middle of a reconcile, while the list is half updated.
- Per-table *span state* holds each realized key's requested spans and whether it is a heading, and the effective
  spans last sent to the widget for each row.
- A row's `spans` binding, in the row's scope, stores the request in that state. During a reconcile it only marks the
  state dirty; outside one (a row's `spans` changing on its own) it resolves at once.
- The sort is read by the rows Effect itself, not by an Effect of its own, so two Effects cannot resolve against either
  order. Whether the sort is engaged and the rows' order come from the same pass when the rows source reorders in the
  batch that sets the sort (a local sort). A sort bound to state that drives a server query does not: clearing it
  re-runs the Effect while the rows are still in the sorted order, and the resolve can report one spurious
  `kRowSpanOverrun` until the rows arrive.

The resolve walks the rows top to bottom, one column at a time, and diffs the result against what was last sent:
`TableWidget::setRowSpans` is called for each row whose effective spans changed, the last call for a row with an empty
list, and never for a row that has never had one. A row that was removed needs no call. A row given the widget of a
removed row is told its own spans, an empty list included when the removed row had any, since a backend keeps a span
by widget; and a row whose widget went, as one outside a table's window, is told its spans again on its next widget. It
resolves after the rows
Effect's reconcile and after a change of one row's `spans`, so a backend can see an inconsistent span, for the
duration of one change (the last covered row removed, the rows moved under an unchanged span). Hence the backends'
tolerance below. A requested span is refused, and its cell draws in its own row alone, when:

- its `column` is not a column of the table, or its `rows` or `columns` is 0 (a span of 1 by 1 is valid and covers
  nothing);
- the row is a heading row;
- it runs past the last row the mount holds (a table paged by the document holds one page, so a span across a page
  boundary runs past the last row), or over a heading row;
- the row's column is covered by an earlier row's effective span, whether or not this row has a span of its own
  there, or the span would cover a cell an earlier span (of this row or one above) covers: a span covers its rows and
  `columns` visible places from its column's place in the arrangement; the earlier span wins, so the later one never
  overlaps it;
- the row repeats a column its earlier `RowSpan` already named (the first wins).

Only the bad span is refused; the row's other spans and every other row's stay. Each refusal is reported, not ignored:
`detail::site::kRowSpanInvalid` for an unknown column, a `rows` of 0, a heading row's span and a repeated column,
`kRowSpanOverrun` for a span that runs past the last row or over a heading, and `kRowSpanOverlap` for a covered
column. A refusal is reported once per table for as long as the set of refused spans is the same, and again when the
set changes. A site is a bare string: the mount's reports carry no path, so an author looks at the rows' order.

Two conditions draw no spans at all. While the table's `sort` is engaged, the spans are not drawn and nothing is
reported, since a sort moves the rows apart and a header click is the user's doing; they return when the sort is
cleared. The sort counts only where the mount wires it, on a table with a sortable column (`setSort` is told it only
then), so a table with a `sort` and no sortable column keeps its spans; and a sort the interpreter cannot compare
still counts as engaged while the rows keep their order. And while the table's rows are windowed (by their number, or
by the cells of a table over a source),
where a row's widget may be released while the rows it covers are still shown, spans are refused, and
`kRowSpanVirtualized` is reported once per table, only when some row requests a span of two or more rows.

A span's `columns` (`RowSpan::columns`) covers that many visible columns from its own, its own included, in every row
it covers; the giver has already cut it at a column the user moved or hid (`cutColumns`), and the mount passes it on.
A span whose own column is hidden covers nothing and is not sent. Both backends must find a span's cell, and the cells
it covers, by their columns and never by their places in the row: the span covers its own column and the ones drawn
after it, in the order the arrangement gives, clipped at the last one shown, and the cells it covers in its own row
and the rows below are hidden. The block is drawn over those columns where they are drawn now, so it follows a
resize, a pin and a sideways scroll; the part that scrolls under the pinned columns is cut off. This holds for a
table over a source as for one over `rows`, whose rows are taken in the order of their view rows. A click anywhere on
the block is a click on the spanning cell.
A grid of a form gives its spans through `FormGridSource::setSpans`, and a fixed grid through its cells' `rows` and
`columns` (`FixedCell`): `covered` is true for every cell another row's span covers, only while the grid is unsorted
and its rows are not windowed, which is exactly while the mount draws the spans, and the walk, a paste and a click
pass over a covered cell. The mount and both grid sources must agree on that edge: all three ask one predicate,
`detail::realizesEveryRow` (`windowingOf`'s rows, outside server mode, over the default `Virtualization`), with the
view's rows and the visible columns. A fixed grid is never sorted, and its rows are the expanded rows, a block's
counted per collection row, so a block over a large collection windows the grid as any other rows do. While windowed,
a fixed grid still gives its spans, which the mount refuses and reports (`kRowSpanVirtualized`), and a grid of a form
gives none.

**What the backends do** with a row's effective spans, `setRowSpans(row, spans)` (see
[`backend_contract.md`](backend_contract.md)). A backend derives which cells are covered from the current order of the
rows and their spans, at layout or paint time and never when `setRowSpans` is called, so a move of rows under an
unchanged span, which sends nothing, is followed. It clips a span that runs past its last row or onto a heading row
rather than trusting it. Then:

- The spanning cell is laid out as a cell of its column and row, for the width of the column, and its height is the
  height of the rows it covers plus the gaps between them. The spanning cell is left out of its origin row's height:
  a row's height is that of its tallest cell that covers only that row. When a spanning cell is taller than the rows
  it covers together, the shortfall is added to the last of them. That is computed for the table, as a cross-row
  value, not by the row. The cell is placed down the height by its column's `valign`. Its width counts toward its
  column's content width as any cell's does.
- A spanning cell takes the look of its origin row over its whole height: tone, stripe (`alternate`), selection,
  hover and focus, on an opaque surface, with the row rule between the covered rows not drawn through it. A covered
  row draws its own look in its other columns; a covered row that is selected while its origin row is not shows the
  origin row's unselected look in the spanned column, and a covered row's focus ring is partly under the spanning
  cell. Both are intended.
- Rows stay rows. A click, a double click, a tap, hover or Enter on the spanning cell, wherever on its height, acts
  on its origin row; the same on any other cell of a covered row acts on that row. Selection, the current row, a
  range and Ctrl+A count each row as before, and a covered row's key is reported as its own.
- The accessible name of a row (`label`) is the row's alone. The spanning cell is the origin row's, and a covered
  row's reading leaves it out; a document that needs its text in each row's reading says so in `rowLabel`.

## Controlled inputs

The document is the single source of truth: a widget shows what its slot says, and a user's action
is a request the application may refuse. An input whose value is a slot is controlled:

| Kind | Value | Request |
|---|---|---|
| TextInput | `value` | `onChange`, `onSubmit` (the text) |
| Checkbox | `checked` | `onToggle` |
| Select | `selected` | `onSelect` (the key) |
| Slider | `value` | `onChange` |
| DateTimeInput | `value` | `onChange` |
| FilePicker | `path` | `onPicked` |
| ColorInput | `value` | `onChange` (the colour) |
| Panel (collapsible) | `collapsed` | `onToggle` |
| Tabs | `selected` | `onSelect` (the bar's highlight) |
| Dialog, Drawer | `open` | `onDismiss` (a request to close) |
| Table | `selection` | `onSelectionChange` |
| Splitter | `sizes` | `onResize` (every pane's size) |
| Collapsible | `open` | `onToggle` |

A TextInput's `onCommit` requests no value, so it posts no turn. A Banner's dismissal is not a
request to change a value the banner shows: the banner stays as it is until the application hides
it.

The widget shows the request already — that is what the toolkit does when the user acts. The mount
records what each controlled widget shows: the last value it set, or the user's request since. After
the application's handler, the event posts **one turn** to the owner, behind the flush the event
caused; that turn reads the slot untracked and, when the widget shows anything else, calls the
setter with the slot's value. So:

- a request the application refuses snaps back after the turn;
- an accepted request costs no setter call at all: the binding sees the value the widget already
  shows and sends nothing;
- a request the application transforms (trims, clamps, upper-cases) shows the raw request until the
  flush, then the transform. The cursor rule of the backend contract keeps that one turn harmless for
  a text input and an input method.

A slot without a handler is read-only: the event is installed anyway, and the request snaps back. A
constant is not a slot: the widget keeps what the user did, as a QML literal does once a control is
edited. A Tabs is re-asserted to the page it shows; a Dialog or Drawer whose content failed to mount
stays closed when the application keeps `open` true, rather than opening empty, and the
re-assertion does not retry the mount. The turn holds its check weakly, so a turn posted for content
that is gone by then does nothing; an event whose handler destroyed its own widget posts no turn.

## Failures and misuse

Misuse and failures in this layer are reported through the runtime's owner probe and then refused,
as in [`../reactive/signals.md`, "Misuse"](../reactive/signals.md#misuse-reported-then-refused). A
test that triggers one installs `morph::testing::OwnerProbeRecorder`.

| What happens | Site | Refusal |
|---|---|---|
| A binding throws, at mount or in a flush | `reactive::detail::site::kEffectThrew` | Its setter is not called, so the widget keeps the last value it was given, or its default. The mount goes on with the rest of the node. The next change of what the binding read evaluates it again. |
| Content a binding mounts throws partway: a Switch case, a Tabs page, a Dialog's content, a row | `reactive::detail::site::kEffectThrew` | Nothing of the content is left behind. A Switch shows nothing, a Tabs keeps the previous page, a Dialog stays closed, a row is left out ([below](#content-that-fails)). |
| A Table row's cells are not exactly one non-null node per column | `reactive::detail::site::kEffectThrew` | The row is left out, as a row that fails to mount is. |
| A ForEach or Table snapshot repeats a key | `ui::detail::site::kDuplicateKey`, once per later occurrence | The later row is skipped; the first decides value and place. |
| A tree's rows are not the rows of its content, by count or key, once the turn has settled | `ui::detail::site::kTreeRowsOutOfStep` | Nothing is refused: the indent and marks may sit on the wrong content until the rows agree again. |
| A node's `dropPositions` takes none of the three positions | `ui::detail::site::kDropTakesNoPosition` | The node is no drop target. |
| A widget callback or a drop's `accepts` throws | `ui::detail::site::kCallbackThrew` | It goes no further; the backend's call returns normally; a predicate that threw refuses the drop; earlier writes still flush. |

A report repeats on every run that meets the same condition: a snapshot that still repeats a key,
or a row that still fails, is reported again at the next change of the rows.

Mistakes in the description itself throw `std::invalid_argument` where they are written, not when
the tree is mounted: an empty binding in a `Prop`, an empty selector in `switchOf`'s enumeration
form `switchOn`, an empty function in `forEach` or `table`, and a null root in `Mounted`.

### Content that fails

A mount that throws goes no further than the content it was building, and leaves none of it
behind.

- **A node mounted directly** — the tree outside any content a binding mounts, including content a
  *constant* Switch selector, Tabs index or Dialog `open` mounts — throws out of the `Mounted`
  constructor.
- **Content a binding mounts** is built in an Effect, also during the constructor, so its failure
  is reported as `kEffectThrew` instead. When the mount is tried again depends on the kind.
  - A Switch shows nothing for that key: it tore the old case down before mounting the new one,
    and an old case shown for a new key would be stale. Its selector is equality-gated, so the
    next change of the key mounts again.
  - A Tabs keeps the previous page shown and selected, and puts the bar's highlight, which the
    user's pick may already have moved, back on it. It then calls its `onSelect` with the page
    still shown, as a widget callback, so the application's index follows the widget and selecting
    the failed tab again is a change that mounts again. All of this needs a page that was already
    shown: when the first page a Tabs mounts fails, there is nothing to restore — `onSelect` is not
    called and `setSelected` does not run, so the bar keeps whatever highlight it has.
  - A Dialog stays closed, and calls its `onDismiss`, as a widget callback, so the application's
    `open` follows the widget and opening the dialog again is a change that mounts again.
  - A Tabs index or a Dialog `open` that still names the failed content — a Tabs without
    `onSelect`, a first page that failed, a Dialog without `onDismiss`, or a callback that did not
    move the application's value — is not gated: every run of its binding tries the mount again,
    including a run caused by another signal the binding reads. That is at most one mount attempt
    per run, each failure reported again and `onSelect` or `onDismiss` called again. Without such a
    run, a Tabs keeps showing the previous page and a Dialog stays closed. An application whose
    callback puts the failed value back — posting `open = true` again, say — retries once per
    owner turn; how often to retry is that application's policy.
  - `onSelect` and `onDismiss` are called last: a widget callback may destroy the `Mounted`
    ([Callbacks](#callbacks)), and nothing of the mount is touched after them. A *constant* index or
    `open` has no application state to bring in line; its content's failure throws out of the
    constructor, and neither callback is called.
  - A ForEach or Table row is reported, left out, and mounted again at the next change of the
    rows. The other rows are mounted and ordered all the same, and the row list stays equal to the
    container's order even when a move throws. Only the first failure of one run is reported.

A row view that writes the signal its ForEach's rows binding reads directly, while it is being
built, does not make the ForEach run again for that write: the write lands during the ForEach's
own Effect run, which an Effect's write to a signal it reads never re-runs
([`../reactive/signals.md`, "The algorithm"](../reactive/signals.md#the-algorithm)). The written
rows appear at the next change of the rows.

## Design decisions

| Decision | Why |
|---|---|
| Fine-grained bindings, no virtual tree and no diff | A change reaches exactly the setter that depends on it; widget identity, focus and selection survive. |
| A constant creates no reactive node | Most props of most screens never change; they cost one setter call and nothing after. |
| A callable is always a binding, and a pointer or a floating-point value is never a lossy constant | Both mistakes compile and then show something else; the type rules make them a compile error or a binding. |
| Content in child scopes, taken only once complete | One mechanism gives "bindings before widgets, children before parents" and all-or-nothing content for a case, a page, a dialog and a row. |
| Content scopes one level deeper than their owner | Owner-first Effect order then holds across mounted content and the scopes a mount is placed under, whatever the creation order. |
| Slots carry an optional id | A code-generating renderer refers to a value by number; a C++ author who builds a tree for `Mounted` alone need not number anything. |
| Controlled inputs re-assert in a posted turn, against what the widget shows | Re-asserting inside the event would show a transform before the flush and fight an input method; comparing with what the widget shows makes an accepted edit free. |
| Lazy, kept Tabs pages | A tab that is never opened costs nothing; a tab left keeps its state. |
| Failed Tabs and Dialog content is reported to the application through `onSelect` / `onDismiss`, over an ungated binding | The application's state then matches what the widget shows, so the user's next pick or opening retries, with no mechanism beyond the callbacks the application already handles. |
| Keyed rows with a longest-run reorder | Keys keep identity across updates; the run keeps a reorder to the fewest moves a backend has to animate or re-lay out. |
| Row construction untracked | A row view that reads a signal directly must not make the whole list a dependent of that signal. |
| Callbacks contained by the mount | A backend need not be exception-safe around a handler, and a failing handler cannot take a native event loop down with it. |
| `switchOf`, not `switch_` | A keyword cannot be a function name; the spelling reads as a phrase at the call site. |

## Out of scope

Not in the palette: themes beyond `TextRole`, charts other than points, bars, histograms and box plots against a
numeric axis (areas, pies), chart interaction, and translation catalogues — a
binding produces translated text. The document's further kinds and properties join with the
interpreter ([The palette](#the-palette)).
