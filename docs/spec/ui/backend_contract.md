# Backend contract — design

Design spec for `include/morph/ui/backend.hpp` — the retained widgets a mount drives and the
`IViewBackend` that makes them — and for the two test instruments that fix the contract:
`ui::testing::RecordingBackend` (`include/morph/ui/testing/recording_backend.hpp`) and the
conformance cases (`include/morph/ui/testing/backend_conformance.hpp`).

Read this before implementing a backend for a frontend, and before changing a widget interface.
What the mount does with these widgets is [`view_tree.md`](view_tree.md).

## Contents

- [Widgets](#widgets)
- [Handlers](#handlers)
- [Containers](#containers)
- [Interfaces](#interfaces)
- [Selection by key](#selection-by-key)
- [Drag and drop](#drag-and-drop)
- [Trees](#trees)
- [Images](#images)
- [The popover](#the-popover)
- [The spotlight](#the-spotlight)
- [RecordingBackend](#recordingbackend)
- [The conformance suite](#the-conformance-suite)
- [Design decisions](#design-decisions)

## Widgets

- `IViewBackend` has one factory per kind. Each makes the widget, appends it as the last child of
  `parent` — or makes a root when `parent` is null — and never returns null. A kind's fixed
  parameters (a TextInput's mode, a stack's, scroll area's or splitter's axis, a DateTimeInput's
  mode and display zone, a Select's style, a FilePicker's mode, a Drawer's side) are factory
  arguments.
- `createCustom(parent, {name, props, minVersion, sized})` is the one factory that may return null, and is
  not pure: null means the backend did not load the component, and the mount shows the node's
  fallback instead. A backend that loads no components keeps the default, which returns null; one
  that loads a component returns a `CustomWidget`, whose props are set by name (`setTextProp`,
  `setBoolProp`, `setNumberProp`, `setFileProp`) and whose events go to the handler given to `setOnEvent`.
  With `sized` the mount calls `setLayout` once: the component fills its box on an axis that is not content and keeps
  its natural size on one that is. A file it is given is held to what an `ImageWidget` is: one over
  `kMaxImagePixels`, or an `image/*` whose size cannot be read, reaches the component as failed with the reason.
- `createSpotlight(parent)` makes a `SpotlightWidget` ([The spotlight](#the-spotlight)). Its default throws
  `std::logic_error`: a backend that draws no spotlight cannot run a guided tour, and says so.
- **A new widget is visible, enabled, content-sized, not draggable and not a drop target, and has
  no accessible name or role of its own, no test id, no tooltip, the theme's default surface and no
  chords. A new field (text and the seven inputs) is editable, not required, without errors and not
  stale. A new dialog or drawer is closed; a new collapsible section is open.** The mount calls the `Widget` setters for those defaults
  (`setVisible`, `setEnabled`, `setLayout`, `setDragKey`, `setDropHandler`, `setAccessibleName`,
  `setAccessibleRole`, `setTestId`, `setTooltip`, `setSurface`, `setKeys`) and the `FieldWidget`
  setters (`setReadOnly`, `setRequired`, `setErrors`, `setStale`) only to change them; it
  calls a dialog's `setOpen` at mount whatever the value, `false` included.
- **Focus.** `focus()` moves keyboard focus to the widget. The mount calls it on the first
  `autofocus` widget in document order once a mount completes ([view tree](view_tree.md#focus)), and on the next or
  the previous control of the focus chain when a table's key handler says focus leaves it (`KeyOutcome::FocusNext`,
  `FocusPrevious`; [view tree](view_tree.md#the-focus-chain)).
- **Reached from the keyboard.** Every control a pointer can operate can also be reached with Tab and operated
  from the keyboard. A backend that draws a control the pointer alone moves gives it a focus stop and keys that make
  the same report: a splitter's handle is a focus stop whose arrow keys along the axis move it one unit and whose
  Home and End move it as far as it goes, each move reported through `onResize` as a drag is. The terminal gives all of
  a splitter's handles one stop, after what the panes hold.
- **Status messages are announced.** On a backend with an accessibility tree (Qt Quick), a toast's `show` is
  announced to assistive technology as it appears, with its text, without moving the focus: politely, and
  assertively for `Tone::Err`. The dismiss interval stands still while the pointer is over the toast and starts
  again in full when it leaves, so a message being read is not taken away.
- **A table is a table.** On a backend with an accessibility tree, a table's node presents its rows and columns as a
  table: its row and column counts, and a cell at a row and a column whose text is what the cell shows, whose place
  and extent are its row's and column's (a span's extent), whose selection is its row's, and whose column header is
  the header's node. The nodes the table holds besides (its rows, headers and controls) stay in the tree.
- **Hover.** `setOnHover(onHover)` calls `onHover` each time the pointer comes to rest over the widget. The
  default does nothing, so a backend without a pointer conforms. Hovering is a hint, such as a prefetch, never
  something a widget relies on. Qt Quick reports it through `MorphWidget`'s `HoverHandler` when a handler is set.
- **Opening a select.** `SelectWidget::setOnOpen(onOpen)` calls `onOpen` each time the user opens a dropdown,
  also one with no options to show. The default does nothing, and a radio group is never opened. Like hovering it
  is a hint, used to fetch again options whose fetch failed. Qt Quick reports the combo box's popup opening; the
  TUI reports the list opening, or the attempt to open it when there are no options.
- **Searching a select, and choosing several.** What a dropdown's list shows is decided in `SelectList`
  (`ui/select_list.hpp`), which every backend draws from: options gathered by `group`, the matches of the search text in
  label and detail, the highlight and where a key moves it, the chosen keys in order, and the text of the closed field.
  - `setSearch` gives the open list a search line, named after the field. Opening puts the focus there with an empty
    text. Up, Down, Page Up and Page Down move the highlight past the headings and stop at the ends; Enter chooses;
    Escape closes and gives the field the focus back.
  - `SelectSearch::Client` lists what contains the text. `SelectSearch::Server` lists every option it is given and calls
    `setOnSearch` after each edit, and on opening when the last text was not empty. Options that arrive while the list is
    open keep the text and the highlighted option. A chosen key they lack shows the label it was last seen with, else
    the one `setChosenLabels` gave.
  - The matches are marked by more than colour, whoever filters.
  - With `setMultiple`, choosing adds an option at the end or takes it out, calls `setOnChosen` with every chosen key,
    and leaves the list open, where each chosen option shows its place.
  - `setSearch` and `setMultiple` of a backend without them throw `std::logic_error`.
- **Chords.** `setKeys(chords, onChord)` declares the chords ([`chords.md`](chords.md) says which strings are chords) a widget handles while focus is inside
  it, and `onChord` receives the chord pressed. A widget that declares `Tab` or `Shift+Tab` receives them instead
  of focus moving: a grid walks its cells with them, and moves focus along the chain itself at its ends. A chord pressed while focus is inside several
  widgets that declare it goes to the innermost of them only, and a chord pressed inside a widget
  that takes no input (below) goes to none. A key pressed with focus on a widget goes, the same on every backend:
  1. to a chord the focused widget declares itself, since declaring it on that very node is how an author says the
     key means something else there;
  2. then to the widget's own handling of the key, for the keys its kind takes. A button takes Enter and Space, which
     click it. A single-line or password text input takes Enter only when it has a submit handler: it commits, submits,
     and the key stops there; without one it commits, and Enter goes on. A segmented select, one with no option marked
     included (Right chooses the first, Left the last), takes Left and Right, which choose the previous or the next
     option (`onSelect` once) and stop at the ends; Space and Enter on it go on, so Enter reaches a dialog's `default`.
     It is one Tab stop, entered at the marked option, as ARIA's radio group is. A check box takes Space, which toggles
     it, and lets Enter go on. A table takes Enter, which activates the current row, and, while it or one of its rows
     holds the focus itself, the arrows, Home, End, PageUp, PageDown, Space, Shift+Up, Shift+Down and, in `Multiple`
     mode, Ctrl+A ([Selection by key](#selection-by-key)); a `Single` table's Ctrl+A, and a key a control inside a cell
     leaves, go on. Every other key a kind handles (editing keys, arrows, a list's navigation) is its own as before;
  3. then to the ancestors' chords, innermost first, for a key the widget left. A dialog's Enter chord (a document's
     `default`) is one of them, so it runs for Enter that no focused widget took.

  The mount gives `setOnSubmit` an empty handler for a text input without `onSubmit`, and a backend reads an empty
  handler as "this field does not submit".
- **A chord commits what is typed, Escape gives it up.** When a chord an ancestor declares runs, the focused field first
  commits what was typed and not yet reported, so a chord that saves saves it. The plain Escape key, declared as `Esc`
  or `Escape`, commits nothing; nor does a field that its handler, or the dialog or drawer Escape closes, hides or takes
  the focus from. What the key sets reaches the widgets on a later turn, so the edit stays given up until the user's
  next key or press. The text stays as it is, and a field that still has the focus then, or gets it back, goes on being
  edited.
  What was typed has reached `onChange` at each key all the same: what Escape leaves out is the commit, and with it the
  value of a field that reports only when it commits.
- **Read-only.** A field made read-only by `setReadOnly(true)` shows its value, takes focus and lets its text be
  selected, and reports no edit, submit or commit; `setReadOnly(false)` makes it editable again. What was typed and not
  yet reported (a date, a colour) is reported as the field becomes read-only, so it never shows a value it has not. It
  is drawn so that it does not look editable: on Qt Quick on the page's background colour instead of the input fill,
  keeping its border and focus ring; on the terminal, where no field has an input fill, as its text in place in the
  normal text colour, distinct from a disabled field's muted text.
- **A cut single-line text.** A single-line text input (not masked) and a date input's typed field that has neither the
  focus nor a selection and holds text wider than the room it has for it show the text from the start, cut at the end
  with an ellipsis, as a one-line text is, read-only or editable. The cut is only drawn: it is never written into the
  value, and the value, the accessible name and value, a probe's text, the selection and every event are those of the
  whole text. With the focus, or while a selection exists, the editor shows the text as it does otherwise. A text area
  wraps and is not cut.
- **Date inputs.** A graphical backend offers a calendar beside the typed date field, opening on
  the field's date or on today in the display zone. A day chosen produces the same text an edit
  would and reaches `onChange` the same way, so the field's text is the one source of the value.
  The terminal offers typed text only. A read-only date input shows no calendar. `setPattern(pattern)`, called once
  before the value and only for a pattern that is not empty, makes the field show its value with `formatDate` and
  read typed text with `parseDate`, ISO always being read too; the calendar writes its day in the same pattern.
- **Menus.** `createMenu(parent, style)` makes a bar of top-level entries (`MenuStyle::Bar`) or one
  button that opens the top level as a popup (`MenuStyle::Button`), whose trigger `setTrigger(MenuTrigger{label,
  icon, emphasis})` sets: the label is its text and accessible name; an icon-only trigger draws its
  icon from the theme's set, `more` as `⋯` when the set does not name it, and another icon the set
  does not name as the widget's accessible name, so a trigger is never blank. `setItems` replaces
  the whole tree of `MenuEntry{label, icon, keys, checked, enabled, items, separator, description, heading}`.
  `keys` is only shown beside the label; `checked` engaged shows a check mark that only `setItems`
  moves; an entry with `items` opens its submenu; a `separator` is a line between entries, never
  chosen or opened; a `description` is a muted line of help with its entry. `onActivate` receives
  the chosen entry's path, its index at each level from the top with separators counted, and only
  for an enabled entry without a submenu whose ancestors are all enabled.
- **Spans.** `TextWidget::setSpans` and `BannerWidget::setSpans` replace what the widget shows with runs, in order,
  in the widget's role or tone: a backend draws a `strong` run in its bold weight and a `mono` run in its monospace
  face, and every run's text as its characters. The mount calls `setSpans` in place of `setText` for a node that has
  spans. Both are pure, so a backend cannot drop the emphasis silently. What a probe and assistive technology read
  of such a widget is the runs' text joined (`spansText`).
- **Caption hint.** `setCaptionHint` shows a hint after the caption and its required mark, led by a middle dot, on
  the caption's line and in its face; the caption elides first when the line is short, and the hint is drawn only
  while the input shows a caption. A text refuses it.
- **Description and tone.** `setDescription` shows a line under the control, after the messages, and makes it the
  control's accessible description after the messages (`aria-describedby`). `setTone` evaluates the value without
  making it invalid: the control is outlined in the tone and the description drawn in the tone's colour instead of
  muted. A field with errors is drawn as `Err`, so errors and an evaluation share one outline, and only errors block.
  On the terminal, which draws no outline, an `err` or `warn` field's control row adds the `!` mark. A text takes
  neither: the mount never calls them on one, and every backend refuses them there (`std::logic_error`).
- **Required mark.** `setRequired(true)` marks a field that must be given. The mark follows the caption, on the
  caption's line, while the field draws one (`setCaption(label, true)`), so the control keeps the field's whole
  width; without a caption it sits beside the control. A required text's mark follows the end of its last line.
- **Key-values.** Each caption sits beside its value, or above it once `setCaptionPlacement(Above)` is called. `setCaptionWidth(units)` fixes the width of the caption column beside the values; without it the column is as wide as the widest caption, and a caption longer than the column wraps where the backend can and is cut with an ellipsis where it cannot. A
  toned value (`KeyValueItem::tone` other than `Neutral`) is drawn in the tone's colour and the strong weight, and a
  value with spans draws them as a text does; its accessible text is the runs' text joined. A caption beside its value is on
  the value's first line, whichever of the two wraps.
- **Text is characters.** Every setter's text is shown as the characters it holds: a backend never interprets a
  document's or a value's text as markup, so a name or a comment that holds `<b>` or `<a href=…>` shows those
  characters.
- Every setter takes UTF-8. **A setter called with the value the widget already shows changes
  nothing**: in particular a text input keeps its cursor, its selection and an input method's
  composition. A controlled input's re-assertion, or another renderer, may make such a call.
- **Input widgets are controlled.** A user's action changes what the widget shows, as the toolkit
  does by itself, and reports the request through the handler; the mount then shows what the
  application's slot says, in a turn posted after the request's flush, so a request the application
  refuses snaps back ([`view_tree.md`, "Controlled inputs"](view_tree.md#controlled-inputs)). A
  commit requests no value, so it is not followed by a re-assertion. A user's dismissal closes a
  dialog or drawer before `onDismiss` runs; one the application keeps open is opened again. A
  banner's dismissal changes nothing the banner shows. A splitter shows the sizes the user dragged
  to, and a collapsible section the state the user asked for, before the handler runs.
- **No setter calls a handler.** Setting a value, replacing options, items or rows, requesting a
  selection, opening or closing, collapsing — none of it is a user's doing, so none of it reaches
  `onChange`, `onToggle`, `onSelect`, `onSelectionChange` or any other handler. That covers what a
  widget does by itself in response to a setter: a Select re-marking its requested key after
  `setOptions`, a Table marking or unmarking a row that arrives or goes. A binding that writes back
  what the user typed therefore cannot loop.
- `setVisible(false)` hides the widget and everything inside it; `setEnabled(false)` stops input to
  the widget and everything inside it. **A widget inside a hidden, disabled or collapsed container,
  inside a closed dialog or drawer, or inside a closed collapsible section other than in its
  header, takes no input**, however deep it sits; it takes input again once every container around
  it is shown, enabled, expanded and open. A collapsed panel's own collapse control, and a closed
  section's own control and header, still work.
- **Banners.** A dismissal of a dismissible banner reaches `onDismiss` and leaves the banner shown:
  the application hides it. A banner or empty state with an empty action label shows no button.
- **Drop zones.** A drop is taken whole or refused whole: every file must have an accepted
  extension (compared without regard to case; no extensions accepts every file), and a zone that is
  not `multiple` refuses a drop of several files. A taken drop reaches `onDrop` with the paths in
  the order dropped.
- **Splitters.** `setSizes` with an empty list, or with one whose length differs from the number of
  panes, leaves each pane of a horizontal splitter to its own width sizing: `fixed(n)` is n units, `percent(n)` a
  share of the splitter's width (the handles not taken off first), `stretch(w)` shares what is left by weight, and
  `content` counts as `stretch(1)`, so panes that are all content, or all `stretch(1)`, share equally; a vertical
  splitter shares its height equally. Every pane's bounds (`minWidth`/`maxWidth`, or the heights for a vertical
  splitter) bound it on both frontends, a user's drag included, matching sizes or not. On the terminal a pane is at
  least one cell. Until the user drags, the shares are applied again whenever the splitter's size changes; after a drag
  the panes keep the sizes the user gave them. A user's drag reaches `onResize` with every pane's size once the
  user lets go.
- A widget's destructor detaches it from its parent and frees its native resources. The mount
  destroys children before parents.

## Handlers

- Handlers are handed over once (`setOnClick`, `setOnChange`, …); an empty one does nothing. The
  mount wraps each in `Runtime::widgetEvent`, so a backend calls them directly from its native
  event handler.
- **A handler may destroy its own widget.** Every backend keeps a handler alive for the duration
  of its own call — for example by calling a copy of it — as `RecordingBackend` does. A backend
  that calls the stored `std::function` in place frees the running closure when the handler
  destroys its widget.
- **No handler runs after its widget's destructor returns**, even for input that arrived before.
  A backend whose input can be delivered later than the event that caused it (a queued connection)
  drops what is still pending for a destroyed widget.
- A backend may assume a handler never throws, a drop's `accepts` predicate included: the mount
  catches and reports what one throws ([`view_tree.md`, "Callbacks"](view_tree.md#callbacks)).

## Containers

`ContainerWidget::moveChild(child, index)` removes `child` and inserts it before the child now at
`index`; an index past the end means last. **The child is moved, not recreated**: it keeps its
native state — properties, handlers, focus, selection, the text a user typed into it. A backend
whose toolkit can only remove and re-add a child must carry that state across. Only the mount
reorders children, and only through this.

`ContainerWidget::takeChild(child, index)` takes `child` from the container that holds it and puts it before the child
now at `index`. As with `moveChild`, the child and all it holds keep their native state, the text a user typed, the
scroll positions, the focus, the cursor and the selection included, and report nothing: **a field being edited is not
left, so it commits nothing.** A toolkit that takes the focus from a widget as its parent changes gives it back within
the call. Only where the focus cannot stay, as the new container is not shown, is the field left as at any other loss of
the focus. A component of the application is outside this promise: it may see its focus go and come back. Only the
mount calls it, for content that moves ([`view_tree.md`](view_tree.md)).

| Container | Children |
|---|---|
| `StackWidget` | In order along the axis fixed at creation, `setGap` apart; a row's or a column's natural length along the axis is the other children's lengths and the gaps plus, for its stretching children together, the weights' sum times the largest of their naturals per weight (`W * max(n / w)`, `n` within the child's bounds and at least its content minimum), so that each share is at least its child's natural; with one stretching child that is its natural. A row's width asked for without regard to its own width (`widthFreeNatural` on Qt Quick) follows the same rule; `setAlign` places them across the axis and `setJustify` the spare length along it. A wrapping row (`setWrap(true)`, called before its first child) fills lines in order: each shown child has a basis (a content child its natural width, a fixed child its amount, a stretch child its minimum width, no more than its natural width, else its natural width, each within its bounds and at most the row's width); a child starts a new line when its basis and a gap do not fit after those on the line (a line always holds one child; a child with no basis takes no gap and starts no line); on a line the stretch children share the spare width by weight, each stopping at its maximum, and a line with none places it by `justify`; a line is as tall as its tallest child, `align` places a child down it, and lines are a gap apart, the same step as between children; a child wider than the row sits alone at the row's width. Its natural width is its children's on one line, its natural height its lines' at the width it is given. A divided stack (`setDivided(true)`, called before its first child, never on a wrapping row) draws a 1 px rule in the theme's divider colour between each two shown children, centred in the gap, horizontal in a column and vertical in a row; the rule takes 1 px of its own, so a gap of 0 still separates the children. The terminal draws no rule: it would take a row of its own and double a list's height, and its lines are already apart |
| `GridWidget` | Row-major in `setColumns` equal columns (each `stretch(1)`; its natural width is the column count times its widest cell), or in `setTracks` columns sized by their tracks, `setGap` apart; `setSpan(child, n)` widens one, and a child spans 1 until told; `setAlign` places each cell's content in its row; `setMinColumnWidth(units)` shows `max(1, min(columns, floor((W + g) / (m * u + g) + 1e-6)))` columns, W the width inside the grid, g the gap, m the least width, u the unit and the epsilon keeping a width that exactly holds n columns at n; the natural width stays the full column count's, the natural height follows the columns shown at the width the grid was last laid out at, so a grid whose columns drop pushes its siblings down on both frontends |
| `PanelWidget` | A card unless the node names a surface: filled with the card scheme's surface, which its content inherits, with the card's border, radius and shadow; on a card it draws no shadow. Inside the frame, `setPadding` in; a collapsed panel hides its content, which takes no input. `setHeader`'s widget is not part of "its content" for this: it stays shown and usable while collapsed |
| `ScrollWidget` | One scrolled viewport, on the axis fixed at creation, that keeps the focused child visible. While its content does not fit and nothing inside takes the focus it is a focus stop itself, and the arrows, Page Up, Page Down, Home and End move it. In a tree, which is one focused child whatever row has the focus, the focused row must be brought into view |
| `SlotWidget` | Shown as they are; hosts a Switch case or a Tabs page. A scrollable slot (`setScrollable(true)`) shows a child that does not stretch in height at its natural height in a vertical viewport of its own height, which keeps the focused widget in view, and scrolls only while that child is taller than the slot (a slot whose content fits takes no input and, on the terminal, no focus); a child that stretches in height fills it, as in a slot that does not scroll, but is never shorter than its `minHeight` or, for a column that states none, than what its own children need at least (the sum, with the gaps, of the least height of each that stretches and the natural height of the others): while the slot is shorter than that and the other children together, the slot scrolls them at that height. The slot reads its shown child's height sizing itself. A Tabs page is a slot that fills the tabs node's page area (the mount lays it out `stretch` both ways), is scrollable, and pads its own content by the node's page inset inside its scroll |
| `TabsWidget` | `setInset(step)` makes the strip and its rule span the widget, starts the first tab that step in and, unless `setPageInset` is called, pads each page by it on every side with nothing else between the strip's rule and the page; the page slot does the padding, inside its own scroll, so a page that scrolls clips at the node's edges, its bar sits there and a bleeding child reaches them; `setPageInset(step)` (the mount calls it once, only when the view gives a page inset, which may be 0) pads each page by its own step in place of the inset's; `setStripSurface(name)` draws the strip, and nothing else, on that surface across the widget (the mount calls each once, only for a nonzero step and a nonempty name). Page slots in the order first shown; the mount keeps exactly the selected page's slot visible, and `setSelected` moves the bar's highlight only |
| `DialogWidget` | The overlay's content; a focus trap while open, which `focus()` of a widget behind it does not leave; a closed dialog shows nothing and takes no input, its children included. `footer()` is a container the overlay owns and lays out after its content, showing nothing while it is empty; the mount puts the overlay's actions there. A `DrawerWidget` has the same footer. `setSheet(true)` draws the dialog as a sheet that fills the window, square, with a head holding a dismiss control (`setDismissLabel`, "Close" by default) before the title, which dismisses exactly as Escape does; a press outside is not possible. A sheet keeps every rule of the dialog, and changing it while open keeps the content and its state. The sheet's dismiss control is drawn as a ghost button (its label in the accent). On Qt Quick a modal dialog or drawer dims the window behind it with `color.scrim`; a sheet fills the window and draws none, and the terminal draws none |
| `TableWidget` | Rows, each a horizontal stack of cells in column order; `setSelectColumn(true)` once, before any row, for a table that draws its selection as check boxes; `setRowKey(row, key)` once per row, right after it is built, then `setRowHeading(row)` for a heading row, whose one cell spans every column and the select column, then `setRowTone(row, tone)` for a toned row and `setRowLabel(row, label)` for a named one, and again on every change; `setRowSpans(row, spans)` for a row with spans, once the change's rows are placed, in any order relative to tone and label. A hidden cell keeps its column: the cells after it stay under their own headers |

**Spacing.** `setGap` and `setPadding` take a spacing step, 0 to `kMaxSpacingStep` (5); the mount clamps a document's
value with `spacingStep`, so a backend never sees another. Each backend maps a step to its own distance: the theme's
`space.<step>` in px on Qt Quick, cells by axis on the terminal.

**Button emphasis.** `ButtonWidget::setEmphasis(ButtonEmphasis)` takes `Normal`, `Primary`, `Danger`, `Ghost` or
`DangerOutline`; the mount calls it only for another value than `Normal`, so a document without the `emphasis` key
(`normal`, `primary`, `danger`, `ghost`, `dangerOutline`) records nothing new. `DangerOutline` is a destructive action
that is not the screen's main one: Qt Quick draws it as a normal button (the control surface's fill, `color.controlSurface`, and a 1 px border in `color.controlBorder`) with the
border in `color.err.border` and the label in the error colour, and the terminal in the error colour and not bold,
which keeps it apart from both `Danger` and `Normal`. Qt Quick fills a primary button in the accent and a danger one in the error
colour, and draws a ghost button with its label in the accent, no border or fill, minimal padding, and a faint tint in `color.hover` on hover or press
— for an action embedded in other content (a table row's remove, a disclosure chevron) where full button chrome would
read as a second control beside it rather than part of it. The terminal draws `Primary`/`Danger` bold, a danger one
in the error colour, and falls back to `Normal`'s plain style for `Ghost`.

**Badge style.** `BadgeWidget::setStyle(BadgeStyle::Outline)` draws a badge outlined: the surface's fill with the
tone's outline colour as border and its colour as text, where a filled one is drawn in the tone's fill. A red outline then means one thing
(STAT) and a red fill another (out of specification). `BadgeStyle::Quiet` draws the surface's fill with the control
border and the muted text colour whatever the tone (the tone colours only an icon): the low-key label beside outlined
ones, such as the routine priority. The terminal draws an outline or quiet badge as `(text)`, a filled one as `[text]`.

**Shape, size and mono.** `ButtonWidget::setShape`, `BadgeWidget::setShape(ControlShape::Round)` draw a control with
corners of half its height, at least as wide as it is tall: a circle for a short label, a stadium for a longer one, and
the surface it sits on is drawn in that shape too. `ButtonWidget::setShape(ControlShape::Square)` draws a button for a
glyph: the theme's corners, no least width, little side padding, at least as wide as tall and a strong caption at the
body size; a badge takes no `Square`. `ButtonWidget::setSize(ButtonSize::Small)` makes a push button
compact: the least side padding, a strong label in the small type step, and the theme's small button height (`button.smallHeight`, above or below the control height; the control height without it). A round button is never drawn taller than it is wide: placed narrower than its height, its surface and rings are a circle of its width, centred, while the widget keeps its height and touch area. `setMono(true)` on a
button or a badge draws the label in the `mono` text role's face. The mount calls each once, and only for the
non-default value. The terminal has no corners and only one face, so a round shape and `mono` draw nothing there; a small
or square push button is `[S1]` where a normal one is `[ S1 ]`. `ButtonWidget::setWeight(int)` draws the caption at a
weight, 1 to 1000, in place of the weight the theme gives it (`font.weight.button` for a strong caption, normal
otherwise); the mount calls it once, only for a nonzero weight. A backend with no weights draws a weight of 600 or
more bold and a lighter one plain, whatever the emphasis does by default.

**Button style and selection.** `ButtonWidget::setStyle(ButtonStyle)` makes a button an entry of a list (`Item`): it
behaves as a push button (activation, enablement, tooltip, hover) and is drawn as a line, as wide as its line, its
label at the start and unframed. The mount calls it once, only for `Item`. `setSelected(bool)` marks an item as the
current entry, or a push button as pressed in (a well picked on a plate), or clears the mark; the mount calls it for
either style, only when `selected` is bound or `true`, and a new button is a push button and not selected. Qt Quick
tints the current item in `color.selection` with an accent bar at its leading edge, and draws a selected push button with its frame
and size unchanged, a 2 px accent ring outside its border and, unless it is filled (primary, danger), the item's
accent tint, so selection reads apart from focus, whose border sits inside; assistive technology hears a selected push
button as checked. The terminal draws an item, and a push button's caption inside its brackets, in the list's
selected-item style.

An item may hold content: `ButtonWidget::content()` is a container the button owns, asked for only when an item has
content, as an overlay's `footer()` is asked for only when an action bar mounts. The button draws it as the entry in
place of its label, which stays its accessible name and is not drawn, and it stays one button: one focus stop, one
activation, one current mark across all its lines. A click anywhere on the content activates the button: its
widgets take no input of their own, which the loader guarantees for documents. Qt Quick puts the content inside the
`Button`, whose background and bar span its height; the terminal paints the item's line style across every row and
the content over it, its cells keeping that background; RecordingBackend makes a `Column` child of
the button, and its `click` on a widget inside an entry's content clicks the entry.

**The cross axis.** A child sized `content` fills its container across the container's axis; `fixed(n)` gets `n`
units, at most the space there is; `stretch` is unchanged. In a column every content child is as wide as the column,
in a row as tall as the row; a grid cell, and the content of a panel, scroll area, slot, tab page, dialog or drawer,
fills its width. A kind whose width is its label (a button, a badge, a checkbox) fills the line but draws at its
natural width at the line's start, on Qt Quick as on the terminal. Along the axis a stack packs its children at the
start, `setGap` apart; only a `stretch` child takes spare length, so a `stretch` child of a column takes the column's
spare height, and a stretching scroll above a bar keeps the bar at the column's end. In a row or a column the
`stretch` children (and a content-sized spacer, which counts as `stretch(1)` with no natural length) share the length
the other children and the gaps leave **by weight, from zero**: two children of weight 1 are equal whatever their
content. A share outside its child's bounds is frozen at the bound and the rest is shared again by weight among the
others: each pass shares the open length by weight and clamps; when the clamping added length in total the children
raised to their minimum are frozen, when it removed length the children cut to their maximum are, and when it
changed nothing every child is. Three `stretch(1)` children in 90 units, the first with a minimum of 50, are 50, 20
and 20. Minimums that together exceed the length overflow the stack. Panels, collapsibles, scroll areas, slots, tab
pages, dialogs and drawers share their height among their own stretch-height children by the same rule. A content-sized splitter keeps each pane at its own
size until the user drags. A splitter's panes are sized by the splitter, not by this rule. A panel's or a collapsible's content starts under its
header whatever the panel's height; only a stretching child takes the spare height.

**Table cells.** A table draws a 1 px rule under each row in `color.divider` on Qt Quick. A table sizes and places its cells itself. On Qt Quick a cell is inset by `table.cellPaddingX` and `table.cellPaddingY`, and the header's labels with it; the padding is added to a column's declared width on both sides (a `fixed(n)` column is `n` units plus twice the inset, a content column its widest cell plus twice the inset), so it never takes room from the content; the terminal keeps one column between cells, no vertical padding and no inset in a column's width. A cell fills its column's width, except a kind whose
width is its label (a badge, a check box, a push button), which draws at its natural width, at most the column's, at
the column's start, centre or end, as `TableColumn::align` says. A badge placed narrower than its natural width elides
its text with an ellipsis and keeps its fill, border, padding, icon and remove control; its accessible name stays the
full text and the full text is its tooltip unless the node gives one. Below its padding plus one character and the
ellipsis the label is empty and the frame stays. A badge elides only in a table cell: anywhere else it is never
narrower than its natural width. The column's `align` also places the text of a text cell and of a text
input cell (where the frontend can align an input's text), and the header's label; a container cell fills its
column and places its own content. Every cell keeps its own height and is placed down its row by its column's
`valign`: at the top, centred (the default; rounded down on the terminal) or at the bottom, or, for `Stretch`, at
the row's whole height. No column is squeezed below its header: a content column is at
least its header, a stretch column never less than its header (or, with `shrink`, its floor), and a fixed column
keeps its width (a fixed column narrower than its header cuts the header). A hidden cell widens no column.

A stretch column starts from its content, as a CSS table does, with an ellipsis where CSS overflows. It has a natural
width `n` (the larger of its header and its widest shown cell), a least width `l` (`n` in a column that does not wrap;
in one that wraps, the larger of its header and its cells' least widths, a text cell's being its widest word) and a floor
`f` (its header, or with `shrink` a few characters: 8 units on Qt Quick, `min(header, 4)` cells on the terminal). With
`L` the width left after the fixed and content columns and the gutter or lead, the stretch columns are:
1. `L >= sum(n)`: each `n` plus its weighted share of the spare `L - sum(n)`; a weight shares only the spare.
2. `sum(l) <= L < sum(n)`: each `l` plus the share `(n - l) * (L - sum(l)) / (sum(n) - sum(l))` of the room between its
   widths; only a column with `n > l` narrows, and weights take no part.
3. `sum(f) <= L < sum(l)`: each starts at `l`, and the deficit is taken from the columns with `shrink`, last first, each
   down to `f`, then from the other stretch columns in the same order.
4. `L < sum(f)`: each at `f`. Qt Quick then scrolls sideways once the columns are 1 px or more wider than the table;
   the terminal takes the overflow from every column, last first, and cuts at the table's edge.

The steps meet without a jump, so no column narrows as the table widens, and in steps 1 to 3 the stretch columns add up
to `L` exactly. A table with one stretch column gives it `L`. The widths follow the shown rows: a filter, a page
or a toggle that changes them moves the stretch columns, as it moves the content columns. Proportions that ignore the
content cannot be said, and a literal `percent` table column is refused. The terminal cannot wrap, so a text
cell its column cuts ends in an ellipsis in its last cell, on each line (on one joined line in a column that does not wrap);
its least width is the widest word of a text cell in a wrapping column and the natural width of any other cell, so the
terminal never narrows a container's text, which Qt Quick does. A table over a `TableSource` realizes only the rows and
columns in or near view, and the mount lays its columns out (`setColumnWindow`) by the same rules, in the backend's
measure (`tableMeasure`) with each column's padding in every width. A fixed column keeps its width, as does a column
whose width the user set; a content column is as wide as the larger of its header and its widest cell measured (the backend's estimate until either is measured), which only grows once measured. A stretch column's
`n` is the larger of its header and the widest cell measured so far: a windowed table cannot see the rows it has not
realized, so measures only accumulate, and a change of the shown rows can only grow `n`, which is the source-path reading
of "the widths follow the shown rows". Its `l` is `n` in a column that does not wrap and, in one that wraps, the larger
of its header and the widest least width a cell reported (`ColumnMeasure::least`); its `f` is its header, or with
`shrink` `tableMeasure().shrinkFloor` (8 units on Qt Quick, 4 cells and the gap on the terminal), never above its
header. `L` is the horizontal viewport the backend reports (`setOnHorizontalRange`, which leaves out the select column,
the row mark and the menu's room) less the widths of the other visible columns. The mount computes the stretch widths
whenever `L` or a measure changes, so they narrow as well as widen; a table whose viewport is not reported yet keeps a
stretch column at the estimate. A backend reports each column's header (again when a sort mark or a font changes it)
and each shown cell's natural and least width through `setOnColumnMeasured`; the mount keeps the largest of each. A
table whose columns are wider than the
table scrolls sideways on Qt Quick, with a bar that shows while it can; on the terminal the columns past its edge are cut and cannot be reached.

**Content that does not fit.** A container does not shrink its children on its own: whether a text elides or a row
wraps is the document's choice (`wrap`, `minWidth`, a stretch). A container's minimum width is its content's: a stack
or a panel is never laid out narrower than its padding and its children's minimums, so a row of content-sized children
that cannot fit raises its column's minimum, and so on up to the first container whose width its parent does not
choose (a page, a splitter's pane, a window root). A document's `minWidth` wins. A single-line input elides like a
one-line text while it has neither the focus nor a selection. A child sized by a `percent` is placed as a fixed child is, on both
frontends: a stack's or a panel's content minimum raises it; only a `stretch` sibling takes the spare width, and in a row with none `justify` packs a percent child as it packs a
fixed one. A percent child adds its natural width to its row's natural width, never its share, so the share a row hands
out does not depend on the row's own natural width. A table, a scroll and every leaf take
their own overflow; a table's cells are placed at their column's width and do not raise it. A badge's minimum is its
natural width, so a stack or a panel that holds one is raised with it, on the terminal as on Qt Quick, whether the badge
is sized `fixed` or `percent`; on a frontend that wraps text, a text that wraps, and a key-value's value, are never laid
out narrower than their widest unbreakable segment, so a stack or a panel that holds one is raised with it, as with a
badge; a one-line text, which elides, has no such minimum. The terminal does not wrap a text: it cuts each line at its
width and keeps no minimum for it. A push button's minimum is its natural width too (a list item, a select, an input and a
menu trigger have none), so a stretch push button gives up share before it gives up its label; only a table cell, which is not raised, is placed narrower. On the terminal the minimum
reaches along a row through the stack's gaps and padding, and across a column and through a panel's frame and padding; a
stack that holds no badge has none, and a table row, which its table places, has none. A page (a slot) whose
content cannot be narrower than it scrolls sideways when it is scrollable, and a scrolling vertical `scroll` does too.
A frontend that can says so, once per container while it is mounted, when a container that is shown and sized holds
content wider than itself by 2 px or more (a smaller shortfall is layout rounding); Qt Quick writes it as a warning of
the `morph.layout` category. The terminal cuts the content at the container's edge and says nothing: it has no
diagnostics channel that does not draw over the screen.

**Text alignment.** `TextWidget::setAlign(TextAlign)` places each line of a text within the text's own width at its
start, centre or end; a line is measured on its own, so a wrapped or multi-line text aligns every line. A text as wide
as its content shows no difference. Under a right-to-left layout `Start` and `End` swap. A required text's mark
follows the end of its last line where that line is drawn. A text that was told an alignment, `Start` included, keeps
it in a table or grid cell: the track's `align` no longer places the text, and the cell is given the track's whole
width so that the text's lines are placed by the text. A text told none is placed by its track as before.

**Alignment.** All of the above is the default, `Align::Stretch` and `Justify::Start`; the mount calls `setAlign` and
`setJustify` only for another value, as it does `setEmphasis`, so a screen that says nothing of alignment records
nothing new. `StackWidget::setAlign(Align)` places every child across the axis, and a child's `alignSelf` (in its
`LayoutHints`) places that child instead: under `Start`, `Center` or `End` a content child keeps its own extent across
(a text is one line tall in a row, its natural width in a column) and sits at the start, centred (rounded down on the
terminal) or at the end; a `fixed` or `stretch` child keeps its extent, clamped into its bounds, and is placed the
same way, so a `stretch` card with `maxWidth: 44` in a 70-unit column under `Center` is 44 units wide with 13 either
side. `StackWidget::setJustify(Justify)` places the spare length along the axis while no shown child stretches (one
that stretches takes it all): packed at the start, centred, at the end, or for `Between` in equal gaps, each at least
`setGap`'s, the first child at the start and the last at the end. `GridWidget::setAlign` places each cell's content
vertically in its row as a row places its children; a grid's columns are sized by their count or tracks, so it has no
`setJustify`. `GridWidget::setTracks` sizes each column as a stack sizes its children: fixed tracks their amount,
content tracks their widest cell that spans only them, and stretch tracks what is left, by weight; a spanning cell
covers its tracks and the gaps between them and sizes none. Across its track a cell sits as across a table column
with that `align`: a text's text and a label-width cell (a badge, a check box, a push button) at its natural width at
the start, centre or end, a spanning cell by its first track, and a container cell fills the track.

**Bounds.** A bound clamps the extent the sizing rule gives, in backend units. Along a stack's axis a `stretch`
child's share stops at its maximum and the rest goes to the other `stretch` children; a content or fixed child takes
at least its minimum and at most its maximum; a stack whose minimums do not fit overflows and clips, as a fixed
child does. Across, a child its maximum stops from filling is placed by its alignment, at the start by default: a card sized `stretch` with
`maxWidth: 44` in a 70-unit column is 44 units wide, on both backends.

## Interfaces

| Interface | Setters | Handlers |
|---|---|---|
| `Widget` | `setVisible`, `setEnabled`, `setLayout(LayoutHints)`, `setDragKey(optional<Key>)`, `setAccessibleName`, `setAccessibleRole`, `setTestId`, `setTooltip`, `setSurface` (may be called again, and restyles the widget and everything inside it; empty is the theme's default), `focus()` | `setDropTarget(accepts, onDrop, positions)` (`setDropHandler(accepts, onDrop)` for a target that takes a drop onto itself only), `setKeys(chords, onChord)` (the chord pressed) |
| `ContainerWidget` | `moveChild(child, index)`, `takeChild(child, index)` | — |
| `FieldWidget` (base of Text and the seven inputs) | `setReadOnly`, `setRequired`, `setErrors(messages)`, `setStale`, `setDescription`, `setCaptionHint`, `setTone` (a text refuses `setDescription` and `setCaptionHint`; its tone is its colour, whatever its role) | — |
| `TextWidget` | `setText`, `setRole`, `setSpans`, `setAlign(TextAlign)` (once, only when the document gives an alignment) | — |
| `ButtonWidget` | `setLabel`, `setEmphasis`, `setIcon` (once, for a button with an icon), `setStyle` (once, for an item), `setShape`, `setSize`, `setMono` (each once, only for a non-default value), `setSelected`, `content()` (an item's content, asked for only when it has some) | `setOnClick` (Enter, Space or a click) |
| `TextInputWidget` | `setText` (with the text shown, it keeps the cursor), `setCursor(offset)` (moves the cursor to a byte offset, clamped to the text's end, and an offset inside a UTF-8 sequence back to the start of that code point (a "character" in this contract is a code point); it clears the selection, runs no handler, and neither moves focus nor scrolls), `revealCursor()` (scrolls the scrolling containers around the field so that the cursor's line is in view; best effort, the default does nothing, and `Mounted::placeCursor` calls it after focusing: on Qt Quick it reaches a `Scroll` or a scrolling `Slot` around a multi-line field; on the terminal, a vertical `Scroll` or scrolling `Slot`, which follow focus to the field as a whole and are then moved to the cursor's line; a single-line field has no line to reveal and does nothing; a scroll the toolkit hosts outside these containers is not reached), `setPlaceholder`, `setUnit` (the unit shown, muted, at the trailing edge inside the field; single-line and password only), `setPrefix` (the prefix shown, muted, at the leading edge inside the field, after the icon, and announced before the field's description; single-line and password only), `setMono` (once, only for `true`: the text and the placeholder in the `mono` role's face), `setWrap` (once, only for `false` and only on a multiline input: a line longer than the field stays whole and the field scrolls sideways; the terminal shows each line as written and draws nothing new), `setAlign` (once, only for `Center` or `End`; single-line and password only: where the text sits; `End` draws digits at one width each), `setDecimals` (a number's entry places, for a backend or kit to read; single-line and password only), `setIcon` (an icon of the theme's icon set, drawn at the leading edge; single-line and password only, called once), `setCaption(label, shown)` (the field's label, and whether the input draws it as a visible caption above its control), `setEmphasis` (once, only for `Prominent`: drawn as the focal control, on Qt Quick larger and outlined in the accent, on the terminal bold) | `setOnChange` (the whole new text after each user edit), `setOnSubmit` (Enter in single-line mode), `setOnCommit` (Enter, before the submit, or focus leaving the field after an edit) |
| `CheckboxWidget` | `setLabel`, `setChecked` | `setOnToggle(bool)` |
| `SelectWidget` | `setOptions`, `setSelected(optional<Key>)`, `setSearch`, `setMultiple`, `setChosen(vector<Key>)`, `setChosenLabels`, `setCaption(label, shown)`; a dropdown's list opens under the field, at the field's start when it fits in the window, else ending at the field's end, and always inside the window | `setOnSelect(Key)`, `setOnChosen(vector<Key>)`, `setOnSearch(text)`, `setOnOpen()` (optional, see below) |
| `MenuWidget` | `setItems(entries)`, `setTrigger(MenuTrigger{label, icon, emphasis})` (a button-style menu's); a popup opens under its control, at the control's start when it fits in the window, else ending at the control's end, and always inside the window | `setOnActivate(path)` |
| `StackWidget` | `setGap`, `setAlign(Align)`, `setJustify(Justify)`, `setWrap(bool)`, `setDivided(bool)`, `setPadding(Padding)` (the vertical step above and below, the horizontal step at the sides; once, before any child, only for a padded stack; the stack's natural size includes the inset), `setActionRow()` (only for a row of actions, once before the first child: an overlay's footer actions and an `actionBar`; a backend that reads the theme's `actions.gap` spaces the children by it while it is above 0, in place of `gap`, which is spacing step 2; the terminal reads no dimension and keeps `gap`; a table's row view ignores it), `setHeadBar(bool)` (any time, default false; the shell frame sets it true on its top bar while expanded and false while compact: a backend that reads `head.paddingY` then draws the bar's gap, the space above and below its line, as that token when it is above 0; the terminal and a table's row view ignore it), `setPassesBleed(bool)` (only with true, once before the first child, for the column the interpreter inserts around a list of nodes: a child of the stack that bleeds reaches past the padding of the stack's own container, a panel's or a tab page's, as if the child were that container's; a table's row view ignores it), `setSelected(bool)` (only for a stack that gives `selected`, at mount and on every change: while true the stack draws the accent's 3 px bar at its leading edge, down its height, over its surface and under its children, inside its leading padding; the first call, possibly false, marks the stack selectable, so a backend that reserves room for the bar reserves it from then on whether or not the stack is selected; a table's row view takes the call as a no-op) | — |
| `GridWidget` | `setColumns` (at least one), `setTracks(tracks)` (at least one, in place of `setColumns`), `setMinColumnWidth(units)` (once, before any child, only for a grid without tracks that gives a least width), `setGap`, `setSpan(child, span)`, `setAlign(Align)` | — |
| `SpacerWidget` | — | — |
| `PanelWidget` | `setTitle`, `setHeader(Widget&)` (shown beside the title, called at most once), `setPadding`, `setCollapsible`, `setCollapsed` | `setOnToggle(collapsed)`, with the state the user asked for |
| `ScrollWidget` | — | — |
| `SlotWidget` | `setScrollable(scrollable)` (a new slot does not scroll) | — |
| `TabsWidget` | `setTabs(labels)` (may be called again; a call with the same number of labels replaces the captions and keeps the highlight, the shown page and the keyboard focus), `setSelected(index)` (past the last highlights none), `setBarShown(shown)` (whether the strip of tab buttons is drawn; the selected page shows either way, and a new tabs widget shows its strip), `setMoreLabel(label)` (the label of the menu that holds the tabs that do not fit in the bar; a frontend that does not draw one stores it) | `setOnSelect(index)` |
| `DialogWidget` | `setOpen`, `setTitle`, `setDescription` (a line under the title in the head, not scrolled with the content, and the overlay's accessible description), `setDescriptionSpans` (the same line as runs, called in place of `setDescription`), `footer()`, `setSheet`, `setDismissLabel`, `setHeadNote` (a muted note on the title's row, trailing), `setFooterNote` (a muted note leading in the footer's row; the footer shows while it is not empty), `setCloseButton` (a dismiss control on the title's row, labelled by `setDismissLabel`; a `DrawerWidget` has the same four) (called only when the document binds or sets them) | `setOnDismiss` (Esc on the TUI), for an open dialog, which the dismissal closes first |
| `ToastWidget` | `show(text, tone)` (one call: shows the message, announces it, and restarts the dismiss interval regardless of whether the toast is already on-screen, unless the pointer is over the toast, which holds it) | — |
| `BusyWidget` | `setActive`, `setLabel` | — |
| `TableWidget` | `setColumns(vector<TableColumn>)`, `setShowHeader(bool)` (whether the header row is drawn), `setSelectionMode`, `setRowKey(row, key)`, `setRowTone(row, optional<Tone>)` (after `setRowKey`, and on every change), `setRowMarks(row, RowMarks)` (after `setRowKey` for a row whose look carries marks, and on every change: `unmatched` draws the row muted, `busy` with the theme's busy mark, `locked` with its locked mark, and `tooltip` is the row's tooltip, over its own; a busy or locked row whose `tooltip` is empty says why on hover, "Saving this row" or "Locked by another user"; `RowMarks{}` draws an unmarked row; default: ignored), `setSelection(keys)`, `setSelectColumn(bool)`, `setSelectAllLabel(text)`, `setRowLabel(row, text)`, `setRowHeading(row)` (once, after `setRowKey`: the row is never marked, reported or activated), `setRowSummary(row)` (once, after `setRowKey`: a summary row, drawn on `color.table.summary` and never selected or activated; default: ignored), `setRowSpans(row, vector<RowSpan>)` (after `setRowKey`, and on every change; the spans are resolved ([Row spans](view_tree.md#row-spans)), so once a change settles a backend is told none out of range, overlapping, past the last row or on a heading; while it settles it may see one, so it derives coverage at layout or paint time from the rows' current order, never at this call, and clips a span that runs past its last row or onto a heading; a call with an empty list clears the row's), `setExistingKeys(keys)` (every key, in row order, while the rows are windowed; none once every row is realized again, told once as the table falls back below its threshold and not again while it stays there), `setPassiveKeys(keys)` (right after every `setExistingKeys` for a table over `rows`: every heading key, realized or not, replacing the keys told before, and none with the empty `setExistingKeys`; never for a table over a `TableSource`; default: ignored), `setSort(vector<TableSort>)` (the sort chain, most significant first: each key's header draws `sortMarkText(direction, place, count)` after its label — ` ▲` or ` ▼`, and with two or more keys its place from 1, ` ▲2` — and carries `sortDescription` as its accessible description, `sorted ascending` or, with two or more keys, `sorted ascending, key 2 of 3`; a header not in the chain draws no mark and has no description; only for a table with a sortable column), `setMenu(entries, onChoose)` (only for a table with menus: a header's menu opens on a right click on it, or `Shift+F10` or the context-menu key with it focused, and the table's menu, `entries(nullopt)`, from a `⋯` at the header row's trailing end named `Table options`, which keeps room of its own so that it covers no header or filter button; a menu opened from the keyboard is used from the keyboard, and Escape closes it however it was opened; the entries are asked for each time a menu opens; default: no menus), `setCellMenu(entries(row, column), chosen(row, column, path))` (pure: a right click, a long press, or `Shift+F10` or the context-menu key on the focused cell opens the cell's menu at the cell; first the row becomes the selection alone, reported as `Replace`, when it is not selected, a selected row keeping the selection; then `entries` is asked, which focuses the cell (`setFocusCell`) when it is not focused, and the menu shows what it returned; a choice calls `chosen` with the cell and the entry's path, never for a separator, a heading, a disabled entry or one with a submenu; while the table has the focus, a key it does not take itself that is one of the chords `setCellMenuKeys(chords)` gave asks for the focused cell's entries and is matched against their `keys` at every level, the first enabled entry without a submenu whose chord it is running as if chosen and the key stopping there; any other key asks for nothing; default for `setCellMenuKeys`: ignored, and then no key runs an entry), `setVisibleColumns(columns)` (the arrangement's visible columns in layout order, for a table over a `TableSource`, once built and on every change; the places a move and a group count in; untold, every column in its own order; default: ignored), `setFiltered(columns)` (each filterable column's header draws a filter button, filled for these columns, whose headers are then named `{label}, filtered`; default: ignored), `setColumnGroups(vector<TableColumnGroup>)` (a row over the headers: each group's label over the visible places `first` to `first + count - 1`, with its own filter button, filled while `filtered`; empty draws no row; default: ignored), `setBands(vector<BandRun>)` (the header bands above the column headers and a group row, outermost level first; empty draws none; default: ignored), `setStatus(TableStatus)` (the status line: counts, a failed fetch's or level's state with Retry when it offers it, what stands while its cause lasts (`standing`) with its entries, and the latest message with its entries; each entry is drawn as a button with its label, which `setOnStatusEntry` reports by id; one not `shown` takes no space; default: ignored), `setSelectionView(except)` (every row but these keys is marked, rows the backend does not hold included, until the next `setSelection`; in that state a `Ctrl`+click reports `Extend` and keeps the view, and a plain click, a `Shift`+click and Ctrl+A end it, as [Selection by key](#selection-by-key) says; default: ignored, which only a backend without `setOnSelectAll` may keep), `setCellLoad(row, column, CellLoad)` (after `setRowKey` and on every change, for a table over a `TableSource`: `Unloaded` a placeholder of a fixed width in the column's alignment, `Failed` an error mark of that width, over the cell's content, neither widening the column; default: ignored), `setCellAccent(row, column, CellAccent)` (after `setRowKey`, on every change, and whenever a cell is attached to a row at a column, for a table over a `TableSource`: `tone` tints the cell with the theme's tone surface under its selection and focus marks; `tooltip` shows on hover after the theme's delay and on keyboard focus at once, is the cell's accessible description and draws the theme's "more here" mark; `invalid` draws the theme's error mark in place of the cell's text; `detail` draws the "more here" mark for a detail not fetched yet; a cell no call names has no accent; default: ignored), `setOnCellDetail(handler(key, column))` (called when the tooltip of a cell whose accent has `detail` would show: on hover after the theme's delay, or when the cell takes the keyboard focus; the mount fetches the detail once per record the row holds and sets the accent again with it as the tooltip, so a backend may call it again for the same cell; a cell that offers its detail anew, after its row took another record, is asked for again on the next hover or focus, and a terminal, having no hover, calls it on focus and again while the focus stays on a cell that offers its detail anew; default: ignored); a column's `unit` (in `setColumns`) is drawn after its label, as `headerText` writes it ("Mass [kg]") or on a second, muted line, and the header's accessible name is `headerAccessibleName` ("Mass, kg"); for a table over a `TableSource`, each default to nothing: `setColumnWindow(columns, offsets, widths, totalWidth, pinned)` (the columns the mount realizes, pinned first, with their offsets and widths and the full width; the header shows these only), `setHorizontalOffset(x)` (anchoring: the scroll moves without a report), `setFocusCell(viewRow, column)` (marks the cell and scrolls it into view), `setFocusRow(viewRow)` (rows were added, removed or hidden before the focused row while it was out of view: the mark moves to `viewRow` in its column, and nothing scrolls), `setCounts(optional rows, columns)` (rows nothing under a lower bound), `scrollToRow(viewRow)`, `setHighlightedRow(optional viewRow)`, `setCellColumn(row, cell, optional column)` (places a cell; nothing pools it: not drawn, no place, its column blank; a backend places cells by this call, never by their order in the row), `setRowIndex(row, viewRow)` (a realized row's view index, once it is realized and whenever it changes; the focused row stays realized outside `setRealizedWindow`'s range, so a backend places each row by its index; `setRealizedWindow` names the contiguous range only; it is told to every source table after each pass, one that realizes every row, a document's `rows` table below its threshold, as `(0, count, count)`, since a backend takes the view's count from it), `tableMeasure()` (the backend's horizontal measure: one `Sizing` unit, one monospace character, a content column's starting width, the padding a column takes beyond its content, added to a fixed or user width, and the narrowest a `shrink` column goes, padding included, in the measure its scroll, viewport, measured widths and `setColumnWindow` use; default 1, 1, 100, 0, 8) | `setOnSelectionChange(keys, SelectionChange)`, `setOnActivate(Key)` (Enter or a double click), `setOnVisibleRangeChanged(first, count)` (the rows wanted next as the user scrolls; default: ignored, and then the mount never dewindows a row), `setOnSort(column, HeaderClick)` (a click on a sortable column's header, or Enter or Space on it where the header takes focus, `Plain`; a `Shift`+click, `Shift+Enter` or `Shift+Space`, `Shift`; the index counts the columns `setColumns` gave, which the select column is not one of; another header reports nothing), `setOnColumnMove(column, position)` (dragging a header onto another, or `Ctrl+Shift+Left` and `Ctrl+Shift+Right` on a focused header, with the column's new visible place; a backend that draws no drag reports the keys only; default: ignored), `setOnColumnResize(column, optional units)` (only for a table whose columns resize: dragging a header's trailing edge, its width in `Sizing` units, and a double click on the edge none; a backend that draws no edge ignores it), `setOnFilter(column)` (a filterable column's filter button), `setOnGroupFilter(group)` (a group's filter button), `setOnCopy()` (`Ctrl+C` on the focused table), each defaulting to nothing, `setOnRetry()` (the status line's Retry; default: ignored), `setOnStatusEntry(id)` (a status line entry chosen, by its id; default: ignored), and for a `TableSource` table `setOnHorizontalRange(scrollX, viewport)`, `setOnColumnMeasured(column, ColumnMeasure{header, natural, least})`, `setOnFocusMove(FocusMove)`, `setOnSelectRange(anchorRow, focusRow, SelectionChange)`; and for an editable table,
each defaulting to nothing: `setOnText(text)` (printable text typed while a cell has focus and no editor is open),
`setOnCellClick(viewRow, column, doubleClick)` (a click on a cell, `false`; the second click of a double click calls it
again with `true`), `setOnFocusOut()` (focus moved to a widget outside the table, its cell editor and its popups: focus in a popup a
widget inside the table opened, a dropdown's list or a date picker, is not focus out, though the popup is drawn
outside the table),
`setCellEditor(row, column, editor)` (draws `editor`, a child of `row`, over the cell's area in place of its content,
and null draws the cell again; an editor that holds the focus when it closes gives it back to the table), `setCellMarks(row, column, CellMarks)` (after `setRowKey`, on every change, and
whenever a cell is attached to a row at a column: `readOnly` the theme's read-only cell surface, `modified` its
modified mark, `error` its error mark, `stale` and `muted` the stale and muted looks; a cell no call names has none)
and `setRowModified(row, bool)` (the row header's modified mark), `setCellSelection(optional<array<size_t, 4>>)`
(`{firstRow, rowCount, firstPosition, positionCount}` in view rows and visible places, the places of the layout and
not indices into the columns; empty draws none; it never calls the handler) and `setOnCellSelect(anchorRow,
anchorPosition, focusRow, focusPosition)` (the table selects cells: it draws no row selection and reports no
`onSelectionChange`; a drag from cell to cell, a `Shift`+click from the focused cell, a click on a row's header (anchor
`(row, 0)`, focus `(row, last position)`) and a column header's selection gesture (anchor `(0, position)`, focus
`(last row, position)`) report the rectangle; `Shift` with an arrow and `Ctrl+A` are the table's own chords, declared
with `setKeys`). The terminal marks the rows a rectangle spans with `*` in the gutter, as it marks selected rows, and
draws no column of it; a click in a row's gutter selects the row's cells and a `Ctrl`+click on a header the column's.
Qt Quick draws the rectangle over the cells it spans and gives each row a header, a leading strip before the first
column, whose click selects the row's cells; a `Ctrl`+click on a header selects the column's and does not sort, while
a plain click and a `Shift`+click sort as on any table. Its drag selection is a mouse's: a touch drag scrolls the rows,
so a grid past the window threshold still scrolls under a finger. The terminal draws an error mark `!` and a
modified one `+` at a cell's trailing edge, a modified row `+` in its selection mark's cell while it is not selected,
an open editor in its cell's slot, and reports focus leaving before the frame after the one that found it outside.
The backend never reorders rows for a sort: it shows `setSort`, and what a click means is the lowering's |
| `DateTimeInputWidget` | `setValue(optional<Timestamp>)` (`nullopt` or an empty `Timestamp` shows an empty field), `setCaption(label, shown)`; the calendar opens under the field, at the field's start when it fits in the window, else ending at the field's end, and always inside the window | `setOnChange(optional<Timestamp>)` (`nullopt` for a cleared field), `setOnUnreadable(unreadable)` (`true` when an edit ended in text that names no instant, before a chord of an ancestor runs; `false` when a later edit ended with the value held before; a new value calls `onChange` alone) |
| `SliderWidget` | `setRange(minimum, maximum, step)`, `setValue`, `setValueText` (called only for a slider that has a value text, and on each change of it; see [A slider's value text](#a-sliders-value-text)) | `setOnChange(value)`, `setOnCommit(value)` (a finished move: a release after a drag, a key step, or a wheel step) |
| `FilePickerWidget` | `setPath` | `setOnPicked(path)` |
| `ColorInputWidget` | `setValue(text)` (`#rrggbb`, or empty for none), `setSwatches(swatches)` (each `{color, label}`), `setCaption(label, shown)` | `setOnChange(colour)`, `setOnCommit(colour)` (Enter or the field losing focus after an edit, or a swatch's press; it runs after `onChange` for the same colour), `setOnUnreadable(unreadable)` as the date field's, for text that names no colour. The hex field reads `#rrggbb` or `rrggbb` in either case (`parseHexColor`), shows the colour as `#rrggbb` in lower case and reports it; any other text reports nothing, stays in the field, and shows the message `notAColorMessage` gives ("not a colour: `#12`") under it until a colour is entered or the application sets a value. Qt Quick draws a preview square, the hex field and a row of swatch buttons, each named by its label, else its hex. The terminal draws the hex field with a `!` mark while its text is not a colour, the name of the swatch the colour matches after the text, and steps through the swatches with Up and Down |
| `TreeWidget` (a container) | `setRows(vector<TreeRow>)` (one per child, in the children's order), `setSelected(optional<Key>)`, `setLabel`, `setMovable` | `setOnToggle(key, open)`, `setOnSelect(key)`, `setOnMove(key, target, position)`; see [Trees](#trees) |
| `ImageWidget` | `setSource(ImageSource)` (`Loading`, `Ready` with the bytes and media type, or `Failed` with a reason), `setAlt` (empty marks the picture decorative), `setFit(ImageFit)` and `setScale` (the mount calls them only for a fit other than `Contain` and a scale that is bound or not 1), `setRegions`, `setSelectedRegion` | `setOnRegion(id)`, `setOnRegionHover(id or nothing)`, `setOnClick()`; see [Images](#images) |
| `BannerWidget` | `setTone`, `setText`, `setSpans`, `setActionLabel`, `setDismissible` (once), `setActionStyle(style, stretch)` (once, only for a style that is not `Ghost` or a stretched action: a `Link` draws the action inside the message at the span marked `action`, else after it, and stays a button to assistive technology; a `Button` is framed; a stretched action takes a line of its own, as wide as the banner) | `setOnAction`, `setOnDismiss` |
| `BadgeWidget` | `setTone`, `setText`, `setIcon` (once), `setStyle` (once, only for `Outline`), `setShape` (once, only for `Round`), `setMono` (once, only for `true`) | `setOnRemove(onRemove, label)`: only for a removable badge, which then draws a remove control after its text (the framework icon `close`) named `label`, and takes the focus; Delete, Backspace, Enter or Space on it, or a click on its control, calls `onRemove`. A badge without it takes no focus |
| `ProgressWidget` | `setValue(optional<double>)`, `setLabel` | — |
| `StepsWidget` | `setSteps(vector<Step>)` (each `Step` is `{label, state, detail}`. A nonempty `detail` is the step's muted second line. Qt Quick: under the label in the muted colour at the small size, on one line; the circle and the connectors stay centred on the label's line and the indicator is as tall as its tallest step; a step's natural and minimum width are its label's, and a detail wider than that is cut at its end with an ellipsis, so it never widens a step. Terminal: after the label, one space and the detail in brackets, in the muted style; the natural width includes the bracketed detail, and a row narrower than the label plus the whole bracketed detail drops the detail, before the label is cut. An empty detail draws nothing. Unlabelled, no detail is drawn. A step's accessible name, labelled or not, is its label, its detail when nonempty and its state when it has one (`current`, `done`, `failed`), joined by `, `; the indicator's own name, `shownText` and probe text stay the current step's label alone), `setCurrent(optional<size_t>)`, `setLabelled(bool)` (pure; the mount calls it only when the document gives `labelled`) | — |
| `KeyValueWidget` | `setItems(vector<KeyValueItem>)`, `setCaptionPlacement` (once, only for `Above`), `setCaptionWidth` (once, only when the node gives a width) | — |
| `EmptyStateWidget` | `setTitle`, `setText`, `setIcon` (once), `setActionLabel` | `setOnAction` |
| `ChartWidget` | `setData(ChartData)`, at mount and on every change (`view_tree.md`, Chart data); it takes no focus. A `Histogram`, a `Box` series and stacked bars are drawn as `view_tree.md` lays them out (Histogram, Box, Stacked bars), in the drawing order it fixes. A `Bars` series is drawn as `view_tree.md`, Bars, lays out (the terminal's cell rules are in `tui/frontend.md`, Qt Quick's in `qt_quick/backend.md`), on the baseline that `ChartData` implies: 0 clamped into `yMin`..`yMax` | — |
| `DrawerWidget` | `setOpen`, `setTitle`, `setDescription` and `setDescriptionSpans` (as a dialog's), `footer()` | `setOnDismiss` (Esc on the TUI), for an open drawer |
| `SplitterWidget` | `setSizes(vector<int>)` | `setOnResize(sizes)` (at the end of a drag, and after each key that moves a handle) |
| `CollapsibleWidget` | `setTitle`, `setHeader(child)` (at most once), `setOpen` | `setOnToggle(open)`, with the state the user asked for |
| `DropZoneWidget` | `setAccept(extensions)`, `setMultiple` (both once) | `setOnDrop(paths)` |
| `CustomWidget` | `setTextProp(name, text)`, `setBoolProp(name, bool)`, `setNumberProp(name, double)`, `setFileProp(name, ImageSource)` | `setOnEvent(event, payload)` |
| `PageWidget` (a `ContainerWidget`) | — (made by `createPage(parent, PageGeometry)`; the geometry is a factory argument) | — |
| `PageRegionWidget` (a `ContainerWidget`) | — (made by `createPageRegion(parent, RegionGeometry)`) | — |

A page asks its container for a natural width of the sheet, a least width of 0 and a height that follows the width it is given
([`document_page.md`](document_page.md#size-request)); the mount sets its role (`document`) and surface (`paper`). The
recording backend records `size`, `margins`, `scale` and `displayed` on a `Page`, and `anchor`, `rect` and `overflow` on a
`PageRegion`, and logs a change of the derived `scale`, `displayed`, `rect` and `overflow` (`setPageAvailableWidth`,
`setRegionContentHeight`).

**The clipboard.** `IViewBackend::copyText(text)` puts text on the system clipboard and says whether it did: Qt Quick
through `QGuiApplication::clipboard()`, the terminal through an OSC 52 sequence written to its output (whether the
terminal honours it cannot be known, so it answers true), and `RecordingBackend` by recording it for `clipboardText()`.
The default answers false: a backend without a clipboard copies nothing. `IViewBackend::pasteText()` reads the
clipboard's text, what a grid's `Ctrl+V` pastes: Qt Quick from `QGuiApplication::clipboard()`, `RecordingBackend` the
text `copyText` last recorded, nothing while `setClipboard(false)`; the default, which the terminal keeps, answers
nothing.

**Column indices.** The `column` of every `TableWidget` call and handler above is an index into the columns
`setColumns` gave, which hold every column, hidden ones included, and do not change when the layout does. Only a move's
`position` and a group's `first` are visible places of the arrangement.

**The width class.** `IViewBackend::widthClass()` is the class of the surface the backend draws on, now, and
`setOnWidthClass(listener)` registers the one listener told of each later change, on the owner and outside any layout
pass; empty clears it. Registering does not call the listener: the caller reads `widthClass()` for the current class,
so the initial value has one write path, before the first mount. Both are pure, so a backend cannot silently report
nothing. Every backend classes its width in units through `ui::widthClassOf(units)` (`compact` below 80, `medium` below
108 (`kExpandedWidthUnits`), `expanded` otherwise), so the thresholds live in one place: the terminal its viewport's columns, Qt Quick its host
item's width over `Theme.unitWidth`.

**The height class and the pointer.** `heightClass()` and `pointer()` are what `{"env": "heightClass"}` and
`{"env": "pointer"}` read, and `setOnSurface(listener)` registers the one listener told of each later change of either,
as `setOnWidthClass` does. They have defaults, `expanded`, `fine` and no report, for a backend that knows neither. The
thresholds are `ui::heightClassOf(units)`'s: the terminal gives it twice its rows, Qt Quick the host item's height over
`Theme.unitWidth`, and nothing while an on-screen keyboard is shown. Qt Quick takes the pointer from the device of the
last press in the window and reports a change after the release, so that no layout moves under a finger.

### A slider's value text

A slider holds an integer. Where that integer stands for something else (a position on a fractional range, an index
into named levels), `setValueText` says what.

- **Shown and announced agree.** A backend must draw the value text beside the track, and it must be the first line of
  the slider's accessible description, before its messages and its description; the two are never different texts.
- **It stands for the number.** A backend that draws the number (the terminal) must draw the value text in its place.
  With no value text, or an empty one, the number is the value: the terminal draws it, Qt Quick draws the track alone,
  and assistive technology reads the control's own numeric value.
- **The text is the application's.** A backend never derives it from the value or changes it on a user's move: it
  shows the text it was last told until the next one. A node binds `valueText` to what it binds `value` to, so both
  follow in the same flush, and a refused move leaves both as they were.
- **The number stays what is moved.** Range, step, `onChange` and `onCommit` are in the slider's integers. A toolkit
  whose slider announces a number of its own (Qt Quick's value interface) goes on announcing it beside the text.
- **Room.** The text never covers the track: the terminal's slider asks for a track of at least eight cells beside it,
  and Qt Quick gives the text at most half the control, ends a longer one in an ellipsis, and keeps the room of the
  widest text shown so far, so the track does not stretch under the pointer.

## Selection by key

Both selecting widgets keep what was **requested** apart from what they **mark**, so a value and
the list it refers to may arrive in either order.

- **Select.** The widget keeps the key last requested by `setSelected` or chosen by the user, and
  marks the option with that key whenever the current options contain one. A key outside the
  options marks none and stays requested: options that bring it back mark it again.
- **Table.** The widget keeps the keys last requested by `setSelection` or selected by the user, and
  marks the current rows that have one of them. A key with no row marks nothing and stays
  requested, so a row that arrives with it later is marked, a row that goes is unmarked, and a
  reorder keeps the marks. The selection mode limits what the user can select, not what
  `setSelection` marks. A heading row is never marked: a click on it does nothing, the current row
  skips it, and Ctrl+A, a range and the select-all box pass over it.
- **The rows a selection covers.** A heading row and a summary row are *passive*. Every backend must
  agree on these rules, which the conformance suite checks on a table that holds every row and on a
  windowed one:
  - A toggle (Ctrl+click, Space) or a click on a passive row never changes the selection and reports
    nothing.
  - A range (Shift+click, Shift with an arrow) covers the keyed rows from the anchor to the target, in
    row order, and never a passive one between them.
  - A passive row is never the target of a range. A Shift+click on one changes nothing and reports
    nothing. Shift with an arrow must pass over a passive row, as the current row always does, and end
    the range on the next keyed row that way. When only passive rows lie that way, the current row stays
    where it is and the selection is kept: Shift with an arrow never clears the selection or reports an
    empty one because of a passive row.
  - Select-all (Ctrl+A, the select-all box) covers every keyed row but the passive ones, and with all of
    those selected already clears them.
  - Over a windowed table, a range and select-all run over the keys `setExistingKeys` told, and must
    leave out every key the backend was told is passive (`setPassiveKeys`, `setRowHeading`,
    `setRowSummary`), whether its row is realized now, was released or was never realized.
  - Over a windowed table, a selected key whose row was released stays selected: a toggle (Ctrl+click,
    Space) must report it beside the toggled row. The anchor holds by key: a range, by Shift+click or by
    Shift with an arrow, starts at the anchor whether or not its row is realized. Only an anchor that
    no longer exists is replaced: by the row the cursor leaves for an arrow, by the clicked row for a
    click.
  - Over `rows`, the mount builds every key's row view whether or not its row is realized, so it
    knows each heading up front: right after every `setExistingKeys` it calls `setPassiveKeys` with
    every heading key, realized or not, and that list replaces the one told before. A backend never
    has to realize a row to learn that it is passive.
  - Over a `TableSource`, a row's kind is known only once its row look is built, which happens only
    when the row is realized, so the mount never calls `setPassiveKeys` there. A key whose row the
    backend has never realized it cannot know to be passive; a table that needs that guarantee
    gives `setOnSelectAll` and `setOnSelectRange`, whose caller knows every row.
  - While the selection is of the view (`setSelectionView`), every backend must agree on three more:
    - A toggle (Ctrl+click, Space) reports `Extend` with every key the backend knows that is now marked,
      the clicked one toggled: over a windowed table every key `setExistingKeys` told but the passive
      ones, realized or not; otherwise the rows it holds. The view stays until the caller sets the
      selection or the view again, so the backend's marks do not change.
    - Every toggle a backend reported since the view was last set counts in each later report until the
      caller answers: two Ctrl+clicks before any answer report both keys toggled, and a key toggled twice
      is not toggled. The backend drops those toggles when the caller sets the selection or the view.
      Select-all reads the view's marks with them.
    - A range (Shift+click, Shift with an arrow) and a plain click end the view: the backend marks the
      keys it reports, as it does outside the view, before the caller answers.
    - Select-all without `setOnSelectAll` ends the view too, and reads "every row selected" from the
      view's marks: with no key left out it clears the selection, otherwise it selects every row.

    Why: a toggle acts on one key, so its report must leave every other marked key marked, and only a
    report over every key the backend knows does that over a windowed table, where the caller may count
    a released row as held. The caller reads a report as the whole state of the keys in it, so a second
    toggle computed from the unanswered view alone would undo the first. A range and select-all name the whole selection, so the view no longer
    describes it, and a backend that kept drawing the view would show a selection that no report
    holds. Select-all reads the marks the user sees, not the keys last requested, which the view does
    not change.
  - None of the three acts on a table the user cannot reach: hidden or disabled, itself or a container
    around it. The mount never hides or disables one row of a table, so a row is reachable exactly
    when its table is, and a backend need not check each row of a range.
- A Table shows the user's selection whether or not the application binds `selection`. A user's
  selection replaces the requested keys, and `onSelectionChange` then gets exactly the keys of the
  existing rows now selected, in any mode: a key still waiting for its row is dropped by a user's
  change, while `setSelection` keeps it waiting. A backend may report each step of the user's
  picking (a click, then a Ctrl-click); the last report is the whole selection, and no report names
  a key without a row. A backend may hold only some of a table's rows (one page, or the rows a source
  gave it): when a report is an `Extend`, the mount and the interpreter keep the selected keys of the
  others, those a filter hides included, so a backend reports only the keys it holds, by the same drop
  rule.
- **The table's selection model** is the same on every backend; the document says nothing of it. Enter never selects:

  | Input | `Single` | `Multiple` | Reports |
  |---|---|---|---|
  | Click | selects the row | selects only the row, and makes it the anchor | `Replace` |
  | Ctrl+click | as a click | toggles the row, keeps the rest, and makes it the anchor | `Extend` (`Replace` in `Single`) |
  | Shift+click | as a click | selects the rows from the anchor to this one, in place of the rest | `Replace` |
  | Up, Down, Home, End, PageUp, PageDown | move the current row | move the current row | — |
  | Space | selects the current row | toggles the current row, and makes it the anchor | `Extend` (`Replace` in `Single`) |
  | Shift+Up, Shift+Down | as Up and Down | move the current row and select from the anchor to it | `Replace` |
  | Ctrl+A | goes on outwards | selects every row; with every row selected already, clears them | `Extend` |
  | Enter | activates the current row | activates the current row | — |

  A table given `setOnSelectAll` calls it for Ctrl+A, and for its header box, in place of selecting and reporting:
  the caller selects its whole view, rows the backend does not hold included, and sets the selection back. The
  recording, terminal and Qt Quick backends take it, over a `TableSource` too, where it stands in for the range
  through `setOnSelectRange`; a backend that does not, selects as the table above says.

  **Over a `TableSource`** the backend holds only the rows the mount realized, so it resolves no range and no
  select-all itself. Every backend, the recording one included, must agree on these rules, which the conformance
  suite checks with an `onSelectRange` that records the view rows it is given:

  - In a `Multiple` table, a Shift+click on a keyed row must call `setOnSelectRange` with the anchor's view row and
    the clicked row's, as `Replace`, and must never select or report rows itself.
  - Shift with an arrow must move the focused cell through `setOnFocusMove` and then, in a `Multiple` table, call
    `setOnSelectRange` with the anchor's view row and the newly focused row's, as `Replace`; without an anchor, the
    range starts at the row the focus leaves.
  - Ctrl+A in a `Multiple` table without `setOnSelectAll` must call `setOnSelectRange` with view rows `0` and the
    view's last row (`setRealizedWindow`'s `total` less one), as `Extend`, and makes row `0` the anchor; it does
    nothing while the view is empty. In a `Single` table it goes on outwards, as over `rows`.
  - The anchor is a view row: a click, a Ctrl+click or Space on a keyed row makes that row's view row the anchor;
    a range never moves it.
  - A Shift+click on a passive row changes nothing and calls nothing, as everywhere.
  - With no `setOnSelectRange` handler, a range and Ctrl+A select nothing and report nothing.

  A table over `rows`, windowed or not, holds every key (`setExistingKeys`) and keeps resolving a range and
  select-all itself, as the table above says. The recording backend tells the two apart as the terminal one does:
  only a table over a `TableSource` is given `setOnHorizontalRange`.

  A **select column** (`setSelectColumn(true)`) draws the same selection as a leading column of check boxes. A row's
  box is checked while the row is selected, and toggling it is a Ctrl-click on the row. The header box is checked
  while every row shown is selected, partly checked while some are, clear while none are, and disabled while the
  table shows no rows; toggling it is Ctrl+A. Neither box changes its own state, so a selection the document refuses
  leaves both as the selection is. A row's box carries the row's name (`setRowLabel`, else its key).

  Only a plain click is half of a double click, so two quick Ctrl-clicks toggle a row twice. Shift with an arrow and
  no anchor starts the range at the row the current row leaves. A range and Ctrl+A run over the keys in row order,
  rows the backend has not realized included (`setExistingKeys`). The kind (`SelectionChange`) travels with every
  report: a `Replace` is the whole selection, and an `Extend` keeps every selected key the backend does not hold.
  A modified click reaches a terminal application only where the emulator passes it on (xterm keeps Shift+click
  for its own text selection), so on a terminal the dependable toggle is Space and the dependable range Shift with
  an arrow.

## Drag and drop

A widget with a drag key can be dragged; a widget with a drop handler is a target. While dragging,
the backend asks the target's `accepts(key)` before highlighting it and before a drop. A drop it
refuses delivers nothing; an accepted one calls `onDrop(key)` once. The mount always passes a
predicate — an accept-everything one when the node's `accepts` is empty — so a backend never sees
an empty one. A source or target the user cannot reach (hidden, disabled, or inside such a
container) takes part in no drag.

`setDropTarget(accepts, onDrop, positions)` makes the target; `setDropHandler(accepts, onDrop)` is the same for a
target that takes a drop onto itself only. A target splits itself along the axis of the stack it is in, or
vertically when it is in none, and the pointer's place along that axis gives `dropPositionAt(positions, fraction)`:
with `into` taken the leading quarter is `Before`, the trailing quarter `After` and the middle `Into`; without it the
halves are `Before` and `After`; a position the target does not take gives way to `Into`, else to the other end.
`Before` and `After` draw an insertion line on the leading or the trailing edge, across the axis, and `Into` the
target's highlight. `onDrop(key, position)` is called once, with the position the pointer was released at. A
terminal splits by cells: the first cell of the target along its axis is `before` when that position is taken, and the
last is `after`, whatever the target's size, and a cell between them is `into` where it is taken, else the half it is in.
A target one cell long along its axis is split across it: its leading half is `before`, its trailing half `after`, and the
middle `into` where that is taken. A node whose `DropPositions` takes none of the three is reported
(`site::kDropTakesNoPosition`) and is no drop target. `setDropHandler` with an empty `onDrop` makes no drop target. The
probe's
`dragTo(source, target, position)` releases the pointer at the leading edge, the middle or the trailing edge of the
target.

## Trees

A `TreeWidget` is a container whose children are the visible rows' content, in order; `setRows` describes the same rows,
by key, depth, whether the row has children and whether they are shown. The two arrive in one turn, and a widget shown
between them draws the rows both have. The widget draws each child indented by its row's depth (spacing step 3 a level)
after a disclosure mark for a row with children, marks the selected row, and is one tab stop with roving focus whose
focused row survives a `setRows` that still has it, and goes to its nearest ancestor that is still shown (`treeFocusAfter`),
else the first row, when it is gone. Its keys are `treeStep`'s
(`include/morph/ui/tree.hpp`), the one definition every backend and the recording backend use. A press on a disclosure
mark reports `onToggle` with the state the row is to take, a press elsewhere on a row focuses it and reports
`onSelect`; none of these changes what the widget shows. Its accessible role is a tree and each row's a tree item that
is expandable, expanded and selected as the row is, and, where the toolkit has no field for them (Qt Quick), is described
as `level N, I of M`. Moving by drag is the generic drag and drop of a widget, set
by the mount on each row's content widget; `treeMoveAllowed` is its `accepts`. A drop `after` a row that is open is
reported as `before` its first child, which is where the insertion line is drawn. A one-cell terminal row is split across,
so a drag there reaches all three positions by where along the row it is released.

## Images

An `ImageWidget` never sees a file reference and has no fetch seam: the interpreter fetches the bytes through its
host and hands the widget an `ImageSource`.

- **State.** While the source is `Loading`, and after it is `Failed`, the widget shows its alternative text muted, with
  the failure's reason beside it. A `Ready` source's bytes are decoded by the backend, off the main thread where the
  toolkit can (Qt Quick); a single-threaded WebAssembly build decodes on the main thread.
- **Bound.** A picture of more than `kMaxImagePixels` (64 megapixels) is not decoded: the backend reads its size from
  the header and shows the widget as failed, with a reason that names the size; a header it cannot read fails the
  widget too, since nothing says how large the picture is, and the decoder's own memory limit is held to 256 MiB.
- **Fit.** `Contain` draws the whole picture at the largest size that fits the room, `Cover` fills the room and cuts
  what does not fit, `Width` fills the width with the height following from the aspect ratio, and `None` draws the
  picture's own size. `setScale` multiplies the size `Width` and `None` give. A terminal has no pixels and draws
  neither.
- **Regions.** A region is a transparent hit area over the fitted picture, placed in the picture's own pixels, so it
  follows the fit and the scale. Each is a button to assistive technology, named by its label, else its id, inside a
  group named by the alternative text. A press on the picture
  calls `onRegion` with the id of the topmost region that holds the point (`imageRegionAt`: a later region lies over
  an earlier one, and a region's left and top edges are in it and its right and bottom edges are out), and `onClick`
  when none does. A press does nothing until the source is `Ready`, in every backend.
- **Keys.** An image with regions and a region handler is one Tab stop, however many regions it has; `ImageRegionCursor`
  holds which region is current and `imageRegionStep` decides where a key goes, so every backend agrees. Tab comes to
  the region that was current last, else the selected one, else the first. Left and Right go to the previous and the
  next region in list order, Up and Down to the nearest one above or below by their centres, Home and End to the first
  and the last; Enter or Space calls `onRegion` with the current one. A region a cover fit cuts off is passed over. A
  key with nowhere to go is left to the containers, so a scroll around the picture can take it. The current region is
  scrolled into view, and is kept by its id when the list is replaced; once its id is gone, the one in its place in the
  list is current. With regions, a press that hits none of them is the pointer's and assistive technology's alone.
- **Near.** `setOnRegionHover` is told the id of the region the pointer or the keyboard came to last, once per change,
  and nothing once neither is on one: when the pointer leaves, when the focus goes, and when the picture is replaced.
  It is told nothing before the picture is ready. The mount runs the document's handler on the owner's next turn, so a
  setter may call it. It is a hint: nothing may be reachable through it alone.
- **Look.** With a region handler the backend outlines the topmost region under the pointer thinly and shows the
  pointing hand. The selected region's outline is thick, and the focus adds a ring of its own, so the three are told
  apart by form and not by colour alone.
- **Alternative text.** An empty alternative text marks the picture decorative: assistive technology skips it.
- **Terminal.** `[image: alt]` on a first row, muted `[loading: alt]` while it loads and `[image failed: alt
  (reason)]` after a failure; once ready, the regions as a list of buttons below it, one `[label]` a row, `*` before the
  selected one and `>` before the one the cursor is on. Up and Left go a row up, Down and Right a row down, whatever the regions' places in the picture, Home and End to the first and the last; Enter, Space or a click on a row
  calls `onRegion` (with no region handler, nothing), and a click on the first row, or Enter with no regions, calls `onClick`; neither does anything until the picture is ready, and a press on a region row never falls back to `onClick`.
- **RecordingBackend.** Properties `source` (`Loading`, `Failed:<reason>`, `Ready:<media type>:<byte count>`), `alt`,
  `fit`, `scale`, `regions` (each `id@x,y,width,height`, then `:label`) and `selected`. `pressImage(id, x, y)` presses a
  point as a pointer would and answers the region reported, `activateRegion(id, region)` activates one as Enter would.
  `press(id, chord)` and `pressImageKey(id, chord)` take the keys above and `hoverImage(id, point)` moves the pointer.

## The popover

`PopoverWidget` (`createPopover(parent)`) is a container for a panel that belongs to another widget and is not a dialog:
a menu of search results under a field. It is non-modal and takes no focus, so focus stays where it was; it dims
nothing; it is anchored under its parent container's box and aligned to its leading edge, with a width of its own
(`setWidth(units)`; 0 is the parent's width). `setOpen(bool)` shows or hides it and never calls `onDismiss`;
`setOnDismiss(handler)` is called when the backend sees a press outside both the popover and its parent; Escape belongs to the field the panel serves, which closes the panel itself. On a
backend with a floating layer (Qt Quick) it floats over the content and takes no space in its parent's layout; on a
backend without one (the terminal) it is the rows under the parent, in flow. The recording backend records `open`,
`width` and its children. `MenuEntry::heading` is a label in a menu that is not a command: drawn as muted text, exposed
as static text and never chosen; `MenuTrigger::detail` is a button menu's second line under its label, which the
terminal joins to the label with a dot. `MenuTrigger::avatar` is a person's initials, drawn in a filled circle before
the label (the terminal draws them in brackets, `[AM] Anna`); `MenuTrigger::caret` is the marker after the text: `Down`
for a menu that opens, `UpDown` for one that chooses a value, such as a scope. The terminal's trigger always ends in a
marker, since it has no frame to say it opens, so there `None` and `Down` both draw `▾` and `UpDown` draws `↕`. The
recording backend records `avatar` and `caret` on every `setTrigger`. Qt Quick draws the circle and the chevron from
shapes of its own, in the trigger's text colour, so no icon file is needed.

## The spotlight

`SpotlightWidget` (`createSpotlight(parent)`) shows a guided tour's card: a container whose children are the card's
content, drawn over the whole window whatever its parent, which takes no room in its parent's layout. A new spotlight
is closed and names no target.

- **The target.** `setTarget(testId)` names the widget to ring; `nullopt` rings nothing. Each backend keeps an index of
  its own live widgets by test id, updated when a widget's test id is set and when it is destroyed, and the spotlight
  rings the first, in creation order, that is effectively shown: visible itself, every container around it visible,
  every overlay around it open and no closed section around it. Several widgets can carry one id (a hidden tab showing
  the same screen, a repeated row). It picks again on every change of the index and every change of a candidate's or
  a container's visibility. `targetShown()` says whether it rings one; `setOnTargetShownChanged(handler)` hears each
  change. With nothing shown the card is centred with no cut-out. A widget of another backend, such as the
  inspector's window, is never a candidate.
- **Focus.** Opening moves keyboard focus into the card (its first shown button, or its first focusable widget, or the
  spotlight); closing hands it back to the widget that had it when it opened. Tab stays in the card;
  `setTargetFocusable(true)` adds the ringed widget after the card's widgets, so a step that waits for the person can
  be finished from the keyboard.
- **Keys.** A chord a widget inside the spotlight declares is delivered before the focused widget's own keys (so a
  focused segmented select or row cannot take Left and Right from the card), except Enter and Space, which the
  focused widget takes first as it always does. The exception is focus outside the card: on the ringed widget, or on a
  popup it opened (a menu's list), that control takes the key first and the card's chords run only for a key it left
  alone, so Escape closes an open menu and ends the tour only once it is closed.
- **Pointer.** A press on the dimmed area reaches nothing; a press inside the ringed widget's box reaches it.

Qt Quick dims the window with four scrim rectangles and rings the target in the focus colour; the terminal places the
card's box under or over the target and draws the target in reverse video, dimming nothing
([qt_quick/backend.md](../qt_quick/backend.md), [tui/frontend.md](../tui/frontend.md)). The recording backend records
`open`, `target` (`none` for none), `targetFocusable`, and, resolving its target against its live widgets on every
change, `targetShown` and `ringed` (the ringed widget's id, `0` for none).

## RecordingBackend

The headless reference backend and the test double for everything above the contract.

- **Width class.** It has no width, and reports `expanded`, the class of every screen before a client set one, until
  `setWidthClass(name)` changes it; a change calls the `setOnWidthClass` listener, so a test drives a resize.

- **Ids and kinds.** Widget ids are creation numbers from 1. A stack's kind is `Column` or `Row` by
  its axis; every other kind is the interface name without `Widget` (`Text`, `Slot`, `Table`, …).
- **Operation log** (`log()`, `clearLog()`), one line per operation, oldest first:
  `create Kind#id in Parent#id` (`in root` for a root), `set Kind#id name=value`,
  `move Kind#id to n`, `destroy Kind#id`. Factory parameters are recorded as properties without a
  log line. Handlers are stored without a log line, except that `setDropHandler` records the
  property `drop=handler` and `setKeys` the property `keys`, the chords joined by commas. `focus()`
  logs `focus Kind#id`, `setOnHover` keeps its handler for `hover(id)` and `setOnOpen` for `open(id)` without a log line, and `focused()` returns the id of the widget that last took focus, or 0. What a widget changes by itself — an interaction helper's effect, a
  Select or Table re-marking its selection — changes a property without a log line.
- **Golden dump** (`dump()`): one line per live widget, `Kind#id name=value …`, properties in name
  order, children indented two spaces per depth, every line ending in a newline. A child whose
  parent was destroyed first becomes a root.
- **Properties.** Every kind records `visible`, `enabled`, `layout` (as `width/height`, each followed by ` min=<n>`
  and ` max=<n>` for its bounds, then ` self=<align>` for an `alignSelf` and ` bleed` for a bleeding node), `dragKey`, `drop`, `a11yName`,
  `a11yRole`, `testId`, `tooltip`, `surface` and `keys` when their setters run; text and the seven
  inputs record `readonly`, `required`, `errors`, `stale`, `description` and `tone`; and each kind its own: `text`, `spans`, `role` (Text); `label`, `emphasis`, `icon`, `style`, `selected` (Button); `mode`, `text`, `placeholder`,
  `unit`, `decimals`, `icon`, `emphasis`, `caption`, `captionShown` (TextInput); `label`, `checked` (Checkbox); `style` (`Dropdown`, `Radio` or `Segmented`), `options`, `selected` (Select, where
  `selected` is the option it marks, else `none`, and an option with a group or a detail is `<key>:<label>/<group>/<detail>`), `search`, `multiple`, `chosen`, `chosenLabels` (a Select that has them); `items` (Menu, as below), and a button-style menu's `style=Button` (at creation), `label`, `icon` and `emphasis`; `gap`, `align`, `justify`, `padding` (Column, Row); `columns`,
  `tracks` (each width, then `;align=` where it is not `start`), `gap`, `align`, and `span` on a child (Grid); `title`, `padding`, `collapsible`, `collapsed` (Panel);
  `axis` (Scroll); `tabs`, `selected`, `barShown` (Tabs); `open`, `title`, `description` (Dialog); `active`, `label` (Busy);
  `columns` (each `label:width`, then `;align=` and `;valign=` for a place other than the default),
  `selectionMode`, `selection` (the requested keys it marks, in the order requested),
  `rowKey`, and `rowSpans` on a row (`column:rows` pairs joined by commas in column order, as `0:2,3:2`, a span across columns as `column:rowsxcolumns`, as `0:2x3`, `none` after a call with an empty list, and absent until the first call; Table), `summary` (`true`) on a summary row, and `bands` on the table (each run `level:label|unit@first+count`, `;pinned` for a pinned run, `|unit` only with a unit); `mode`, `offset`, `value`, `pattern` (DateTimeInput); `range`, `value`, `valueText` (once told one)
  (Slider); `mode`, `path` (FilePicker); `value`, `swatches` (each `#rrggbb`, then `:label` when it has one), `caption`, `captionShown`, and `error` (the message shown, `none` after a colour replaced it, absent until the first refusal) (ColorInput); `tone`, `text`, `spans`, `actionLabel`, `dismissible` (Banner);
  `tone`, `text`, `icon`, `style`, and `removable` (the remove control's name) of a removable one (Badge); `value`, `label` (Progress); `steps`, `current` (Steps); `items`
  `captions` and `captionWidth` (KeyValue); `title`, `text`, `icon`, `actionLabel` (EmptyState); `side`, `open`, `title`, `description` (Drawer);
  `axis`, `sizes` (Splitter); `title`, `header` (the header child's id), `open` (Collapsible);
  `open`, `target` (`none` for none), `targetFocusable`, `targetShown`, `ringed` (Spotlight; the store tells listeners of
  every change that can move a spotlight's target, and `press` delivers the chords of an open spotlight's content
  before the focused widget's own keys except Enter and Space, and, while the focus is outside the card, after the ringed
  widget's own handling of the key);
  `accept`, `multiple` (DropZone); `component`, `minVersion` and each prop as `prop.<name>` (Custom);
  `yRange`, `xRange`, `barSlot`, `yLabel`, `yTicks`, `xTicks`, `lines`, `xLines`, `bands`, `stacked`, `series`,
  `summary` (Chart, each set only when its text changed, so a test sees which parts of the data moved; `xTicks`,
  `xLines` and `bands` not until they are first not empty, and `stacked` not until it is first `true`, so a chart
  without them logs nothing for them).
- **Components.** `createCustom` loads only the components named by `loadsComponents(names)`, none
  until it is called, so a custom node shows its fallback by default. A loaded one is a `Custom`
  widget, and `raiseEvent(id, event, payload)` raises its event as the component would.
- **Values.** `true`/`false`; an enumerator by its name; a key as a decimal integer or a
  double-quoted string (`7` and `"7"` differ); `none` for an absent key or date; a date as an
  ISO-8601 UTC instant with milliseconds, `empty` for an empty `Timestamp`; sizing as `content`,
  `fixed(n)` or `stretch(n)`, a layout as `width/height`; lists as `[a,b]`; options as
  `[key:label,…]`; columns as `[label:sizing,…]`; a slider's range as `minimum..maximum/step`;
  a fraction in its shortest decimal form (`0.25`); steps as `[label:State,…]`, a nonempty detail following its step as `;detail=<text>` (`[Received:Done;detail=A. Weber\, 09:14,Verified:Active]`), a `;` in a label or detail escaped whether or not the step has a detail; key-value pairs
  as `[label:value,…]`, a value with spans as its runs in brackets and a tone other than `Neutral` following as
  `;tone=<Tone>` (`[Serial number:[DEAB-902114;mono],Containers:180 needed;tone=Err]`), with `;` escaped in a caption
  or value so it cannot forge a tone; sizes as `[n,…]`; a chart's ranges as `[lo,hi]`, its ticks as `[text@value,…]`, its lines and x lines
  as `[label@value;tone;style,…]` (`err`, `dashed`), its bands as `[label@from..to;tone,…]`, and its series as `[label;joined;[point|…],…]` (a `Bars` series followed by `;bars` after its points, a `Histogram` by `;histogram`, a `Box` by `;box`, a `Line` series by nothing: `[Revenue;false;[Jan@0,12;;|Feb@1,15;;];bars]`), each point
  `xLabel@x,y;tone;note` with `y` as a number, `gap` for none, or the axis end followed by `↑` or `↓` for a clipped
  point, and the tone empty for an unmarked one; a bin's `x` as `x..xTo`, a stacked bar's `y` as `base..y`, and a
  box's `y` followed by `{low/q1/q3/high}` (`@0,3{1/2/4/4};;`); every chart number shortest-round-trip, so a log is the same on
  every platform; runs as `[Lot ,L-26-0381;mono]`, each run's text followed by `;strong` and
  `;mono` when set (a node with spans records `spans` and no `text`); a
  menu as `[label;attr=value…,…]`, where an entry's attributes follow its label only when they
  differ from the default (`;icon=`, `;keys=`, `;checked=true` or `false`, `;enabled=false`,
  `;description=`), a separator is `;separator` alone, and
  its submenu follows in brackets: `[File[Open;keys=Ctrl+O,Recent[a.txt]],;separator,Wrap;checked=true]`.
- **Escaping.** Free text is escaped so that every value stays on its line and reads as one field:
  a line feed becomes `\n`, a carriage return `\r`, and a backslash or `=` is preceded by a
  backslash. Text inside a list also escapes `,`, `[` and `]`, text inside a menu, a run, a key-value pair or a step also `;`, text inside a chart
  property also `;`, `@` and `|`, and a
  string key also escapes `"`.
- **Lookups.** `find(kind, name, value)` is the first live widget, by id, of that kind whose
  property equals `value`, compared against the escaped form; `all(kind)` lists them in creation
  order; `prop(id, name)` is the escaped value, or empty when never set, and `hasProp(id, name)`
  tells the two apart; `exists(id)`; `idOf(widget)`, `kindOf(id)`, `children(id)` and
  `widget(id)`. `prop`, `hasProp`, `kindOf`, `children` and `widget` throw `std::out_of_range`
  for an id that names no live widget, where `exists` returns false; `idOf` throws it for a widget
  that is not one of this backend's live widgets.
- **Interaction helpers** act as the user would: `click` (a button, or the action button of a
  banner or empty state), `edit`, `submit` (Enter: the commit, then the submit), `commit` (focus
  leaving: the text the field shows), `moveCursor`, `toggle`, `choose`, `chooseIndex` (a menu's
  top-level entry or a tab), `chooseMenuEntry(id, path)`, `collapse`, `expand(id, open)` (a
  collapsible section), `dismiss` (a dialog, a drawer, a dismissible banner, or a removable badge, whose `onRemove` it runs), `resize(id,
  sizes)`, `dropFiles(id, paths)` (true when the zone took the drop), `selectRows` (reported as `Replace`, its last
  key the anchor), `clickRow(id, key, RowClick)` (a click with its modifiers, as the selection model has it),
  `clickHeader(id, column, click = Plain)` (a sortable column's index reaches `onSort` with `click`; another
  header does nothing, as a user's click on it does), `menuOf(id, optional column)` (a header's menu, or the
  table's for none, as a user opening it sees it), `chooseMenu(id, optional column, labels)` (an entry by its labels
  from the top, resolved to its path; nothing for a disabled entry, one inside a disabled entry or one with a
  submenu), `moveColumn(id, column, position)` (nothing for the place the column holds or one past the last visible
  column), `resizeColumn(id, column,
  optional units)`, `clickFilter(id, column)` (a filterable column's), `clickGroupFilter(id, group)`, `pressCopy(id)`
  (as `Ctrl+C`, which `press` also takes on a table that copies), `activateRow`,
  `setDateTime`, `slide`, `pick`, `typeColor`, `pickSwatch`, `pressImage`, `activateRegion` and `drag`. A helper first changes what the native widget would
  change by itself — the field's text and cursor, the box's check mark, the marked option or rows,
  the highlighted tab, the collapsed or open state, a dismissed dialog's or drawer's `open`, the
  pane sizes, the value or path — and then calls the stored handler. It calls a copy of the
  handler, so a handler may
  destroy its own widget.
  - A widget the user cannot reach ignores every helper: one that is hidden or disabled, or inside a
    container that is hidden, disabled or collapsed, or a closed dialog or anything inside one.
    `activateRow` asks that of the row, `drag` of both widgets.
  - A read-only field also ignores `edit`, `submit`, `commit`, `toggle`, `choose`, `setDateTime`,
    `slide` and `pick`.
  - `chooseMenuEntry` and `chooseIndex` on a menu run nothing for a path that names no entry, a
    separator, an entry with a submenu, or an entry that is disabled or inside a disabled one.
  - `press(id, chord)` presses a chord with focus on widget `id`, in the key order of **Chords** above: a chord
    `id` declares; then the built-in keys of its kind (a `Button`'s `Enter` or `Space` clicks it; a single-line or
    password `TextInput`'s `Enter` commits, then submits and stops when the field has a submit handler, and goes on
    when it has none; a `Checkbox`'s `Space` toggles it; a `Table`'s `Enter` activates its first marked row, and
    stops there whether or not one is marked; a `Multiple` table's `Ctrl+A` selects every row or clears them, as
    `Extend`, and a `Single` one's goes on; over a `TableSource`, `Ctrl+A`, `Shift+Up`, `Shift+Down` and
    `clickRow` with `RowClick::Range` go to `setOnSelectRange` as **Over a `TableSource`** above says); then the innermost ancestor that declares the chord. A handler that
    destroys `id` stops the key there. `press` returns whether any step took the key. It changes no recorded
    focus.
  - A helper used on a kind it does not apply to throws `std::logic_error`, and so does an action
    no user could take: a header helper given a column whose header is not drawn (one the visible columns leave
    out), a menu label its level does not have, a group the table does not draw, choosing a key the Select does not offer, collapsing a panel that is not
    collapsible, selecting a key with no row, a row twice, any row in a `None` table or more than
    one in a `Single` one, activating a key with no row, dragging a widget onto itself, clicking a
    banner or empty state that shows no action button, dismissing a banner that is not
    dismissible, resizing with a size count other than the pane count, dropping no files. That is
    a mistake in the test.
  - `drag(source, target)` returns true when the source has a drag key, the target a drop handler,
    and the target's predicate accepted the key; then `onDrop` has run. An empty predicate accepts
    nothing here, so a drop that lands on a mounted target without `accepts` shows the mount's
    accept-everything default at work.

- **Configuring a table.** A table records `sort` as its chain (`0:Ascending,2:Descending`, `none` when empty),
  `filtered` as its columns (`[0,2]`) and `columnGroups` as `label:first+count` (`[Company:0+3]`, with
  `;filtered=true` for a filtered group, and `:`, `+` and `;` in a label escaped); a filterable column's entry in
  `columns` carries `;filterable=true`; `headerText(id, column)`, `headerName(id, column)` and
  `headerDescription(id, column)` read a header as a terminal or a screen reader would, and `clipboardText()` is the
  last text `copyText` was given, empty before any.

- **Text cursor.** A TextInput keeps a cursor, a byte offset into its text, read with `cursor(id)`.
  `edit` and `submit` leave it at the end of the new text, `moveCursor(id, position)` moves it
  (clamped to the text), `setCursor` moves it the same way without a log entry, and to the start of a code point for an offset inside one (`snapToCodePointStart`, which every backend places a cursor through), and `revealCursor` does nothing, `setText` with the text the field shows leaves it alone, and `setText` with
  another text puts it at the end.

`tests/test_ui_recording_backend.cpp` tests the log, the dump, the lookups and the helpers.

## The conformance suite

`conformanceCases()` returns every case, in a fixed order, as `ConformanceCase{name, run}`; each
`run` takes a `ConformanceProbe` and returns `nullopt` for a pass or the failure message. A
backend's test suite runs every case on a fresh probe. `RecordingBackend` passes them in
`tests/test_ui_conformance.cpp`.

`spotlightConformanceCases()` holds five more, for the spotlight: its card takes input only while open; it finds a target
made after it was named; hiding the target, hiding a container around it and destroying it flip `targetShown` and reach
the handler; of two widgets with one id it rings the first shown; inside it the content's chords come before the
focused widget's own keys, Enter and Space excepted. They read the ringed widget through `ConformanceProbe::targetOf`, whose
default reads none, so a probe that does not implement it fails them. A backend runs them once it draws a spotlight.

`layoutConformanceCases()` are the cases of where a backend that lays widgets out draws them, read through the
probe's `boundsOf(widget)`: the widget's bounds in the backend's own units (a cell on the terminal, the theme's unit
width and height on Qt Quick), a `WidgetBounds{x, y, width, height}` from the top left of the window or screen,
compared within one unit. A probe that reads no geometry answers none, and every layout case run on it fails rather
than passing unmeasured; `RecordingBackend` lays nothing out and runs only `conformanceCases()`. Each case mounts
the container it measures inside another, since a root fills the window or screen whatever its own sizing:

1. Along a row, a `stretch` child's share stops at its maximum and its `stretch` sibling takes the rest.
2. Along a row, a content child is at least its minimum wide.
3. Across a column, a `stretch` child stops at its maximum, at the start.
4. Down a column, a `stretch` child's height stops at its maximum and its sibling takes the rest.
5. A row 3 units tall with `align: center` places a one-unit text one unit down.
6. A column with `justify: end` places its last child's end at its own end; with `between`, its first child at the
   start and its last at the end.
7. A `stretch` child capped at 20 in a 70-unit column with `alignSelf: center`, and one capped at 44 under the
   column's `align: center`, each have equal space either side.
8. In a 30-unit table column with `align: End`, a badge cell's right edge is the column's text's right edge: the
   column's right edge less the inset every cell has.
9. In a table row where one cell is five lines tall, a one-line cell of a `valign: Start` column has its top at the
   row's top, and one of a `valign: End` column its bottom at the row's bottom. Five lines, so a centred cell is two
   lines from either, more than the unit a measure may be off by.
10. A heading row's one cell, in a table of a 10-unit and a 20-unit column whose cells are containers, starts where
    the first column's cell starts and ends where the second's ends.
11. In a 20-unit column, a scroll that stretches in height above a one-line bar keeps the bar at the column's end
    however long the scroll's content is: the scroll takes the column's spare height, not its content's.
12. A scrollable slot 20 units tall shows a content-height column of 40 lines in a viewport of its own height and
    brings the focused 40th line into view; a column that stretches in height fills the slot from its top.
13. In a 40-unit grid with no gap, tracks `fixed(10)` and `stretch` give their texts cells 10 and 30 units wide.
14. A badge in a `fixed(12)` track with `align: Center` is narrower than its track and has as much space before it
    as after it.
15. A content-sized chart in a 60-unit column with `align: start` is 40 units wide and 8 tall: wide and tall enough
    to read before any sizing.
16. An open dialog drawn as a sheet fills the surface: a stretching text inside it is at least as wide as a
    stretching text beside it in the root, less 10 units for the sheet's border and padding.
17. A slot of fixed height 20 showing a one-row `ForEach` sized as the content it holds, a column of a stretching
    scroll above a one-line bar, ends the bar at the slot's end: the slot reads its direct child's sizing alone, so
    that `ForEach` carries the stretch.
18. A wrapping row with gap 1 and three `fixed(12)` texts keeps them on one line at 36 units plus two step-1
    distances, and at 30 units puts the third at the row's left under the first, the row as tall as its two lines.
19. In a wrapping row, a stretch text with `minWidth: 10` beside a `fixed(12)` text takes the line's spare width
    (the row's width less 12 and a step) at 40 units, and sits alone at the row's width, the fixed text below it,
    at 20: a stretch child's basis is its minimum width. A stretch text of two characters with `minWidth: 20` shares
    a line with a `fixed(12)` text in a 30-unit row: a minimum is a basis only up to the child's natural width.

Two cases follow the numbered list: a panel padded by 5 steps whose content is a holder column of a bleeding child and
a sibling (the column the interpreter makes for two or more nodes) lays the bleeding child from the frame's inner left
edge to its inner right edge, and the sibling inside the padding.
A tabs node with a page inset of 5 steps and a page holding a holder column of a bleeding child and a sibling lays the
bleeding child from the node's left edge to its right edge, also when the page is taller than the node and scrolls.
A `fixed(20)` text "abc" with `TextAlign::End` draws its line against its width's end (its right edge within one unit
of the widget's, its start more than 15 units in), and one with no alignment starts at the widget's left edge; the case
reads `textExtentOf` for where the line is drawn.
In a `fixed(60)` row a `percent(25)` child and a `stretch` sibling are 15 and 45 units wide, and 10 and 50 with a
`maxWidth` of 10 on the first. In a `fixed(41)` horizontal splitter a `percent(50)` pane and a content pane are 20 and
20 units, two content panes share equally, matching `sizes` place the panes, and a `stretch` pane capped at 8 is 8.
In a `fixed(60)` row of a `stretch` text "a" and a thirty-character `stretch` text the widths are 30 and 30, and 20 and
40 at weights 1 and 2. A content-sized row of "a" and a ten-character text, both `stretch`, is as wide as ten characters
times its two weights (16 to 21 units: the sum of the naturals would be about 11) and its second text keeps its ten
characters; a `stretch` row inside such a row, holding the same two texts, keeps them too. Three `stretch` texts in a
`fixed(60)` row, the first with `minWidth: 30`, are 30, 15 and 15. A `stretch` text beside a content-sized spacer in a
`fixed(40)` row is 20. Two `stretch`-height children of one and ten lines in a 20-unit column are 10 and 10. A
`stretch` push button in a `fixed(60)` row beside another is at least as wide as the same button sized by its
content.

### The probe

A backend author implements one `ConformanceProbe`. Its driving operations act as a user would,
through the backend's own input path where it has one, and each may run pending work before and
after it; its reading operations report what the widget shows now.

| Operation | Meaning |
|---|---|
| `backend()` | The backend under test |
| `runtime()` | The runtime the cases' signals and mounts belong to |
| `settle()` | Runs posted flushes and pending native events until nothing is left |
| `textOf(widget)` | A Text's or TextInput's text, a Button's or Checkbox's label, a button-style menu's trigger label, the label of the option a Select marks (empty when it marks none), a Slider's value text, a Chart's summary |
| `visibleOf(widget)` | The widget's own flag as its last `setVisible` left it: a hidden ancestor, a collapsed panel or a closed dialog around it does not make it false |
| `enabledOf(widget)` | The widget's own flag as its last `setEnabled` left it |
| `childCount(container)` | How many children a container has |
| `childAt(container, index)` | A child, or null past the end; a case drives it as it drives a root |
| `click(widget)` | Activates a button |
| `clickAt(across, along)` | Clicks at the horizontal middle of one widget and the vertical middle of another; by default, clicks `across` |
| `type(widget, text)` | Replaces a field's text as typing would: the field is cleared first, so it ends up holding exactly `text`; `onChange` may see intermediate texts |
| `drag(source, target)` | Drags one widget onto another |
| `dismiss(dialog)` | Dismisses a dialog or drawer (Esc on the TUI), or a dismissible banner; removes a removable badge with its remove control |
| `selectRows(table, rows)` | Selects rows by position, in the order the user picks them — at least one, and only one in a `Single` table — so the user's selection is exactly those rows |
| `clickRow(table, row, click)` | Clicks a row by position as a user would, plain (`RowClick::Only`), with Ctrl (`Toggle`) or with Shift (`Range`) |
| `clickHeader(table, column, click)` | Clicks a column's header as a user would, with Shift held for `HeaderClick::Shift`; `click` defaults to `Plain` |
| `selectedRows(table)` | The positions of the rows the table shows as selected, ascending |
| `moveCursor(field, position)` | Moves a text field's cursor as the arrow keys or a click would, without changing the text |
| `cursorOf(field)` | Where a text field's cursor is, as a byte offset into its text |
| `press(focused, chord)` | Presses a chord with focus on a widget, moving focus there first if the probe must |
| `hasFocus(widget)` | Whether the widget has keyboard focus |
| `chooseMenuEntry(menu, path)` | Chooses a menu entry by its path, opening a button-style menu through its trigger and each submenu on the way |
| `expand(section, open)` | Opens or closes a collapsible section with its own control |
| `dropFiles(zone, paths)` | Drops files from the operating system onto a drop zone |
| `descriptionOf(widget)` | What assistive technology reads as a widget's description; none by default, and the cases that read one then fail |
| `targetOf(spotlight)` | The widget a spotlight rings; none by default |
| `boundsOf(widget)` | Where the widget is drawn, in the backend's units, for the layout cases; none by default, for a probe that reads no geometry |
| `textExtentOf(text)` | The box around the lines a Text draws, in the units `boundsOf` uses; none by default, and a layout case that reads it then fails as one that reads no bounds does |
| `headerMenu(table, column)` | Opens a header's menu, or the table's for none, as a user would, reads its top level's entries and closes it |
| `chooseHeaderMenuEntry(table, column, path)` | Opens a header's or the table's menu and chooses an entry by its path |
| `moveColumn(table, column, position)` | Moves a column as a user would: a header drag, or the keys on a focused header |
| `headerText(table, column)` | The text a header draws: its label and its sort mark |
| `headerName(table, column)` | A header's accessible name |
| `headerDescription(table, column)` | A header's accessible description |
| `pressFilter(table, column)` | Presses a filterable column's filter button |
| `pressGroupFilter(table, group)` | Presses a column group's filter button in the group row |
| `clipboardText()` | What `copyText` put on the clipboard, read back from where the backend wrote it |
| `highlightedRow(table)` | The position of the row that carries the mark of `setHighlightedRow`; none when no row does |

The operations from `headerMenu` on have default bodies that drive nothing and read nothing, as `descriptionOf` and
`boundsOf` have: a probe that keeps them fails the cases that use them.

A case reaches widgets only through `Mounted::root()`, `childAt` and further roots it mounts, or
through widgets it makes with `backend()` itself, so a probe needs no lookup by name.

### The cases

Each case is named by the rule it checks:

1. A Text shows its constant text.
2. A bound Text updates once per batch, and not for an equal write.
3. `visible` and `enabled` follow their bindings.
4. A click runs the button's action once, and what it wrote reaches the screen.
5. Typing reaches `onChange`, and a value set by the application is shown and not echoed.
6. A Switch shows the selected case, and nothing for a key without one.
7. Tabs mount a page on its first selection, keep it, and show only the selected one.
8. A ForEach updates a kept row in place: the same widget, its view not built again.
9. A ForEach follows inserts, removals and reorders.
10. A moved widget keeps its native state: the text a user typed into it.
11. A Dialog holds its content only while open.
12. A new Dialog is closed, and a closed Dialog takes no input — neither a dismissal nor a click on
    a child.
13. A widget inside a hidden, disabled or collapsed container takes no click, typing, drag or row
    selection, with each gate at least two levels above the widget, and takes them again once the
    gate is lifted.
14. A setter given the text a field already shows keeps the cursor where the user left it.
15. A text field shows what the application makes of an edit: a refused edit snaps back, an
    upper-cased one shows the upper case.
16. A dismissal the application refuses leaves the dialog open, with its content reachable.
17. No setter calls a handler: values, options, menu items, rows, selections, a table's sort, tab indices,
    opening and collapsing, a chart's data, including a Select re-resolving its request after new options and a Table
    re-marking rows that arrive or go.
18. A Select marks the requested key whenever its options contain it, whichever arrives first, and
    remembers it across options that lack it.
19. A Table in `Multiple` mode reports a user's change as exactly the existing rows selected; the
    application writes it back to the selection slot, as a controlled table needs.
20. A Table shows a user's selection with no selection bound.
21. A hidden Table cell keeps its column in its row.
22. No handler runs after its widget was destroyed.
23. A handler may destroy its own widget; the backend keeps the running handler alive and stays
    usable afterwards.
24. A drag onto an accepting target delivers the key once.
25. A drag onto a refusing target delivers nothing.
26. A drop target without `accepts` takes every key.
27. A chord goes to the innermost widget that declares it, and one only an outer widget declares
    reaches that widget.
28. A chord pressed inside a container hidden two levels up runs nothing; while shown it runs once.
29. Enter on a focused button that declares an Enter chord runs the chord, not the click.
30. Enter on a focused button inside a column that declares an Enter chord clicks the button, and the column's
    chord does not run.
31. In a dialog whose content column declares an Enter chord, Enter on a single-line text input with a submit
    handler commits and submits it, and the dialog's chord does not run.
32. In the same dialog, Enter on a single-line text input without a submit handler commits it, and the dialog's
    chord runs once.
33. In the same dialog, Enter on a focused check box leaves it unchanged and runs the dialog's chord; Space toggles
    it and runs no chord.
34. Enter on a single-line text input that declares an Enter chord itself runs the chord, and neither commits nor
    submits.
35. The first `autofocus` widget in document order has focus once the mount completes.
36. A menu reports only an enabled entry without a submenu, and an entry enabled later can be
    chosen.
37. Typing into a read-only input reaches no handler and leaves its value; once editable again,
    typing reaches `onChange`.
38. Dismissing a dismissible banner reaches `onDismiss` once, and the banner stays shown.
39. A closed collapsible section's content takes no click and its header does; the user's opening
    reaches `onToggle`, and once the application opens it the content takes clicks.
40. A drop zone takes a drop of one accepted file, compared without case, and refuses a file it
    does not accept and several files when it takes one.
41. In a `Multiple` table a plain click selects only its row, and a Ctrl-click adds a second row and then removes
    it, keeping the first; the click reports `Replace`, each Ctrl-click `Extend`.
42. A click on row 1, then a Shift-click on row 3, selects rows 1 to 3; a Shift-click on row 0 then selects rows 0
    and 1, the range from the same anchor in place of the rest. Each Shift-click reports `Replace`.
43. On a focused table of text cells, Ctrl+A in `Multiple` mode selects every row and pressed again clears them,
    each as `Extend`; in `Single` mode it selects nothing and reaches the enclosing column's chord, and after a click
    on row 1, Enter activates row 1.
44. A click on a sortable column's header reports its index once, a click on another column's header reports
    nothing, and showing a sort (`setSort`) reports nothing.
45. In a table of a heading row and three data rows, Ctrl+A selects the three data rows and not the heading, and a
    click on the heading row changes nothing and reports nothing.
46. Tabs labelled `A` and `B`, with `B` picked by the user, then relabelled `A` and `B · 3`, still highlight
    `B · 3`, and `B`'s page is the one shown.
47. A button-style menu labelled `More` over `[A, separator, B, C]` reads `More`; choosing `[2]` runs `B`, and
    choosing the separator `[1]` then runs nothing.
48. Dismissing a removable badge, the user removing it, runs its `onRemove` once.
49. A chart shows the summary of the data it was last given: set with summary `A`, then `B`, it reads `B`.
50. A Text given spans `Lot `, a mono `L-26-0381` and a strong ` <b>x</b>` reads `Lot L-26-0381 <b>x</b>`: its
    runs' characters joined in order, a run's markup shown as characters.
51. A text input described `Required range 2–8 °C` reads that as its accessible description; given the error
    `Outside 2–8 °C` it reads the error, a line feed and the description; the error cleared, the description again.
52. An open dialog described `Enter your password to sign.` reads that as its accessible description, and
    `Signing as Approved.` once the binding changes.
53. A segmented select over `A`, `B`, `C` with `B` marked reads `B`; Right chooses `C` and reports it once, a
    second Right at the end reports nothing, and Enter reaches the enclosing column's chord.
54. A list entry holding a column of two texts shows them in its `content()`; a click on the entry and a click on its
    first text each run the entry's action once, and inside a hidden column neither does.
55. In a table of three rows whose first row spans its first column down all three, that cell's top is the first
    row's other cell's top and its bottom the last row's other cell's bottom, to a unit, and the second row's cell in
    that column has no bounds.
56. In that table, with the spanning column's cells placed at the top of their rows, a click in the spanning cell's
    column at the third row's line, below the cell's content, selects the first row's key: a click anywhere on the
    span's height is a click on the span.
57. A `Shift`-click on a sortable header reports `Shift`, and a plain click `Plain`.
58. With the chain `Mass` descending, `Name` ascending, `Site` ascending, the headers read `Name ▲2`, `Mass ▼1` and
    `Site ▲3`, and `Name`'s description is `sorted ascending, key 2 of 3`; with `Name` descending alone it reads
    `Name ▼`, described `sorted descending`, and `Mass` has no description.
59. A header's menu of `Sort ascending`, a separator and `Hide column` shows those three, and choosing `[2]` in column
    1's menu reports column 1 and the path `[2]`.
60. The table's menu is the menu with no column: choosing its first entry reports none and `[0]`.
61. Moving column 0 to place 1 reports `(0, 1)`.
62. With `filtered = {0}` over two filterable columns, the first header is named `Name, filtered` and the second
    `Mass`.
63. `Ctrl+C` on a focused table reports a copy once.
64. `copyText("a\tb")` answers true, and the clipboard then reads `a\tb`.
65. Pressing the filter button of a filterable column reports that column once.
66. Pressing a column group's filter button reports the group once.
67. A slider whose value text is `1.0 mL` shows it, and reads it, a line feed and its description as its accessible
    description. Both follow the text when the value changes, when the text alone changes and when Right moves the
    slider; an error is read after the value text and before the description; only the user's move is reported.
68. `setCursor` moves a field's cursor, clamps it to the text and keeps it at a code point's start.
69. A drop on a target that takes all three positions reports the one the pointer was released at, and one on a target
    that takes `Before` and `After` only the half it was released in.
70. A tree reports what its keys and its drags do, and changes nothing itself.
71. An unlabelled steps indicator still names its current step.
72. A stack told it is the head bar, and then that it is not, keeps its children, their order and their visibility.
73. In a `Multiple` table of rows `a`, a heading, `b` and `c`, once holding every row and once windowed (its
    threshold below its row count), Ctrl+A selects `a`, `b` and `c`; a Ctrl-click on the heading changes nothing and
    reports nothing; a click on `a` and a Shift-click on `c` select `a`, `b` and `c`, reported as `Replace`.
74. In a `Multiple` table over a `TableSource` of rows `a`, a summary row, `b` and `c`, every row realized, with an
    `onSelectRange` that records what it is given: a click on `a` and a Shift-click on `c` hand `0-3` as `Replace`;
    a Shift-click on the summary row hands nothing; Ctrl+A hands `0-3` as `Extend`; a Ctrl-click on `b` and a
    Shift-click on `a` hand `2-0` as `Replace`. Only the click and the Ctrl-click change the selection or report one.
    The same table with no `onSelectRange`: after a click on `a`, a Shift-click on `c` and Ctrl+A select nothing
    and report nothing.
75. In a table over a `TableSource`, no row is marked before a highlight is bound; the bound row is, the mark follows
    to another row and goes with the binding, and a highlight selects and reports nothing.
76. A column `Mass` in `kg` draws `Mass [kg]` in its header and is named `Mass, kg`; one without a unit draws and says
    its label.
77. In a `Multiple` table of four rows where nothing was clicked, with the second row current by the arrows,
    Shift+Down selects the second and third rows and a second one the second to the fourth, each as `Replace`: a range
    without an anchor starts at the row the arrow leaves.
78. A read-only check box, slider and segmented select report nothing when clicked and when Right is pressed, and
    report one change each once editable.
79. On an image with three regions one above the other, Enter reports the first, Down and End go on and Enter reports
    each, Down at the last and Up at the first reach the container's chord, the current region stays current by its id
    when the list is replaced, and `onRegionHover` hears each region the keyboard comes to once.
80. A searched select lists its options by group, then those whose label or detail has the text in any case, then none;
    the option chosen from what it lists is reported, and the next opening starts without a text.
81. A select the server searches shows the text given for a chosen key its options lack, reports the text typed, filters
    nothing, shows the answer in the open list and the label of a choice a later answer lacks, and reports the empty text
    when it is opened again.
82. A select of several options reports every chosen key in the order chosen, one its options lack among them, keeps its
    list open with each option's place, and takes out an option chosen twice.

Cases 55 and 56 read bounds, so they are among `layoutConformanceCases()`; every other one is in `conformanceCases()`.

### The keyboard and scrolling walk

`ui/testing/keyboard_walk.hpp` holds a second suite, for a front end that draws and takes keys: `walkCases()`, run on
a `WalkProbe`. A `ConformanceProbe` puts the focus on a widget and then presses a key, so it cannot tell that Tab
never gets there or that the focused widget is out of sight. A `WalkProbe` adds the input a walk uses, none of which
moves the focus first:

| Operation | Meaning |
|---|---|
| `pressKey(chord)` | Presses a chord on whatever has the focus |
| `wheel(over, steps)` | Turns the wheel over a widget, positive towards the end, and waits until the scrolling has ended |
| `surface()` | The window or the screen, in the units of `boundsOf` |
| `walkToHeader(table, column)` | Takes the focus to a column's header with the keys the front end documents |
| `headerBoundsOf(table, column)` | Where a header is drawn; none while it is not, as past the edge of a table that does not scroll sideways |

Its cases. After every key the focused widget must lie inside every area around it and on the
screen:

1. Tab reaches one control of every kind that takes input in the order they stand, passes a disabled and a hidden
   button, and Shift+Tab walks the opposite way.
2. Each control is operated with its keys alone after Tab reached it.
3. A scroll follows the focus through 30 buttons and back, and both of two nested scrolls do.
4. A dialog and a drawer with 40 buttons, once in a scroll of their own and once bare and so taller than the screen, are
   opened with Enter; the focus goes inside, each button comes into view, Tab goes round inside, Esc dismisses and the
   opener has the focus again.
5. A table's current row stays in view under the arrows, Home, End and the page keys, in a scroll around the table and
   in a table of fixed height.
6. The keys reach the header of the first, a middle and the last column of a table wider than its place, and Enter
   sorts by it; a header that is drawn lies inside the table then.
7. A splitter's handle is a stop whose arrow reports new sizes.
8. An area with only text is a stop that the page keys, Home and End scroll.
9. After the focused button was hidden or disabled Enter does not click it, and Tab goes on.
10. The wheel brings either end of a scroll into view and leaves the focus; at an inner scroll's end it moves the outer
    one; over a slider, a dropdown, a segmented select or a number field it scrolls and changes no value.

A front end states the cases it is known to fail as `WalkGap`s, each with a part of the message it fails with, and
`walkProblems(makeProbe, gaps)` runs every case and reports what is not as stated: a failure without a gap, and a gap
whose case passes or fails otherwise. Neither the terminal nor Qt Quick states one.

`RecordingBackend` draws nothing and is no front end, so it runs `conformanceCases()` alone. Each front end also runs
the walk with a probe that drops every input, and every case must fail then.

### What the probe cannot reach

The probe drives clicks, typing, chords, menu choices, section toggles, file drops, drags,
dismissals and row selection only, so some rules of this
contract are each backend's own tests to make:

- that a widget the user cannot reach takes no `choose`, `toggle` or row activation, and that a
  drag onto an unreachable target delivers nothing;
- that a read-only dropdown, date-time input or file picker takes no change, and that a read-only text input takes no
  submit or commit — rule 31 checks typing only, and rule 78 a check box, a slider and a segmented select;
- that rules 22 and 23 hold for handler kinds other than a click;
- that a select column's boxes are drawn and named — case 43's Ctrl+A is the header box's operation;
- that the header marks the sorted column and its direction — case 44 checks the click alone;
- that a Table column's `align` places a text's characters and the header's label at its end — layout case 8
  measures a badge's box only;
- that a hidden Table cell's neighbours are drawn under their own headers — rule 21 checks the
  row's structure only;
- that a controlled input other than a text field and a dialog snaps back — `RecordingBackend`'s own
  tests drive every kind.

Rule 22 is observable only for a backend whose input can be delivered later than the driving call,
such as a queued connection; a probe whose `click` delivers before it returns passes it without
exercising it.

## Design decisions

| Decision | Why |
|---|---|
| Typed factories, one interface per kind | A backend implements exactly what each node needs; a missing setter is a compile error, not a runtime lookup. |
| Setters never call handlers | Two-way bindings (a field bound to the signal its `onChange` writes) cannot loop, on any toolkit. |
| A setter with the shown value changes nothing | A controlled input is re-asserted after every edit; a cursor or a composition that jumped on each would make typing impossible. |
| Defaults stated by the contract | The mount skips the setters that would only restate them, which keeps logs and native call counts to what a node actually says. |
| Selection kept as a request, marked against what exists | The value and the list it names come from different bindings, in either order; neither order may lose the selection. |
| The backend keeps a running handler alive | A button that closes its own dialog or removes its own row is ordinary UI, not an edge case. |
| A recording backend as the reference | Every mount behaviour is asserted as a log or a dump without a toolkit, and the real backends are held to the same cases through the probe. |
