# `callHost` / `settleWith` — design

Design spec for `morph::async::callHost` and `morph::async::settleWith`
(`include/morph/core/host_call.hpp`): how a producer inside the framework calls
what a host supplies (a store, a channel, a data source) without leaving the
answer it owes unpaid.

Read this before calling a host's function from code that holds a
`Completion<T>::Promise`, a list of waiters, or a mark that a call is in flight.

## The problem

A producer takes on a debt before it calls the host: it has returned a
`Completion`, queued a waiter, or set `loading`. The host's call is asynchronous,
so its failures are expected through its `Completion`. It is also an ordinary
C++ call, so it may throw, and the throw passes every `onError` that would have
paid the debt: the completion never settles, and the mark stays set, so every
later call waits for one that is not running.

## Rules

- `callHost` must run the call exactly once, before it returns.
- A completion the call returns is returned unchanged.
- A throw must arrive as a rejection of the returned completion with that
  exception, whatever its type.
- An empty `Completion` (one with no state, which attaches nothing and never
  settles) must arrive as a rejection with `std::runtime_error`, the error
  `emptyCompletionError()` makes. A producer that fails a host's call in place
  rather than through `callHost` uses the same error.
- A rejection `callHost` makes is delivered on the executor it is given, as a
  task of its own, and never inside the call. A caller may therefore set its
  mark before the call or after it, and is not re-entered.
- `settleWith` must settle its promise before it returns: with the value the
  callable returns, or with what it throws.

A host's synchronous throw and its rejected completion therefore have one
meaning, decided in one place: the producer's `onError`. A channel that throws
`DisconnectedError` is offline, as one that rejects with it is; one that throws
`DisconnectedAfterSendError` has failed, as one that rejects with it has.

## What it does not do

- It does not bound the call's time. A completion a host never settles stays
  open; a deadline is the caller's.
- It does not guard a callable with nothing to settle. An observer is guarded
  where it is called, and its throw is logged.
- It does not catch what a continuation throws: the completion's executor
  decides that.

## Lifetime

The executor is borrowed. It must outlive the delivery of the returned
completion, which is the rule `Completion::makeSettleable` sets. `callHost`
keeps neither the callable nor anything it captured.

## Where it is used

| Producer | Host call |
|---|---|
| `ui::QueueingDispatcher` | the wrapped channel's `execute`, on the first send and in a replay |
| `ui::TableStates` | `ITableStateStore::load` and `save` |
| `ui::TableViews` | `ITableStateStore::load`, `save` and `publish` |
| `ui::PreferencesTableStateStore` | the dispatcher's `bind` and the channel's `execute` |
| `ui::EngineRows::distinctValues` (`settleWith`) | the `table::DataSource` the engine reads |
| `reactive::Query`, `reactive::Mutation` (`emptyCompletionError` only) | the fetcher and the runner; a throw and an empty completion fail the call in place, before the call returns, as [`../reactive/control.md`](../reactive/control.md) requires |

## Cross-references

- [`completion.md`](completion.md): the completion and its promise.
- [`callback_scope.md`](callback_scope.md): the gate a receiver puts on delivery.
- [`../table/table.md`](../table/table.md): what a failed load or save does.
