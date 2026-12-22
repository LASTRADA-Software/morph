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
as a top-level member; and it never holds one inside an optional, a container, a map or a nested struct, where no check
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

The one exception is a Decimal or Quantity node, whose spelling is not unique (`{"num":712,"den":100,"dp":2}` and
`{"num":356,"den":50,"dp":2}` are one value). It **must** have exactly the keys `num`, `den` and `dp`, each an
integer literal, with `den` positive, and agree with the encoding on the exact rational and on `dp`; anything else is
`malformed`. An integer field holds an int64: digits outside it are `outOfRange`. Consequences a reader would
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

## Not covered

- Calculated fields and grids from a runtime schema.
- Describing a definition-dependent action to an agent adapter (MCP).
- Storing definitions or managing their versions: that is the host's, behind `IDefinitionSource`.
