# Two-step confirmations — design

Some actions cannot finish without asking the person something the client could not know to ask before: "the batch has
samples, keep or remove them?". Such an action **asks**: its call ends refused with a question, the client puts the
question to the person, and the same call is sent again with the answer beside its payload.

| Header | What it holds |
|---|---|
| `include/morph/core/confirmation.hpp` | `model::Question`, `model::ConfirmationRequired`, `model::askUser`, `model::kMaxQuestions` |
| `include/morph/core/confirmed_call.hpp` | `model::Answer`, `model::Asker`, and the loop that sends a call again with each answer |
| `include/morph/session/session.hpp` | `session::Answers`, `Context::answers` |
| `include/morph/core/bridge.hpp` | `BridgeHandler::executeConfirmed`, `executeWithAnswers`, `RawHandler::executeWithAnswers` |
| `include/morph/ui/confirming_dispatcher.hpp` | `ui::ConfirmingDispatcher`, the same for every call a screen makes |

## Contents

- [Asking in an action](#asking-in-an-action)
- [What an action that asks must keep to](#what-an-action-that-asks-must-keep-to)
- [How it travels](#how-it-travels)
- [Answering in C++](#answering-in-c)
- [Answering in the client](#answering-in-the-client)
- [An agent](#an-agent)
- [The journal](#the-journal)
- [Alternatives considered](#alternatives-considered)

## Asking in an action

```cpp
Removed Stock::execute(RemoveBatch const& action) {
    if (samplesOf(action.batch) > 0) {
        std::string const how = morph::model::askUser({.id = "samples",
                                                       .code = "stock.batchHasSamples",
                                                       .args = {{"batch", action.batch}},
                                                       .answers = {"keep", "remove"},
                                                       .suggested = "keep",
                                                       .message = "batch has samples"});
        ...
    }
    ...
}
```

`askUser` returns the answer the call carries, or throws `ConfirmationRequired`, which derives from `ActionRefusal`.
A question has

- an **id**, the key its answer comes back under, unique within the action. The same question about another fact needs
  another id (`renumber.7`); otherwise an earlier answer is taken for it;
- a **code** and named **arguments**, worded by the catalogue exactly as a refusal's ([`../ui/refusals.md`](../ui/refusals.md));
- its **answers**, one at least, in the order to show them. The caption of one is the catalogue's message for the code
  followed by `.answer.` and the answer (`stock.batchHasSamples.answer.keep`);
- optionally the **suggested** one, which a client makes stand out and nothing takes unasked;
- a **message** for logs and tests.

An answer that is not among `answers`, as when the data changed what may be answered, is asked again. A question with no
id, no code or no answers, or whose suggestion is no answer, throws `std::invalid_argument`: a fault of the action.

One call may ask `kMaxQuestions` (16) questions. A call that carries as many answers and asks another is refused with
`morph.confirm.tooMany`, and a client asks no more than that many.

## What an action that asks must keep to

Every attempt runs the action **from its start**, with the answers so far. Therefore

- an action must change nothing it cannot take back before its last question is answered. A database transaction opened
  before the question is rolled back by the exception;
- the action guard runs before each attempt, and another user's change between two attempts is seen by the next one;
- a `Task` handler may ask after a `co_await`, on the action's own turn, and starts again too;
- a read should not ask: a query of a screen goes through the same loop, but it runs again whenever its data changes.

## How it travels

The question is the `question` member of the `err` reply's `refusal`: `{id, answers, suggested}` beside the refusal's
own `code` and `args` ([`wire.md`](wire.md)). A client that does not know the member sees an ordinary refusal and words
it, so an older client is refused and never answers by accident.

The answers are `Context::answers`, a map from question id to answer that is absent on a call that carries none. They
belong to one call: they are never part of the bridge's default session. They are in the session and not in the
payload, so an action's shape, its schema and its payload fingerprint do not change when it starts to ask.

An answer is a statement by the client, as the payload is. An action must not take one for a permission.

## Answering in C++

`BridgeHandler::executeConfirmed(action, ask, answers)` dispatches the action, calls `ask(question, answer)` on the GUI
executor for each question, and dispatches it again with the answers so far. Its completion settles once:

| What happens | The completion |
|---|---|
| the last attempt finishes or fails | settles with it |
| `answer(std::nullopt)` | rejects with the question |
| `ask` throws | rejects with what it threw, and an answer it kept does nothing |
| the handler is destroyed before an answer | rejects with `HandlerDestroyedError` when the answer comes; nothing is sent |
| `answer` is never called | stays pending |

Only the first call of an `answer` counts. `executeWithAnswers(action, answers)` makes one call with answers known
beforehand; one that is not asked for is ignored.

## Answering in the client

`ConfirmingDispatcher` wraps the `Dispatcher` a screen's calls go through, so a document needs nothing for its actions
to ask. The mutation stays `pending`, and a table's edited cell `stale`, until the last attempt settles. When the person
gives no answer the mutation is refused with the question, so `onError` runs and `refusalText` words it. An evaluation
never asks.

It sits inside the offline queue. An attempt that cannot reach the server is therefore held as the original call, and
asks again when it is replayed; the replay of the calls behind it waits for the answer.

An answer must not be sent for another person: after `principalChanged()` an answer to an earlier question sends
nothing, and its call is refused with `morph.confirm.principalChanged`.

`client::Source::setAsker` gives the dispatcher its asker. The client's shell asks in the frame's dialog
(`ShellFrame::choose`, [`../ui/shell_frame.md`](../ui/shell_frame.md)): a button for each answer with the test id
`shell_confirm_<answer>`, the suggested one with primary emphasis, and `shell_confirm_cancel`, which gives no answer, as
Escape does. Questions wait for each other. A code the catalogue lacks shows `morph.shell.question`, a general sentence,
and is logged; an answer without a caption shows `morph.shell.answer.yes` or `.no` for `yes` and `no`, else its own id.

## An agent

Every MCP tool takes an optional argument `confirmationAnswers`, an object from question id to answer. A call whose
action asks has a result with `isError` whose text is the question as JSON, so the agent can put it to its user and call
again ([`../ui/agent.md`](../ui/agent.md)).

## The journal

Each attempt is an execution. One that asked is a `Failed` entry with the question's message, and `replay()` skips it as
any failed entry. The one that finished carries the answers in `LogEntry::answers`, and `replay()` gives them to the
action, so it takes the same branch without asking.

## Alternatives considered

- **Keep the action suspended on the server until the answer comes.** It would hold a strand, or a transaction, for as
  long as a person thinks, and would lose the call when the connection drops. Running it again needs no state on the
  server.
- **A token that names the attempt.** Nothing is kept on the server that a token could name.
- **Answers in the payload.** Each action would declare fields for them, and a screen that builds the payload would have
  to know which.
- **A separate dry-run action.** Two actions must then agree, and the data may change between them.
