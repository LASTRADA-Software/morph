# Action refusals — design

An action that is refused explains itself to the person in words, in their locale, and never with an exception text.
This page is the mechanism that makes that possible: a failure that carries a code and named arguments to the client,
and a message-catalogue lookup by a key that is known only when the failure arrives. The words themselves are the
application's, in its catalogues.

| Header | What it holds |
|---|---|
| `include/morph/core/action_refusal.hpp` | `morph::model::RefusalArg`, `morph::model::ActionRefusal` |
| `include/morph/core/wire.hpp` | the `err` envelope's `refusal` member (`wire::RefusalBody`), `wire::executeFailure` |
| `include/morph/ui/expression.hpp`, `src/ui/expression.cpp` | the `refusal` form, `t` with a key expression, the `refusalText` function |
| `include/morph/ui/author.hpp` | `refusal()` on query and mutation handles, `tAt`, `refusalText` |

## Contents

- [What a refusal is](#what-a-refusal-is)
- [How it travels](#how-it-travels)
- [How a document reads it](#how-a-document-reads-it)
- [The catalogue lookup by a run-time key](#the-catalogue-lookup-by-a-run-time-key)
- [`refusalText`](#refusaltext)
- [What `error` holds for a failure that is not a refusal](#what-error-holds-for-a-failure-that-is-not-a-refusal)
- [Load-time checks](#load-time-checks)
- [Wire compatibility](#wire-compatibility)
- [Invariants](#invariants)
- [Alternatives considered](#alternatives-considered)

## What a refusal is

This page's subject is `morph::model::ActionRefusal`, the refusal an application throws on purpose and a screen words.
[`../core/action_guards.md`](../core/action_guards.md) has a section of the same name that covers the wider case, any
exception a guard throws.

`morph::model::ActionRefusal` is an exception deriving from `std::runtime_error`. It carries

- a **code**: a dotted name the application owns (`lims.billing.invoiceLeased`). It is the key the catalogue words,
  and so it is stable across releases of the wording;
- **named arguments**: `RefusalArg{name, value}` pairs, both strings (`{"holder", "alice"}`). They are the facts the
  sentence needs. A number is written as a plain numeric literal (`5000.5`, no grouping), so a `:number` placeholder
  formats it in the client's locale; a date is written as the text the sentence should show;
- a **message** for logs and tests, the `what()` text, which the application writes for a developer ("SubmitInvoice:
  invoice 7 is being edited by 'alice'").

The type is named `ActionRefusal` and not `Refusal` because `morph::ui::Refusal` already names why a bundle or a
screen was not accepted at load, a different thing a reader must not confuse with an action's.

The wire carries a failure as one `message` string. A screen cannot word that text: it is written in one language, with
action names and ids in it, and the server cannot word it in the client's locale because it does not know it. The
mechanism therefore sends the *facts* (the code and the arguments) and leaves the *words* to the client.

An action that needs an answer from the person refuses with a question, `model::ConfirmationRequired`, which derives
from `ActionRefusal`: a client that asks sends the call again with the answer, and any other words it as a refusal
([`../core/confirmations.md`](../core/confirmations.md)).

## How it travels

**Server.** `RemoteServer` settles an execute from the exception the dispatcher hands it. When that exception is an
`ActionRefusal` (any type deriving from it), the `err` reply carries `refusal: {code, args}` beside the message. The
journal records the message as it does for any failed action. An exception that is not an `ActionRefusal` yields an
`err` with no `refusal` member.

An action guard's refusal travels the same way: a guard that throws an `ActionRefusal` is rethrown unchanged through
`runGuardJournaled` on every execution site, so the `err` carries the code and arguments exactly as for a throw from
`Model::execute`.

**Client over a connection.** `wire::executeFailure(envelope, message)` builds the exception a pending execute is
settled with: an `ActionRefusal` (code, arguments and the envelope's message) when the `err` carries a `refusal`, else
the `std::runtime_error` of today. `net::SocketBackend`, `QtWebSocketBackend` and `SimulatedRemoteBackend` all use it,
so a refusal reaches a completion as the same type whichever transport carried it.

**In process.** `Bridge::localOp` and `localTaskOp` reject the completion with the exception the model or its guard
threw, unchanged, so the completion holds the `ActionRefusal` itself.

The interpreter reads a failed completion's exception the same way on every path: if it is an `ActionRefusal`, the
mutation's or query's refusal state holds `{code, args}`; otherwise it holds `null`.

## How a document reads it

`{"refusal": "m"}` reads a mutation's or a query's refusal: `null` when the last run did not fail with an
`ActionRefusal` (or has not failed), otherwise a record `{"code": "...", "args": [{"name": "...", "value": "..."}]}`.
It is set and cleared exactly as `error` is: a successful run clears it, and a run superseded under `latest` does not
write it. The author API is `refusal()` on `MutationHandle` and `QueryHandle`.

`errorKind` is unchanged: a refusal is kind `error` like any other failure of the model. A document that wants to
branch on a refusal tests `engaged(refusal)`.

`refusalText(refusal)` is the words: see [`refusalText`](#refusaltext). For a refusal, the `error` text is the
exception's `what()`, and a screen never shows it for a refusal.

## The catalogue lookup by a run-time key

`t`'s key is a literal string in the document, so a message whose key is known only when a failure arrives cannot be
written. The `t` form therefore accepts, in place of its literal key, `{"expr": <expression>}` evaluating to a string:

```json
{ "t": { "expr": { "ref": "code" } }, "fallback": "Refused.", "args": { "holder": { "ref": "who" } } }
```

(`tAt(key, fallback, args)` in the author API.) The wrapper is needed because a bare object in `t`'s key position is
otherwise an error, and it keeps the literal form unchanged.

`args` may be a record of expressions, as today, or `{"expr": <expression>}` evaluating to a **list of `{name, value}`
records**, which becomes the message's named arguments. A record of expressions whose only field is named `expr` is
therefore read as the wrapper, not as a field; an application that needs an argument called `expr` uses the list form.
An argument named `holder` is the MessageFormat 2 variable `$holder`; its value is a string, formatted as text.

**A string that spells a number is a number to `:number`.** Arguments stay strings on the wire, so the server writes a
number as a plain literal (`5000.5`, `-3`, `12`: an optional minus, digits, and optionally a point and digits, at most
18 digits in all). A placeholder or a `.input` declaration that names `:number` (`{$amount :number}`) reads such a
string as the decimal it spells, at the places it writes, and formats it in the user's locale like any decimal:
`5,000.5` in `en`, `5.000,5` in `de`. A `.match` on a `:number` selector reads it the same way, so plural categories
and exact keys select on it (`one` for `1`, `other` for `3`, in the locale's own rules). Without `:number` a string is
text, whatever it looks like. A string that is not such a literal (`a lot`, ` 5`, `1e3`, `+5`) is a formatting error of
the operand, handled as the message formatter handles a non-numeric operand today: the placeholder shows `{$amount}`
and the formatter reports that the argument is not a number, and a `.match` variant keyed by a number or plural
category does not match that selector (only `*` does). The formatter has no `:integer`; `:number` is the one numeric
function.

A list element that is not a record with a string `name`, or whose `value` is not a string, is a type error at run
time: reported, and the element left out.

The fallback stays a literal string: it is checked at load as it is today.

## `refusalText`

`refusalText(refusal)` yields the sentence a screen shows, built from the refusal's code and arguments:

1. the catalogue's message for the **code**, else the framework's own for one of its codes
   ([`catalogue.md`](catalogue.md#the-frameworks-messages)), formatted with the arguments;
2. else the **class sentence**: the message for the first of the code's class keys that the catalogue has. The class
   keys are each dotted prefix of the code, longest first, each followed by `.generic`; for
   `lims.billing.invoiceLeased` they are `lims.billing.generic`, then `lims.generic`. morph knows no prefix by name;
   the keys follow from the code alone, so an application organises its sentences by whatever prefixes it uses;
3. else the interpreter's built-in sentence, `This was refused.`.

A `null` refusal yields `null`, as every function of `expr/1` does for a `null` argument, so a screen may bind the text
unconditionally; it shows nothing until a refusal arrives.
The exception's message is never shown: it is for logs.

The code's arguments are given to whichever message is chosen, the class sentence included, so a `lims.generic` that
says "Held by {$holder}" works for every code that carries `holder`.

Resolution uses the session's locale and provider like `t`, so it re-evaluates when the locale changes.

## What `error` holds for a failure that is not a refusal

A failure that is not an `ActionRefusal` is internal: the person cannot act on its text, which names actions, ids and
library internals in one language. So:

- **`error` never holds the exception text of a failure that is not a refusal.** It holds the catalogue's message for
  `morph.failure.generic` in the session's locale, or, without one, the built-in sentence
  `This could not be completed.`. The sentence is worded when the failure settles, in the locale then in force. A
  catalogue that throws on `morph.failure.generic` gives the built-in sentence, and its own failure is logged: the
  wording never throws out of the failure it words.
- **The exception text of such a failure is always logged where the failure is read**, at warning level through
  `morph::log`, so a developer still finds it. A refusal is not logged there: it is an answer, not a fault.
- **A refusal's `error` keeps its `what()`**, as above, beside the `refusal` state a screen words.

The same wording, a refusal's `what()` or the sentence above, is what every surface a person reads carries for a
failure. The surfaces, each with the same rule:

- **A query's and a mutation's `error`**, whichever path the failure took: a completion that fails, a call that
  throws, a reply that is not a document value, a model alias with no instance.
- **A form's `onError` event value.** The `event` a form's `onError` commands read is that text, never the
  exception's, so a document that shows it (`"Failed: " + event`) shows the sentence.
- **A table's status line and messages for a failed row fetch.** Every fetch a `WindowRows` makes (a page, keyed
  rows, a row's position, a column's distinct values) that fails other than by being stopped carries that text as its
  `TableError` message, so `The rows could not be loaded: …`, `The rows could not be copied: …` and
  `The range could not be selected: …` end with the refusal's text or the sentence.
- **A table's status line for an arrangement save that fails.** A `TableStates` save whose store completion fails
  reaches the session's tables as `Refused` with that text as its reason:
  `The table's arrangement could not be saved: …`. A `Refused` the store answers itself keeps the reason the store
  gave: that is the store's answer, not an exception. A `TableStates` built outside a session words such a failure
  with `failureText` unless given `wordFailures`, since its `onSaveFailed` handler is then host code, not a screen.
- **A table's saved-views messages.** A `TableViews` load, save or publish whose store completion fails, or whose
  store call throws, words the failure through its `TableStates` (`TableStates::worded`, the same `wordFailures`
  wording): `The saved views could not be loaded: …`, `Views could not be saved: …` and
  `This view could not be published: …` end with the refusal's text or the sentence. A `Refused` or `Conflict` the
  store answers keeps its own words, and so does a document that does not read. Over a `TableStates` with no
  `wordFailures`, built outside a session, the message carries the exception's `what()`, and nothing after the
  prefix for a failure that is not a `std::exception`.

Text that is not shown to a person keeps the exception's own text (`detail::failureText`): the problem a table
reports when its stored state cannot be loaded, which goes to the diagnostics a client logs; the error a
`PreferenceSync`, `TourSync` or `CustomScreenSync` hands its host callback; and every log line.

**The development inspector is a developer surface, not a person's.** The reason for hiding a failure's text is that
the person cannot act on it; a developer can, and the inspector exists only in development mode
([`inspector.md`](inspector.md)). So beside the `error` it shows, a query's cache entry and a mutation keep the
failure's own text, and the inspector's `lastError` carries that text: `detail::failureText` for a failure that is an
exception, a refusal's `what()`, and for a failure the framework raises without one (a reply that is not a document
value, a model alias with no instance) the text it logs. Its `shownError` carries the `error` a person is shown. Both
are set by the same failure and cleared by the same success, so they never describe two different failures. Nothing a
document reads holds the kept text: `error`, `errorKind` and `refusal` are unchanged.

`errorKind` is unchanged: `offline`, `timeout` and the other kinds still tell a screen which failure it was, and a
document words those itself. A failure that is not a `std::exception` is treated the same, and logged as
`unknown error`.

Over a remote backend the server already replaces an unexpected exception's text with a reference
([`../core/backend.md`](../core/backend.md)); this rule covers the rest: an in-process backend, a transport's own
failures, and the framework's own errors on the client.

## Load-time checks

The expression checker checks the `fallback`'s syntax, for a literal key and a run-time key alike. Nothing at load or
at registration checks that a `t` key, literal or run-time, has an entry in a catalogue: a missing literal key shows
its fallback without a report. A **missing run-time key** is reported at run time as a problem (the diagnostics a
client logs and `ScreenHarness::problems()` collects), once per expression site and key: the interpreter keeps its
diagnostics per mounted screen, and two bindings of `refusalText` on one screen each report the same absent code. For
`refusalText` the report is for the refusal's *code* being absent from the catalogue, whether or not a class sentence
then stood in; a class key being absent is not reported, since the chain is meant to fall through. Covering keys is the
application's own test over its catalogues, for literal and run-time keys alike; the interpreter's report is the
backstop for a run-time code the test missed.

## Wire compatibility

The `refusal` member is omitted when absent, as every default-valued member is, so an `err` for a failure that is not a
refusal is byte-for-byte what it was. A client that does not know the member ignores it, because `decode` reads with
`error_on_unknown_keys = false`, and shows the message as before. A server that does not send it yields a plain
`runtime_error`, and `refusal` reads `null`. No protocol version changes.

A refusal comes only from a guard or the model's run. An exception thrown before the model runs (an admission check,
a malformed request) is answered as any other exception is, with a message and no `refusal`.

An older client refuses, at load, a document that uses `refusal`, `refusalText` or `t` with `{"expr": …}`, as
[`expressions.md`](expressions.md) states for any form a vocabulary version does not know.

## Invariants

- A thrown `ActionRefusal` reaches the client as an `ActionRefusal` with the same code and arguments, on every path.
- A thrown exception that is not an `ActionRefusal` never produces a `refusal` member.
- The message of a refusal is never an input to the sentence a screen shows.
- A query's or a mutation's `error` never holds the exception text of a failure that is not an `ActionRefusal`; that
  text is logged.
- `refusalText` makes no catalogue lookup of its own beyond the code and its class keys, and invents no wording but the
  framework's messages for its own codes and the built-in sentence.

## Alternatives considered

- **Wording on the server in the client's locale.** The server would need the locale per call, and the words would live
  in two places (the catalogue the client holds and the server's code).
- **A status-code enum in morph.** The codes are the application's domain words; morph would have to name them.
- **Parsing the message.** Fragile, and the message is in one language.
- **A load-time list of codes per bundle.** The server's codes are the application's and change without the bundle, so
  the list would be stale in exactly the case it exists for.
- **A sibling key for the argument list (`argList`) instead of the `{"expr": …}` wrapper.** It would leave a record of
  expressions with an argument named `expr` unambiguous. The wrapper is the same shape on the key and on the arguments,
  so one rule covers both; the cost is that an argument named `expr` must use the list form.
- **A new error kind for refusals.** It would change what every existing `errorKind` comparison sees for an exception
  that is now an `ActionRefusal`; the separate `refusal` state gives the same branch without that.
