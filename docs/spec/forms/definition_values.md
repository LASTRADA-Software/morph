# `morph::forms::DefinitionValues` — fields defined at run time, on one compiled action

`forms/definition_values.hpp` (the carrier and the source interface) ·
`forms/definition_check.hpp` (the check and its guard)

## The problem it exists for

An application whose forms are *data* — a laboratory test defined as master data, with its own input fields, units,
places and limits, in versions — cannot compile one action per definition. Adding a test must not need a new client or
server build. [instance_constraints.md](instance_constraints.md) covers the case where the fields are compiled and only
their parameters are data; it cannot add or remove a field. This page covers the case where the fields themselves are
data: one compiled action carries the values of any definition's fields, keyed by name at run time, and the server
checks them against the definition version they name before the handler runs.

The action stays one compiled action, so its authorization, its journaling and its declared effects are exactly those
of any other action. Only the values are open.

## The carrier

```cpp
struct SaveResult {
    using guard = morph::forms::DefinitionValuesGuard;
    std::string sample;
    morph::forms::DefinitionValues values;
};
```

`DefinitionValues` is an ordinary member of the action. On the wire it is

```json
{"sample": "S-1",
 "values": {"definition": "ph", "version": 2,
            "fields": {"reading": {"num": 712, "den": 100, "dp": 2}, "analyst": "ana"}}}
```

| Member | Type | Meaning |
|---|---|---|
| `definition` | `std::string` | The definition's id. |
| `version` | `std::uint32_t` | The version the values were filled in under. |
| `fields` | `std::map<std::string, glz::raw_json, std::less<>>` | Each field's value, as the JSON text the body carried. |

### Why a dedicated member, and not glaze's unknown-key hooks

`tests/test_extension_bag_spike.cpp` routes unknown top-level keys into a map with
`glz::meta<T>::unknown_read`/`unknown_write`. Those hooks exist only on the `glz::meta<T>::value` object path, so an
action using them must list its own compiled members by hand and gives up pure reflection. A dedicated member has no
such cost: the action stays a plain reflected aggregate, every other member keeps its reflected name, and the runtime
fields cannot collide with a compiled member's name because they live one level down, under `fields`.

### Why each value is raw JSON text

A value is kept as the text it arrived as. An exact value therefore keeps every digit through decode, the journal and
replay: nothing parses it into a `double` and writes it back. The check parses a copy; the carrier is never rewritten.

## Where the definitions come from — `IDefinitionSource`

```cpp
class IDefinitionSource {
public:
    virtual std::optional<std::string> schema(std::string_view id, std::uint32_t version) const = 0;
};
```

The host implements it, over a table, a file, a cache. `schema` returns the schema text of one definition version, in
the vocabulary `FormModel::fromSchema` reads — the same text a form is built from, so the form and the check read one
document. It returns `std::nullopt` when the source has no such definition or no such version.

A model supplies its source:

```cpp
struct Lab {
    IDefinitionSource const& definitions() const;                               // ProvidesDefinitions<Lab>
    std::optional<DefinitionKey> expectedDefinition(SaveResult const&) const;   // BindsDefinitions<Lab, SaveResult>
    std::string execute(SaveResult const&);
};
```

### The target's binding decides the rules, not the client

The definition id and version in a body are the client's claim. A client that could choose them could submit under a
laxer definition or an older version than the one its target is bound to. **The check must compare the named version
with the one the action's target is bound to, and refuse any other** (`definitionMismatch`). The model supplies the
binding: `expectedDefinition(action)` returns the `DefinitionKey` the action's target (the sample, the record the
action addresses) is bound to, read from the action and the model's own state, or `std::nullopt` when it is bound to
none, which refuses any values. `DefinitionValuesGuard` requires both `definitions()` and `expectedDefinition(action)`;
a model without the binding does not compile against it. A guard that calls `requireDefinitionValues` directly passes
the binding itself. `expectedDefinition` may throw, with the same effect as a throw from `schema`.

