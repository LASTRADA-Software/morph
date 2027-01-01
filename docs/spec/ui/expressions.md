# Expressions (`expr/1`) — design

Design spec for the expression language of the UI document (`include/morph/ui/expression.hpp`, implemented in `src/ui/expression.cpp`) and
the MessageFormat 2 subset its `t` reads (`include/morph/ui/message.hpp`). Every bound property,
query body, condition and command argument of a document is an expression: a JSON tree that
`parseExpression` reads into an immutable `ui::Expr`, `checkExpression` checks against the
document's names, and `evaluate` evaluates against an `Environment` — the interpreter's reactive
reads, or a `StaticEnvironment` of plain values.

Read this before adding a form or a function. A new form or function joins the current version,
`expr/1`, and a document that uses one needs a client that has it: an older client refuses the
document at load, since an unknown form or function is a load error, so a server that serves older
clients keeps such documents free of it. The shared corpus is
`tests/ui/corpus/expressions.json`, and the message corpus `tests/ui/corpus/messages.json`.

## Contents

- [Forms](#forms)
- [Semantics](#semantics)
- [Static checking](#static-checking)
- [Functions](#functions)
- [Formatting](#formatting)
- [Messages](#messages)
- [The environment](#the-environment)
- [Design decisions](#design-decisions)

## Forms

| Form | `ExprKind` | Reads |
|---|---|---|
| A JSON scalar, `{"lit": v}`, `{"lit": v, "as": "type"}` | `Literal` | The constant; `lit` wraps a list or a record. With `as`, the constant is read as a value of that type (`valueFromJson(json, type)`) and one the type does not admit is refused at load: `{"lit": "2026-01-02T03:04:05Z", "as": "timestamp"}` is an instant, which JSON alone writes only as text |
| `{"ref": "name.path"}` | `Ref` | A name, then a path (record fields by name, list elements by index) |
| `{"row": "path"}` | `Row` | A field of the innermost row; `""` is the whole row |
| `{"get": e, "path": "a.b"}` | `Get` | A path read out of any expression's value, as `ref` reads below its name |
| `{"query": "q"}` | `Query` | A query's value |
| `{"pending": "x"}`, `{"error": "x"}`, `{"errorKind": "x"}` | `Pending`, `Error`, `ErrorKind` | A query's or mutation's flight, error text and error kind |
| `{"refusal": "x"}` | `Refusal` | A query's or mutation's last failure when it was an action refusal: `null`, or `{code, args}` ([`refusals.md`](refusals.md)) |
| `{"result": "m"}` | `Result` | A mutation's last result |
| `{"can": "x"}` | `Can` | Whether the principal may run a query or mutation, or the client has `host:<command>`, or (`context`) a scope switcher with an option is installed, which is when `setContext` can run |
| `{"pref": "point.path"}` | `Pref` | A customization point's choice |
| `{"fn": "name", "args": [...]}` | `Call` | A library function |
| `{"t": "key", "fallback": "text", "args": {...}}` | `Call` (`t`) | The translated message |
| `{"if": [c, a, b]}` | `If` | `a` when `c` is true, else `b`. More conditions go into the same list, `[c1, a1, c2, a2, …, b]`: the value of the first that is true. A `null` condition makes the whole `null`, and nothing after the condition that decides is evaluated. Two levels however many conditions, where a nested `if` costs two each; a client that knows only three operands refuses a longer list |
| `{"obj": {...}}`, `{"list": [...]}` | `Object`, `List` | Constructors |
| `{"map": e, "as": "x", "to": e}`, `{"filter": e, "as": "x", "where": e}` | `Map`, `Filter` | Comprehensions over a list |
| `{"runs": e, "as": "x", "by": e}` | `Runs` | The list split into runs of adjacent elements whose `by` values are equal, each a record `{key, count, first, last, items}` |
| `{"sort": e, "as": "x", "by": e, "order": e}` | `Sort` | The list ordered by the value `by` gives each element; `order` is `"asc"` (also when absent or `null`) or `"desc"` |
| `{"env": "name"}` | `Env` | `widthClass`, `heightClass`, `pointer`, `locale`, `platform`, `online`, `backend`, `context` (see below) |
| `{"session": "name"}` | `Session` | `principal`, `userName`, `displayName`, `userKey`, `tenant`, `authenticated` |
| `{"host": "name"}` | `Host` | A value the application registered, `null` when absent |

A width class is the window's. A grid's `minColumnWidth`, a stretch's bounds and a wrapping row follow the room a node is given instead, which a sidebar or a pane's share changes without the window changing.

`widthClass` is the width of the surface the client draws on, in the unit `fixed(n)` counts: `compact` below 80
units, `medium` below 108 (`kExpandedWidthUnits`: the compact bound, 80, plus the shell sidebar's 28), `expanded` otherwise (`ui::widthClassOf`). The client sets it from its view backend before
the first mount and updates it on a resize. The terminal counts its columns, so an 80-column terminal is `medium`; Qt
Quick counts the window's width in `Theme.unitWidth`s. A document's breakpoints therefore sit at the same number of
its own units on both frontends.

`heightClass` is the height of that surface in the same unit: `compact` below 75 units, `medium` below 140, `expanded`
otherwise (`ui::heightClassOf`). A terminal counts a row as two units, since a cell is about twice as high as it is wide.
An on-screen keyboard does not change it: what is under the keyboard is still there. `pointer` is `coarse` for a finger and
`fine` for a mouse or a pen, by the last press, and changes once nothing is pressed any more; before the first press it is
`coarse` on a device with a touch screen and nothing finer. A terminal is always `fine`. A document uses it for how
large things are and how far apart, not for which fields it shows: a person who takes a pen after a finger keeps the
page, with what is typed in it. The client sets both as it sets `widthClass`.

The other names, as the client sets them:

| Name | Value | Source |
|---|---|---|
| `locale` | A BCP 47 string, `en` until changed | The session's formatting facts (`Session::setLocale`, `setFormatting`): every change of the facts' locale writes it, so `locale` and the dates, numbers and messages a document shows never disagree. A `Session` has it from construction, and `setEnvironment` keeps it |
| `platform` | `linux`, `macos`, `windows`, `web`, `android` or `unknown` | The platform the client binary was built for |
| `online` | `true` or `false` | The client's source: `false` from the moment its transport drops until it connects again; an in-process source has no transport to lose and stays `true`. A drop the transport does not report (a server that stops answering on a connection that stays open) is not seen |
| `backend` | `primary`, `local` or `remote` | The client's source: `local` for a linked application run in process, `remote` for a server. A committed backend switch replaces it |
| `context` | the chosen option's value (a string or an integer), `null` with no scope switcher or before it answers; its load-time type is `any`, since the options are the shell's, so a document uses it where a string or an integer is taken | The shell's scope switcher ([`shell_parts.md`](shell_parts.md#the-context)). It is read like the others and changed only by the `setContext` command |

A `Session` that no client drives (a test, or an application's own) reads `null` for `heightClass`, `pointer`, `platform`,
`online` and `backend` until its owner sets them with `setEnvironmentValue`.

An expression object has one form key and only that form's companion keys (`fn` with `args`; `t`
with `fallback` and `args`; `map` with `as` and `to`; `filter` with `as` and `where`; `sort` with
`as`, `by` and `order`; `runs` with `as` and `by`; `get` with `path`). Any other key beside the form, the
empty key `""` included, is refused as "does not belong" at its own pointer. An array is not an expression
— a list is `{"list": [...]}` or `{"lit": [...]}` — and a number with a fraction is refused: an exact
value is `{"num", "den", "dp"}`. Every node carries its JSON Pointer, which refusals and diagnostics
name.

`get` reads its path with `walk` (see [The environment](#the-environment)), the reader `ref` and
`row` use, so `{"get": e, "path": p}` means what a `ref` means after its head and the two never
disagree on a path: `first(xs)`'s `lot.stock` is `{"get": {"fn": "first", ...}, "path":
"lot.stock"}`. The path is a literal, non-empty string in `ref`'s dotted syntax, which keeps every
read a document makes checkable; a path computed at run time is not in `expr/1`. `get` of `null`, a
missing field, and a path through a scalar are `null` without a report. Its static type is `any`;
an operand whose type is known to be neither a record nor a list is refused at load.

**Size bound.** An expression of more than 256 nodes is refused (`kMaxExpressionNodes`). A node is
one JSON expression: a literal, however large its value, is one node. The parser counts as it
descends. The text underneath is bounded first: `parseJson` refuses JSON nested deeper than 80
objects and arrays (`kMaxJsonDepth`) before the JSON parser runs, because that parser and every pass
over the tree recurse, and a few hundred levels exhaust a 1 MB thread stack. `parseJson` also
refuses text that is more than one JSON value: only whitespace may follow the value, so a document
with a stray closing brace is refused rather than loaded without what follows it.

## Semantics

- **Total.** `evaluate` always returns. There is no recursion, no user function, and the only
  loop is a comprehension over a list the data already holds.
- **Absence propagates.** A function whose required argument is `null` returns `null` without
  looking further. `if` with a `null` condition is `null`. `engaged`, `coalesce`, `and`, `or` and
  `any`/`all` over elements are the exceptions their definitions give.
- **Three-valued logic.** `and`, `or` and `not` are Kleene's: `false` dominates `and` and `true`
  dominates `or`, whatever else is `null`.
- **Errors are values.** A type mismatch, an overflow, a division by zero or units that do not
  convert yields `null` and is reported through `Environment::report` with the failing node's path.
  `StaticEnvironment` keeps each path once.
- **Exact arithmetic.** Numbers are `math::Rational`, through its checked operations. The result of
  `add`, `sub` and `mul` of two `int`s is an `int`; with a decimal, a decimal at the wider of the
  operands' places. `div` keeps the exact quotient: an `int` when two `int`s divide, otherwise a
  decimal at the operands' places, which display rounds — so a document shows a quotient with
  `decimal(x, dp)`.
- **Rounding** is half to even wherever `expr/1` rounds, unless the call names `"halfUp"`, which is
  half away from zero: `round(0.125, 2)` is `0.12`, `round(0.125, 2, "halfUp")` is `0.13` and
  `round(-0.125, 2, "halfUp")` is `-0.13`, as the pharmacopoeial rule (USP General Notices 7.20,
  Ph. Eur. 1.2) and `HALF_UP` round a magnitude. The mode is the last, optional argument of
  `round`, `decimal`, `sqrt`, `stdev` and `rsd`; it is the document's word at the call, not a client setting, because a
  rounded value is data a screen compares with a limit and submits. A literal mode other than
  `"halfEven"` or `"halfUp"` is refused at load; a computed one is a reported mismatch, and a
  `null` mode makes the result `null` like any absent argument. `mean`, `number`, `quantity`,
  `money` and `format` round half to even. Every rounding is one checked rounding,
  `math::checkedRoundToDecimalPlaces`: the value is scaled by `10^dp` and divided in 128 bits, so
  it never saturates, and its result is empty only when the rounded value's numerator does not fit
  an `int64`. `10/3` at 18 places is `3.333333333333333333`;
  `28/3` at 18 places is not representable, and every function that would round it (`round`,
  `mean`, `decimal`, `number`, `quantity`, `money`, `format`) is `null`, reported "the result
  overflows", rather than showing a clamped value. In a message the placeholder shows as `{$name}`
  and the error is returned, and such a number matches only a `.match`'s `*`.
- **Quantities.** Two quantities add, subtract and compare when their units convert; the result is
  in the left operand's unit. A quantity times or over a plain number keeps its unit; a quantity over
  a quantity is a decimal ratio; a product of two quantities, or a sum of a quantity and a plain
  number, is a mismatch. Conversion uses the client's `UnitTable` — each unit's canonical unit and
  its exact factor, from `x-unitAlternatives` — and a unit missing from the table is its own
  canonical unit. A converted value is exact; its places widen by the decimal places of the
  conversion ratio, so 1500 mg converts to 1.500 g, not 2 g.
- **Equality.** `eq` and `ne` compare numbers by value (an `int` and a decimal; quantities across
  units), lists and records element by element, and anything else by kind and value; values of
  kinds that cannot compare are unequal. `lt`, `le`, `gt` and `ge` order numbers, quantities,
  timestamps, strings (by bytes) and booleans (`false` before `true`); anything else, and a boolean
  against another kind, is a mismatch. Two `yyyy-MM-dd` dates order
  correctly as strings; ISO date-time text orders correctly only against text in the same spelling
  (`…:00Z` sorts after `…:00.500Z`), so a document that orders instants holds timestamps. A date
  and a timestamp do not compare: relating a calendar day to an instant needs a zone, which a
  document states by converting one of them.
- **Sorting.** `sort`, and a table's sort, order values as `lt` does, except strings: those compare
  case-folded as the table engine's default collator folds them (`table::CodePointCollator`: ASCII
  `A`-`Z` and Latin-1 `À`-`Þ` but `×` lowered, other bytes as they are), and by their own bytes when
  they fold the same, so `Paracetamol` comes before `paracetamol` whatever the source order. `null`
  sorts last in both directions. The sort is stable, and descending reverses the comparison, not the
  list, so equal values keep their source order either way; when every value is `null` the list
  keeps its order. Values `lt` cannot order (a string against a number) are a mismatch: `sort`
  yields `null` and reports it. `order` other than `"asc"` or `"desc"` is a mismatch too, and a
  `null` list yields `null`. `by` reads the element as `x`; `order` is read once, outside it. Folding
  covers ASCII and Latin-1 case only, not accents or other scripts, as the engine's collator does.
- **Runs.** `runs` splits a list into runs of adjacent elements whose `by` values are equal, in the
  list's order: `eq`'s equality, except that `null` equals `null`, so the elements without the value
  make one run. Each run is `{"key": <the shared value>, "count": n, "first": <element>, "last":
  <element>, "items": [...]}`, and a table's group heading reads the same record. An empty list gives
  `[]` and a `null` list `null`; a `by` that fails for an element fails the form, which yields `null`.
  A failure anywhere inside `by` counts, a non-bool operand of `and` or `or` included, though those
  forms themselves still give their three-valued answer.
  Elements that share a value but are not adjacent make separate runs; sort first to group them all.
- **Dates and instants** are two values. A **date** is `yyyy-MM-dd` text, a calendar day with no
  time of day and no zone: a pull date or an expiry date is the same day in Basel and in Boston. An
  **instant** is a timestamp, or ISO date-time text that `DateTime::fromIso8601` reads. `""` in any
  date function is absence, `null` without a report: it is what a cleared date input writes. Other
  text is a mismatch, and so is `yyyy-MM-dd` text that names no day (`2026-02-30`). The date
  functions and a date input read a value through one reader, `readDateValue`.
- **`dateAdd(x, n, unit)`** moves a date or an instant by `n` whole units, an `int`, negative to go
  back: `days`, `weeks`, `months`, `years`, `hours` or `minutes`. The result keeps the value's
  form: a date gives a date, a timestamp a timestamp, and ISO text the instant as
  `DateTime::toIso8601` writes it (`yyyy-MM-ddTHH:MM:SS.mmmZ`, what a date input in `date-time`
  mode writes).
  - Days and weeks move a date's calendar day, and add 24 and 168 hours to an instant, which is the
    same at a fixed offset. Hours and minutes add exact durations to an instant; on a date they are
    a mismatch ("a date has no time of day").
  - Months and years move the calendar month and keep the day, clamped to the month's last day:
    `2026-01-31` plus one month is `2026-02-28`, and `2028-02-29` plus one year is `2029-02-28`. A
    year is twelve months. On an instant the calendar is the one at the display offset: the instant
    is shifted by `utcOffsetMinutes`, its civil date moved, and the offset taken off again, so the
    wall-clock time at that offset is kept. The client holds an offset, not zone rules, so a month
    added to `09:00 +01:00` in January is `09:00 +01:00` in July; a document that means a calendar
    day holds a date, which no offset or daylight saving time can move.
  - Clamping is not associative: `2026-01-31` plus one month, plus one month again, is
    `2026-03-28`, while plus two months is `2026-03-31`. A schedule adds each timepoint to its
    start, never to the previous one. This is the convention of `java.time`'s `plusMonths` and
    .NET's `AddMonths`, not JavaScript's, which would put a month after 31 January on 3 March.
  - A result outside years 1 to 9999, which ISO text cannot write, is `null`, reported "the date is
    out of range". `n` is compared with the span of those years in its unit before any calendar
    arithmetic, whose day and month counts are narrower than an `int`, so a huge `n` is reported
    and never narrowed into a date.
  - A literal `unit` other than the six, and an `n` whose type is known and is not `int`, are
    refused at load. The static type is the first argument's (`timestamp` or `string`), else `any`.

## Static checking

`checkExpression(expr, resolver)` walks the tree once. Every name is resolved through the
`NameResolver` the document supplies (comprehension variables first); it decides what each name
means and returns its type or why it does not resolve (`PermissiveResolver` accepts everything as
`any`, for expressions outside a document). A function's arguments are checked against the kinds it
takes when the argument's type is known; the condition of `if` and the `where` of `filter` must be
`bool` when known; a `sort`'s `order` must be a string when known; a literal `t` fallback must be in the message
subset. The result is the
expression's static type: precise for literals, constructors, comparisons, formatting and integer
arithmetic, and `any` where it depends on data the document does not describe.

### Profiles

`checkExpression(expr, resolver, profile)` also refuses what an `ExpressionProfile` leaves out; the two-argument form
checks against `ExpressionProfile::full()`. A profile holds a bit per form (`ExprKind`, `kExprKindCount`) and per
library function (`FunctionId`, `kFunctionIdCount`), and it only removes: the forms, the library and the evaluator are
`expr/1` in every profile, so one corpus tests every implementation. A host that evaluates an expression where the
document's scopes do not exist, a report rendered without a session, checks it against a profile that leaves out what
it cannot answer, and the author is refused when the document loads rather than reading a `null` when it runs.

- `full()` allows everything.
- `sessionFree()` leaves out the forms `query`, `pending`, `error`, `errorKind`, `refusal`, `result`, `can`, `pref`,
  `env`, `session` and `host`, and the functions `t` and `refusalText`: whatever needs a query, a mutation, a
  customization point, the client environment, the session or a host value, or the message catalogue.
- A node outside the profile is refused at its own path, ``the form `query` is not available here`` or ``the function
  `t` is not available here``. The nodes are tested before their operands, so the outermost refused node is the one
  named. The evaluator is unchanged, because a checked expression never reaches a refused node.
- Names are the keys a document writes (`exprKindName`, `exprKindFromName`): `lit`, `ref`, ..., and `fn` for every
  `Call`; `functionIdName` names a library function. All three name functions are exhaustive `switch`es with no
  `default`, so an enumerator added without a name is a `-Wswitch` error where they compile. `kExprKindCount` and
  `kFunctionIdCount` are computed from them (the number of leading values that have a name), so an enumerator added
  with a name extends the profile's bitsets by itself. The library table is checked against `functionIdName` and
  `kFunctionIdCount` when it compiles, and a test walks every form through its name and back.
- `LoadOptions::profile` ([`document.md`](document.md), "The expression profile") carries a profile to the document
  loader, which checks every expression of a document against it.

Extra functions are not part of a profile. A function an embedder defines would make its copy a dialect the corpus no
longer tests, and a document using it would fail to load on every other client (an unknown function is a load error).
An embedder supplies anything else as values: names its `NameResolver` resolves and its `Environment` reads, which
every profile allows. The aggregates over a collection are in the library already: `count`, `sum`, `mean`, `min`,
`max`, `stdev` and `rsd`.

The corpus's `check` entries take an optional `profile` (`"full"`, the default, or `"sessionFree"`); an entry with a
`reason` and `at` must be refused with that reason at that path under the profile.

## Functions

| Group | Functions |
|---|---|
| Logic, comparison | `and`, `or` (one or more), `not`, `eq`, `ne`, `lt`, `le`, `gt`, `ge` |
| Arithmetic | `add`, `sub`, `mul`, `div`, `neg`, `abs`, `round(x, dp, mode?)`, `sqrt(x, dp, mode?)` |
| Optional | `engaged(x)` (never `null`), `coalesce(x, ...)` (the first non-`null`) |
| Strings | `concat(s, ...)`, `format(template, args...)`, `trim`, `length` (code points), `isEmpty` (a string or a list), `contains` |
| Lists | `count`, `sum` (0 for an empty list), `mean`, `min`, `max`, `stdev(list, dp, mode?)` (sample, n − 1), `rsd(list, dp, mode?)` (in percent), `any`, `all`, `first`, `includes`, `indexOf`, `concatLists(list, ...)`, `slice(list, start, count?)` |
| Dates | `dateAdd(x, n, unit)`, `dateRange(from, to)` |
| Display | `number`, `decimal(x, dp, mode?)`, `quantity(x, unit?)`, `money(x, currency, form?)`, `date(x, style?)`, `dateTime(x, style?)` |
| Entry | `parseDecimal(text, dp?)` |
| Text | `t(key, fallback, args?)` (`key` a literal, or `{"expr": e}` for a string, which the author API writes as `tAt`), `refusalText(refusal)` |

- `format`'s placeholders are `{0}`, `{1}`, …; `{{` and `}}` are literal braces. An argument shows
  as text, a bool as `true`/`false`, a number or quantity as `number` and `quantity` show it, a
  timestamp as `dateTime`.
- `sum` and `mean` take numbers, or quantities in one dimension (converted to the first element's
  unit); `mean` is the exact sum over the count, rounded half to even at the elements' widest places.
  A result reported to a rule that rounds once from the unrounded value, as the pharmacopoeias'
  does, is the exact mean `div(sum(xs), count(xs))` rounded once with `round(…, dp, "halfUp")`:
  `decimal(mean(xs), 1, "halfUp")` rounds twice, and for `99.6` and `99.3` shows `99.4` where the
  exact `99.45` reports as `99.5`.
  `min` and `max` return the element itself.
- `abs(x)` is the magnitude of a number or quantity, of the same kind, places and unit; `abs` of the
  most negative `int` overflows, as `neg` does.
- `sqrt`, `stdev` and `rsd` are **exact until one correctly rounded result**: of the decimals at `dp`
  places (0 to 18), the one nearest the exact real result, and on an exact tie the one `mode` picks
  (the rounding modes above). The result is always a decimal at `dp` places, so `sqrt(4, 0)` is the
  decimal `2`. A root is never computed in floating point and then rounded, since that loses ties:
  `√0.2025` is exactly `0.45`, whose nearest `double` is above it.
  - `sqrt(x, dp, mode?)` takes a plain number of 0 or more. A negative number is `null`, reported
    "the square root of a negative number"; a quantity is a mismatch, since `expr/1` has no unit to
    the half power.
  - `stdev(list, dp, mode?)` is the sample standard deviation, dividing by `n − 1` as USP <1010>,
    Ph. Eur. 2.2.46 and USP <621> do for a set of results and replicate injections:
    `√((n·Σx² − (Σx)²) / (n·(n − 1)))`. `rsd(list, dp, mode?)` is `100 × SD / |mean|` in percent,
    `√(10⁴ · n · (n·Σx² − (Σx)²) / ((n − 1) · (Σx)²))`, a plain decimal. Neither rounds the mean
    or the variance first; the one-pass formula is safe because exact arithmetic has no
    cancellation. They take numbers, or quantities in one dimension converted to the first
    element's unit, as `sum` does: `stdev` of quantities is a quantity in that unit, `rsd` of
    quantities a plain decimal. Fewer than two values, or a `null` element, is `null` without a
    report (a worksheet holds one preparation while the second is typed); `rsd` of values whose
    sum is zero is `null`, reported; a negative mean counts by its magnitude.
  - **Width.** The elements are put over one denominator `D`, the least common multiple of their
    denominators (a decimal's divides its `10^places`, an exact quotient such as `div(1, 3)` has
    its own), as integers `X = x · D`, and the sums are computed in a checked 128-bit integer. The
    root is of `M = A / B` with, for `stdev`, `A = (n·ΣX² − (ΣX)²) · 10^(2·dp)` and
    `B = n·(n − 1)·D²`, and for `rsd` `A = 10^(4 + 2·dp) · n · (n·ΣX² − (ΣX)²)` and
    `B = (n − 1)·(ΣX)²`. The result is exact whenever `D`, each `X`, `A`, `B` and every
    intermediate fit (`D` in 63 bits, `X` in 64, the rest in 128) and the result's numerator fits
    an `int64`; past that it is `null`, reported "the statistics overflow". Values with no spread
    (`n·ΣX² = (ΣX)²`) give 0 at any `dp`, since `A` is 0 whatever its other factors. In the worst case for ten
    thousand values of seven significant digits, bounding `n·ΣX² − (ΣX)²` by `n·ΣX² ≤ 10²²`, `A`
    fits for `stdev` to 8 places and for `rsd` to 4; real data, whose spread is small beside its
    magnitude, sits far inside.
  - **The root.** With `F = ⌊A / B⌋` and `q = ⌊√F⌋`, which is `⌊√M⌋`, the result is `q / 10^dp`,
    raised by one unit in the last place when `M > (q + ½)²`, or when `M = (q + ½)²` and the mode is
    `halfUp` or `q` is odd. The comparison reads the remainder of `A / B`, not `F` alone: `F` against
    `(q + ½)²` never ties and misses every value just above one, so `sqrt(6.3, 0)` would be `2`
    instead of `3`.
- `any` and `all` are Kleene over the elements: `any([])` is `false`, `all([])` is `true`.
- `indexOf` is `null` when the value is absent; `includes` is `false`.
- `concatLists` takes one to 255 lists and answers their elements in order. Each argument must be a
  list where its type is known; the static type is `list<T>` when every known element type is `T`,
  else `list<any>`. A `null` argument makes the result `null`, as every strict function's does (a
  list that is still loading reads `coalesce(q, [])`), and any other value that is not a list is a
  reported mismatch. `concat` stays strings-only.
- `slice` answers `count` elements of the list from `start`, or every element from `start` without a
  count; a start past the end answers `[]`. The list is checked as `concatLists`' are, and `start` and
  `count` as integers, where their types are known; a negative one, or one that is not an integer, is
  a reported mismatch. A `null` argument makes the result `null`.
- `parseDecimal` reads text typed in the active locale (its separators, sign and digits, through
  `render::parseDecimal`) as an exact decimal, at `dp` places when given and otherwise at the places
  typed. Text that does not spell a number, or has more fraction digits than `dp`, is `null` and not
  an error: it is what an entry holds while it is being typed. It is how a text input's `event`
  becomes a number a body can carry.

## Formatting

`FormatContext` carries the active locale, its `render::NumericLocale` (separators, sign, digits),
the `render::TranslationProvider`, the `UnitTable`, the display zone's offset and an optional
`DateFormatter`.

- `number(x)` shows an `int`, or a decimal at its own places; `decimal(x, dp)` at `dp` places;
  `quantity(x, unit?)` the magnitude and the unit's display text, converted first when a unit is
  given; `money(x, currency, form?)` at the currency's minor digits as ISO 4217 gives them (0 for `BIF`, `CLP`,
  `DJF`, `GNF`, `ISK`, `JPY`, `KMF`, `KRW`, `PYG`, `RWF`, `UGX`, `VND`, `VUV`, `XAF`, `XOF` and `XPF`; 3 for
  `BHD`, `IQD`, `JOD`, `KWD`, `LYD`, `OMR` and `TND`; otherwise 2), with the currency placed by `FormatContext::currency`: the locale's symbol (`€13,196.40`,
  `13.196,40 €`) when `form` is `"symbol"`, the default, else the code. A context with no currency facts writes
  `13196.40 EUR`. `number` and `quantity` take the separators `FormatContext::numeric` holds, which
  `Session::setLocale` installs from the locale table. All go through `render::formatCanonicalNumber`. See
  [`locale_table.md`](locale_table.md).
- `date` and `dateTime` take a date, a timestamp or ISO-8601 date-time text, and format it in a
  style (`short`, `medium`, the default, or `long`) through the `DateFormatter`; without one they
  write `FormatContext::datePattern` or `dateTimePattern` when it is set, in every style alike, so
  one screen never mixes two forms of a date; without a pattern they write `2026-10-11` and
  `2026-10-11 08:30` (`long` adds seconds). An instant is shifted to the display zone first. A date
  is that calendar day at any offset, and `dateTime` shows it as midnight of that day in the display
  zone, as a date input does. `""` is `null` without a report. Without a `DateFormatter`, an instant
  the display zone moves outside the years 1 to 9999 is `null`, reported "the date is out of range",
  as `dateAdd` reports it: a pattern and the ISO form write four-digit years only, and never a cut text.

- `dateRange(from, to)` writes two days as one span, each read as `date` reads (an instant is shifted to the
  display zone first): `20–24 Oct 2026` within a month, `28 Oct – 3 Nov 2026` within a year, `30 Dec 2026 – 2 Jan
  2027` across years, and a single day when both are the same. The days are unpadded and the month is the English
  abbreviation of a date pattern's `MMM`. The form is fixed rather than the application's date pattern, which writes
  one day and cannot say which parts two days share. Either end `""` or `null` gives `null` without a report; text
  that is not a date, and an instant whose day in the display zone is outside the years 0000 to 9999, is a mismatch.

**Date patterns** (`ui/date_pattern.hpp`: `checkDatePattern`, `formatDate`, `parseDate`, which the formatter, the
interpreter and both frontends share). The tokens are `yyyy`, `MM`, `MMM` (`Jan` … `Dec`, in English whatever the
locale, read without regard to case: the regulated convention, and a localized name would read back differently per
locale), `dd`, `HH`, `mm`, `ss` and `xxx` (the display zone's offset from UTC as `+02:00`, `+00:00` for UTC: the
client holds an offset, not zone data, so zone names are not a token); the literals are `-`, `/`, `.`, `:`, `,` and a
space. A pattern holds `yyyy`, `dd` and one of `MM` or `MMM` once each; a date pattern no time token; a date-and-time
pattern `HH` and `mm` once each and `ss` and `xxx` at most once; and no two tokens touch without a literal between them,
except `MMM` beside a number, so `ddMMyyyy` is refused. So every text it writes reads back to the same instant. Text is
read in the pattern and then as ISO 8601 (`yyyy-MM-dd`, `yyyy-MM-dd HH:mm`, `yyyy-MM-ddTHH:mm` in the display zone, or
a full instant), so a pasted ISO date still works; text read with `xxx` takes its instant from the offset it names,
so `24-Oct-2026 09:41 +02:00` is 07:41 UTC whatever the display zone.

- **Under a locale scope.** Inside a `localeScope` ([`document_page.md`](document_page.md#the-locale-scope)) the context
  an expression reads is the session's with the scope's locale, its row of the locale table (separators, sign, currency
  placement) and the date patterns the application declared, else that row's; `t` resolves in the scope's locale. The
  environment's `formatting()` answers it, so `number`, `decimal`, `quantity`, `money`, `date`, `dateTime`,
  `dateRange`, `format` and a message's `:number` follow the scope with no change to the function. `parseDecimal` is
  entry and always reads the session's facts, as does every parse of typed text. `{"env": "locale"}` stays the
  session's. The units, the display zone and the `DateFormatter` are the session's.

## Messages

`t(key, fallback, args)` asks the `TranslationProvider` for `(key, locale)`; the catalogue's
pattern is used when it parses, and otherwise the fallback is, with the refusal reported. A
fallback that does not parse is shown as its raw text, reported.

**The subset** (`parseMessage`) is MessageFormat 2's: text with `\` escaping `\`, `{`, `}` and `|`;
placeholders `{$name}`, `{$name :number}`, `{$name :string}`; `.input {$name :function}`
declarations; and `.match` on declared `:number` or `:string` variables, each variant a key per
selector — a plural category, an exact number (`0` or `=0`), an exact or `|quoted|` string, or `*` —
and a quoted pattern `{{...}}`. A `.match` needs a catch-all variant. Only an unquoted `*` is the
catch-all: the quoted key `|*|` is the literal string `*`, matches only that, and never counts as the
catch-all a `.match` needs. Literal placeholders (`{0}`,
`{|x|}`), options, markup, other functions and `.local` are outside the subset and refuse the
pattern.

**Selection** (`formatMessage`) picks the variant whose keys match best, selector by selector: an
exact key before a plural category before `*`. A variable that is missing, `null` or of the wrong
kind shows as `{$name}` and is returned as an error, which `t` reports.

A `:number` operand is an `int`, a decimal, a quantity, or a **string holding a numeric literal**
(`-?[0-9]+(\.[0-9]+)?`, at most 18 digits), which reads as the decimal it spells at the places it writes, as
MessageFormat 2 specifies for a string operand. That is how an action refusal's string arguments format in the user's
locale and select plural categories. A string that is not such a literal is a non-numeric operand: it shows as
`{$name}` with an error, and matches no `.match` key but `*`. Without `:number` a string is text. There is no
`:integer`.

**Plural categories** (`pluralCategory`) are CLDR's, from the operands `n`, `i` and `v` (a
decimal's places are its visible fraction digits): `en`, `de`, `nl`, `sv`, `it`, `es`, `fr`, `pt`,
`pl`, `ru`, `uk`, `cs` and `ar` carry their rules; every other language selects only `other`. The
language subtag decides, so `pl-PL` uses Polish.

**Run-time keys and list arguments.** `t`'s key may be `{"expr": e}` for an expression `e` evaluating to a string, and
its `args` may be `{"expr": e}` for an `e` evaluating to a list of `{name, value}` records, each becoming a named
argument whose string value is formatted as text, or as a number under `:number`. `refusalText(refusal)` is the sentence for an action refusal: the
catalogue's message for its code, else its class sentence (`a.b.generic`, then `a.generic`), else `This was refused.`.
See [`refusals.md`](refusals.md).

## The environment

`Environment` is what the interpreter implements: `ref`, `row`, `control` (the query and mutation
forms), `pref`, `client` (`env`, `session`, `host`), `formatting` and `report`. A name it does not
hold reads `null`. `walk(value, path)` reads a path out of a value: a record's field by name, a
list's element by a decimal index. A segment that names nothing reads `null`, with no report: a
missing field, a segment of a list that is not all digits, and an index past the end, including
one too large for any list to reach, which is never wrapped onto an element that exists.
`StaticEnvironment` holds its values in public members and records diagnostics once per path.

## Design decisions

- **Parse once, check once, evaluate often.** Parsing and checking happen at load; evaluation, on
  every reactive read, walks a tree of shared, immutable nodes and allocates only what it returns.
- **Coarse static types.** A document does not restate action schemas, so the checker cannot type
  most data. It types what the document itself writes, and that is where its errors are.
- **Messages are a subset of a standard.** MessageFormat 2 is what catalogues and translators
  already use; the subset is what a UI needs, and a pattern outside it is refused rather than half
  understood.
