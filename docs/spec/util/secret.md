# The `Secret` type — design

`morph::Secret<T>` is a member of an action or a result whose value the handler
reads and the journal never stores: a password, an access token.

```cpp
struct SignRecord {
    std::string record;
    morph::Secret<std::string> password;
};

bool const right = check(action.password.reveal());  // the handler reads it
```

The headers are `include/morph/util/secret.hpp` and
`include/morph/core/redaction.hpp`.

## Who gets the value

| Place | What it holds |
|---|---|
| The handler, guard and validator; the caller's result | The value |
| The wire, both ways | The value: the JSON is that of a plain `T` |
| The action's schema | The schema of a plain `T` |
| The journal entry's `payload` and `result` | `"[secret]"` |
| The text of a `ParseError` | The reason and the byte position, without the JSON around them |

## The type

- It is filled as a plain member is: anything that converts to `T` initialises
  it, and a screen's body binds it to what it would bind a `T` member to.
- It is read by calling `reveal()`. It does not convert to `T`, and it has no
  formatter and no stream operator, so a log line that names it does not
  compile. Code that calls `reveal()` is responsible for where the value goes.
- `operator==` compares the values, and not in constant time. Check a password
  against its digest, as before.
- Reading JSON into one replaces the value it held. A failed read keeps it.
- A value that may be missing is `std::optional<Secret<T>>`. A `Secret` of an
  optional does not compile, because it would be written as `null` where the
  plain member is left out.

## In the journal

- Every `Secret` in the request and in the result is written as `"[secret]"`,
  for a `Succeeded` and for a `Failed` entry, for an action dispatched from the
  wire and for one run in process, and for an ordinary and a `Task` handler.
- **An empty secret looks the same as a set one.** An optional secret that is
  not set is left out, as any unset optional is, so the entry does show whether
  the optional was given.
- **A nested secret is covered**: in an optional, a smart pointer, a variant, a
  pair, a tuple, a list, a map's values or a member struct, at any depth.
  `holdsSecret<T>()` answers whether a type can hold one. It cannot see into a
  type that reads and writes itself with its own glaze codec, so such a type
  must not hold one.
- The entry holds the decoded action written again. A key the action does not
  declare is therefore left out too: a misspelled `pasword` would carry the
  value.
- `LogEntry::redacted` is set for every entry of an action whose request or
  result can hold a secret.
- **`replay()` refuses a succeeded entry so marked**, and `undoLast()` refuses
  when it would have to run one again; see
  [journal.md](../journal/journal.md). Rebuild such a model from its own store.

An application that writes an entry itself, such as an outbox row, encodes the
action with `redactedJson(action)` and sets `redacted`.

## What follows from the type

- **No stored job.** `BRIDGE_REGISTER_JOB` refuses an action that can hold a
  `Secret` at compile time.
- **A credential on a screen.** `ui::author::ActionFacts<A>::credential` is
  `true` for an action that can hold a `Secret`, so a screen does not queue it
  offline and the assistant does not get it as a tool.

## Changing an existing member

A member that changes from `T` to `Secret<T>` keeps its JSON, so clients need no
change. The payload fingerprint changes, because an entry recorded since holds
the placeholder where an older one holds the value. To replay older entries,
register a migration that returns the payload as it is. The old entries
themselves still hold the value; removing it from them is the operator's
decision.

## Limits

The value is an ordinary `T` in memory: it is not wiped when the object is
destroyed. What the type does not reach is listed in
[security.md](../security.md#passwords-and-tokens-in-an-action).

## Testing

`tests/test_secret.cpp` covers the rules above;
`tests/compile_checks/job_registration_refused.cpp` covers the refused job, and
`examples/lims/tests/test_signing.cpp` the signing actions of the example.