**Host code throws.** `schema` may throw. A throw refuses the action that asked: the check stops, the handler does not
run, and the exception propagates unchanged out of the guard, exactly as any guard's throw does
([action_guards.md, "What a refusal is"](../core/action_guards.md#what-a-refusal-is)). It is journaled as
`Outcome::Failed` with its `what()`; over a connection the client reads the redacted text and a reference. A throw is
never read as "unknown definition" and never as "no check": the check fails closed.

**Lifetime.** The source is the host's. `definitions()` returns a reference that must stay valid for as long as the
model can run an action. The check calls `schema` on the model's strand, during the guard, once per `DefinitionValues`
member, and keeps nothing the call returns.

## Key scope

- **A definition id is unique within the `IDefinitionSource` of the model the action is addressed to.** Two models
  whose sources both hold `ph` hold two unrelated definitions; each action is checked against its own model's. The
  framework keeps no registry of definitions, so there is no process-wide id to collide.
- **`(definition, version)` names one schema.** Values are checked against the version they name, never the newest:
  values filled in under version 1 still validate under version 1 after version 2 exists, for a target bound to
  version 1. Which version a target is bound to is the model's, through `expectedDefinition`.
- **A field name is unique within one definition version**, as a property name is unique within a schema's
  `properties`. Two definitions may declare the same field name with different meanings.

## The check

`DefinitionValuesGuard` is an action guard. Declaring it (`using guard = morph::forms::DefinitionValuesGuard;`) runs
the check on every execution site, after the validator and before `Model::execute`, as every guard runs. A model whose
action needs another guard as well calls `requireDefinitionValues(model.definitions(), model.expectedDefinition(action),
action)` from that guard.

**The check is not optional.** An action carrying a `DefinitionValues` must declare a guard; it carries at most one,
as a top-level member; and it never holds one inside an optional, a smart pointer, a variant, a pair, a tuple, a
container, a map or a nested struct, where no check
reaches it. Each of these fails to compile at the action's registration (a `static_assert` in `prepareAction`, which
every execution path instantiates), so values cannot reach a handler unchecked by omission.

`requireDefinitionValues` checks the action's `DefinitionValues` member and throws `DefinitionValuesRefusal` for the
first violation. An action with no such member does not compile against it.

For one `DefinitionValues`, `checkDefinitionValues(source, expected, values)` runs, in order, stopping after a step
that found anything:

1. **The limits** (`checkDefinitionLimits`), before the source is asked or any value is parsed.
2. **The binding.** The named `(definition, version)` must equal `expected`; anything else, or no `expected`, is
   `definitionMismatch`, before the source is asked.
3. **The lookup.** `source.schema(definition, version)`; `std::nullopt` is `unknownDefinition`.
4. **The definition.** The schema is read by `definitionModel` — `FormModel::fromSchema` behind the schema limits. A
   schema that does not read is `unreadableDefinition`. A field `unsupportedDefinitionField` names is
   `unsupportedField`, naming that field, for every submission under that version.
5. **The values** (`checkValuesAgainst`), each in field-name order: a name the definition does not declare is
   `unknownField`; a value is then checked by the round trip below. JSON `null` is no value.
6. **Required.** Each field the schema names in `required` that has no value, or `null`, is `required`, in schema
   order.

### One rule, one owner: the engine's encoding, byte for byte

The check does not restate the form's rules, and it checks the bytes the handler will read, never a normalised copy
of them. Each value is run through the forms engine's encoder (`encodeScalar`, in the neutral locale and zone): a
number literal (`integer`, `number`, `slider`) is encoded from its own digits, exactly, never through a `double`; any
other value from the draft a form's control would show for it (`decodeScalar`). A value **must** be accepted exactly
when the encoding succeeds and the trimmed text submitted equals the encoding byte for byte; the encoder's own error
names the violation otherwise. So a value passes the server exactly when a form built from the same schema would
submit that very text, and the client's check and the server's are one implementation. The server's is the one that
counts: any client, or a script, can send any body.

An array of numbers is encoded from its items' own digits, as a number is. Two values have a second spelling a form
sends, because a draft cannot show them: `[]`, for a list loaded empty, and an instant with a part of a second as
`time::DateTime` writes it (`2026-07-05T14:30:15.250Z`). An `epochDateTime` is judged as the integer it is: the form
read the wall clock in its own display zone, so the years 0000 to 9999 are widened by the largest zone offset, 14
hours.

The other exception is a Decimal or Quantity node, whose spelling is not unique (`{"num":712,"den":100,"dp":2}` and
`{"num":356,"den":50,"dp":2}` are one value). It **must** have exactly the keys `num`, `den` and `dp`, each an integer
literal, with `den` positive, and agree with the encoding on the exact rational, with a `dp` no larger than the
encoding's (a form may show the field at fewer places, and then sends those); a larger `dp` is `tooPrecise`, anything
else `malformed`. An integer field holds an int64: digits outside it are `outOfRange`. Consequences a reader would
otherwise have to derive:

- `5.0` and `1e2` for an integer are `malformed`; a plain number given as a Decimal node is `malformed`.
- `14.0000000000000001` against a maximum of 14 is `aboveMaximum`, and `0.1000000000000000001` at two places is
  `tooPrecise`: the digits are compared as written.
- Text must be spelled as the engine writes it (`JSON.stringify`'s escapes); `"an\u0061"` is `malformed`.

- A Decimal given finer than its places (`{"num":7123,"den":1000,"dp":2}` at two places) is `tooPrecise`, never
  rounded. Rounding would store a value nobody submitted.
- A value of the wrong type or shape (a string for an integer, a plain number for a Decimal) is `malformed`.
- Text with leading or trailing spaces is `malformed`: a form trims what it submits.
- A date-time with seconds a form's control cannot enter is `malformed`.

### The closed set of field kinds

The check takes `text`, `multiline`, `integer`, `number`, `decimal`, `quantity`, `boolean`, `enum`, `datetime`, `date`,
`epochDateTime`, `epochDate`, `slider` and `array` (of scalars). It does **not** take `choice` (its options come from
an action the server would have to run), `object` or `objectArray`. A definition declaring one is refused as
`unsupportedField`; it is never checked as the nearest kind it resembles.

**Calculated and read-only fields are refused.** A definition declaring an `x-computed`, `x-derived` or `x-readonly`
field is `unsupportedField`, naming that field, for every submission, and a form refuses to build from it. For a
compiled action the dispatch path clears or recomputes such members before the handler runs; nothing does that for a
runtime field, so accepting one would hand the handler a value the client chose for a field the client may not set.

**An amount in an alternative unit.** A form sends a quantity entered in one of the field's alternative units as the
exact amount in the canonical unit, which the canonical unit's places may not state (10 min in hours). The check takes
an amount that one of the field's units states exactly at that unit's own places, judging its bounds on the exact
value.

**The definition's rules.** `x-rules` are checked over the values together, as the form checks them: a field a
`requiredWhen` requires and that has no value is `required`, and when nothing else is wrong and a gating rule is false
the values are `ruleBroken`. A rule still undecided, or of a kind this version does not know, refuses nothing.

### The closed set of violations

`ValuesViolationKind`, with its refusal code `morph.forms.values.<name>`:

| Kind | Name | Field named |
|---|---|---|
| `IdTooLong` | `idTooLong` | no |
| `TooManyFields` | `tooManyFields` | no |
| `NameTooLong` | `nameTooLong` | the name's longest prefix of at most 32 bytes that ends on a whole UTF-8 character |
| `ValueTooLarge` | `valueTooLarge` | yes |
| `NestedTooDeep` | `nestedTooDeep` | yes |
| `DefinitionMismatch` | `definitionMismatch` | no |
| `UnknownDefinition` | `unknownDefinition` | no |
| `UnreadableDefinition` | `unreadableDefinition` | no |
| `UnsupportedField` | `unsupportedField` | yes |
| `UnknownField` | `unknownField` | yes |
| `Required` | `required` | yes |
| `Malformed` | `malformed` | yes |
| `TooPrecise` | `tooPrecise` | yes |
| `BelowMinimum` | `belowMinimum` | yes |
| `AboveMaximum` | `aboveMaximum` | yes |
| `NotAMultiple` | `notAMultiple` | yes |
| `NotAnOption` | `notAnOption` | yes |
| `OutOfRange` | `outOfRange` | yes |
| `RuleBroken` | `ruleBroken` | no |

An engine error code not in this table maps to `malformed`.

### What the refusal is

`DefinitionValuesRefusal` derives from `morph::model::ActionRefusal` ([../ui/refusals.md](../ui/refusals.md)). Its
code is the violation's, and its arguments are `definition`, `version` and, when the violation concerns one field,
`field`. A screen words it from its catalogue in the person's locale, with the field named, and never shows the
exception's text. `violation()` returns the violation for code that catches the type. The refusal is journaled as
`Outcome::Failed`, as every guard refusal is.

The refusal reports the first violation. `checkDefinitionValues` returns all of them, for a host that wants to list
every field.

## Limits

Every limit is checked before the source is asked and before any value is parsed. The limits bound the work the check
does; the body's total size is bounded earlier, by the transport's frame limit, since the carrier is decoded with the
rest of the action.

| Limit | Value | Edge |
|---|---|---|
| `kMaxDefinitionIdBytes` | 128 | 128 bytes pass; 129 is `idTooLong`. |
| `kMaxDefinitionFields` | 256 | 256 values pass; 257 is `tooManyFields`, and nothing else is checked. |
| `kMaxDefinitionFieldNameBytes` | 128 | 128 bytes pass; 129 is `nameTooLong`. |
| `kMaxDefinitionValueBytes` | 4096 | a value's text of 4096 bytes passes; 4097 is `valueTooLarge`. |
| `kMaxDefinitionValueDepth` | 1 | a scalar (0) or one object or array of scalars (1) passes; a bracket inside a string does not count; 2 is `nestedTooDeep`. |
| `kMaxDefinitionSchemaBytes` | 262144 | the schema text is refused before it is parsed when longer; `unreadableDefinition`. |
| `kMaxDefinitionFields` (schema) | 256 | a schema declaring more top-level fields is `unreadableDefinition`. |

The same two schema limits apply to a form built from a runtime schema, through the same `definitionModel`.

## Decode and round trip

- **Decoding replaces the whole value.** A body read into a populated `DefinitionValues` leaves none of the fields it
  held before (a glaze map read otherwise keeps the entries it had), and a key the body leaves out takes its default.
- **Load then save returns the values unchanged.** Each value is written back as the text it was read from, so
  `{"num":712,"den":100,"dp":2}` is journaled, replayed and served byte for byte.
- The carrier is not rewritten by the check: a value the check accepts reaches the handler as it was sent.

## Platform

`version` is `std::uint32_t`, the same width everywhere. Integers keep every digit through the check (the engine's DOM
holds them as 64-bit integers); a `number` field's fraction is read through a `double`, as the form reads it, and
compared on the shortest decimal that reads back as the same `double` — identical on every platform CI runs. Exact
values are compared as rationals, never through floating point. The check runs in the neutral locale and UTC: the
person's locale never changes what the server accepts.

## Accessibility

The check has no surface. What a person sees is the refusal, worded by the screen's catalogue with the field named
(see [../ui/refusals.md](../ui/refusals.md)).

## In ui/1 — a form whose schema comes from data

A `form` node takes its schema from a definition record instead of the catalog when it gives `schema`:

```json
{ "kind": "form", "id": "res", "model": "sample", "action": "SaveResult",
  "schema": { "ref": "definition.data" }, "into": "values",
  "with": { "obj": { "sample": { "ref": "sampleKey" } } } }
```

| Key | Meaning |
|---|---|
| `schema` | An expression giving the definition record: `definition` (a text of 1 to `kMaxDefinitionIdBytes` bytes), `version` (a whole number, 0 to 2^32-1) and `schema` (the definition's schema, as a record or as JSON text). |
| `into` | The action member that holds the `DefinitionValues`. Required with `schema`, refused without it. |
| `with` | An expression giving a record of the action's other members, read each time the form submits — so it gives what it gives then, not what it gave when the person started typing. Refused without `schema`. |

**Field order.** A schema given as JSON text keeps its properties' order. A schema given as a record does not: a
record's members are sorted by name. A record schema in which an object with two or more properties has one without
`x-order` is therefore reported when the form is built, and the form is still built, in name order; give each
property an `x-order`, or give the schema as text.

**What it builds.** The form reads the record once, when it is declared, and builds its model with `definitionModel`
— `FormModel::fromSchema` behind the schema limits above — so the form and the server check read the schema through
one reader. Overlays in `fields` apply to the runtime fields as to compiled ones. A record that is not one (absent,
`null`, a missing or ill-typed member) or a schema that does not read is reported, and no form is built; the node
draws its action name, as a form with no catalog schema does. A definition the server check would refuse as
`unsupportedField` (a field of a kind outside the closed set, or a calculated or read-only field) is reported the
same way, and no form is built. A form whose record comes from a query is therefore
mounted where the record is present: in a `switch` case on the query's data, whose content is declared when the case
is shown.

**What it submits.** The form's `body` element value is the definition's fields, as for any form. The call carries

```json
{ <with's members>, "<into>": { "definition": "<id>", "version": <n>, "fields": <body> } }
```

A `with` that gives something other than a record or `null` is reported, and the call carries no other members; a
`with` member named like `into` is reported and left out, since `into` holds the form's values. The server checks the
values (above); the form's own checks are the same engine and a convenience.

**Calculated fields.** A runtime schema's `x-computed` and `x-derived` fields are drawn and never evaluated, since
the action's body is not the form's body; such a form takes no `derive`, and the loader refuses one.

### The schema changing while the form is open

**The form keeps the definition version it was built from for as long as it is mounted.** A later value of the
`schema` expression — another version, another definition, or `null` — does not rebuild it: what the person typed
stays, the fields stay those of the version they were typed under, and the submission names that version, which the
server checks against that version. Mounting the form again (leaving and re-entering its `switch` case, opening the
screen again) builds it from the record present then. A form that followed the expression would drop or re-check
typed input against rules the person did not fill it in under, and would submit values under a version other than
the one shown when they were entered.

### What the loader checks, and what is checked at run time

The runtime fields do not exist when a document is loaded, so the loader cannot check a name of one.

At load:

- `schema` and `with` are expressions, checked as every expression is.
- `into` is given exactly when `schema` is, and names a member of the action's catalog schema when the catalog has
  it, whose schema is a `DefinitionValues`: an object of `definition`, `version` and `fields`.
- `with` is given only with `schema`, and `derive` only without it.
- The action is an action of the form's model, as for every form.

At run time, when the form is built:

- The record's shape and the schema's readability and limits; a failure is reported and no form is built.
- An overlay in `fields` naming a field the runtime schema does not have is reported as a form that does not build,
  as for a catalog schema.

Never checked at load, for a form with `schema`:

- A reference to a runtime field (`res.reading.value`): a form's element values are an open set, and a name the
  built form does not have reads `null`.
- A fixed grid's cell `field` or a grid over the form naming a runtime field: the loader skips its field check for a
  `schema` form, and the grid finds the field, or not, in the built form.

## Not covered

- Evaluating calculated fields from a runtime schema, and grids of runtime rows.
- Describing a definition-dependent action to an agent adapter (MCP).
- Storing definitions or managing their versions: that is the host's, behind `IDefinitionSource`.
