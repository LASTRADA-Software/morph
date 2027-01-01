# The forms engine — design

Design spec for `include/morph/forms/engine/`: the runtime model of a schema-driven form, its rules, its exact
values and its reactive session, in C++ and without a toolkit. The emitters (`forms/forms.hpp`) describe an
action as schema JSON; the engine reads that JSON back into a form a user can fill in, and assembles the exact
body the action takes.

Read this before changing a header under `forms/engine/`. The headers here are the model, rules, values,
`FormSession`, the submitters, `Form<A>`, the collection and wizard sessions, and the rendering (`formView`,
overrides, the field overlay, `collectionView`, `wizardView`) that a document's `form`, `collection` and `wizard`
nodes reach through the interpreter. The app shell is not part of the engine: it mounts screens by document id,
which is the host's contract ([../ui/host.md](../ui/host.md)).

## Contents

- [Packaging](#packaging)
- [The field model](#the-field-model)
- [Rules](#rules)
- [Values and exactness](#values-and-exactness)
- [FormSession](#formsession)
- [Submitters and typed forms](#submitters-and-typed-forms)
- [The field overlay](#the-field-overlay)
- [Rendering](#rendering)
- [What changed, and edits not yet committed](#what-changed-and-edits-not-yet-committed)
- [Derived values](#derived-values)
- [Collections](#collections)
- [Wizards](#wizards)
- [Rendering collections and wizards](#rendering-collections-and-wizards)
- [Corpora](#corpora)
- [Design decisions](#design-decisions)

## Packaging

In the base `morph` target. What does not depend on a consumer's types is compiled in `src/forms/`
(`form_session.cpp`, `field_control.cpp`); the rest is in the headers:

| Header | Holds |
|---|---|
| `field_model.hpp` | `FieldKind`, `SubmitMode`, `FieldSpec`, `FieldGroupSpec`, `FormModel` |
| `rules.hpp` | `SchemaError`, `Tri`, `RuleOperand`, `RuleExpr`, the gating and presentation verdicts |
| `values.hpp` | `FieldError`, `WireValue`, `Encoding`, `ValueContext`, `encodeScalar`, `decodeScalar`, `convertDraft`, `parseOptions` |
| `form_session.hpp` | `Submitter`, `ChoiceFetcher`, `FormSessionOptions`, `FieldState`, `RowState`, `FormSession`; its rounds of derived values use `forms/derive.hpp`'s `DeriveOptions`, `DeriveRound`, `DeriveLoad` and `DeriveState` |
| `handler_submitter.hpp` | `handlerSubmitter`, `handlerChoiceFetcher` |
| `typed_form.hpp` | `Form<A, M, S>`, and the definition of `FormModel::forAction<A>()` |
| `overrides.hpp` | `FieldView`, `Overrides` |
| `field_layout.hpp` | `FieldLayout` (shared with the authoring API, which names it without including the engine) |
| `field_control.hpp` | `detail::engine::scalarControl`, the control of a scalar field a form's cell and a grid's cell editor both draw |
| `form_view.hpp` | `FormViewOptions`, `formView` |
| `collection.hpp` | `CollectionModel`, `CollectionColumn`, `CollectionAction`, `CollectionRow`, `PendingConfirm`, `SchemaLookup`, `CollectionSession` |
| `wizard.hpp` | `WizardModel`, `WizardStepSpec`, `WizardSession` |
| `collection_view.hpp` | `CollectionChrome`, `CollectionViewOptions`, `collectionView` |
| `wizard_view.hpp` | `WizardChrome`, `WizardViewOptions`, `wizardView` |
| `detail/text.hpp` | JSON reading and quoting, exact decimal text, ISO-8601 wall-clock text |

The engine depends on `morph::reactive` and on the UI document's values and expressions
(`ui/value.hpp`, `ui/expression.hpp`), never on a renderer. Only `typed_form.hpp` and `handler_submitter.hpp`
include the schema emitters and the bridge; a controller that needs a `FormSession` over served schema JSON
compiles in no action type. `BlankAs` lives in `forms/blank_as.hpp` so both sides can name it.

`render::parseDecimal` (`render/locale_format.hpp`) is the one decimal entry parser: locale text through
`normalizeLocaleNumber`, then the digits to an exact `math::Rational`, refusing more places than declared
rather than rounding, and refusing what does not fit `Rational`.

## The field model

`FormModel::fromSchema(actionType, schemaJson) -> std::expected<FormModel, SchemaError>` parses the text with
`ui::parseJson` (integers keep every digit; nesting deeper than 80 levels is refused), resolves `$ref` and
nullable `anyOf`/`oneOf`, and produces one `FieldSpec` per property in `x-order` (a stable sort, so key order in
the text does not matter).

| `FieldKind` | Read from | Wire encoding |
|---|---|---|
| `Text`, `Multiline` | `string`; `x-widget: textarea` | string |
| `Integer` | `integer` | the digits typed, leading zeros dropped |
| `Number` | `number` (`x-displayDecimals` caps places) | a JSON number of the digits typed |
| `Decimal` | `x-decimalPlaces` without `ExtUnits` | `{num, den, dp}` |
| `Quantity` | `x-decimalPlaces` with `ExtUnits` (+ `x-unitAlternatives`) | `{num, den, dp}` in the canonical unit |
| `Boolean` | `boolean` | `true` / `false` |
| `Enum` | `enum`, or `const` branches of `anyOf`/`oneOf` | the option's literal |
| `Choice` | `x-optionsAction`, `x-optionValue`, `x-optionLabel`, `x-optionsDependsOn` | the option's literal |
| `DateTime`, `Date` | `format: date-time` / `date` | ISO 8601 UTC / `YYYY-MM-DD` |
| `EpochDateTime`, `EpochDate` | `x-widget: epochSeconds` / `epochDays` on an integer | int64 seconds / days since the epoch, UTC |
| `Slider` | `x-widget: slider` with `x-min` and `x-max`; the track (`x-step`, default 1) is read as the exact decimals written, and a step that is not positive is 1 | integer (number for a `number` type) |
| `Array` | an array of scalars, entered as a list (see "Values and exactness") | a JSON array of the item type; an `integer` or `number` item is held to the bounds the items' schema states (`x-exactMinimum`, else `minimum`; likewise the maximum), an item of an enumeration to its options, and the list to `maxItems` |
| `Object` | a nested object | a nested object |
| `ObjectArray` | an array of objects | an array of nested objects |

A `FieldSpec` also carries the label, help, placeholder and i18n key; `required` and `x-blankAs`; `x-readonly`,
`x-hidden`, `x-computed` and its inputs, `x-derived`; exact bounds (`minimum`, `maximum`, `multipleOf`, `x-exactMinimum`,
`x-exactMaximum`) and instance bounds (`x-minimum`, `x-maximum`); places; the units with their exact factors;
the enum options; the Choice descriptor; the section and column span; the slider range; and the children of an
`Object` or `ObjectArray`. Nesting is described to `kMaxNestingDepth` (4) levels and stops where a `$ref` chain
repeats, so a self-referential type terminates; a member past either limit is `truncated`. The model carries the
groups (`x-layout.groups`, then an implicit trailing group for fields no section claims), the parsed rules and
the submit mode (`x-submitMode: explicit`, else automatic).

`FormModel::forAction<A>()` is `fromSchema(ActionTraits<A>::typeId(), schemaJson<A>())`, the same reader, so a
typed and a runtime form of one action are one model. It is declared in `field_model.hpp` and defined in
`typed_form.hpp`; it throws `std::logic_error` when the emitted schema does not read, which is a defect, never
bad input.

## Rules

`x-rules` is read into `RuleExpr` trees: the 16 kinds the emitters write, and any other kind as `Unknown`, so an
older client never refuses a newer server's form.

**One evaluator.** Each rule is translated, when the model is read, into the UI document's expression language
(`expr/1`, [../ui/expressions.md](../ui/expressions.md)) and evaluated with `ui::evaluate`. The client therefore has one
evaluator for rules, relations and checks, and the rules inherit its exact arithmetic and its Kleene logic.

**Operands.** A rule's fields are numbered `f0`, `f1`, … (so a wire name need not be a document name), and each
reads as two names:

| Name | Blank draft | Draft that does not encode | Valid draft |
|---|---|---|---|
| `fN.engaged` | `false` | `null` | `true` |
| `fN.value` | `null` | `null` | the exact value: `int`, `decimal`, `bool`, `string` or `timestamp` |

Both are needed because a blank operand and an invalid one are both "no value" to the expression language, and
the rules treat them differently.

**Translations.**

| Kind | Holds when |
|---|---|
| `engaged`, `notEngaged` | `fN.engaged`, `not(fN.engaged)` |
| `equals` | `if(fN.engaged, eq(fN.value, literal), blank)`, where `blank` is the node's `blankEquals` (absent: `false`); the literal is a bool, a string, an `int` (from `valueText` when the emitter wrote the digits) or a decimal: a number, `{num, den}` as the emitter writes a `Rational` literal, or `{num, den, dp}`. Any other object (a missing or non-integer member, a zero `den`, another member) is `null`, so the comparison is `Unknown` |
| `greater`, `greaterOrEqual`, `less`, `lessOrEqual` | `if(and(fa.engaged, fb.engaged), gt(fa.value, fb.value), true)`: vacuous while either is blank, `null` while either is invalid or the kinds do not order |
| `exactlyOneOf`, `atLeastOneOf`, `mutuallyExclusive` | counts of the definite (`filter` on `engaged`) and the open (`not(engaged(x))`) operands; `null` only while the open count could change the answer |
| `and`, `or`, `not` | the functions of the same names, three-valued |
| `requiredWhen` (gate) | `if(coalesce(when, false), and(f.engaged…), true)`: every named field must be engaged while the condition is definitely true |
| `visibleWhen`, `readonlyWhen`, `requiredWhen` (presentation) | the `when` clause |
| unknown kind, or a presentation kind used as a condition | `null` |

**Verdicts.** `null` is `Tri::Unknown`. `gatingVerdict` blocks readiness only on `False`: an `Unknown` gate waits
on a field that is required or does not encode, which blocks through readiness itself, and a kind this engine does
not know must not lock a form. `visibleVerdict`, `readonlyVerdict` and `requiredVerdict` combine every
presentation rule that **names** the field (membership, not only the first field): hidden as soon as one
`visibleWhen` is false, frozen and required as soon as one `readonlyWhen` / `requiredWhen` is true; `Unknown`
presents as visible, editable and not required.

**A member with no empty state.** An action's plain member (`bool urgent = false`) left out of the body holds its
default on the server, so a rule comparing it judges that default. The emitter writes `"blankEquals": true` on an
`equals` whose literal is the member's default, and a blank field then makes the condition true, as the server does.

**A derived member is blank** to every rule, whatever was loaded into it: the server clears it before it judges them.

**Limits.** An integer beyond int64 reaches the body with every digit but is `null` to a rule (the expression
language has no wider int), so a comparison with it is `Unknown`. A translation larger than `expr/1`'s 256 nodes
is a `SchemaError`.

## Values and exactness

`encodeScalar(spec, draft, unit, context) -> Encoding` trims the draft; blank is `std::nullopt` (a required `Boolean`
encodes `false`: an unchecked box is an answer. A field's encoding applies the same to a top-level `Boolean` a
`requiredWhen` rule makes required, reading the rule over every field as entered and the field itself as blank, so
boxes whose rules name each other form no cycle); otherwise the `WireValue` (the literal, byte for byte, and the
`ui::Value` rules compare) or a `FieldError` with a stable code — `malformed`, `too-precise`, `below-minimum`,
`above-maximum`, `not-a-multiple`, `not-an-option`, `out-of-range`, `incomplete`, `unrepresentable`, `too-long`,
`refused` — and its message resolved through the translations (`morph.forms.error.<code>`).

- Integers compare as digit strings against the exact bounds (`x-exactMinimum` wins over `minimum`), so nothing
  passes through a double. That holds within one layer of the schema. A property's own `minimum` laid over a `$ref`
  (or over the branch of a nullable `anyOf`) replaces the definition's whole lower bound, its `x-exactMinimum`
  included, as a declared `FieldMeta` bound on an `int64_t` or `uint64_t` member is written; `maximum` likewise. A
  property that states its own `x-exactMinimum` keeps it over its own `minimum`.
- A `Decimal` or `Quantity` typed in unit *u* (decimals *d*, factor *n/m* to the canonical unit) encodes the
  unreduced `{num: digits·10^(d−places)·n, den: 10^d·m, dp: canonical places}` — the bytes the body corpus pins.
  Bounds, instance bounds and `multipleOf` are checked exactly in the canonical unit.
- A `Number` is the canonical text typed, gated by its bounds and `x-displayDecimals`.
- **A field nobody edits is not judged as an entry.** A computed or derived member's `minimum`, `maximum`, `multipleOf`
  and their exact and instance forms are not read into the model: the server works the value out and judges it, and the
  person could not bring it within one. A computed, derived or read-only `Number` loaded with more places than the
  field shows is sent back as it was loaded, never refused as `too-precise`.
- An `EpochDate` and an `EpochDateTime` are checked against the bounds of their integer, as an `Integer` is.
- `FieldSpec::maxValueBytes` bounds the JSON of a value (`too-long`). `definitionModel` sets it to the server's limit,
  so a form built from a definition says at the field what the server would refuse.
- A date-time is the wall clock typed in the display zone, sent as UTC. What is sent always lies in the years 0000 to
  9999 in UTC, both inclusive: a wall clock that is outside them in UTC is refused (`below-minimum`,
  `above-maximum`), never sent as year 10000 or -1 (an epoch count has no such spelling, so an `EpochDateTime` keeps
  the display zone's range below). A loaded instant outside
  them is blank. One inside them whose wall clock in the display zone is not (`9999-12-31T23:59:59Z` one hour east)
  loads as the UTC instant itself, `9999-12-31T23:59:59Z`, and a draft ending in `Z` is read as UTC, so the load
  followed by a save sends the same instant.
- An `EpochDate` or `EpochDateTime` holds what its input edits: the years 0000 to 9999, for a date-time in the display
  zone. That is days -719528 (0000-01-01) to 2932896 (9999-12-31), and at offset 0 seconds -62167219200 to
  253402300799, both inclusive; a display zone east of UTC moves the second range earlier by its offset, one west of
  it later. `decodeScalar` reads a count outside the range as a mismatched value: blank, never another date, so a
  load followed by a save cannot write a different count.
- An `Array` draft is its items separated by commas, or by semicolons when the items are `integer` or `number` and
  the locale's decimal separator is a comma, so that `1,5` is one item there and never two (`1,5; 2` is
  `[1.5,2]`). A `number` item is read in the locale without grouping, an `integer` item as digits, so a comma-decimal
  `integer` list refuses `1,5` as `malformed`. The placeholder names the separator the field reads. An unquoted item is trimmed, and a blank one is dropped, so
  `" , "` is `[]`. A text item (any item type but `integer`, `number` and `boolean`) may be written in double quotes,
  a doubled `""` inside standing for one quote; a quoted item is kept as written, so it may hold a comma, padding or
  nothing. An unterminated quote, or anything but spaces between a closing quote and the next separator, is
  `malformed`. A quote inside an unquoted item is the item's own (`say "hi"` is one item).
- `x-blankAs: empty` sends `null`, the cleared state, for a blank optional text field once it was filled: typed
  into, or loaded with a string (`""` included) or with `null`. `omit` leaves it out. A member of an object or of a
  collection row follows the same rule as a top-level field (`FieldState::sendsCleared`). An object is left out
  whole only when every member is blank and none is cleared, so an object holding only a cleared member is sent.
  A cleared field is a blank rule operand: not engaged under any rule kind, as `allRulesSatisfied` judges the
  decoded `Blankable` ([forms.md](forms.md#clearing-a-field-in-an-edit-form--blankable)). The engine never sends
  `""` for such a field, so a stored `""` reloads as cleared and is sent back as `null`.

`decodeScalar` is the inverse, for prefill: numbers in the display locale without grouping, instants in the display
zone. A draft shows whole seconds and holds no empty list, so a field keeps what it was loaded with: while the draft is
untouched, an instant with a part of a second is sent with it, and a list loaded as `[]` is sent as `[]`. An `Array`
shows `number` items in the locale and joins items with the separator it reads, and quotes exactly the text items that
need it (an empty item, one holding the separator, one starting with a quote, one with leading or trailing spaces), so
every array of the item type decodes to a draft that encodes back to the same array. A Quantity decodes into a unit
(`decodeScalar`'s `unit`): the exact wire value is converted to it and rounded once, half away from zero, to the unit's
own places, never first rounded to the canonical unit's. A load into a non-canonical entry unit, and the comparison of
a saved field with the record's value (below), read it that way, so a value typed in a finer unit than the canonical
one loads, and saves, unchanged. `convertDraft` converts a draft between units exactly, rounding half away from zero to
the target's decimals; a draft it cannot convert (no number, or too large) keeps its text through a unit switch.
`parseOptions` reads option rows: the reply if it is an array, else its first array member; values keep every digit.

## FormSession

`FormSession(runtime, model, submit, choices, options)` is the reactive state of one form, a controller in the
sense of [../reactive/control.md](../reactive/control.md). Non-copyable and non-movable: fields and in-flight replies point into
it. A view mounted on it is destroyed first.

- **Fields.** `FieldState`: the `text`, `unit` and `engaged` signals (a write to `text` is a user edit, as is
  `edit(json)`, a load of a wire value the session does not mark programmatic, refused for an object field given
  anything but an object and a list field given anything but an array); the
  `encoded`, `error`, `visible`, `readonly` and `required` computeds; the resolved label, help and placeholder.
  `field(path)` takes `name`, `parent.member`, `rows[i].member` (a row by position) and `rows#key.member` (by key,
  as `FieldState::path()` writes it); `assign`, `clearField`, `revert` and `modified` take the same paths.
  `clearField(path)` blanks a field without engaging it, so an `x-blankAs` field is left out of the body rather than
  sent as cleared; `Form<A>::set` runs it for an absent `Blankable`.
- **Nesting.** An `Object` owns a `FieldState` per member and encodes them with their own encoders; a blank
  optional object is left out, a blank required member makes it `incomplete`. An object is blank once every member the
  person can edit is: a computed, derived or read-only member does not keep it. A required object that is blank but
  whose members all have an answer (an unchecked box is `false`) is sent. An `ObjectArray` owns `RowState`s
  with stable keys (`addRow`, `removeRow`), encodes `[]` once engaged or while required, and a truncated member
  holding a value is `unrepresentable`.
- **Readiness.** Every required field encodes, no field has an error, no gating rule is `False`, and
  `options.accepts` (when set) accepts the body. `body()` is the JSON text in `x-order` while ready.
- **Held.** A session built with `FormSessionOptions::held` submits nothing on its own and asks for no options until
  `release()`: a wizard's later steps and a collection's editor are built before the person reaches them.
- **Submission** is an `Exclusive` `reactive::Mutation` over the `Submitter`: `pending()`, `lastReply()`,
  `lastError()` and `successCount()`, which ticks once per success. In automatic mode an Effect submits whenever
  the form becomes ready with a body it has not sent; in explicit mode only `submit()` does. A form already ready
  when it is built submits once in automatic mode.
- **Programmatic changes** — `prefill(bodyJson)`, `refill(bodyJson)`, `assign(path, json)`, `revert(path)`, `reset()`,
  a round of derived values, and clearing a stale Choice selection — never submit by themselves: each records the body
  it produces as already seen, so the next user edit submits. A change made while the form holds an edit not yet sent
  (typed in the same turn, while a save is in flight, while a Choice's options load, or while the body was not ready)
  does not, because that body still carries the edit: automatic submission sends it as it would have sent the edit
  alone. `prefill` and `reset` replace every field and always record their body: an edit of an automatic form not yet
  sent is sent as it was typed, for the record it was made on, once the save in flight ends. "Not yet sent" is judged
  against the top-level fields' snapshots when the body was last sent or recorded. `submit()` while a submission is in
  flight is refused, and takes the body in flight as the one last sent, so the body it was asked to send is sent once
  that one settles, even when a load or `assign` had recorded it as seen (a wizard's automatic step entered again while
  its earlier save runs).
- **A submission's outcome belongs to the record it was sent for.** `prefill` and `reset` load another record:
  a reply that lands after one, and an outcome that settled before it, are about the record before. Such a reply
  must never end an edit of the loaded record, even where a field holds the value that was sent, and its field
  errors are not shown; the refusals held are cleared at the load. `outcomeCurrent()` is `false` while
  `lastReply()`/`lastError()` are about an earlier record, and a form view then shows neither. `refill` and
  `assign` are the same record and leave the outcome current.
- **Edits since the last load.** The session keeps each top-level field's snapshot (its draft, unit and engagement, and
  its members' and rows') as `prefill`, `reset` or `assign` last left it, and as it was built. `refill(bodyJson)` loads
  like `prefill`, except that a top-level field whose snapshot differs (the user changed it since) keeps what was
  entered. It is for a later value of the record already being edited; `prefill` is for another record. A successful
  submission, automatic or explicit, ends the edit of every field still holding what it sent, so the record's later
  values reach those; a field changed after the submission was sent, or one whose submission failed, stays an edit. An
  automatic form submits while the person may still be typing, which two rules make safe. First, the record's form of
  the value just sent does not load: a saved scalar takes the record's value only when it would encode differently from
  the draft, so a typed `1` stays `1` when the record answers `1.000` (the comparison is the encoded body entry, not
  the text, with the record's value read in the unit the draft is in, so `1500` typed in grams stays when the record
  holds 1.5 kg). Second, the snapshot a success is judged against is the one taken when that submission went out, so
  text typed while it was in flight is never mistaken for it, even when a following submission starts in the same turn
  as the reply. What the field was loaded with is forgotten with it, so typing the old text again sends that text and
  not the old record's exact value. The engine has no focus, so "still typing" is "changed since the last send", which
  is exactly what the snapshots record. An automatic form's object and collection do not end their edit on a save:
  their members and rows cannot be compared with the record without rebuilding them under the cursor, so they own what
  was entered until the form is rebuilt or loaded with `prefill`. A member the record leaves out loads blank into a
  field that is no longer an edit, as it does in `prefill`.
- **A refused field.** A reply with an `errors` member saved nothing; each entry marks the field its path names. The
  mark is about what the field held **when it was sent**: a field changed since shows none, and shows it again once it
  holds that value again. An object and a list are compared by what their members hold. An entry with an empty text
  marks the field with a general sentence (`refused`); an empty list marks nothing. A row's error names the row by its
  place in the body that was sent.
- **Formatting follows the screen.** `setFormat(locale, datePattern, dateTimePattern)` on a `FormSession` (and so on a
  `WizardSession`'s steps and a `CollectionSession`'s editor) replaces the number locale and the date patterns of a
  built form. The number locale is read by every field's encoding, so each re-encodes its draft at once and the body
  follows; the drafts keep the text as typed, so `1,5` typed under a comma locale reads as an error once the locale
  switches to a point. A list of numbers is written again from the list it held, since its separator follows the locale
  and the old text would read as another list; an instant is written again in the new display zone. What the form
  recorded for such a field at the load is written again with it, so a revert after the change gives the value the
  record holds, and the change is no edit. The date inputs' `pattern` is read tracked and follows. The screen's
  interpreter keeps an effect per form, collection and wizard that applies the session's current formatting, and holds
  the facts it applied, because the number locale is a set of views into them.
- **Texts follow the screen.** `setTranslations(provider, bcp47)` on a `FormSession` (and so on a `WizardSession`'s
  steps and a `CollectionSession`'s editor) replaces the catalogue and the locale of a built form. A field's `label()`,
  `help()` and `placeholder()`, `groupTitle(i)`, a wizard's `title()` and `stepTitle(i)`, and the error messages
  (`values()`) resolve through them on each read and are tracked, so a view that binds them shows the new text without
  a remount; `formView` binds every one of them, the control's accessible name and description included. Whether a
  field has a help line at all (`hasHelp()`) is decided untracked when the view is built. The same effect that applies
  the formatting calls `setTranslations` with the session's translations and locale, so a `setLocale` or
  `setTranslations` on the `Session` reaches every mounted form.
- **Choice options** are a `reactive::Query<std::string, std::string>` per Choice, keyed on the options request: `{}`
  for an independent Choice, `{"parent": <literal>, …}` once every parent encodes, idle while one does not. A parent
  change refetches, and a reply for a superseded request is dropped. A selection the answered options no longer contain
  is cleared (`clear`, the default of a `select` node's `onStale`, [../ui/document.md](../ui/document.md)), but only
  once the query has answered for the current parents, so a selection prefilled before its options arrive survives. An
  idle query, and a failed fetch, keep the selection. A selection in a field nobody can edit now (computed, derived,
  read-only) is never cleared. A failed fetch is not repeated on its own: `retryOptions()` fetches again, and opening
  the field's dropdown in `formView`, or pressing the "Try again" button a radio group shows after a failure
  (`morph.retry`), runs it, so options that failed when the form was built (an action that needs the screen's own setup
  first) are fetched once the user asks for them.
- **A Choice member of a collection row** looks up each `x-optionsDependsOn` name among its row's members first, then
  among the top-level fields, so a grade can depend on its row's material and the form's site. Its options are not
  fetched until an editor of it opens (`FieldState::openOptions()`, which a grid's cell editor and a dropdown call as
  they open, and a radio group as it is drawn), so
  a column of 300 rows fetches nothing until a user opens a cell. Every row member's fetch goes through one cache of
  the session (`SessionCore::sharedChoices`): identical `(optionsAction, request)` pairs share one fetch for the
  session's life, a second ask joining the fetch in flight or taking its reply, and a failed fetch is not kept, so
  the next ask fetches again. A column of rows over five materials makes five requests. A top-level Choice keeps its
  own query, unshared.
- **A `ChoiceFetcher` may throw instead of returning a `Completion`**, and a throw must be the same as a fetch that
  failed: the field's options end refused with the exception, nothing stays pending, the selection is kept, and
  `retryOptions()` fetches again. For a shared fetch, the pair must leave the cache before anyone is told, and every
  ask waiting on it — the one that issued it and any that joined while the fetcher ran — must be rejected with that
  exception, on the runtime's owner. So the next ask of the pair always reaches the fetcher, an ask made from a
  rejection handler included. The asking call itself never throws what the fetcher threw. A fetcher that returns an
  empty `Completion` (no state: it attaches nothing and never settles) is a shared fetch that failed in the same way,
  with `std::runtime_error`, as `async::callHost` treats one ([`../core/host_call.md`](../core/host_call.md)).
- **Options narrowed per row.** `FieldState::narrowOptions(values)` keeps only the options whose JSON literal is
  listed (a grid column's `options` overlay); `options()` offers the narrowed list, and nothing restores every option.
  `overridePlaceholder(text)` replaces the placeholder the same way (a column's `placeholder` overlay).
- **Automatic submission waits for options in flight.** While any top-level Choice is fetching, its selection is
  unjudged — a parent just changed — so the automatic Effect does not submit; the settled query wakes it, after
  a stale selection has been cleared.
- **Automatic submission waits for the submission in flight.** The submission is `Exclusive`, so a body ready while
  another is in flight would be refused; the Effect waits instead and sends the latest body when the one in flight
  settles, so typing against a slow server loses nothing.
- **Groups.** `groupCollapsed(i)` and `tabSelection(i)` are per-group signals a view binds; `groupTitle(i)`
  resolves `<action>.group.<i>` through the translations, tracked.

Labels resolve the explicit `x-i18nKey` first, then (top level only) the derived `<action>.<field>.<slot>`, then
the schema's literal (`render::resolveText`).

## Submitters and typed forms

- `handlerSubmitter(callbacks, handlers…)` and `handlerChoiceFetcher(callbacks, handlers…)` route an action type
  to the first `BridgeHandler` whose model registers it (`servesAction`) and run it through `executeJson`; an
  action none serves fails with `std::invalid_argument` on `callbacks`. A form then reaches the model instance the
  rest of the screen uses.
- `Form<A, M, S>(runtime, handler, choices, options)` owns a `FormSession` over `FormModel::forAction<A>()`: the
  body is decoded into `A` and executed through the handler, so the result is typed. `ActionValidator<A>` joins
  readiness through `accepts`; `set<&A::member>(v)` is a programmatic change; `value()` is the body decoded;
  `lastResult()` is the session's last reply decoded, so the typed result and the JSON reply change together.

## The field overlay

`FieldOverlay` is what a `form` node's `fields` ([../ui/document.md](../ui/document.md)), or an application, changes about a top-level field
before the session is built; `FormModel::fromSchema(action, schema, overlays)` applies it.

- `omit` removes the property from the schema, so the member is out of the form and of the body; a `required`
  entry naming it then marks nothing. `hidden` sets `x-hidden`: in the body, out of the view.
- `label`, `widget` and `blankAs` set `title`, `x-widget` and `x-blankAs` before the schema is read, so a widget
  overlay chooses the kind as the schema's own keyword would (`textarea`, `radio`, `slider`, `epochDays`, …). A
  `blankAs` overlay makes a cleared field arrive as `null`, which only a `Blankable` member keeps as cleared.
- `unit` picks a Quantity's entry unit (`FieldSpec::entryUnit`) among its units, or replaces the unit shown on a
  field without units. A draft starts, and a prefill and a reset return, in the entry unit; the wire value stays in
  the canonical unit.
- `decimals` is `x-decimalPlaces` given by the screen: the canonical unit's entry places and the wire `dp` (another unit of a Quantity keeps its own); a Number's display decimals.
- An overlay naming a field the schema does not have, or a unit that is not one of the field's, is a
  `SchemaError`.

`FormModel::withSubmitMode` is a document's `submit` choosing over `x-submitMode`.

## Rendering

`formView(session, options)` renders a session as a view tree; mount it after the session and destroy the mount
before it.

| Kind | Control |
|---|---|
| Text, Multiline | `TextInput` (single-line, multiline) |
| Integer, Number, Decimal | `TextInput` showing its unit (`unit`), with its entry places (`decimals`: 0 for an Integer, else the chosen unit's, the display places or the declared places) |
| Quantity | `TextInput` showing its unit, as a Decimal's (one unit); with alternatives, a `TextInput` with no unit and a unit `Select` beside it; switching converts the draft exactly |
| Boolean | `Checkbox` labelled with the field |
| Enum, Choice | `Select` (dropdown, or radio for `x-widget: radio`) keyed by each option's JSON literal; a Choice adds a `Busy` while its options load, and as a radio group a "Try again" button (`retry_<path>`) after a failed fetch |
| DateTime, EpochDateTime; Date, EpochDate | `DateTimeInput` (date-time in the display zone; date); the input shows and reads `FormSessionOptions::datePattern` or `dateTimePattern` while they are set (`ScreenCore::engineOptions` fills them from the session's formatting), and the draft text stays ISO; the input follows `FormSession::setFormat`, which the screen calls whenever its formatting changes |
| Slider | `Slider` over `x-min`..`x-max` by `x-step` when all three are integers; otherwise over the track's positions `0..N` (see below) |
| Array | `TextInput` of the list draft ("Values and exactness") |
| Object | `Panel` of its members' cells |
| ObjectArray | a `forEach` of row panels, each with Remove, and an Add button, both disabled while the list is read-only; with `x-widget: grid` (or an overlay's `widget: grid`), a grid of its rows (`ui::formGrid`, [../table/editing.md](../table/editing.md#a-grid-of-a-form)), one column per member in schema order, headed by the member's label (`x-i18nKey` through the catalogue, else its title); a read-only list's rows cannot be added or removed |

- **A fractional slider.** The view tree's `Slider` holds integers, so a track whose bounds or step have a fraction is
  drawn over its positions: position `i` is `x-min + i·x-step`, and `N` is the most whole steps that fit between the
  bounds (`0.5..2.5` by `0.5` is `0..4`; `0..1` by `0.3` is `0..3`, ending at 0.9). Moving it writes the exact value at
  the position, at the most fraction digits the bounds and step are written with (`1.5`, `-0.75`, `0.00`); a draft
  shows at its nearest position, clamped to the track, and a blank or non-number draft at position 0. A track whose
  bounds, step or position count leave the exact range is drawn as a `TextInput`. The control is named by the field's
  label like every other, and its value text is the exact value, shown beside the track and announced: the value at the
  position, or the draft's own number where it lies between positions or off the track (`1.3` drawn at `1.5` reads
  `1.3`), so the text always agrees with what the form submits; a blank or non-number draft reads as the value at
  position 0, where it is drawn. The value text is written in the session's number locale. A slider's draft, integral
  or fractional, is always in canonical spelling (`.` as the decimal point, no grouping): the control writes it so and
  a loaded value decodes to it, so the encoder reads it so in every locale, and `1.125` is never read as a grouped
  `1125` where `.` groups.
- **A cell** is the label (a `ui::TextRole::Label` text, so the theme's `field.caption.case` shapes it) and the control (which marks a required field, live, and describes itself with the help),
  visible while the field is. The cell owns the caption, and the control owns the required mark and the unit: the mark is the
  control's alone, so a required field shows it once on every backend, and the control is told the field's label
  with `showLabel` false, so it draws no second caption. Each control carries the view tree's field state: read-only, required, the field's error as its
  one message, and the help as its `description`, which the control draws under itself and assistive technology
  reads as its description, so the help is tied to the control on every kit. A control an `Overrides::Render` draws
  need not read the field state, and an Object's panel and an ObjectArray's rows are not one control, so for those
  the cell draws the help as a muted text under the control. Test ids: `field_<path>` on the control, `label_<path>`, `cell_<path>`, `unit_<path>`,
  `add_<path>`, `remove_<path>#<key>`, `form_title`, `form_submit`, `form_status`, `form_result`.
- **Where the caption goes** is `FormViewOptions::fieldLayout` (`forms::FieldLayout`, in
  `forms/engine/field_layout.hpp` so the authoring API names it without the engine). `Stacked`, the default, is the
  column above: label, control. `Inline` makes the cell a row centred across (`align: center`, gap step 3): the
  label at `fixed(inlineLabelWidth)` (default 16 units) and the control in a column that stretches, so the control
  fills the rest of the line; a Boolean, whose checkbox carries its label, gets a spacer of the label's width in the
  label's place, so its box lines up with the other controls. The control's column already starts at the label's width, so its
  description lines up under it; a field whose help the cell draws (an override's) is a column of that row and a
  second row, the help indented by a spacer of the label's width, with `cell_<path>` on the column. An Object's panel and
  an ObjectArray's rows stay stacked, and their members follow the form's layout. A document sets `inlineLabelWidth` with `captionWidth`, a literal from 1 to 64 that needs `fieldLayout: inline`. `formView` throws
  `std::invalid_argument` for an `inlineLabelWidth` below 1. While a field shows an error, an inline label centres on
  the control and its message together: centring on the control alone needs a baseline the view tree does not carry.
- **Layout.** A section is a `Panel`, consecutive tab groups one `Tabs`, an accordion a collapsible `Panel`, the
  implicit group a flat grid; each group is a `Grid` of `gridColumns` columns (the flat one 1 while `gridColumns`
  is 2), every cell spanning its `x-colspan` clamped to the grid. Tab selection and collapse are the session's
  signals, so switching tabs keeps what was typed.
- **Chrome.** A heading over the fields: `FormViewOptions::title` when it is set (bound, or a constant that is not
  empty, shown whatever `showTitle` says, since a title given is a title wanted; test id `form_title`), else the
  schema's title while `showTitle`. The status line while `showStatus`; a button in explicit mode labelled
  `submitLabel` (default `Submit`; a `ui::Prop`, so a host may bind it), enabled while ready and not in flight; the
  last error (a refusal's own text; for any other failure the sentence of `morph.failure.generic`, the exception's text
  going to the log), and while `showStatus` the last reply: a quiet form still reports a failure, since nothing else on
  it would say the save did not happen. The status line names the label: `ready: press Deposit` for a form whose button
  says *Deposit*.
- **Overrides** replace a field's control, resolved by field path, widget hint, unit, then kind. The replacement
  is handed a `FieldView` (the spec, the state, the session) and may wrap `defaultControl()`; it writes the draft
  as the built-in control does.
- **Through a document.** The interpreter lowers a `form` node to `formView` over a session it builds from
  `Catalog::schema`, the node's overlay and its model alias ([../ui/interpreter.md](../ui/interpreter.md#lowering)).

- **A host component per field.** A document's field overlay may name a `component` that draws the field
  ([../ui/interpreter.md](../ui/interpreter.md#lowering)): the interpreter adds it as a field-path override, and the cell
  around it (caption, help, visibility) is drawn as for every override.

The scalar controls (every kind but an Object and an ObjectArray) are `detail::engine::scalarControl(session,
field)` in `forms/engine/field_control.hpp`, which a grid's cell editor draws too; `form_view.hpp` includes it and
`ui/grid_sources.hpp`, and neither of those includes `form_view.hpp`.

**Not supported:** a document's subtree overrides.

## What changed, and edits not yet committed

- **The load record.** For every scalar field, the members of an Object and of each row of an `ObjectArray`
  included, the session keeps the draft, the unit and the engagement it held when the form was last loaded, by
  `FieldState::path()` (`specimens#3.mass`), and each row of a collection then. Construction, `prefill`, `reset`,
  a `refill` that loads a field and a successful submission that ends a field's edit write it, for the fields they
  load.
- **`modified(path)`** (tracked) is true when the field's draft or unit differs from the record, or the field is a
  member of a row added since the load. A computed member (`FieldSpec::computed`, from `x-computed`) and a derived
  one (`FieldSpec::derived`, from `x-derived`) are never modified: only a round writes them. Any other member stays modified whatever freezes it after the user typed in it.
  **`rowModified(arrayPath, key)`** is true when a member of the row is modified or the row was added since.
- **`loadGeneration()`** (tracked) is a count that moves with each load: each write through `FieldState::load`,
  which sets the fields it writes afresh, their units included. Construction, `prefill`, `reset`, a `refill` that
  loads a field, a successful submission that ends a field's edit and a round of derived values (`loadDerived`)
  that writes a member are loads. A switch of units as loaded alone (`switchUnitsAsLoaded`) is not, and nor is a
  `revert`. What follows loads, such as a fixed grid's `unit` overlay giving a field its unit again after a load,
  reads it; since a switch as loaded moves it not, one grid's switch is never another's load.
- **`recordGeneration()`** (tracked) is a count that moves with each `prefill` and `reset` alone, so what must not
  outlive the record, such as a grid's undo of deleted rows, compares it.
- **`revert(path)`** restores the record's draft, unit and engagement, programmatically, so an `x-blankAs: empty`
  field the record left out is left out of the body again; a row's path (`specimens#3`) reverts each member, and
  reverting a row added since the load removes it. Once no row is left, a collection the record left out is left out
  of the body again; a row removed by hand is an edit, and the collection is then sent as `[]`.
- **`field(path)`** takes a row by key too: `rows#<key>.member`, as `FieldState::path()` writes it, beside
  `rows[i].member` by position.
- **Before-submit hooks.** `addBeforeSubmit(hook)` returns an id for `removeBeforeSubmit`; `submit()` runs every
  hook, in the order added, before it reads the body, so an edit not committed yet (a grid's open cell editor)
  is sent with the rest.
- **A refused submission's fields.** A reply's `errors` member names them: an object from a field's path
  (`specimens[1].mass`, read as `field(path)` reads it) to a message, or to a list of messages of which the first is
  shown. Each is that field's refusal: `refusal(path)` (tracked) gives it while the field keeps the draft it had then;
  a path the form has no field for is not shown. A row index names the row that held that place in the body sent,
  by its key, wherever it is when the reply arrives; an error for a row removed since is shown at no field, and the
  reply still refuses (`saves` is `false`). Such a reply did not save the record, so what it sent stays an
  edit. The next reply replaces them, and a failure clears them. A failure names no field: a
  `model::ActionRefusal`'s arguments fill its sentence, and an argument whose name happens to be a field's path is
  not that field's error. A reply member named `errors` is reserved for field errors: an action whose reply carries
  a domain member of that name has it read as field errors, and the record taken as not saved.
- A field is frozen (`readonly()`) by `x-readonly`, `x-computed`, `x-derived`, a frozen parent or a `readonlyWhen`
  naming it.

**A loaded amount is saved as it was loaded.** The draft of a `Decimal` or
`Quantity` shows the amount in the field's places and unit, which can round it.
While the field still shows what was loaded, its encoding is the loaded amount
itself, so a form saves back a value nobody edited unchanged.

**A record that lands during a submission.** `refill` leaves a field alone while
the user's entry for it is on its way. What the record says of such a field is
kept and loaded when the submission succeeds, unless the record says only what it
said before the submission, which makes it a read older than the write. A field
the user had not changed takes the record's value at once, and that value counts
as what was sent of it: the submission's success must not turn it into an edit.

**An automatic form's edits that wait.** An edit made while a submission is in
flight, or while a Choice's options are out, is sent when its turn comes to the
record it was made on (`FormSessionOptions::target`, a `SubmitTarget` taken when
the edit has to wait). Loading another record holds the edit not sent yet, and
held edits are sent oldest first, before those of the record shown. In a screen
an edit that still waits when another person signs in is refused and not sent
([../ui/interpreter.md](../ui/interpreter.md), "Mutations").

**A field changed during a submission** is compared with what was sent once that
is saved, since the record holds it: the value the form was loaded with, typed
back meanwhile, is an edit, and a refill leaves it.

**A reply that refuses a field** shows its message as the field's error
(`FieldState::shownError`), in every rendering, and as a failed save in the
result line.

**A Choice's options again.** `reloadOptions()` asks each Choice for its options
once more, those inside an object or a row included, keeping the ones it has
until the answer. A collection's editor does it as a row is opened, and a model
table's cell editor as it opens. With `FormSessionOptions::keepsLoadedChoice` a
Choice keeps the value it was loaded with though the options do not list it; a
value the person chose is blanked once the options no longer have it.

**A readonly field's unit** is readonly with it: the amount is written in the
unit chosen, so a field that takes no edit takes no unit.

## Derived values

A form asks for the values it cannot compute from what it holds in **rounds**
([../table/editing.md](../table/editing.md#derived-values)): an evaluation of the action, whose recomputed body gives
the computed members (`x-computed`, on the action and on a row type), and a call of the form's derive action, whose
`forms::Derived` reply gives the derived members (`x-derived`, `FieldSpec::derived`). Neither is a member the user can
edit, so a round never replaces a draft the user typed.

- **`deriveWith(DeriveOptions)`** turns rounds on: `evaluate` sends the body to the action's evaluation (the UI
  service's `ui-evaluate`), `derive` sends `{"body": <body>}` to the derive action, `scheduler` runs the debounce,
  `debounce` is how long a commit waits for a further one (**150 ms** by default), and `refused` is told the paths a
  derive reply named that are no derived member. Until it is called a session makes no round.
- **`noteCommit()`** is what a committed edit runs (a grid's `FormGridSource::committed`). With a round in flight
  it marks the round stale; otherwise it restarts the debounce timer, whose expiry starts a round; with no scheduler
  a round starts at once.
- **A round** captures itself (`captureRound()`: the next sequence, `partialBody()`, and the row keys of every
  collection by `FieldState::path()`), sets `deriveState()` to `Running`, and sends the evaluation and the derive call,
  each when set, with that body. At most one round is in flight. Both host calls are made through `async::callHost`:
  one that throws or returns an empty `Completion` fails the round (`Failed`), never leaves it `Running`. The round
  settles before `DeriveOptions::refused` is told what a derive reply refused, so a callback that throws cannot hold
  off the next round.
- **`partialBody()`** is the body as far as it encodes: every top-level field that encodes; an Object or a collection
  member by member, a blank member or one that does not encode left out; every row written, in order, `{}` for a row
  with nothing. A left-out member decodes to its default on the server.
- **Loading.** `loadDerived(round, Derived)` writes the derived members a reply names, and
  `loadDerived(round, evaluatedBody)` the computed members of the recomputed body (a computed member the body leaves
  out of an object it holds is blank; its `errors` and `ready` are not read). Both resolve `name[i]` through
  `round.rowKeys[name][i]` and the row's current position by key, so a value lands on the row it was computed for
  after rows were inserted or removed, and a value for a row removed since is dropped (not refused). A path that
  names no member of the reply's kind is refused and returned in `DeriveLoad::refused`. A load is programmatic and no
  edit, as `assign` is: nothing is submitted, what the user typed stays an edit, and a member it writes that held its
  loaded value holds the new one as loaded. A field's snapshot (`FieldState::snapshot`, what `refill` and a save's
  settle compare) leaves computed and derived members out, so a round never makes a top-level field look edited or
  different from what a submission sent: a save the round overlaps still ends the edit of what it sent, and a later
  `refill` still reaches the collection. A computed or derived member is never `modified`.
- **`switchUnitsAsLoaded(switches)`** switches units the same way, converting each draft: what the first unit a grid's
  per-row `unit` overlay gives each loaded row is, so the cell is not modified by it and a revert returns to it. It
  takes unit switches only, so nothing beyond the cells it names is recorded as loaded. `showAtPlacesAsLoaded(changes)`
  gives fields their places the same way: what a grid's per-row `decimals` overlay does.
- **A loaded number is shown from its exact value.** A `Number`, `Decimal` or `Quantity` keeps the value it was loaded
  with. While its draft still shows that value, a switch of units and `FieldState::showAtPlaces` must read the draft
  from the value again, in the new unit or at the new places, never from the text already rounded: 1234 g loaded into
  a field of one place in kg reads 1234 when switched to g. A draft the user changed is converted, or kept, as text.
- **Order.** Each kind of reply keeps the sequence it last loaded; a reply of an older round loads nothing, so derived
  values never go back to an older result. A load drops the rounds sent before it: after `prefill` (another record)
  or `reset`, no reply of a round sent earlier loads, so values computed for one record never land on another; after a
  `refill` that loads a field, the round in flight loads nothing either and is stale, so one more round follows it
  with what the refill left. When both replies of a round settle, `deriveState()` is `Failed` if
  either failed (the values stay as they were), else `Current`; a stale round then starts one more at once, with the
  newer body. `recalculate()` starts a round unless one is in flight. `deriveFailing()` is true from a round that
  failed until a round succeeds, a retry in flight included: a grid's stale marks and its standing "Derived values could
  not be recalculated" with "Recalculate" follow it, so they stay while the retry runs.
- **`insertRow(position)`** inserts a blank row before `position` (past the end appends), a user action like
  `addRow`.
- **`removeRows(keys)`** removes rows by key in one change and returns them as `RemovedRow{position, row}`, each with
  the position it stood at, ascending; **`restoreRows(rows)`** puts them back, each at its position, in one change, the
  rows whole (their keys, drafts and units), so a grid's "Undo" of a deletion restores what was typed. An array's
  `minItems` and `maxItems` are `FieldSpec::minItems` and `maxItems`, the bounds a grid's row operations keep. A typed
  list of more items than `maxItems` is `too-long`; one of fewer than `minItems` is sent, and the server judges it.

## Collections

`CollectionModel::fromSchema(viewJson)` reads the `v-*` view document ([views.md](views.md)): the kind
(`collection`, `master-detail`), title, query, row key, the columns (field, label, the table `kind` by
`table::ColumnKind`'s JSON names, `v-hidden`, places, unit), the row action and the actions with their `bind`,
`scope` and `confirm`. An unknown `v-kind` or column `kind`, a missing `v-query`, `field` or `action` is a
`SchemaError`.

`CollectionSession(runtime, model, schemas, submit, choices, options)`:

- **The list** is a `reactive::Query` executing `v-query` with `{}`. `rows()` reads the reply (an array, or its
  first array member): each row's exact key text, its JSON with every digit, and the visible columns' cells — an
  exact `{num, den}` at its `dp` (else the column's places) with the column's unit, anything else as its text. Numbers
  are written in the session's number locale, without grouping, and follow `setFormat`.
- **The table source.** `source()` is a `table::VectorSource` with one column per `v-columns` entry (hidden ones
  included), kept in step with `rows()`: integers as `int64` (row keys too, so ids past 2^53 stay distinct), exact
  values as `Rational`, text, bools. Sorting, filtering and selection are the table engine's over it
  ([../table/engine.md](../table/engine.md)); the session keeps no order of its own.
- **Actions** are one `Exclusive` `reactive::Mutation`: a row action's body is its `bind` entries with the row's exact
  JSON values, a collection action's is `{}`. A `confirm` action waits in `pendingConfirm()` until `confirm()` runs it
  or `cancelConfirm()` drops it. The body is read from the row when the action is **fired**, so a confirmed action acts
  on the row the person was asked about even when a reload took it out of the list; firing on a row the list does not
  have does nothing. A bound member the row leaves out is left out of the body, never sent as `null`. A success
  refetches the list; a reply with an `errors` member is a refusal, `actionRefusal()`, which the view shows beside the
  list's and the action's failures.
- **The editor** is a `FormSession` over the row action's schema (from `schemas`; none when it is unknown), held until
  a row is opened. `open(rowKey)` prefills it from the row's bound values; a prefill replaces every field, so nothing
  typed for another row carries over, and it submits nothing. Each success of the editor (its `successCount`)
  refetches, and closes the editor when the save was of the row open now (`outcomeCurrent()`); a save of a row opened
  before never closes the editor of the row open now. What was typed while the save ran is not saved, so an editor
  holding such an edit (`FormSession::edited()`) stays open. A failure keeps it open, and so does a reply that refuses
  a field (`FormSession::saves` is false), which saved nothing: the editor stays on the refusal and the list is not
  refetched.

`restart(reachable)` lists another instance: the rows, the open editor and an
action waiting for a confirmation go, no row of the earlier instance is shown
while the new list is out, and without an instance nothing is asked.

## Wizards

`WizardModel::fromSchema(wizardId, wizardJson)` reads `w-title` and `w-steps` (each step's `action`, `title` and
`prefill` of `"<Action>.<member>"` paths); a wizard without steps is refused.

`WizardSession(runtime, model, schemas, submit, choices, options)` keeps one `FormSession` per step, alive for the
wizard's lifetime, and throws `std::invalid_argument` when a step's schema is unknown or does not read.

- **Done.** A step is done while its current body is the one whose submission last succeeded; an edit makes it not
  done until the new body succeeds, and a failed submission leaves it not done. A reply that names a field error
  (`FormSession::saves` is false) did not save the record, so it counts as a failed submission: the step is not
  done, nothing of it is resolved, and a Next waiting on it stays on the step, where the refusal shows. The `submit`
  callable is called through `async::callHost`, so one that throws or returns an empty `Completion` is a failed
  submission too: the step settles (not `pending()`), and a Next waiting on it is dropped.
- **Next** moves on at once from a done step; from a step that is ready and not in flight it submits and moves on
  when that submission succeeds and the step still holds what was sent; a step edited meanwhile stays, not done.
  `canNext()` says which. **Back** always returns, every step keeping its values.
- **A step not reached yet** is held: it submits nothing and asks for no options. Entering it releases it, and entering
  it again asks its options again, since an earlier step may have made the record its prefill names.
- **Resolved values.** Each success records its body's members, then its reply's, as JSON under `"<Action>.<member>"`,
  so the reply wins on a name collision. An action type may hold dots itself: a path belongs to the longest step action
  it starts with. A later success of the same action replaces the earlier one's members whole: a member the new body
  and reply leave out (an optional field cleared after Back) is no longer resolved. Entering a step assigns its prefill
  from them as JSON values, programmatically; a prefill path of an action that has succeeded but no longer resolves
  assigns `null`, so the step never shows or sends the earlier value. A path of an action that has not succeeded
  assigns nothing. A step the prefill leaves ready and not done submits once in automatic mode, also while its earlier
  submission is still in flight (the new body is sent when that one settles), and returning to a done step submits
  nothing.
- `title()` and `stepTitle(i)` resolve `<id>.title` and `<id>.step.<i>.title` through the translations, tracked;
  `setTranslations` forwards to every step.

Entering a step assigns a prefill when its resolved value differs from the one
the step was last given: a value typed over it stays when the person goes back
and forward again without changing it.

`restart()` starts a wizard over: the first step is current, every step is blank
and not done, and a reply of the earlier run changes nothing.

## Rendering collections and wizards

`collectionView(session, options)` and `wizardView(session, options)` render the sessions as view trees; as with
`formView`, mount the result after the session and destroy the mount before it. Their `options.form` is handed
to every form they draw, so `Overrides` reach the editor's and every step's fields.

- **A collection** is a header (the title, a `Busy` while the list loads, a button per collection action), an
  error line (the list's failure, else the last action's), a `Table` of the visible columns' exact cells with a
  last column of Open and the row actions, the confirm `Dialog` (open while `pendingConfirm()` is engaged; accept
  runs the action, cancel or dismissal drops it), and the editor's `formView`: in a `Dialog` open while
  `openRow()` is engaged for a `collection` view, beside the table and shown while a row is open for a
  `master-detail` one, whose table selects the open row and opens the row selected. Activating a row opens it when the view has a row action.
  Every action button is disabled while an action is in flight. Test ids: `collection_title`,
  `collectionAction_<Action>`, `collection_error`, `collection_rows`, `cell_<field>_<rowKey>`,
  `rowOpen_<rowKey>`, `rowAction_<Action>_<rowKey>`, `confirmDialog`, `confirm_message`, `confirm_accept`,
  `confirm_cancel`, `editorDialog`, `detailForm`; a row key past 2^53 keeps every digit in them.
- **A wizard** is a header (`<title>  (<step> / <steps>)` and a `Steps` indicator: done, current, pending), a
  `Switch` over the steps' `formView`s that mounts the current one (the values live in the step sessions, so
  leaving a step loses nothing), and Back and Next, enabled by `canBack()` and `canNext()`, with a note on the
  last step. Test ids: `wizard_title`, `wizard_steps`, `wizard_step_<index>`, `wizardBack`, `wizardNext`,
  `wizard_last`.
- **Titles.** `CollectionViewOptions::title` and `WizardViewOptions::title` replace the schema's title in the
  built-in header (`collection_title`; the wizard's before the step's position); empty shows the schema's. A
  header chrome draws its own.
- **Chrome.** `CollectionChrome` and `WizardChrome` replace the view's own parts with a host's: the collection's
  header, each row (the rows are then a list of the chrome's nodes rather than a table), the rows table whole
  (`rows`, handed the session and what draws a row's Open and row-action buttons for its key text, empty when the
  view has neither; unused while `row` is set), the confirm (mounted only while an action waits) and the editor
  dialog (handed the editor's form view to place); the wizard's header and navigation. A chrome is handed the
  session and drives it through the same calls the built-in parts make, so its gates are the session's: a chrome's
  Next does nothing until `canNext()`. A master-detail view has no editor dialog to replace.
- **Through a document.** The interpreter lowers a `collection` or `wizard` node to these views over sessions it
  builds from `Catalog::view` or `Catalog::wizard` and its model alias
  ([../ui/interpreter.md](../ui/interpreter.md#lowering)). It sets the collection's `rows` chrome: the rows are a
  table on the engine over `source()`, sorted, filtered, arranged, copied and persisted as every other table of
  the screen ([../table/table.md](../table/table.md#collections-and-master-detail)).

## Corpora

Measured, not asserted, by `tests/test_forms_engine_corpora.cpp` and the corpus cases of the other suites:

- **Rule corpus** (`tests/data/rule_corpus.json`, 54 rows): every row's `ready`, `visible` and `readonly`, and the
  engine's `ready` against `allRulesSatisfied` on the same row, so the client and the server cannot disagree.
- **Form and server agreement** (`tests/test_forms_server_agreement.cpp`): each row types into a form built from
  `schemaJson<A>()` and sends a hand-written body for the same input over a client bridge and to a `RemoteServer`.
  Both accept, and the server takes both bodies as the same action, or both refuse; a row where they differ says why.
  The form alone refuses a `Quantity` with too many places, which the dispatch path rounds, a bare `Rational`'s extra
  places, which limit entry only, and a member without an empty state left blank, which keeps its default when the body
  leaves it out. The server alone refuses a `Quantity` outside its unit's `UnitTraits::bounds`, which the schema does
  not state. The rows cover every field kind a C++ member can have, accepted and refused.
- **Body corpus** (`tests/data/body_corpus.json`): each case is a schema, a locale, a display offset, an optional
  prefill and the text typed per field, and its body is the exact bytes the engine sends — or `null` when the form
  is not ready.
- **Instance bounds and conformance**: every row of `tests/data/instance_bounds.json` and every conformance fixture
  through a session.
- **Rendering**: controls per kind, labels from translations and in `x-order`, the live required mark, help,
  explicit Submit, the reply and error line, rule-driven visibility and read-only, sections, tab runs, accordions
  and grids, object panels and collection rows, override precedence and an override driving the session, on
  `RecordingBackend` (`tests/test_forms_engine_view.cpp`); a `form` document through the interpreter
  (`tests/test_ui_interpreter_forms.cpp`), on Qt Quick (`tests/qt_quick/test_qt_quick_interpreter.cpp`) and on the
  terminal (`tests/tui/test_tui_forms.cpp`).
- **Collections and wizards**: `CollectionSession` and `WizardSession` (`tests/test_forms_engine_collection.cpp`,
  `tests/test_forms_engine_wizard.cpp`); drawn widgets — cells and buttons by test id, the confirm and editor
  dialogs' visibility, the master-detail layout, the header, row, confirm, editor and navigation chrome — on
  `RecordingBackend` (`tests/test_forms_engine_collection_view.cpp`, `tests/test_forms_engine_wizard_view.cpp`); a
  collection and a wizard document through the interpreter, on Qt Quick and on the terminal. The chrome of the
  embedded forms is `formView`'s options and `Overrides`, which reach them.

### Choices a renderer could make otherwise

Each is a named case of the body corpus, or a test of the engine's own suite:

| Behaviour | Engine | Why |
|---|---|---|
| Nested objects, collections of objects | fields with their own encoders | every member kind the emitters write has an encoder, so nothing within the nesting limit is unrepresentable |
| A blank parent of a dependent Choice | keeps the child's selection (the query is idle) | no options were fetched to judge it against |
| An operand whose draft does not encode, for `engaged` | `Unknown` | a value the server would refuse does not satisfy a condition |
| A presentation rule naming several fields | applies to every field it names | membership |
| Automatic submission while Choice options are in flight | waits for the options | the body could carry a selection the new parent does not offer |

## Design decisions

| Decision | Why |
|---|---|
| Rules through `expr/1`, not an evaluator of their own | One evaluator on the client for rules, relations and checks; its three-valued logic and exact comparisons are what the rules need |
| Two names per operand (`engaged`, `value`) | A blank and an invalid operand are both `null` as values, and the rules distinguish them |
| Gates block only on `False` | `Unknown` comes from a field that already blocks, or from a rule kind an older client does not know |
| The body as JSON text assembled in `x-order` | The bytes are the contract the parity corpus compares; a DOM round trip would reorder keys and could round numbers |
| `forAction` declared in the model, defined with the emitters | A runtime form reads served JSON and needs no action type; only typed code pays for the emitters |
| Programmatic changes mark their body as seen | A prefill, a reset or a cleared stale selection is not a user's request to submit |
