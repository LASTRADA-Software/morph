# Theme tokens — design

An application's look is data: a theme is a set of **DTCG 2025.10** token files, the format a design tool exports,
served in the bundle, checked when the bundle is registered, resolved on the client into the closed `ui-theme/1`
token set, and applied to the renderer. This implements the token parts of spec 6 §6
(`docs/superpowers/specs/2026-10-08-app-hosting-design.md`).

| Header | What it holds |
|---|---|
| `include/morph/ui/theme.hpp` | `parseTokens`, `resolveTokens`, `parseThemeIndex`, `resolveTheme`, `checkTheme`, `colorOf`, `kThemeTokens`, `themeValues`, `unreadThemeTokens`, `themeProblems`, `highContrastTheme` |
| `include/morph/ui/service.hpp` | `UiRegistry` checks themes at `addFile` and `build` |
| `include/morph/qt_quick/theme.hpp` | `qt_quick::applyTheme`, `qt_quick::setPlatformContrast` |

## Contents

- [Token files](#token-files)
- [Aliases and layering](#aliases-and-layering)
- [The theme index](#the-theme-index)
- [At registration](#at-registration)
- [What the client reads](#what-the-client-reads)
- [Surfaces](#surfaces)
- [The closed set](#the-closed-set)
- [On Qt Quick](#on-qt-quick)
- [High contrast](#high-contrast)
- [Icons](#icons)
- [Design decisions](#design-decisions)
- [Not yet](#not-yet)

## Token files

A token file is a JSON object of groups and tokens. A **token** is an object with `$value`; a **group** is any other
object, and groups nest. A token's `$type` is its own or the nearest enclosing group's. `$description`,
`$extensions`, `$deprecated` and other `$` keys are ignored.

A token holds no tokens, as DTCG requires: an object with `$value` and a member that does not start with `$` is
refused, naming the token and the member. A name cannot be a token and a group at once in nested JSON, so a token
that has parts is written as a group whose **`$root`** member is the token. `$root` is the token at the group's own
path, so `color.ok.$root` is `color.ok`:

```json
{ "color": { "$type": "color",
             "ok": { "$root": { "$value": "#17602F" }, "bg": { "$value": "#E2F4E8" } } } }
```

gives `color.ok` and `color.ok.bg`, and a file that writes `"ok": { "$value": "#17602F" }` gives the same `color.ok`.
An alias names either spelling: `{color.ok.$root}` is read as `{color.ok}`. Across layers the later file wins, as for
any path. `$root` at the top of a file is refused, since there is no group path to name.

```json
{ "color": { "$type": "color",
             "surface": { "$value": { "colorSpace": "srgb", "components": [1, 1, 1], "hex": "#ffffff" } },
             "accent":  { "$value": "#2563EB" }, "focus": { "$value": "{color.accent}" } },
  "space": { "$type": "dimension", "2": { "$value": { "value": 8, "unit": "px" } } } }
```

`parseTokens` checks the shape of the simple types and of `shadow`, and accepts the other composite ones unchecked:

| `$type` | Value |
|---|---|
| `color` | `"#rgb"`, `"#rrggbb"`, `"#rrggbbaa"`, or the 2025.10 object: its `hex`, or `srgb` `components` from 0 to 1 with an optional `alpha` |
| `dimension` | `{"value": n, "unit": "px" \| "rem"}` |
| `duration` | `{"value": n, "unit": "ms" \| "s"}` |
| `number` | a number |
| `fontFamily` | a name, or a non-empty list of names |
| `fontWeight` | 1 to 1000, or a DTCG weight name (`semi-bold`, …) |
| `shadow` | `{"color", "offsetX", "offsetY", "blur", "spread"}` with a colour and four dimensions, or a non-empty list of them |
| `strokeStyle` | `solid` or `dashed` where the set reads it (`border.style`), refused at `checkTheme` otherwise; accepted unchecked elsewhere |
| `keyword` | one of the names the token's spec lists (`shape.iconOnly`, `font.overline.case`, `field.caption.case`, `collapsible.marker`), refused at `checkTheme` otherwise; DTCG has no type for a switch, and `strokeStyle` names stroke dashes only, so this is a `ui-theme/1` type; accepted unchecked elsewhere |
| `typography`, `border`, `gradient`, `transition`, `cubicBezier` | accepted unchecked |

A token of another `$type` stays in the parsed set with its type and no value check; `themeValues` ignores a path
whose type is not the set's, and the report in [What the client reads](#what-the-client-reads) names it. Refused: text that is not a JSON object or nests deeper
than `kMaxJsonDepth`, a must-understand (`!`) name, a name with `.`, `{` or `}`, a member that is not an object, a
token with no type that is not a plain alias, a value that does not have its type's shape, `$extends`, and more than
16384 tokens, and a token that holds members. A colour in another colour space with no `hex` is refused rather than
converted.

## Aliases and layering

A `$value` that is exactly `"{a.b}"` is an alias of the token at `a.b`; the same string inside a composite value
(a shadow's `color`) is replaced by its target's value. `resolveTokens(layers)` layers the files in order, a later
file replacing a token of the same path, then resolves every alias against the layered set. An alias with no
`$type` takes its target's; one with a `$type` must match it. Refused, naming the path or the chain:

- an alias cycle, including one that only the layering closes;
- an alias to a token no layer has;
- a chain of more than 64 aliases (`kMaxAliasChain`): 64 aliases from a token to a value that is no alias resolve,
  65 are refused, whatever order the token paths sort and resolve in; an alias inside a composite value counts as
  one. Resolution is bounded whatever the input;
- a resolved theme of more than 65536 JSON nodes (`kMaxResolvedNodes`, inclusive; every value, member and element is
  one), or a resolved value nested deeper than 64 levels (`kMaxJsonDepth`): an alias inside a composite value copies
  its target's resolved value, so each copy is checked before it is made, and a small file that doubles a value at each
  level is refused rather than resolved;
- a typed alias to a token of another type;
- a resolved value that does not have its type's shape.

## The theme index

A theme index is a `theme` bundle file whose top level has a string `vocab`:

```json
{ "vocab": "ui-theme/1",
  "base": "theme/base.tokens.json", "light": "theme/light.tokens.json", "dark": "theme/dark.tokens.json",
  "density": { "comfortable": "theme/comfortable.tokens.json", "compact": "theme/compact.tokens.json" },
  "surfaces": { "sidebar": "theme/sidebar.tokens.json" } }
```

`base` is required; every other string member is a named variant; `density` and `surfaces` map names to files;
`icons` maps icon names to `icon` files ([Icons](#icons)). Each list holds at most 16 names, and the icon set at most
256. `resolveTheme(index, files, variant, density,
surface)` layers `base`, then the variant, the density and the surface, each optional, and resolves.

## At registration

`UiRegistry::addFile` parses a `theme` file as an index when it has a string `vocab` and as a token file otherwise,
and refuses one that does not parse. `build` checks each index with `checkTheme`: every combination of a variant (or
none), a density (or none) and a surface (or none) over `base` must resolve from the bundle's token files, so a
cycle, a missing reference, or a file the index names that the bundle lacks refuses the bundle, naming the index and
the combination (`base + dark + density compact: …`). At most 17³ combinations are resolved.

## What the client reads

The closed set below is all that draws. A token file may hold more: a design tool's export carries tokens for other
platforms, and a palette that the set's tokens alias. `unreadThemeTokens(index, files)` names, over every file the
index lists, each token that is neither a path of the set nor reachable from one through aliases (a plain alias, or one
inside a composite value, followed transitively through every file that has the path), and each token of a `$type`
ui-theme/1 reads no token of. A palette token that a set token aliases is read; `color.sucess` is not. A path is
reported once, with the first file that has it.

The report is not a refusal: the application still starts. `UiRegistry::build` logs each at warn
(`[ui-serve] theme <index>: <file>: the token <path> is not a ui-theme/1 token and no token of the set refers to it,
so nothing draws it`, or `… is of type <t>, which ui-theme/1 does not read`), and `applyBundleTheme` returns them among
its problems, which the Qt Quick frontend logs. `themeProblems` gives both channels the same sentences.

A theme whose text cannot be read on its fills is reported the same way. `themeContrastProblems(values)` checks the
WCAG 2.1 AA ratios: `color.text` and `color.muted` at 4.5:1 on `color.hover`, `color.selection`, `color.track` and
`color.controlSurface` (muted is body and caption text, so it gets what text gets); each tone (`ok`, `warn`, `err`,
`info`, `neutral`) at 4.5:1 on its own `.bg`, the pair a banner's message and a badge draw; and `color.controlBorder`
at 3:1 on `color.controlSurface`, the fill it encloses (a component boundary). The outline is not checked against
`color.surface`: on a tinted surface the control's own fill sets it apart, and by default the two fills are one. Each
fill is composited over `color.surface` when it is translucent (for example `color.hover: color.text is 1.50:1 on it,
below 4.5:1`), and `themeProblems` runs it for the base and for each surface's resolved values. A tone is not checked
on `color.surface`: a surface that restates only its own roles inherits the base's tones, and a dark one that shows no
toned text would be reported for all five. The defaults hold every pair; the closest are muted on the selection
(4.59:1), the neutral tone on its fill (4.88:1) and the control outline (3.26:1). The theme is still applied.

## Surfaces

A surface is a named set of colour roles a node and everything inside it draw with (`Common::surface`). Seven are
built in, so an application gets the shell's look with no theme file; a theme index's surface of the same name
replaces one, and declares any other:

| Surface | Background | Colour roles |
|---|---|---|
| `page` | `color.background` | the theme's |
| `card` | `color.surface`, with `radius.card`, a border and `elevation.card` | the theme's |
| `sidebar` | `#1f2430` | text `#c9ccd6`, muted `#a0a6b7`, accent `#4c8dff`, selection, border, track and divider `#2f3646`, control fill `#2a3040`, control outline `#767e92`, hover `#ffffff14`, the neutral tone `#a0a6b7` and the four tones `ok` `#66bb6a`, `warn` `#ffb74d`, `err` `#f48a88` and `info` `#64a8ff` (each tone's colour, dot and border are that colour, its fill that at 15 %; the theme's tones, drawn for a light surface, are below 3:1 on `#1f2430`), no selection text (a theme's base-level `color.selectionText` is meant for light surfaces and does not reach it; a declared `sidebar` surface sets its own, and a selected item's text is the sidebar's text); the rest the theme's; a theme that recolours a tone for the sidebar declares it in a `sidebar` surface. These colours must pass `themeContrastProblems` as a theme's own roles do: muted text 4.5:1 on hover, selection, track and control fill, each tone 4.5:1 on its own fill, the selected item's text 4.5:1 on the selection, the control outline 3:1 on the control fill |
| `toolbar` | `color.surface`, with a border `#e3e5ea` | the theme's |
| `bar` | `color.surface`, with no border, radius or shadow; the bars `pinned` writes | the theme's |
| `toolbarJoined` | the `bar`'s: `color.surface`, no border | the `bar`'s, through its own scheme whose every role is bound to `bar`'s, so a theme that restyles `bar` restyles it too and one that declares `toolbarJoined` replaces these roles alone; the shell draws its top bar on it while the page continues the head's block |
| `paper` | `#ffffff`, with a `#d2d7de` hairline border and `elevation.card` | text `#1c1e21`, muted `#4d5461`, accent and focus `#17784a`, selection `#e2f4e8`, selection text `#1c1e21`, border and track `#d2d7de`, divider `#e6e9ed`, control fill `#ffffff`, control outline `#868e9a`, hover `#1d1d1f14`, the neutral tone `#4d5461` and the four tones `ok` `#17602f`, `warn` `#7a4a00`, `err` `#9b1c1c` and `info` `#1f3fa8` (each tone's fill that colour at 15 %), the table header rule `#dde1e6`; every role a literal, so none comes from a dark theme, because it is the sheet of a document page ([`document_page.md`](document_page.md#the-page)). A theme may replace it by name. `themeContrastProblems` checks it: a test reads the roles from `ownPaperScheme` in `Theme.qml` itself and runs the check on them. The terminal draws no surface for it |

A surface's `border.style` and `list.selection` are read like any token of it. While it is `dashed`, the outline of a button, a badge and an input on the surface is stroked in dashes (a `MorphDashedOutline`) in place of the solid border; the surface's own background has no border to dash, except a card's and a toolbar's, which stay solid. A round button or badge (`shape: round`) draws the surface's background with its own corners, half its height, so no square shows behind it. While a surface's `list.selection` is `fill`, a selected list item on it is marked by the selection colour alone, and its label and content draw in the surface's selection text, which is its text colour while it sets no `color.selectionText`.

**In the client.** A bundle carries its theme files by id (`Bundle::themes`). Once a bundle is open and before the
shell mounts, the Qt Quick frontend applies it with `applyBundleTheme`: the index's `base`, and each of its surfaces
resolved with its layer; a bundle without a theme index restores the defaults. It does so unless the frontend is told
to ignore the bundle's theme (`FrontendConfig::bundleTheme`), for an application that applies its own. No variant or
density is chosen yet.

Every built-in surface sets every role `MorphScheme` declares, either bound to the theme's value or as a literal of
its own palette, so the dark sidebar, which holds the navigator's search field and pin buttons, is not drawn with the
light defaults (white controls under light text, a light outline, an invisible hover). `toolbar`'s border is its own
`#e3e5ea`.

A theme's surface is resolved with its layer over the theme (`resolveTheme(…, surface)`), so a role it does not set
is the theme's. Surfaces do not nest their colours: a card inside a sidebar is a card. A dialog and a drawer draw on
`card`, whatever surface encloses the node that declares them. A panel draws on `card` unless it names a surface; an
empty surface is the default; a panel on a card (a panel in a panel, a dialog or a drawer) draws its border and fill but
no shadow, since a card on a card has no elevation; a flat panel names `page`. A surface name that is neither
built in nor in the theme draws nothing and changes no colour.

## The closed set

`kThemeTokens` is the closed `ui-theme/1` set, each path with its kind and the `MorphUi` default:

| Paths | Kind |
|---|---|
| `color.surface`, `color.text`, `color.muted`, `color.accent`, `color.focus`, `color.border`, `color.selection` | colour |
| `color.ok`, `color.warn`, `color.err`, `color.info`, `color.neutral`, each with `.bg`, `.border` and `.dot`; `color.neutral` and its parts default to `#636366`, `#63636626`, `#636366`, `#636366`, so the neutral tone is drawn like the others rather than following `color.muted` | colour |
| `color.hover` (`#1d1d1f14`): the fill under a hovered or pressed list item, ghost button, segmented option and menu entry; translucent, so it darkens whatever light surface it lies on by one step and keeps its text readable | colour |
| `color.controlSurface` (`#ffffff`): the fill of a text input, a text area, a select's field, a date input, a check box's box and a normal or danger-outline button; a scheme role, so a surface that sets only `color.surface` leaves its controls on it. A read-only input keeps its own fill | colour |
| `color.controlBorder` (`#8e8e93`, 3.26:1 on white): the outline of those controls at rest; a theme that sets `color.border` alone no longer moves them. A focused control's outline stays `color.focus`, a toned one's its tone's border | colour |
| `color.divider` (`#dcdce0`): a table's row rules and the rules of a divided list; `color.border` stays the outline of a card, a panel, a popup and a table | colour |
| `color.dialogRule`: the rules inside a dialog and a drawer (under the head, above the footer). No default: while a theme does not set it they draw the card surface's `color.divider`. Read from the theme only, not per surface | colour |
| `color.placeholder`: the text an input shows while it is empty (a text input, a text area, a date input, a file picker's path), read per surface. No default: where neither the surface nor the theme sets it, a placeholder draws that surface's `color.muted`. The built-in sidebar takes it only from a declared `sidebar` surface, since its text colours are its own palette. The terminal keeps drawing a placeholder dim | colour |
| `color.scrim` (`#0000004d`, black at 30 %): the dim over the window behind a modal dialog or drawer; a sheet draws none | colour |
| `color.track` (`#e5e5ea`): the unfilled part of a progress bar, and the segmented select's track | colour |
| `color.table.header` (transparent) | colour |
| `color.table.headerRule` (transparent): the 1 px rule under a table's header, in the header's last pixel row. It maps to `Theme.tableHeaderRule` and from there to every built-in scheme (`toolbarJoinedScheme` takes `barScheme`'s) and every surface a theme declares, so a table draws it whether it sits on the page, in a card or on a declared surface. It is its own colour because a header is often closed in a darker line than the rules between rows. The terminal reads no table colour and draws no rule | colour |
| `color.disabled.text` (`#8e8e93`), `color.disabled.bg` (`#f2f2f7`), `color.disabled.border` (`#e5e5ea`): a disabled button's caption and icon, fill and outline. Read once for the whole theme, not per surface. The terminal draws a disabled button dim and reads no token | colour |
| `input.paddingX` (8): the inner inset of every input on each side, the distance from a text input's, a text area's, a date input's or a select's border to its text (and to its prefix, icon and unit); a negative value is refused by `checkTheme` as `input.paddingX: must not be negative`. The terminal pads its inputs by cells and reads no dimension | dimension, in px |
| `head.paddingY` (0): the space above and below the line of the shell's expanded head bar, in px; 0 keeps the bar's own gap (spacing step 2, 8 px), and any value above 0 replaces it, a smaller one included. The compact bar is unchanged. A negative value is refused by `checkTheme` as `head.paddingY: must not be negative`. The terminal reads no dimension, so its head keeps its rows | dimension, in px |
| `actions.gap` (0): the space between the actions of a row of actions, in px: an overlay's footer and an `actionBar` placed in a page, which the head's trail and the workspace's overlay footer (`overlay_actions`) are, as is a horizontal `forEach` directly in an `actionBar`; 0 keeps spacing step 2 (8 px). A negative value is refused by `checkTheme` as `actions.gap: must not be negative`. The terminal reads no dimension, so a row of actions keeps its step 2 between its buttons | dimension, in px |
| `tabs.paddingX` (0), `tabs.gap` (0): a tab's inset on each side of its label, which is also how far the active underline runs past the label, and the space between two tabs, drawn as a leading inset on each tab after the first so that it stays clickable; 0 keeps spacing step 3 for the padding and no gap. A negative value is refused by `checkTheme` as `tabs.paddingX: must not be negative`. The terminal reads no dimension | dimension, in px |
| `table.cellPaddingX` (8), `table.cellPaddingY` (4): the inset of a table cell and of a header label on each axis; a row is as tall as its tallest cell plus twice the vertical inset, and at least `Theme.targetHeight − 8`. The terminal keeps its one-column gap between cells and no vertical padding | dimension, in px |
| `color.chart.1` … `color.chart.4` (`#0072b2`, `#c25400`, `#00805e`, `#a8508a`): a chart's series colours, in drawing order | colour |
| `color.table.busy` (`#1565c0`, the info colour): the 3 px bar a table row an action of this session is working on draws just inside the selection's bar. The terminal draws a glyph and reads no colour | colour |
| `color.table.locked` (`#8e8e9338`, grey at 22 %): the wash over the cells of a table row another user holds; translucent, so the cells read through it. The terminal draws a glyph and reads no colour | colour |
| `color.table.summary` (`#8e8e931f`, grey at 12 %): the surface a table's summary row is drawn on; translucent, so the row's background reads through it. The terminal draws `Σ` in the row's gutter and reads no colour | colour |
| `opacity.stale` | number |
| `opacity.muted` (0.55): the opacity of a table row kept in view although it no longer matches the filter. `opacity.stale` and `opacity.muted` outside 0 to 1 are refused by `checkTheme` as `<path>: must be between 0 and 1`. The terminal draws such a row dim | number |
| `space.0` … `space.5`, defaults 0, 4, 8, 12, 16, 24 | dimension, in px |
| `color.background` (`#f2f3f7`) | colour |
| `radius.control` (6), `radius.card` (10), `radius.badge` (4: a tag, a chip and a select option), `control.height` (32) | dimension, in px |
| `control.touchHeight` (44, the common minimum touch target): a sibling of `control.height` | dimension, in px |
| `control.touchTextSize` (0): the size of a control's own text while the window's width class is compact; 0 keeps the body size. A negative value is refused by `checkTheme`. The terminal draws no text sizes and ignores it | dimension, in px |
| `button.smallHeight` (0), `button.smallTouchHeight` (0): the height of a `size: small` button, on the desktop and while the window is compact; 0 keeps the control height and the touch target. They apply to every small button in the theme, and either may be above or below `control.height` and `control.touchHeight`: a theme that sets `button.smallTouchHeight` below `control.touchHeight` takes the touch target onto itself. A negative value is refused by `checkTheme`. The terminal draws a small button on one row and ignores them | dimension, in px |
| `font.size.body`, `font.size.heading` (0: the platform font's size, and the body size ×1.3): a body size alone, with no `font.family`, draws the body text in the platform family at that size | dimension, in px |
| `font.size.small` (0: the body size ×0.85, rounded): a table header's label, the `small` text role; `font.size.caption` (0: ×0.92, rounded): a field's caption above its control, a stacked key-value's captions and the `caption` and `label` text roles; `font.size.mono` (0: the body size): the `mono` role; `font.size.display` (0: ×1.7, rounded): the `display` role; `font.size.headline` (0: ×1.5, rounded): the `headline` role, which a screen's `titleRole` selects for the head's title. Each derives from the body size, none from another new token, so what a theme leaves unset never depends on what else it sets | dimension, in px |
| `font.weight.strong` (700): the weight of every strong font (`strongFont`, `headingFont`, the table header, a section, a strong run) | font weight: a number from 1 to 1000 or a DTCG weight name (`semi-bold` is 600), read into `ThemeValues::numbers` |
| `font.weight.button` (700): the weight of a button's strong caption (a filled, small or square button); `font.weight.strong` stays the weight of every other strong font | font weight, as `font.weight.strong` |
| `font.family` (none: the platform font) | font family: a name, or a list of names in order of preference |
| `font.mono` (none: the platform's fixed-pitch font), the family of the `mono` text role: a sibling of `font.family`, as the set keeps one spelling per path | font family, as `font.family` |
| `border.style` (`solid`): how the outline of a button, a badge and an input is stroked on a surface, `solid` or `dashed`; read per surface, so one surface (an empty plate well) can draw dashed controls while the rest draw solid | stroke style: `solid` or `dashed`, read into `ThemeValues::strokes`; any other value is refused by `checkTheme` as `border.style: only solid and dashed are drawn` |
| `shape.iconOnly` (`default`): whether a push button or a button-style menu whose caption is an icon alone, and which gives no `shape` of its own, is drawn square (`square`, as `shape: square` on a button). It covers the head's `⋯`, the compact shell's ☰ and a screen's `⋯` menus. Read once for the whole theme, not per surface. The terminal reads no theme token and draws `[ ⋯ ]` either way | keyword: `default` or `square`, read into `ThemeValues::keywords`; any other value is refused by `checkTheme` as `shape.iconOnly: only default and square are drawn` |
| `font.overline.case` (`none`): how the `overline` text role draws. `none` draws it as `section` (body size, strong, muted); `uppercase` draws it at the small size, strong, muted, in capitals, letter-spaced by `0.05 × Theme.smallPixels`. The text is written as it reads and the frontend draws the capitals, so the accessible name stays as written. The terminal draws it bold and muted, as written, whatever the token | keyword: `none` or `uppercase`; any other value is refused as `font.overline.case: only none and uppercase are drawn` |
| `field.caption.case` (`none`): how a field's caption draws, a `Label` text (a form cell's caption included), `MorphField`'s own caption and a table's column headers. `none` draws it in `captionFont`; `uppercase` draws it as an uppercase overline is drawn: the small size, strong, in capitals, letter-spaced by `0.05 × Theme.smallPixels`. The text is written as it reads and the frontend draws the capitals, so the accessible name stays as written. The terminal draws it as written, whatever the token | keyword: `none` or `uppercase`; any other value is refused as `field.caption.case: only none and uppercase are drawn` |
| `collapsible.marker` (`shown`): whether a collapsible section's header and a collapsible panel's header draw their ▸/▾ chevron (`shown`) or not (`none`). With `none` the header keeps everything else: it is still the whole row's toggle, at least a touch target tall, with its role, its name and its expanded state, so the state stays where assistive technology reads it. Read once for the whole theme. The terminal reads no theme token and keeps its `▸ `/`▾ ` heading | keyword: `shown` or `none`; any other value is refused as `collapsible.marker: only shown and none are drawn` |
| `list.selection` (`accent`): how a selected list item (an item-style button: the navigator's entries, menus drawn as lists, a document's list items) is marked. `accent` draws the selection colour and a 3 px accent bar at the leading edge; `fill` draws the selection colour alone. The item's text is `color.selectionText` under either look. Read per surface, as `border.style` is, so one surface (the sidebar) can fill while the rest keep the bar; a surface that does not set it keeps the theme's, the built-in sidebar and bar included. The terminal marks a selected item by inverting it and reads no theme token | keyword: `accent` or `fill`; any other value is refused as `list.selection: only accent and fill are drawn` |
| `color.selectionText`: the text of a selected item-style button (its label, icon and the `Normal`-role text of its content), read per surface. No default: where neither the surface nor the theme sets it, a selected item's text is that surface's `color.text`. A table's selected row is not an item-style button and keeps `color.text`. The built-in sidebar takes it only from a declared `sidebar` surface, since its text and selection colours are its own palette. The terminal marks a selected item by inverting it and reads no colour token. A theme that sets it must hold it 4.5:1 on `color.selection` | colour |
| `elevation.card` (`#00000014`, offsets 0 and 2, blur 10, spread 0): the shadow under a panel that names no surface and under a `card` surface | shadow; of a list of layers, the first |
| `elevation.dialog`: the shadow under a dialog and a drawer (its `blur` is the CSS blur radius: the shadow is a Gaussian of deviation half of it). No default: while a theme does not set it, a dialog and a drawer draw `elevation.card`'s value | shadow, as `elevation.card` |
| `elevation.popup` (`#00000024`, offsets 0 and 8, blur 24, spread 0): a menu's, a dropdown's and a date picker's shadow | shadow, as `elevation.card` |

`themeValues(resolved)` gives every path of the set the theme's value when the theme has it with the set's type, and
its default otherwise; a token outside the set is ignored. A dimension is read in px, and a `rem` is 16 px
(`kPixelsPerRem`): the renderers do not change the root font size. `ThemeValues` keeps colours, numbers and
dimensions in three maps, shadows in a fourth, font family lists (`families`) in a fifth, stroke styles (`strokes`) in a sixth, and keywords (`keywords`) in a seventh.

The six `space` tokens are the spacing scale: `space.<step>` is how far apart a `gap` or `padding` of that step puts
things (`docs/spec/ui/view_tree.md`, the spacing step). Other `space.*` paths, `control.*`, `font.*` and
`elevation.*` are resolved and checked like any token, and join the set with the components that read them.

## On Qt Quick

The `MorphUi` `Theme` singleton's colour roles and `staleOpacity` are writable properties whose values are the
`ui-theme/1` defaults. `qt_quick::applyTheme(engine, values)` sets them on the engine's `Theme` instance:

| `Theme` | Token |
|---|---|
| `text`, `muted`, `surface`, `border`, `neutral`, `selection`, `accent`, `focus`, `hover`, `track`, `controlSurface`, `controlBorder`, `divider` | `color.<same name>` |
| `neutralBg`, `neutralBorder`, `neutralDot` | `color.neutral.bg`, `color.neutral.border`, `color.neutral.dot` |
| `error`, `success`, `info`, `warn` | `color.err`, `color.ok`, `color.info`, `color.warn` |
| `successBg`, `successBorder`, `successDot` | `color.ok.bg`, `color.ok.border`, `color.ok.dot` |
| `warnBg`, `warnBorder`, `warnDot` | `color.warn.bg`, `color.warn.border`, `color.warn.dot` |
| `errorBg`, `errorBorder`, `errorDot` | `color.err.bg`, `color.err.border`, `color.err.dot` |
| `infoBg`, `infoBorder`, `infoDot` | `color.info.bg`, `color.info.border`, `color.info.dot` |
| `tableHeader` | `color.table.header` |
| `tableHeaderRule` | `color.table.headerRule` |
| `chart1` … `chart4` | `color.chart.1` … `color.chart.4` |
| `scrim` | `color.scrim` |
| `staleOpacity` | `opacity.stale` |
| `mutedOpacity` | `opacity.muted` |
| `tableBusy`, `tableLocked`, `tableSummary` | `color.table.busy`, `color.table.locked`, `color.table.summary` |
| `space` (six px lengths) | `space.0` … `space.5` |
| `background` | `color.background` |
| `touchTextSize`, `smallHeight`, `smallTouchHeight` | `control.touchTextSize`, `button.smallHeight`, `button.smallTouchHeight` |
| `radiusControl`, `radiusCard`, `radiusBadge`, `controlHeight`, `touchHeight`, `bodySize`, `headingSize` | `radius.control`, `radius.card`, `radius.badge`, `control.height`, `control.touchHeight`, `font.size.body`, `font.size.heading` |
| `tableCellPaddingX`, `tableCellPaddingY` | `table.cellPaddingX`, `table.cellPaddingY` |
| `smallSize`, `captionSize`, `monoSize`, `displaySize`, `headlineSize` | `font.size.small`, `font.size.caption`, `font.size.mono`, `font.size.display`, `font.size.headline` |
| `strongWeight` | `font.weight.strong` |
| `buttonWeight` | `font.weight.button` |
| `disabledText`, `disabledFill`, `disabledBorder` | `color.disabled.text`, `color.disabled.bg`, `color.disabled.border` |
| `cardShadowColor`, `cardShadowOffsetX`, `cardShadowOffsetY`, `cardShadowBlur`, `cardShadowSpread` | `elevation.card` |
| `popupShadowColor`, `popupShadowOffsetX`, `popupShadowOffsetY`, `popupShadowBlur`, `popupShadowSpread` | `elevation.popup` |
| `fontFamilies` | `font.family` |
| `monoFontFamilies` | `font.mono` |
| `iconOnlySquare` (true for `square`) | `shape.iconOnly` |
| `overlineCaps` (true for `uppercase`) | `font.overline.case` |
| `fieldCaptionCaps` (true for `uppercase`) | `field.caption.case` |
| `collapsibleMarker` (true for `shown`) | `collapsible.marker` |
| `selectionText`, `hasSelectionText` (a role of every scheme; the theme's own is bound by the built-in schemes, a declared surface's is written from its resolved values) | `color.selectionText` |
| `placeholder`, `hasPlaceholder` (a role of every scheme, with `placeholderText` reading the colour or the muted one; the theme's own is bound by the built-in schemes, a declared surface's is written from its resolved values) | `color.placeholder` |
| `dialogRule`, `hasDialogRule` (`dialogRuleShown` reads the colour, or the card scheme's divider while none is set) | `color.dialogRule` |
| `dialogShadowColor`, `dialogShadowOffsetX`, `dialogShadowOffsetY`, `dialogShadowBlur`, `dialogShadowSpread`, `hasDialogShadow` (`dialogShadowShown*` read these, or the card's while none is set) | `elevation.dialog` |
| `listSelectionFill` (true for `fill`; a role of every scheme, written for each surface from its own resolved values) | `list.selection` |
| `inputPaddingX` | `input.paddingX` |
| `headPaddingY` | `head.paddingY` |
| `actionsGap`, `actionSpacing` (`actionsGap` while above 0, else `spaceOf(2)`) | `actions.gap` |
| `tabPaddingX`, `tabGap`, `tabInsetX` (`tabPaddingX` while above 0, else `spaceOf(3)`) | `tabs.paddingX`, `tabs.gap` |

**A chart's colours.** A series reads `chart1` to `chart4` of its widget's scheme in order; a reference line and a
marked point read their tone's colour (`muted` for neutral). Each default holds 3:1 against `color.surface` and
`color.background` (WCAG 1.4.11): 5.19, 4.60, 4.94 and 5.02:1 on white. No four colours stay apart from the four
tone colours under colour-vision deficiency, so a chart never tells series apart by colour alone: each also has its
own marker shape (a `Bars` series its place in the bar group, in the legend's order), a marked point a cross no series uses, and a clipped point an open triangle. A dark theme sets its
own four, as it sets every colour.

**Touch targets follow the width class.** While the window's width class is `compact`, the backend sets
`Theme.touchTargets`, and every control is drawn at `Theme.targetHeight`: at least `control.touchHeight`, else
`control.height`. A button's and an input's background, a text area (twice it) and a table row (8 px less) read it;
a check box and a tab button take it as their least height while `touchTargets` holds, their indicator and label
keeping their size. The width class stands in for touch input, and is not a density layer: it is a fact about the
window, not a choice. While `touchTargets` holds and `control.touchTextSize` is above 0, a control's own text is drawn
at that size (`Theme.controlTextPixels`, through `Theme.controlFontOf(weight)`): the text of a text input with its
prefix and unit label, of a text area, a date input and a select with its segments, and a push button's caption at
`size: normal`. Every push button the library draws follows it, at a `MorphButton`'s weights (the button weight for a
filled or square button, the normal weight for an outline, ghost or danger outline one): a banner's action in the ghost
or button style, a button-style menu's trigger, a file picker's path field and its button, and an empty state's
action. The banner's message, a `link` action, the dismiss glyph, a sheet's dismiss button (an item-style header
button) and a menu's entries stay at the body font. The prominent input keeps the heading size, a `mono` control the mono size, a small button the small
step, and an item-style button, a field's caption, a popup list and the labels of radio selects, check boxes and tabs
the body size. Units keep reading the body font, so no unit moves. A `size: small` button is drawn at
`Theme.smallButtonHeight`: `button.smallTouchHeight` while `touchTargets` holds and it is set, else the touch target;
`button.smallHeight` otherwise, else the control height. The terminal is unchanged: a cell is the target.

`Theme.bodyPixels`, `headingPixels`, `smallPixels`, `captionPixels`, `monoPixels`, `displayPixels` and `headlinePixels` are the font
sizes the components use: a size of 0 derives from the platform font (`Theme.platformMetrics`), the body its size, a
heading 1.3 times the body, and the others as the closed set lists. Every `MorphUi` text and control draws in
`Theme.bodyFont` (`strongFont` where it is emphasised and for a `section` text, which is also muted, `headingFont`
for a heading, `smallFont` and `smallStrongFont` for a `small` text, `tableHeaderFont` for a table header's label (`smallStrongFont`, or `fieldCaptionFont` while `field.caption.case` is `uppercase`), `captionFont` for a
field's caption (`fieldCaptionFont` while `field.caption.case` is `uppercase`), `displayFont` for a `display` text, `headlineFont` for a `headline` text): the theme's families at the font's size, or the platform font
untouched while the theme names no family and sets no `font.size.body`. Every strong font draws at `Theme.strongWeight`, moved to the nearest weight the family has an upright face of
(`Theme.textWeightOf`, `monoWeightOf` for the mono families; the CSS font-matching order: a request under 400 looks
lighter first, one over 500 heavier first, one from 400 to 500 up to 500, then lighter): Qt asked for a weight a family
lacks (500 on a family with only regular and bold faces) can draw an italic face, and a weight never changes the style.
`applyTheme` writes the lookup for the hundreds and the two weight tokens. A family Qt cannot resolve
falls back to Qt's own substitute, and `applyTheme` reports it (`font.family: none of <names> is installed`),
comparing `QFontInfo`'s family against the list.

A `mono` text draws in `Theme.monoFont`: `Theme.monoFamilies` at `monoPixels`, regular weight. `monoFamilies` is the
theme's `font.mono` (`monoFontFamilies`), or, while that is empty, the family of the platform's fixed-pitch font
(`QFontDatabase::systemFont(QFontDatabase::FixedFont)`), which the backend writes as `Theme.platformMonoFamily` when
it starts and on every `applyTheme`. A `font.mono` Qt cannot resolve is reported as `font.family`'s is
(`font.mono: none of <names> is installed`). The size is `font.size.mono`, the body size while it is unset.

**Units follow the theme's font, opt-in.** `Theme.metrics`, which the units read, is the theme's families at
`bodyPixels` while `fontFamilies` is set and the platform font otherwise, so the units and every `fixed(n)` are
unchanged until a theme names a family. `bodyPixels` derives from the platform metrics rather than from `metrics`, so
the size never depends on the metrics it feeds.

A theme that sets `font.size.body` without a family draws its body text in the platform family at that size
(`Theme.themedBody`), while the units still read the platform font, because `metrics` follows `fontFamilies` alone.
Two things follow: a `fixed(n)` width holds fewer body characters than the platform font's (about 8 % fewer at 13 px
against a 12 px platform font), and a `fixed(n)` height holds slightly less than n body lines, since `unitHeight` is
the platform font's line height.

Every `MorphUi` component binds to `Theme`, and a host component that imports `MorphUi` reads the same instance in
the same engine, so a theme reaches both, and applying another theme later updates what is mounted. It returns the
properties it could not set. Every colour row is also a role of each surface's `MorphScheme`, so a surface's own
tokens set it there. A progress bar reads two of them: its fill is `color.accent` on a `color.track` track. `MorphWidget`'s `toneBgOf`,
`toneBorderOf` and `toneDotOf` answer a tone's fill, outline and marker in a widget's scheme (the neutral tone's are
`color.neutral.bg`, `.border` and `.dot`); a filled badge fills with them, and an outline badge, a chip and a banner outline with them.

## High contrast

A person who asks their system for more contrast gets it in every morph application. morph ships two high-contrast
themes, one light and one dark, and the Qt Quick renderer draws in one of them while the platform reports the
preference.

### The shipped themes

`highContrastTheme(HighContrast::Light)` and `highContrastTheme(HighContrast::Dark)` are `themeValues()` with the
colours and the two opacities replaced; every other value is the default. The two are shipped rather than derived from
the system palette, since nothing guarantees what a derived palette holds, while these are held to the rules below by a
test.

- Each theme must set every colour of the closed set, the three that have no default included, so no default colour
  shows through.
- Each theme must pass `themeContrastProblems`.
- Text must hold 7:1 (WCAG 2.1 AAA): `color.text` and `color.muted` on `color.surface`, `color.background`,
  `color.hover`, `color.selection`, `color.track`, `color.controlSurface`, `color.table.header`,
  `color.table.summary` and `color.table.locked`; `color.selectionText` on `color.selection`; `color.placeholder` on
  `color.controlSurface`; each tone on its `.bg` and on `color.surface`; `color.accent` on `color.surface` and
  `color.hover`; `color.disabled.text` on `color.disabled.bg`; and the caption of a filled control, black or white, on
  `color.accent` and `color.err`.
- A boundary, a mark and a chart series must hold 3:1 (WCAG 1.4.11) on `color.surface`: `color.border`,
  `color.controlBorder`, `color.divider`, `color.dialogRule`, `color.table.headerRule`, `color.focus`,
  `color.table.busy`, `color.disabled.border`, each tone's `.border` and `.dot`, and `color.chart.1` to
  `color.chart.4`.
- `opacity.stale` and `opacity.muted` are 0.85, and `color.text` and `color.muted` drawn at them on `color.surface`
  must still hold 7:1.

`color.selection` itself is not held to 3:1 on the surface: muted text at 7:1 on it leaves no room. A selected item is
marked by its accent bar as well, unless the host's `list.selection` is `fill`.

### Following the platform on Qt Quick

The preference is Qt's, `QGuiApplication::styleHints()->accessibility()->contrastPreference()`. It belongs to the user,
so the renderer follows it unless the host turns that off.

- **From when.** An engine follows the preference from its first `Backend`, `applyTheme` or `applyBundleTheme` on. It
  must draw in high contrast from that call on when the preference is already on, and must follow each later change
  while screens are shown. `Theme.highContrast` is true while it does, for a host component that draws colours of its
  own.
- **Only colours change.** While high contrast is on, the `Theme` singleton's colour roles, `staleOpacity` and
  `mutedOpacity` are the shipped theme's. The host's sizes, spacing, fonts, weights, icons, keywords, shadows and dash
  styles must not change.
- **Every surface.** A surface's scheme draws the shipped theme's colours, a built-in surface's and a declared one's
  alike, so no surface keeps colours of its own; its `border.style` and `list.selection` stay its own. A scheme keeps
  its identity, so a mounted widget follows without being adopted again.
- **The host's colours return.** When the preference ends, each colour is the host's again: what `Theme` held when high
  contrast began, or what the host applied since. `applyTheme` and `applyBundleTheme` during high contrast take effect
  at once for everything that is not a colour, and keep the colours, a surface's included, for when it ends. A colour
  written to a `Theme` property directly during high contrast is lost when it ends or when the light and the dark theme
  swap.
- **Light or dark** is the platform's colour scheme (`QStyleHints::colorScheme`). Where that is `Unknown`, it is dark
  when the application palette's window text is lighter than its window. Windows needs the second rule: Qt reports
  `Unknown` there while a contrast theme is on, whichever one it is, and puts the contrast theme's own colours in the
  palette. The choice is made again when the colour scheme changes and when the platform's theme does
  (`QEvent::ThemeChange`), since a swap of one contrast theme for another changes neither the preference nor the
  scheme, and the palette is new only after the preference has been announced.
- **A filled control's caption** (a primary or danger button's, a filled menu trigger's, a checked box's mark, a done or
  failed step's mark) is `Theme.captionOn(fill)`: white on the host's colours and, during high contrast, black or white,
  whichever stands out more from the fill. A dark theme's accent must read on black as a ghost button's label, so it is
  too light for white.
- **The host's opt-out.** `setPlatformContrast(engine, PlatformContrast::Ignore)` stops an engine following. Called
  before the first backend exists, high contrast is never shown; called later, the host's colours return at once.
  `PlatformContrast::Follow` starts it again. A host run by `Frontend` calls it from `FrontendConfig::onEngine`.
- **Scope.** The preference is the process's; following it, and the host's colours kept meanwhile, are one engine's.
  Two engines each keep their own host's colours, and turning one off must not change the other. What follows is owned
  by its engine and ends with it. All of it is on the GUI thread.
- **Failure.** Reading the preference cannot fail: where nothing reports it, there is none. `applyTheme` reports a
  property it could not set, during high contrast as otherwise, except a colour it only keeps.
- **Platform.** Qt reports the preference from 6.10. Built against an older Qt, nothing reports it, and the renderer
  always draws the host's colours. From 6.10 Qt reads it on Windows (a contrast theme is on), macOS (*Increase
  contrast*) and the GNOME desktop; elsewhere it reports none. The colours of a Windows contrast theme are not taken
  over: the shipped theme is drawn.
- **The terminal** renderer does not follow it.

## Icons

A theme index's `icons` is the bundle's icon set: icon name (`isIconName`: `[a-z][a-z0-9.-]{0,63}`) to the id of an
`icon` file, SVG text of at most 64 KiB (`kMaxIconBytes`). `UiRegistry::build` refuses an index whose set names a
file the bundle lacks or one that is not an `icon` file, naming the index and the icon. The client loader fills
`ui::Bundle::icons` with each named icon's SVG.

- **Framework names.** The built-in components draw `empty` (an empty state without an icon of its own),
  `tone.info`, `tone.ok`, `tone.warn`, `tone.err` (a banner's tone), `nav.expand` and `nav.collapse` (a collapsible's
  and a panel's chevron), `select.open` and `select.close` (a closed and an open select's drop-down indicator; a set
  that lacks them leaves the select drawing `nav.expand` and `nav.collapse`), `close` (a dismissible banner's close button) and
  `date.pick` (a date input's calendar button), `more` (an overflow menu's trigger, `⋯`) and `nav.menu` (the compact
  shell frame's navigation menu, `☰`) and `chat.dictate` (the chat panel's Dictate button, which draws its label alone when the
  set lacks it), from the set when it names them, and as their built-in glyph or nothing
  otherwise, so a bundle without a set keeps the built-in look. `nav.back` and `nav.forward` are framework names
  too (`kFrameworkIcons`), though no built-in component uses them on its own: a document names them on a button.
  Qt Quick draws them as a vector chevron when the set does not name them: a push button with no label whose icon
  is `nav.back` or `nav.forward` (a pager's buttons) shows a `MorphChevron`, in the button's caption colour.
- **On Qt Quick.** `applyBundleTheme(engine, themes, icons)` hands the set to `Theme.icons` (name to a
  `data:image/svg+xml` URL) and `Theme.iconSvgs` (name to SVG text) and sets `Theme.iconSet`;
  `Theme.iconSource(name)` is the URL, or empty. It also writes `Theme.iconGlyphs`, name to glyph for every
  framework name that has one (`iconGlyph`, the glyphs the terminal draws), whether or not the bundle has a set. A button, a
  badge, an empty state, a menu entry and a single-line or password text input's leading `icon` draw a node's icon
  from the set when it names it, and the built-in text otherwise (a badge's and a menu entry's name before the label, a
  button and a text input nothing — a text input with no themed icon for its name shows no leading space at all).
  An icon-only push button the set does not name is never blank: with no label it draws, in order, the set's icon, a
  built-in chevron (`nav.back`, `nav.forward`), `Theme.iconGlyphs[name]`, and its accessible name.
- **`currentColor`.** A themed SVG that paints with `currentColor` is drawn in the colour of the control that shows it:
  `Theme.iconSourceIn(name, color)` answers the URL with every `currentColor` replaced by the colour's `#rrggbb`,
  cached by name and colour. A push button and a menu trigger draw it in their caption colour (white on a dark
  head through a ghost button's accent), a menu entry in its text colour, a badge in its label's colour and a text
  input's leading icon in the accent. An SVG without `currentColor` is drawn as it is, so an icon set that never
  uses it keeps its look.
  While the bundle declares a set, a node icon it does not name is reported once per name through the `Components`
  callback (`icon <name> is not in the theme's icon set`); without a set nothing is reported.
- **On the terminal.** Icons stay text: a framework name is drawn as its glyph (`iconGlyph`: `tone.ok` ✓, `tone.warn`
  !, `tone.err` ✗, `tone.info` i, `nav.expand` ▸, `nav.collapse` ▾, `select.open` ▾, `select.close` ▴, `close` ×, `date.pick` ▦, `more` ⋯, `nav.menu`
  ☰) before a badge's or a
  button's text, or a single-line or password text input's own text, and any other name is not drawn.

## Design decisions

| Decision | Chosen | Why |
|---|---|---|
| Where the variant list lives | A `theme` file of its own, the index | The bundle has no other place for it, and the manifest lists it with the token files. |
| Index or token file | A string `vocab` at the top | A DTCG file's top-level members are groups and tokens, objects. |
| When a theme is checked | Shape at `addFile`, resolution at `build` | Aliases cross files, and files arrive in any order. |
| Every combination checked | Up to 17³ resolutions | A density or a surface may alias a token only some variants have. |
| An alias chain bound | 64 | Resolution recurses; a hostile file must not exhaust the stack. |
| The token model | No toolkit | The terminal renderer and the server use it as well. |
| High contrast | Two shipped themes, followed by default | A palette derived from the system's colours has no guaranteed ratio; the preference is the user's, so a host opts out rather than in. |
| Where the host's colours wait during high contrast | `Theme`'s own are kept in C++; a surface's stay in a scheme of their own behind the one widgets hold | Writing over a built-in surface's scheme would destroy its bindings to the theme, and swapping the scheme object would leave mounted widgets on the old one. |
| How Qt Quick gets the values | Properties set on the existing `Theme` singleton | Every component already binds to it; no new QML type is registered. |

## Not yet

- `{"pref": "density"}` choosing a density at runtime.
- Units from the scale tokens rather than from the body font; `control.*` and `elevation.*` beyond those above in the
  closed set.
- The terminal renderer's palette mapping.
