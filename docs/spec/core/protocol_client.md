# The protocol client over a transport — design

**Status: decided, not built.** Every rule below is what the implementation
must do. Until it lands, the two client backends behave as
[backend.md](backend.md) describes them; the sections
`QtWebSocketBackend` and `SocketBackend` there stay authoritative for the code
as it is.

## Contents

- [What is shared, and what is not](#what-is-shared-and-what-is-not)
- [The shape chosen](#the-shape-chosen)
- [The transport interface](#the-transport-interface)
- [The client's entry points](#the-clients-entry-points)
- [Threads](#threads)
- [What the client owns](#what-the-client-owns)
- [States and their interleavings](#states-and-their-interleavings)
- [Where the two backends differ today, and what the client does](#where-the-two-backends-differ-today-and-what-the-client-does)
- [The execute-reply switch](#the-execute-reply-switch)
- [Failure behaviour](#failure-behaviour)
- [Teardown and lifetime](#teardown-and-lifetime)
- [Limits](#limits)
- [Key scope](#key-scope)
- [Closed sets](#closed-sets)
- [Platform](#platform)
- [Tests owed](#tests-owed)
- [Line estimate](#line-estimate)
- [What would change this design](#what-would-change-this-design)

## What is shared, and what is not

`net::SocketBackend` and `qt::QtWebSocketBackend` speak the same protocol to a
`RemoteServer`. Today each one keeps its own copy of:

- the call-id counter and the pending tables (executes and control calls);
- the calls held while the socket is down (private binds, `request`s);
- the `"hello"` sent on each connect, and what its reply teaches (`cancel`,
  `rawBody`, `binaryFrames`);
- the stop-to-`cancel` path;
- the reconnect decision and the backoff arithmetic;
- the connect, disconnect, reconnect and event handlers;
- reply routing: events first, then executes, then control calls.

Only the transport differs:

- **Socket:** a core-cpp coroutine dials, upgrades and reads frames on an
  `exec::IoLoop`.
- **Qt:** a `QWebSocket` emits signals on the thread it lives on.

The client takes everything in the first list. Each backend keeps its
transport and its public surface: constructors, `Config` structs,
`waitForConnected`, the synchronous verbs (`awaitReply` on the socket backend,
`std::logic_error` on Qt) and TLS.

`SimulatedRemoteBackend` does **not** use the client. It has no connection,
no reconnect and no call-id routing: each call hands the server a reply
callback of its own. It shares only the execute-reply switch (see
[The execute-reply switch](#the-execute-reply-switch)).

## The shape chosen

One concrete class, `morph::backend::detail::ProtocolClient`, in
`include/morph/core/detail/protocol_client.hpp`. Its parts:

- It holds no thread and no timer, and it takes no lock except the one that
  guards the event handler.
- It is a passive state machine. The transport calls its entry points when
  something happens, and it calls back into the transport through one small
  abstract interface, `ITransport`, to write a frame, open a connection or arm
  a timer.

It lives under `core/detail/` for the reason `reply_router.hpp` does: `net` is
an optional target, so a `core` header may not include a `net` one, while
both `net` and `qt` may include `core`.

**Why this shape.** It is the one with the least new surface that keeps both
threading guarantees:

- **The client runs on whatever thread its transport calls it from.** The Qt
  shell calls it from the socket's thread, as every Qt verb runs today. The
  socket shell calls it from loop tasks, as its `Core` runs today. No
  threading rule changes for either backend, and the client never decides
  where it runs.
- **The interface has one direction.** The transport calls concrete methods on
  the client, so no callbacks are registered and no `std::function` sits in
  the read path. The client calls the transport through six virtuals.
- **No template.** A client templated on its transport would put the protocol
  logic in every includer and make the Qt `.cpp` instantiate it. One virtual
  call per written frame is negligible beside encoding the envelope.

**Rejected alternatives.**

| Alternative | Why not |
|---|---|
| The client runs on an executor of its own, and the transports post to it | The Qt backend's tables belong to the socket's thread and are checked there on every entry. A second thread puts a hop on every reply and needs a lock or a post on every verb. |
| A transport exposing `setOnText`/`setOnClose`/... callbacks | More surface (registration, clearing, ordering against teardown) for the same calls. A callback installed after the first frame would lose it. |
| A shared base class both backends derive from | It ties `IBackend`'s public verbs to the protocol core and keeps the per-backend overrides. The verbs differ in threading (posted on one, direct on the other), and that difference belongs in the shell. |
| Keep the two copies and share only more free functions | That leaves two pending tables, two queues and two connect sequences. Those copies have already drifted (see the divergence table below). |

## The transport interface

```cpp
namespace morph::backend::detail {

enum class FrameKind : std::uint8_t { Text, Binary };

class ITransport {
public:
    virtual ~ITransport() = default;
    virtual void open() = 0;
    virtual bool send(std::string frame, FrameKind kind) = 0;
    virtual void dropConnection() = 0;
    virtual void armReconnect(std::chrono::milliseconds delay) = 0;
    virtual void wake() noexcept = 0;
    virtual void noteOwner(char const* site) const noexcept = 0;
};

}  // namespace morph::backend::detail
```

| Method | Thread | Must |
|---|---|---|
| `open()` | owner | Start one connection attempt. Every attempt, successful or not, ends in exactly one `onClosed` call, and a successful one calls `onOpened` first. Never calls the client inline. |
| `send(frame, kind)` | owner | Write one encoded envelope as a text or binary WebSocket message. Return `false` when the message will not be written (no connection, or it is closing). Never calls the client inline. |
| `dropConnection()` | owner | End the current connection after the messages already queued are written, as far as the transport can (the socket backend's `closeAfterFlush`). The drop is then reported through `onClosed`. |
| `armReconnect(delay)` | owner | Arm a one-shot timer. When it fires, call `onReconnectDue()` on the owner. At most one is armed. The client never arms it while one is pending. |
| `wake()` | **any** | Arrange for `drainStops()` to run soon on the owner. Must not throw and must not block. Several wakes before a drain may run it once. |
| `noteOwner(site)` | owner | The debug owner check: Qt's `checkThread`, the loop's `noteOwner`. Free in a release build. |

The frame passed to `send` is the encoded envelope only. WebSocket framing,
masking, ping/pong and the close handshake stay in the transport, which
already does them.

## The client's entry points

The transport calls these on the owner thread unless stated otherwise:

| Entry point | Called when |
|---|---|
| `onOpened()` | The handshake completed. |
| `onMessage(std::string_view payload)` | A whole text message, or a binary one that passed the UTF-8 check, arrived. The UTF-8 check on binary messages stays in the transport, because Qt's `QWebSocket` checks text messages itself. |
| `onClosed()` | An attempt ended, whether it failed to connect or an established connection dropped. The client knows which from its own state (`onOpened` ran or not). |
| `onReconnectDue()` | The armed timer fired. |
| `drainStops()` | After a `wake()`. |
| `close()` | The shell is being destroyed. See [Teardown](#teardown-and-lifetime). |

The verbs are entry points too, all on the owner:

- `execute(...)`
- `bind(...)`
- `promote(...)`
- `instances(...)`
- `request(...)`
- `negotiate(...)`
- `deregister(...)`
- `cancelPending(...)`
- `setSession(...)`
- `setConnectHandler(...)`
- `setDisconnectHandler(...)`
- `setReconnectHandler(...)`

The shells map their `IBackend` verbs onto them:

- **Qt** calls them directly.
- **Socket** posts a task that calls them on the loop, as it posts to its
  `Core` today.

Two members are safe from any thread:

- `setEventHandler(handler, exec)`, guarded by the client's event mutex;
- `connectedAnyThread()`, an atomic read for the socket backend's `execute`
  fast path and `waitForConnected`.

## Threads

The **owner** is the transport's thread:

- for `QtWebSocketBackend`, the thread its `QWebSocket` lives on;
- for `SocketBackend`, the `IoLoop`'s thread.

The rules:

- Every member of the client is read and written **only on the owner**, except
  three: the event handler slot (under the event mutex), the `connected`
  atomic, and each pending execute's stop flag (an `atomic<bool>`).
- No entry point is ever called off the owner except `setEventHandler`,
  `connectedAnyThread` and `ITransport::wake`. Each entry point begins with
  `noteOwner`.
- A stop callback runs on whichever thread requested the stop. It must only
  set its call's flag and call `ITransport::wake()`. It touches no table.
- The table below says where each host-visible callback runs. It must agree
  with backend.md's "Thread context" and "Connect/disconnect notifications"
  for both backends:

| Callback | Runs on |
|---|---|
| connect handler | owner, inline in `onOpened` |
| disconnect handler | owner, inline in `onClosed` |
| reconnect handler | posted to the executor it was installed with; never run inline |
| event handler | posted to the executor it was installed with, in arrival order |
| a call's `Completion` continuation | settled on the owner, delivered on the call's `cbExec` |
| `ActionCall::deserializeResult` | owner, when the matching reply arrives |
| `ActionCall::serializeBody` | the shell's calling thread (unchanged: the socket backend serialises before posting) |

**The stop path, decided.** Both backends use one mechanism:

1. The stop callback marks the call and wakes the transport.
2. The drain, on the owner, sends a `cancel` for each marked call that is
   still pending.

This is the Qt backend's path today. The socket backend's `wake()` posts the
drain to the loop.

- **Why one path.** It needs one `ITransport` method that is safe off the
  owner, where posting a cancel per call would need a closure per stop and a
  weak reference to the client.
- **Cost.** The drain scans the pending executes, so it is O(pending) per wake,
  and a burst of stops coalesces into one drain.

## What the client owns

| State | Owner | Touched on |
|---|---|---|
| call-id counter | client: one counter for every kind of request, starting at 1 | owner |
| pending executes | client: `PendingCallTable<PendingExecute>` | owner; drained before any settle |
| pending control calls | client: one table keyed by the same ids, each entry a `{reply, fail, keepSession}` pair | owner |
| held calls (private binds and `request`s made while down) | client: one FIFO of `(Envelope, PendingControl)` in the order made | owner |
| `"hello"`: the offer, `helloOnConnect`, the `negotiate` flag | client | owner |
| per-connection capabilities: `cancel`, `rawBody` (the body form), `binaryFrames` (the frame kind) | client, cleared on every `onClosed`, learned from each `"hello"` reply | owner |
| reconnect decision and backoff delay | client | owner |
| the reconnect **timer** | transport | owner |
| session stamped on control envelopes | client | owner |
| connect, disconnect and reconnect handlers | client | owner |
| event handler and its executor | client | any thread, under the event mutex |
| socket, framing, TLS, dial and handshake timeouts | transport | owner |
| connect waiters, synchronous verbs | shell | shell's choice, as today |

**Deregister replies.** A `deregister` files no entry: its reply finds no
pending id and is dropped, as an unmatched reply is. Qt's
`_pendingDeregisters` set goes; nothing observes the difference.

**Control entries.** A control entry is a pair of closures (Qt's form), not a
struct with one nullable state per result type (the socket backend's form).
Each verb builds its own pair, so a new verb adds no field to a shared struct.

## States and their interleavings

The client's connection state is one of:

| State | Meaning |
|---|---|
| `Idle` | constructed; the shell has not called `start()` |
| `Connecting` | `open()` called, no `onOpened` yet |
| `Connected` | `onOpened` ran; no `onClosed` since |
| `Waiting` | an attempt ended and a reconnect is armed |
| `Over` | no further attempt will be made; verbs that would hold a call reject it |
| `Closed` | `close()` ran; every entry point but `close` is a no-op that rejects its call |

Transitions:

- `start()` → `Connecting`.
- `onOpened` → `Connected`.
- `onClosed` → `Waiting` or `Over`, by the reconnect rule below.
- `onReconnectDue` → `Connecting`.
- `close()` → `Closed`, from any state.

**The reconnect rule.** It is the socket backend's `settleAttempt`, which
covers Qt's `_firstOpenFailed` as one case of it:

- An attempt that never reached the server, on a client that has never been
  connected, goes to `Over` unless `retryFirstConnect && reconnectEnabled`.
  In that case it goes to `Waiting` and **keeps** the held calls.
- Any other ended attempt goes to `Waiting` if `reconnectEnabled`, and to
  `Over` otherwise.
- Every move to `Waiting` arms the timer with the current delay, then grows
  the delay.

**What each operation does in each state:**

| Operation | Idle / Connecting / Waiting | Connected | Over | Closed |
|---|---|---|---|---|
| `execute` | rejects `DisconnectedError` | encodes, files, sends | rejects `DisconnectedError` | rejects `DisconnectedError` |
| private `bind`, `request` | held (FIFO) | encodes, files, sends | rejects `DisconnectedError` | rejects `DisconnectedError` |
| keyed `bind`, `promote`, `instances`, `negotiate` | rejects `DisconnectedError` | encodes, files, sends | rejects `DisconnectedError` | rejects `DisconnectedError` |
| `deregister` | dropped (fire-and-forget) | sent | dropped | dropped |
| `cancelPending(exc)` | rejects held calls with `exc` | sends `cancel` for each pending execute if `cancel` was advertised, then rejects every table and the held calls with `exc` | rejects | no-op |
| stop requested | flag only; nothing pending to cancel | `cancel` sent on the next drain if advertised and still pending | flag only | flag only |
| `onMessage` | not called | routed | not called | ignored |

**On `onOpened`, in this order:**

1. Set connected and reset the delay to `initialReconnectDelay`.
2. File `"hello"` if `helloOnConnect || negotiate`. It goes first, so the
   server reads the offer before any call it could answer raw or in binary.
3. Send the held calls in FIFO order.
4. Run the connect handler.
5. If this is a reconnect, post the reconnect handler.

**On `onClosed`, in this order:**

1. If the connection had been established, run the disconnect handler once.
2. Clear the per-connection capabilities.
3. Reject every pending execute with `DisconnectedAfterSendError`.
4. Reject every pending control call, and the held calls unless they are
   kept, with `DisconnectedError`.
5. Apply the reconnect rule.

**A call in flight across a drop** is settled by step 3 or 4 of the drop it
was sent before. It is never resent on the next connection.

**A settle that re-enters the client.** Every sweep empties its table before it
settles anything, so a continuation that files a new call files into an empty
table and is not swept by the sweep in progress.

## Where the two backends differ today, and what the client does

The client must do one thing for each row. Each **Client does** entry was
chosen to keep the behaviour both specs already promise, and where they
disagree, to follow the stricter one.

| # | Point | `SocketBackend` today | `QtWebSocketBackend` today | Client does |
|---|---|---|---|---|
| 1 | keyed bind, promote, `instances` while down | `DisconnectedError` | `runtime_error("disconnected")` | `DisconnectedError`. A caller catches one type for every transport-down failure, as it already does for `execute`. |
| 2 | `negotiateProtocolVersion` while down | `DisconnectedError` | `runtime_error("protocol negotiation failed: disconnected")` | `DisconnectedError`, as row 1. |
| 3 | a control call's `err` reply | `controlFailure(what, message)`: `"<what> failed: <message>"` | binds: the bare message; `instances`: `"instances failed: …"` | `controlFailure(what, message)` for every control verb: one prefix rule. |
| 4 | a control envelope that fails to encode | rejected with `"<what> failed: " + what()` | rejected with the exception itself | the exception itself: it keeps its type, and the call never reached the wire. |
| 5 | order on connect | hello, held calls, connect handler, reconnect | hello, connect handler, held calls, reconnect | hello, held calls, connect handler, reconnect. A connect handler that issues a call then queues it behind the calls held before it. |
| 6 | disconnect handler on a failed attempt | not run | run on every `disconnected` signal | not run: it reports the drop of an *established* connection, once (backend.md, "Connect/disconnect notifications"). |
| 7 | a connect or disconnect handler that throws | logged; the connection carries on | propagates out of the Qt slot | logged; the client carries on. |
| 8 | order of held calls | one FIFO | private binds first, then `request`s | one FIFO, in the order made. |
| 9 | a call held once no connect will come, after an established connection dropped with `reconnectEnabled` off | rejected (`attemptsOver`) | **queued and never sent** until `cancelPending` or destruction | rejected: state `Over`. |
| 10 | frames written once `binaryFrames` is negotiated | always text, though it offers `binaryFrames` | binary | the kind the connection negotiated, through `send(frame, kind)`. |
| 11 | stop → `cancel` | a post per stopped call | flag plus one drain | flag plus one drain (see [Threads](#threads)). |
| 12 | `deregister` reply | nothing filed; dropped as unmatched | id filed in a set, then dropped | nothing filed. |
| 13 | a `nullptr` `deserializeResult` | rejects with `runtime_error` naming it | rejects with `std::bad_function_call` | rejects with `runtime_error` naming it (see the switch below). |

Rows 1, 2, 3 and 6 change what a Qt caller observes, and backend.md's
"Queueing before the first connect" names the Qt `"disconnected"` text.

- **Specs.** The implementing change must update those sentences in the same
  commit.
- **Tests.** It must report any Qt test that pins the old text or behaviour,
  and edit only those tests.
- **Close condition.** If a pinned behaviour cannot be changed, this design's
  close condition applies (see the end).

Row 9 is a hang today, found by reading `qt_websocket_backend.cpp`
(`_firstOpenFailed` is set only when the client had never connected). It has
not been reproduced.

## The execute-reply switch

The switch over `classifyExecuteReply` is written three times today:

- `net/socket_backend.hpp`, in `dispatchIncomingEnvelope`;
- `src/qt/qt_websocket_backend.cpp`, in `tryRouteExecuteReply`;
- `core/remote.hpp`, in `SimulatedRemoteBackend::execute`'s reply callback.

It becomes one function in `core/detail/reply_router.hpp`:

```cpp
template <class Deserialize>
void settleExecuteReply(CompletionState<std::shared_ptr<void>>& state, Deserialize const& deserialize,
                        wire::Envelope const& reply, std::string_view emptyMessage = {});
```

- `Value`:
  - A null or empty `deserialize` rejects with `runtime_error`.
  - Otherwise the result of `deserialize(reply.body)` sets the value.
  - A throw from `deserialize` rejects with that exception.
- `Timeout` rejects with `TimeoutError`.
- `Error` rejects with `wire::executeFailure(reply, emptyMessage)`.
  - `SimulatedRemoteBackend` passes `"malformed reply"`, which it substitutes
    today.
  - The client passes nothing.
- `switch` over the closed `ExecuteReplyKind`. The `default:` arm that
  `-Wswitch-default` requires does what `Error` does.

The client calls it once. `SimulatedRemoteBackend` calls it from its reply
callback. The three copies become one, and the remote backend gains no
dependency on the client or its transport.

## Failure behaviour

- **Encode fails.** An envelope that fails to encode is rejected through that
  call's own `Completion` and is never filed. A throw after filing would leave
  an entry waiting for a reply to a message never sent.
- **`send` returns `false`.** The call is rejected with `DisconnectedError` and
  not filed, since every filed execute counts as sent when the table drops.
  - The Qt transport's `send` returns `true` whenever the socket is open:
    `QWebSocket` reports a lost write through `disconnected`, which reaches
    `onClosed`.
- **Undecodable message.** A message that does not decode as an envelope
  rejects every pending call, of both kinds, and every held call, with
  `runtime_error("protocol error: server sent a message that is not a valid
  envelope")`. The connection stays up, as both backends do today.
- **Events.**
  - An `event` envelope is routed before reply matching, through `routeEvent`.
  - An event whose body does not decode is dropped.
  - Its handler runs on its executor, so a throw there is that executor's.
- **The `"hello"` sent on connect.** A refusal of it, or a reply that does not
  classify, is logged and the connection carries on without capabilities.
  - A `negotiate` call's refusal rejects that call.
- **A cancel or deregister that fails to encode or send** is dropped. Both are
  best effort, as today.
- **Every path settles.** Every call settles exactly once, on every path:
  reply, drop, `cancelPending`, protocol error, `Over`, and `close()`.

**Host code that throws.**

| Callable | What the client does |
|---|---|
| connect / disconnect handler | caught and logged; the client carries on |
| reconnect handler, event handler | posted; a throw belongs to the executor |
| `deserializeResult` | caught; rejects its call |
| a `Completion` continuation | runs on `cbExec`, never inside the client |
| `ITransport` methods | documented no-throw, except `send` and `open`. A throw from `send` is treated as `false`; a throw from `open` is treated as an attempt that failed at once (`onClosed`). |

## Teardown and lifetime

**Ownership.** The client is held by `shared_ptr`.

- The socket backend's `Core` owns it. Coroutine flows hold the `Core`, so the
  client outlives the `SocketBackend` object while a flow is suspended.
- The Qt backend holds it directly.

**Entry points.** Each entry point that can settle a call takes a strong
reference to the client for its duration. A settle may run a continuation
inline that destroys the shell, and the client must survive to finish the
routine. After any settle it reads only its own members.

**`close()`.**

- **What it does.**
  - It sets `Closed`, clears every handler (the event handler under its mutex)
    and clears the held calls.
  - It rejects every pending execute with `DisconnectedAfterSendError`, and
    every control call and held call with `DisconnectedError`.
  - It is idempotent.
- **What it does not do.** It sends nothing and calls no `ITransport` method:
  - the Qt shell aborts its socket **before** `close()`, so nothing is written;
  - the socket shell drops its connection with `closeAfterFlush` **after**
    `close()`, so the cancels its owner's `cancelPending` queued are still
    written.
- **The `wake()` window.** The transport must stay valid for `wake()` until
  `close()` returns. `close()` destroys every pending entry, and with it every
  stop callback that could call `wake()`; a stop callback's destructor waits
  for a callback running on another thread.

**Teardown order in each shell:**

| Shell | Order |
|---|---|
| `QtWebSocketBackend::~` | stop timers, disconnect signals, flush, abort, `client->close()`, drain posted events |
| `SocketBackend::~` | `runAndWait`: `client->close()`, cancel the backoff timer, `closeAfterFlush` |

**Lifetimes of what the client creates.**

| Thing | Ends when |
|---|---|
| a pending entry | its reply settles it, or a sweep settles it |
| a held call | it is sent on a connect, or a sweep rejects it |
| a stop watch | its entry ends |
| the armed timer | it fires, or the transport cancels it at teardown |
| capabilities | the connection drops |

## Limits

| Limit | Value | Edge |
|---|---|---|
| call id | `uint64_t`, from 1, never reused within a client | 0 is never issued; a reply with id 0 matches nothing. The counter does not wrap in practice (2^64 requests). |
| backoff delay | starts at `initialReconnectDelay`; after each arm, `min(delay × backoffMultiplier, maxReconnectDelay)`, truncated to whole milliseconds | It is not validated, as today: a multiplier ≤ 1 holds or shrinks the delay, and a zero delay retries on the next turn of the owner's loop. It resets to `initialReconnectDelay` on `onOpened`. |
| held calls | unbounded, as today | Bounded only by `Over`, which rejects new ones. |
| pending calls | unbounded, as today | The server's `LimitPolicy` bounds what it accepts. |
| message size | the transport's (`QWebSocket`'s, `WsFrameReader`'s) | unchanged |

## Key scope

| Key | Unique within | Two owners |
|---|---|---|
| call id | one client (one connection's lifetime and the ones after it) | Two clients each start at 1. That is safe because the server scopes replies per connection. |
| a `cancel`'s target | the client's own pending executes | A cancel is sent only for an id this client filed and still holds. |

## Closed sets

- **Reply routing.** An incoming envelope is an `event` (handled by its
  kind), or a reply whose id names a pending execute, or one that names a
  pending control call. Anything else is dropped: a late reply, a deregister's
  reply, a cancel's reply, or an id never issued.
- **Frame kinds.** `FrameKind` has two values, and the transports `switch`
  over it without a `default`.
- **Capabilities.** The client reads three capabilities from a `"hello"`
  reply: `cancel`, `rawBody` and `binaryFrames`. Others are ignored.

## Platform

The client has no platform code. What differs stays in the transports:

- **Qt.** `QWebSocket` validates text messages itself, and the transport
  checks binary ones with `isValidUtf8` before `onMessage`. The socket
  transport checks both in `drainFrames`.
- **Text messages.** Qt converts to and from `QString`, and the socket writes
  bytes. A binary frame skips the conversion, which is why the kind is chosen
  per connection.

## Tests owed

- **Client unit tests over a fake transport.** A fake transport records each
  `send`, `open`, `armReconnect` and `wake`, and calls the entry points
  directly. This is the test surface neither backend has today, because both
  need a real socket.
  - One test per cell of the state × operation table.
  - One test per divergence row that changes a backend.
  - The two orders, on connect and on drop.
  - Re-entry: a continuation that files a call during a sweep, and one that
    destroys the shell.
  - Host throws: a connect handler, a disconnect handler and a deserializer
    that throw.
  - The reconnect rule's three branches, and the backoff limit's edges
    (multiplier ≤ 1, zero delay, the cap).
- **`settleExecuteReply`.** Each arm, a null deserializer, a throwing
  deserializer, and `emptyMessage`.
- **Both backends.** The existing transport suites, run unchanged except for
  tests of rows 1, 2, 3 and 6. Each edited test is named in the change.
- **Fails without the fix.** Each new client test is seen failing against a
  client with its rule removed: drop the FIFO, skip the strong reference, run
  the disconnect handler on a failed attempt.

## Line estimate

Measured on the files as they stand with hello-on-connect, `rawBody` and
`binaryFrames` in place. The counts are non-blank lines, comments included.
The removals and additions are estimates by function range, not
measurements of a built change.

| File | Today | Moves to the client or goes | Stays or is added |
|---|---|---|---|
| `include/morph/net/socket_backend.hpp` | 1364 | about −540: pending structs and `settleControl`, the protocol half of `Core` (filing, cancel, hello, sweeps, connect and drop, routing) and its fields; the verb bodies become posts | transport methods on `Core`, about +40 |
| `src/qt/qt_websocket_backend.cpp` | 673 | about −420: the slots' bodies, the verbs, the sweeps and the routing | transport methods and slot wiring, about +40 |
| `include/morph/qt/qt_websocket_backend.hpp` | 596 | about −150: private structs, tables and helpers | |
| `include/morph/core/remote.hpp` | — | about −20: the switch | one call |
| `include/morph/core/detail/reply_router.hpp` | 174 | | `settleExecuteReply`, about +30 |
| `include/morph/core/detail/protocol_client.hpp` (new) | — | | about +650 with its documentation |
| `docs/spec/core/backend.md` | — | the per-backend protocol paragraphs shrink to links here | |

**Net library code: about −370.** The range is −300 to −480, depending on how
much documentation the client's header carries. The earlier estimate for this
slice was −580, so −370 is above half of it (−290), but not by much.

**Tests.** The new client tests add lines and are not counted.

## What would change this design

- **A per-transport branch inside the client.** If, while implementing, a
  client entry point needs a branch on which transport it runs over, beyond
  what `ITransport` carries, the design is wrong. Stop and record where.
- **A Qt test pins row 1, 2, 3 or 6.** If such a test cannot be edited without
  changing behaviour an application relies on, keep the Qt behaviour behind a
  client option. If that option is needed for more than one row, the shared
  client is not worth its cost.
- **The measured delta.** If the built change saves less than −290 non-blank
  library lines, do not merge it.
