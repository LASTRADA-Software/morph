# The `wire` types — design

`morph::wire` provides the JSON wire envelope and associated helpers used
between any client and `morph::backend::RemoteServer`. A single `Envelope` struct
carries all request and reply variants, discriminated by a `kind` string field.

## Contents

- [Envelope](#envelope)
- [Factory functions](#factory-functions)
- [Encode and decode](#encode-and-decode)
  - [Omitted default fields](#omitted-default-fields)
- [Parsing guarantees and hardening](#parsing-guarantees-and-hardening)
- [Protocol version negotiation](#protocol-version-negotiation)
- [Raw JSON bodies](#raw-json-bodies)
- [Cancelling a call](#cancelling-a-call)
- [Serving action schemas](#serving-action-schemas)
- [The UI service's kinds](#the-ui-services-kinds)
- [The `event` kind](#the-event-kind)
- [The watch, unwatch and changes bodies](#the-watch-unwatch-and-changes-bodies)
- [Action-evolution policy](#action-evolution-policy)
- [API reference](#api-reference)
- [Design decisions](#design-decisions)

## Envelope

Every field is present in the `Envelope` struct so the C++ shape is fixed;
callers populate only what their `kind` needs and leave the rest as
default-constructed values, which `encode` leaves out of the JSON (see
[Omitted default fields](#omitted-default-fields)).

### Discriminator values

| `kind`       | Direction | Purpose | Key fields |
|---|---|---|---|
| `"register"` | request   | Client requests model creation. | `typeId`, `contextKey` (optional stable identity, also carried on `"attach"`) |
| `"attach"`   | request   | Client re-points at a different `primary` of `typeId`, releasing `modelId` if non-zero. Replies `ok` with the target instance's id in `modelId`. | `typeId`, `primary`, `modelId` (optional), `contextKey` (optional) |
| `"assign"`   | request   | Client files a live `modelId` under `primary` of `typeId`. | `typeId`, `primary`, `modelId` |
| `"instances"` | request  | Client asks for the live shared primary keys of `typeId`. Replies `ok` with a JSON array of key strings in `body`. | `typeId` |
| `"schemas"`  | request   | Client asks for `typeId`'s action descriptions. Replies `ok` with a `{actionType: schema}` JSON object in `body`. See [Serving action schemas](#serving-action-schemas). | `typeId` |
| `"deregister"` | request | Client destroys an instance. | `modelId` |
| `"execute"`  | request   | Client dispatches an action. | `callId`, `modelId`, `modelType`, `actionType`, `body`, `session` |
| `"hello"`    | request   | Client announces its protocol version, once per connection, before any `register`/`execute`. See [Protocol version negotiation](#protocol-version-negotiation). | `protocolVersion` |
| `"cancel"`   | request   | Client asks the server to stop one of its own in-flight `execute` calls. Replies `ok` whatever became of the call. Sent only to a server whose `hello` reply advertised `"cancel"`. See [Cancelling a call](#cancelling-a-call). | `callId` (the cancel's own), `cancelCallId` (the execute's), `session` |
| `"ui-hello"` | request   | The UI service's handshake: what the client speaks; replies with the application, the vocabularies its bundle needs and the manifest digest. Answered only by a server configured with the UI service. See [The UI service's kinds](#the-ui-services-kinds). | `body`, `session` |
| `"ui-catalog"` | request | The catalog filtered for the principal, its permitted actions and the load-time facts. UI service only. | `session` |
| `"ui-fetch"` | request   | A bundle file by its content hash; replies with the file's exact bytes in `body`. UI service only. | `body`, `session` |
| `"ui-evaluate"` | request | Evaluates an action's body without executing it; replies with the recomputed body, its field errors and readiness. UI service only. | `body`, `modelType`, `actionType`, `session` |
| `"ui-file"` | request  | One step of a file upload or read. UI service with a file store only. | `body`, `session` |
| `"ui-texts"` | request | The application's texts (field labels, help, placeholders) in the locale `session.locale` names. UI service only. | `session` |
| `"watch"` / `"unwatch"` | request | Adds topics to (or, with `replace`, sets) / removes them from the connection's watch set. See [The watch, unwatch and changes bodies](#the-watch-unwatch-and-changes-bodies). | `body`, `session` |
| `"event"`    | server-initiated | An unprompted notification on a connection that negotiated events. Never a reply to anything. See [The `event` kind](#the-event-kind). | `callId` (always `0`), `body` (`{topic, payload}`) |
| `"ok"`       | reply     | Server success. | `callId`, `body` (serialized result, or — for a `"hello"` reply — the server's `ProtocolRange`), `modelId` (for register-replies) |
| `"err"`      | reply     | Server failure. | `callId`, `message`, `refusal` (optional; see [A refused action's `refusal`](#a-refused-actions-refusal)) |

### `contextKey` — stable identity

`contextKey` is an optional stable identity for the new instance (e.g. an account
id). When present, the server-side holder gets an action log attached (if a
`LogProvider` is configured). When empty, no action log is attached. Carried on
`"register"` and `"attach"` — see
[shared_instances.md](shared_instances.md#the-instance-directory) — so an
instance created by its *first* `attach` (rather than a shared `register`)
gets a log attached exactly as one created via `register` would. Ignored on
every other kind.

### `session` — authorization context

The `session` field carries a `morph::session::Context` for authorization and
routing. A client backend populates it on `"execute"` and `"cancel"`, on every
control request (`"register"`, `"attach"`, `"assign"`, `"instances"`,
`"schemas"`, `"deregister"`, `"watch"`/`"unwatch"`) and on the UI service's
`"ui-*"` kinds; the server authorizes each of them against it. Ignored on
`"hello"` and on replies.

The `principal` sub-field a client sends is a *claim*, not a fact: a configured
`session::IAuthorizer` may verify the accompanying `token` and **overwrite**
`session.principal` with the verified identity before dispatch (see
`session.hpp`). Wire-layer `encode`/`decode` never inspect or validate the
session — they round-trip it verbatim; enforcement lives in the server.

## Factory functions

Thirteen free functions construct `Envelope` instances with the correct `kind` and
relevant fields. Callers never set `kind` manually.

| Function | `kind` | Parameters |
|---|---|---|
| `makeRegister(typeId, contextKey = {})` | `"register"` | Model type id, optional stable identity. |
| `makeRegisterShared(typeId, primary, contextKey = {})` | `"register"` | Model type id, primary key, optional stable identity. Sets `shared`, making the request a register-or-attach against the shared directory. |
| `makeAttach(typeId, primary, modelId = 0, contextKey = {})` | `"attach"` | Model type id, primary key to attach to, instance id to release (`0` for none), optional stable identity. |
| `makeAssign(typeId, primary, modelId)` | `"assign"` | Model type id, primary key to file under, live instance id. |
| `makeInstances(typeId)` | `"instances"` | Model type id whose live shared primary keys are wanted. |
| `makeSchemas(typeId)` | `"schemas"` | Model type id whose action descriptions are wanted. See [Serving action schemas](#serving-action-schemas). |
| `makeDeregister(modelId)` | `"deregister"` | Instance id to destroy. |
| `makeHello(protocolVersion = kProtocolVersion, capabilities = {}, release = nullptr)` | `"hello"` | Protocol version the sender speaks, and the capabilities it offers and the application release it is as a `HelloOffer` in `body`. See [Protocol version negotiation](#protocol-version-negotiation). |
| `makeCancel(targetCallId)` | `"cancel"` | `callId` of the `execute` to stop, stored in `cancelCallId`. The caller assigns the cancel's own `callId` and `session`. See [Cancelling a call](#cancelling-a-call). |
| `makeOk(callId = 0, body = {}, modelId = 0)` | `"ok"` | Correlation id, serialized result (stored in the `body` field), optional model id (for register-replies). |
| `makeErr(message, callId = 0)` | `"err"` | Error message, optional correlation id. |
| `makeEvent(topic, payloadJson)` | `"event"` | Topic and the payload's JSON text; see [The `event` kind](#the-event-kind). |
| `makeRefusalErr(refusal, callId = 0)` | `"err"` | The `ActionRefusal`'s `what()` as `message`, and its code and arguments as `refusal`. See [A refused action's `refusal`](#a-refused-actions-refusal). |

For `"execute"` there is no factory — callers construct the `Envelope` directly
and set `kind = "execute"`, or use the client backends, which build it
internally.

## Encode and decode

| Function | Signature | Notes |
|---|---|---|
| `encode` | `std::string encode(const Envelope&, BodyForm, const WireCodecOps& = defaultWireCodecOps())`; `encode(env, ops)` is `encode(env, BodyForm::Escaped, ops)` | Writes `body` in the form asked for, under the rules of [The body form](#the-body-form). Serializes to a single JSON line via `glz::write_json_exclude<detail::EscapingWriteOpts{}>`, leaving out every member that holds its default apart from the identity fields `kind` and `callId`, which are always written — see [Omitted default fields](#omitted-default-fields). Throws `std::runtime_error` on failure (should never happen for valid input). Escapes ASCII control bytes — see [Control bytes in string fields](#control-bytes-in-string-fields). |
| `decode` | `Envelope decode(std::string_view)` | Reads `body` in either form — see [The body form](#the-body-form). Deserializes from JSON via `glz::read<{.error_on_unknown_keys = false}>`. Rejects input longer than `kMaxEnvelopeBytes` and throws `std::runtime_error` on an oversized or syntactically malformed envelope. **Ignores unknown/extra keys** (forward compatibility) and **does not reject duplicate JSON keys** — see [Parsing guarantees and hardening](#parsing-guarantees-and-hardening). |

glaze reflects the struct's public members, so the JSON object keys are exactly
the C++ field names (`kind`, `callId`, `typeId`, `contextKey`, `primary`,
`shared`, `modelId`, `modelType`, `actionType`, `body`, `message`, `session`,
`protocolVersion`, `cancelCallId`, `refusal`). `decode` starts from a
default-constructed `Envelope`, so any key absent from the input JSON keeps its
default value — omitting fields a given `kind` does not use is expected and does
not throw. `decode` reads with `error_on_unknown_keys = false`, so an
**unknown/extra** key is **ignored** rather than rejected: a newer peer may add a
field an older peer does not know (and vice versa) without breaking the parse —
this is the wire's forward-compatibility contract. Syntactically malformed JSON
is still a hard parse error that throws. Servers catch that thrown exception and
turn it into an `"err"` reply rather than propagating it (see
`RemoteServer::handle`).

### Omitted default fields

`Envelope` is a union of all kinds: an `ok` reply uses three of its fifteen
members and a `deregister` request uses two. glaze writes every member of a
struct it is handed, so without the omission rule below a minimal `ok` reply
carrying an 8-byte payload is **255 bytes, 213 of them fields the kind does not
use**:

```
{"kind":"ok","callId":7,"typeId":"","contextKey":"","primary":"","shared":false,
 "modelId":0,"modelType":"","actionType":"","body":"{\"y\":42}","message":"",
 "session":{"principal":"","token":"","requestId":"","locale":"","metadata":{}},
 "protocolVersion":0}
```

`encode` writes through glaze's exclude-by-key-list form, omitting every
member that holds its default *except* the two identity fields held out below.
The same reply is **44 bytes**:

```
{"kind":"ok","callId":7,"body":"{\"y\":42}"}
```

Measured x86-64 Linux, clang 22.1.8, glaze 7.4.0, `-O2`, all keys written
against defaults omitted:

| message | all keys | defaults omitted |
|---|---|---|
| `ok` reply, 8-byte payload | 255 B | 44 B |
| `execute`, 8-byte payload, one-character ids | 262 B | 94 B |
| `execute`, 8-byte payload, `"Kanban_BoardModel"` / `"CreateSwimlane"` | 291 B | 123 B |
| `ok` reply, 50-row (1,781 B) payload | 2,426 B (1.36x) | 2,215 B (1.24x) |

**Omitting defaults is not a `kProtocolVersion` change, and the reason is worth
stating precisely.** `decode` starts from a default-constructed `Envelope` and
reads with `error_on_unknown_keys = false`. A key that is *absent* therefore
leaves its member at exactly the value the omitted key would have written — so
a peer's decode of the short form and of the all-keys form produce equal
envelopes. Nothing is removed from the schema and nothing is retyped, which is
what the [Action-evolution policy](#action-evolution-policy) requires a bump
for. `tests/test_wire_omitted_fields.cpp` holds the all-keys bytes as a literal
and requires the two forms to decode equal, rather than leaving that as an
argument.

#### Elide payload, never elide identity

Not every member on the struct is a candidate. The rule the omittable list obeys
is that **dropping a member is safe exactly when its default means nothing** —
when "absent" and "present, holding the default" are the same statement to a
reader. That holds for the payload and addressing fields: an empty `typeId`
means no type id, a `modelId` of `0` means no model id (`remote.hpp` tests
`peek.modelId != 0` for precisely that), and `protocolVersion == 0` is
documented on the member itself as "unspecified / legacy peer" — which is
exactly what an encoder that had never heard of the field would produce.

Two fields are held out of the list, and are each pinned by a case in
`tests/test_wire_omitted_fields.cpp`:

- **`kind` is never omitted.** It is the discriminator; an envelope without one
  is malformed. It also keeps `"kind"` the first key of every message.
- **`callId` is never omitted either, including when it is `0`.** It is the
  correlation field. Both transports file every request — execute or control
  call — under a fresh non-zero `callId` and match each reply to the request
  filed under its id; a reply whose id matches nothing, `0` included, is
  dropped. See `QtWebSocketBackend::onTextMessage` and
  `SocketBackend::dispatchIncomingEnvelope`. A peer that never sees the key has
  to *reconstruct* the id before it can match the frame at all.

  Omitting `callId` when zero would rest on the argument that morph's `decode`
  default-initialises and so recovers the value for free. That is true, and it
  is a statement about one decoder. The scenario driver in
  `scripts/scenario/morph_scenario.py` is a second one, and it reads an absent
  key as Python's `None`, which matches neither its correlation check nor its
  documented carve-out for the undecodable-envelope reply. The fix is at the
  source rather than in each consumer: emitting the field unconditionally costs
  eleven bytes on the one
  message shape that carries a zero id, and keeps "where does this frame go"
  answerable from the frame. Teaching every present and future client that
  absence means zero is the larger blast radius and the weaker invariant.

  The consequence for
  [`detail::peekCallId`](#detailpeekcallid--addressing-a-reply-to-a-message-never-decoded)
  is that its scan-window argument holds unconditionally: `callId` is the
  second key of *every* envelope `encode` produces. Its `0`-on-absence return is
  still load-bearing rather than vestigial, because its input is by definition a
  frame this side already declined to parse — whatever a peer sent, at a size
  over the cap — and so is under no obligation to obey morph's own invariants.

**The general form, for anyone adding an `Envelope` member:** if a peer has to
know the field's value to decide *where the message goes*, it is written even at
its default. If the field is payload, it is elided.

#### What "no version bump" is and is not a claim about

The compatibility argument above is a claim about **decoders that
default-initialise and ignore unknown keys** — which is what `morph::wire::decode`
does, and what `test_wire_omitted_fields.cpp` pins. Eliding a field is
transparent to *that* decoder, not to every consumer of the wire. A consumer
that distinguishes "key absent" from "key present at its default" — as the
Python scenario driver's `decoded.get("callId")` does, yielding `None` rather
than `0` — observes the difference whether or not the C++ round-trip is
lossless.

That does not make it a `kProtocolVersion` bump: nothing is removed from the
schema and nothing is retyped, which is what the
[Action-evolution policy](#action-evolution-policy) sets the bar at. It does
mean the bar is about schema compatibility and not about "no consumer can
notice", and a second implementation is the thing that finds the difference.

The failure mode the design has to survive is a member being added or renamed
without this list following it. Both are compile errors:
`detail::defaultValuedKeys` `static_assert`s that `Envelope` still has fifteen
reflected members, and that every name in `detail::kOmittableEnvelopeKeys` is
one of the reflected keys — a rename would otherwise make glaze report
`unknown_key` and turn *every* `encode` call into a throw at runtime.
`detail::isDefaultSession` carries the same assertion for
`session::Context`'s five members, because a new session member left out of
that emptiness test would be silently dropped from every envelope whose other
session fields are empty.

What omitting defaults does **not** address is `body`: it still holds JSON
escaped as a JSON string, so a payload is expanded on the way out and re-parsed
on the way in. Carrying it as `glz::raw_json` instead *is* a retype, does need a
version bump, and interacts with the
[`body` double-parse hazard](#the-body-double-parse-hazard) and the size cap
that exists to bound it — which is why the two are kept separate.

### A refused action's `refusal`

An `err` reply to an `execute` carries an optional `refusal` member, `{"code": "...", "args": [{"name": "...", "value":
"..."}]}`, when the action failed with a `morph::model::ActionRefusal`: the code the application gave the refusal and
its named string arguments. `message` still carries the exception's text, for logs. The member is omitted when the
failure is any other exception, so those replies are unchanged, and a peer that does not know the member ignores it
(`decode` reads with `error_on_unknown_keys = false`) and has the message alone. `wire::executeFailure` turns a decoded
`err` into the exception a pending execute is settled with: an `ActionRefusal` when `refusal` is present, otherwise a
`std::runtime_error` with the message. A refusal's `code` and arguments are not transcribed as `message` is: they are written by the application, not echoed
from a request, and the client words them from a catalogue. See [`../ui/refusals.md`](../ui/refusals.md).

When the refusal asks the person something (`model::ConfirmationRequired`), `refusal` also carries `question`,
`{"id": "...", "answers": ["..."], "suggested": "..."}`, with `suggested` left out for none, and `executeFailure` returns
a `ConfirmationRequired`. The answers come back as the `answers` of the next call's `session`. See
[`confirmations.md`](confirmations.md).

### What an error text holds

An `err` reply's `message` from a `RemoteServer` is one of three things, and never the text of an exception the
framework did not raise itself:

- the server's own text about the request: `unauthorized`, `model not found`, `timeout`, `unknown action: <m>/<a>`,
  a decoder's reason for a body that does not decode, `quantity field out of declared bounds: <path>`, and the like;
- an `ActionRefusal`'s message, beside its `refusal` member;
- for any other exception (a model's, an authoriser's, a service's), `internal error (reference <reference>)`, or the
  text the host's `ServerConfig::errorText` gives. `<reference>` is 16 lower-case hex digits; the server logs the
  exception's full text under it.

See [`../security.md`, "What an error reply reveals"](../security.md#what-an-error-reply-reveals) and
[backend.md, "What an `err` reply's text holds"](backend.md#what-an-err-replys-text-holds).

### A refusal by the authoriser

A server whose authoriser refuses a call (or that needs a principal nobody has signed in as) replies `err` with the
message `wire::kUnauthorizedMessage`, exactly `unauthorized`. A refused `execute` settles with a `std::runtime_error`
of that text; a refused `register`, `attach` or `instances` settles with `wire::UnauthorizedError`, whose text reads
`"<request> failed: unauthorized"` (`wire::controlFailure` builds it). A client classifies both as the error kind
`denied` (`ui::detail::defaultErrorKind`), which is the signal that its permitted set is stale and that a shell part
it asked for is simply not its principal's to have. The classification is of that exact text only: a different
message that merely starts with it is an ordinary failure, and so is an `ActionRefusal`, whatever its message says.

### Bytes that are not UTF-8

`encode` always returns valid UTF-8. A string field may hold bytes that are not
UTF-8: a parse error's text quotes a window of the body cut by bytes, which can
end inside a character, and a model's result or refusal text can come from a
source in another encoding. Every receiver refuses a message that is not UTF-8
and ends the connection (see [Binary frames](#binary-frames)), so one
such reply would fail every call in flight on it. `encode` therefore replaces
each byte that does not start a complete, valid sequence with U+FFFD; valid
text is written unchanged. The replacement happens in `encode` alone, so the
socket and Qt transports send the same bytes.

### Control bytes in string fields

`encode` writes with `detail::EscapingWriteOpts`, a `glz::opts` refinement that
turns on glaze's `escape_control_characters`. glaze leaves ASCII control bytes
(U+0000–U+001F) unescaped by default, which breaks the envelope two distinct
ways depending on where such a byte lands:

- **Invalid output.** RFC 8259 requires those code points to be escaped, and
  glaze's own reader enforces it — so an envelope carrying a raw `0x0B`
  anywhere serializes to JSON the peer's `decode` throws on. Found by the
  `fuzz_dispatch_execute` harness via an `err` reply echoing an unrecognized
  `kind`.
- **Silent corruption.** Worse, without the option the writer's chunked fast
  path *mangles* such a byte once the same string also contains an escaped
  character: with a `\` or `"` earlier in the string, a `0x0B` at certain
  offsets is written out as *two* `0x00` bytes. The payload is destroyed before
  it reaches the wire, and the result still decodes — so nothing downstream can
  detect it.

Escaping is lossless in both directions: such bytes round-trip byte-for-byte,
which matters because `body`, `modelType`, `actionType`, `contextKey`, `typeId`
and the session's `principal`/`token` all carry caller data. `decode` needs no
counterpart — glaze's reader already accepts `\uXXXX`.

`makeErr` additionally replaces control bytes in its `message` with a printable
`\xHH` transcription. That is not about JSON validity, which escaping already
gives, but about output sanitization: an `err` message echoes untrusted content back and is
overwhelmingly destined for a log or console, where a raw `0x1B` would carry an
ANSI escape sequence into the reader's terminal. `message` is diagnostic text,
not data that must round-trip, so replacement costs nothing there.

### `detail::peekCallId` — addressing a reply to a message never decoded

A transport that rejects a frame *before* decoding it (e.g.
`QtWebSocketServerConfig::maxMessageBytes`) still has to answer, and the reply
must be addressed. `wire::detail::peekCallId(json, maxScanBytes = 1024)`
recovers `callId` with a bounded prefix scan, returning `0` when absent,
unparseable, or out of range. The bound keeps the size cap meaningful as a cost
guard; `callId` is the second field `encode` writes on every envelope, `0`
included (see [Omitted default fields](#omitted-default-fields)), so it lands
well inside even a small window, and a `"callId":` sequence cannot be forged
from an earlier string field because `encode` escapes any embedded quote. The
frame being peeked is one this side declined to parse, so it need not come from
`encode` at all; a missing `callId` there reads as `0`.

Replying with a zeroed `callId` is not a harmless degradation: `0` matches no
pending call, so the client drops the reply and the request it was meant for
stays pending until the connection ends.

### The write-failure arm, and how it is covered

`encode` throws if glaze reports a write error. **No `Envelope` value can reach
that arm.** Glaze sets a write-time error only for
`invalid_partial_key`/`unknown_key` or `invalid_variant_object` (a
`std::variant` member, which `Envelope` does not have). Confirmed by experiment
as well as by reading glaze: five flavours of invalid UTF-8, an embedded NUL, a
raw control byte and an 8 MiB payload all encode successfully.

`encode` does pass a key list — the exclude list of
[Omitted default fields](#omitted-default-fields) — so `unknown_key` is
reachable in principle. It is impossible by construction: every name in that
list is `static_assert`ed against `glz::reflect<Envelope>::keys` at compile
time, so a misspelling or a renamed member fails the build rather than throwing
from every `encode` at runtime. The arm is unreachable through any `Envelope`
*value*.

A branch guarding a real invariant would therefore stay permanently uncovered.
`WireCodecOps` covers it the way this repository covers the identical problem
for file I/O (`morph::core::FileIoOps`): an injectable strategy whose single
member, `writeEnvelope`, defaults to the real call, so a default-constructed
`WireCodecOps` is byte-for-byte the real codec, and a test injects a failing
one.

`defaultWireCodecOps()` is a function-local static rather than a
default-constructed temporary in the signature: `encode` runs on every outbound
message, and a fresh `std::function` per call would put an allocation on that
path purely to support a test seam.

`tests/test_wire_encode_fault.cpp` also pins the premise itself — that the
hostile inputs above still encode cleanly — so the rationale is checked rather
than asserted in a comment.

## Parsing guarantees and hardening

`decode` is the wire's untrusted-input boundary. Its guarantees — and, as
important, its *non*-guarantees — are:

### Message-size cap (`kMaxEnvelopeBytes`)

`decode` rejects any input longer than `kMaxEnvelopeBytes` (**8 MiB**) *before*
handing it to the parser, throwing `std::runtime_error`. This is a
denial-of-service backstop, not a correctness check: it bounds the peak
allocation and parse cost a single message can impose. `encode` does not cap
output; a server that constructs an `"ok"` reply larger than the cap produces a
message its own `decode` would reject, so keep result payloads within the bound.
Transports that want a tighter limit should enforce it before calling `decode`.
The shipped Qt transport does exactly this: `morph::qt::QtWebSocketServerConfig::maxMessageBytes` (default: this same constant) rejects an oversized frame before it reaches `RemoteServer::handle()` — see [backend.md](backend.md#qtwebsocketserver--server-side-websocket-transport).

### The `body` double-parse hazard

`body` is a `std::string` carrying **nested JSON as an opaque string**. The
outer `decode` sees it as one flat scalar and never walks its structure, so the
action codec re-parses `body` a *second* time later (on the strand thread, after
authorization) via the action's `fromJson`. Two consequences:

- Any structural or depth check the outer parse performs does **not** apply to
  the contents of `body`. A deeply-nested or pathological payload smuggled
  inside `body` is invisible to the outer parse and only detonates on the inner
  re-parse. glaze 7.4 exposes **no** `max_depth` read option, so the outer
  parse cannot cap nesting depth even for the fields it does walk; the
  `kMaxEnvelopeBytes` size cap is the only wire-layer bound, and it works
  precisely because it bounds the *whole* message including `body`.
- The inner re-parse needs **its own** limits. The wire layer cannot impose
  them; the action codec must (the size cap does bound the total, so `body`
  cannot exceed `kMaxEnvelopeBytes` either).

`tests/fuzz/fuzz_wire_decode.cpp` (built under `MORPH_BUILD_FUZZERS=ON`) fuzzes
exactly this: `decode()`'s outer parse and, for a decoded `execute` envelope,
the inner `ActionTraits::fromJson` re-parse of `body` — proving over a
coverage-guided distribution of inputs, not just the hand-picked cases in
`test_wire_hardening.cpp`, that both stages either succeed or throw
`std::runtime_error` and never crash or hang. See
[testing_strategy.md](../testing_strategy.md).

### Duplicate JSON keys are accepted (last-wins)

glaze 7.4 does **not** reject duplicate object keys, and exposes no option to
make it do so. A duplicated key — top-level (`{"kind":"execute","kind":"register"}`
decodes to `kind == "register"`) or nested (a repeated `session` keeps the last
occurrence) — is silently accepted with the **last** value winning. `decode`
therefore **cannot** enforce rejection via options and does not attempt a
hand-rolled scan. This is a parser-differential smuggling primitive: a
validating proxy or logger that reads the *first* occurrence sees a different
message than morph, which keeps the *last*. Callers **must not** rely on
duplicate-key rejection as a security boundary; a security-sensitive front proxy
must canonicalize or reject duplicate keys itself before the envelope reaches
`decode`.

## Protocol version negotiation

`kProtocolVersion` (`1`) is the protocol version this build of morph speaks.
`Envelope::protocolVersion` carries it; `0` means "unspecified / legacy peer" —
the value on every envelope an encoder unaware of the field produces, and the
value a decoder unaware of the field leaves untouched on an incoming envelope
that omits it. `encode` omits it at `0`, and `decode` reads an absent or
unknown key as the default, so a `protocolVersion`-aware peer talking to an
unaware one sees the field as `0` and nothing else changes.

### The `"hello"` control kind

A dedicated `kind` negotiates the protocol version once, before any
`"register"`/`"execute"` on the same connection:

| `kind` | Direction | Fields used | Reply |
|---|---|---|---|
| `"hello"` | request | `protocolVersion` (the sender's version, from `makeHello()`); `body` = a `HelloOffer` (`{capabilities, release?, serverScreens?}`) listing what the client offers and which application release it is ([`release.md`](release.md)), or empty for nothing | `"ok"` with `body` = the server's `ProtocolRange` (`{min, max, capabilities, release?}`), or `"err"`, with a `refusal` when the release is refused |

`ServerConfig::minProtocolVersion`/`maxProtocolVersion`, given to the
`RemoteServer` constructor, set the inclusive range a server advertises; it defaults to `{kProtocolVersion, kProtocolVersion}`
— this build's single supported version. On `"hello"`, `RemoteServer` compares
the request's `protocolVersion` against that range:

- Inside the range → `"ok"` reply, `body` = `glz::write_json` of a
  `ProtocolRange{min, max}`.
- Outside the range → `"err"` reply, `message = "protocol version unsupported"`.

`SimulatedRemoteBackend::negotiateProtocolVersion()` sends a `"hello"`
synchronously over `handleInline`, and
`QtWebSocketBackend::negotiateProtocolVersion(replyExec)` sends one and settles
a `Completion` from the reply; both classify the decoded reply through
`interpretHelloReply`:

- The peer's `"ok"` → `ProtocolNegotiationResult::Negotiated`.
- An `"err"` whose `message` is exactly `"unknown envelope kind: hello"` (the
  generic unrecognised-`kind` message a pre-negotiation `RemoteServer`
  produces for a `kind` it does not switch on) → `ProtocolNegotiationResult::LegacyPeer`.
  The caller is not blocked from proceeding — a legacy peer simply never speaks
  the handshake.
- Any other `"err"` (e.g. `"protocol version unsupported"`) → throws
  `std::runtime_error`, refusing to proceed rather than surfacing a confusing
  per-request failure later.

Calling `negotiateProtocolVersion()` is **opt-in** — the application decides
when (typically once, right after `waitForConnected()` on the Qt backend, or
right after constructing a `SimulatedRemoteBackend`) and whether to call it at
all. A caller that never calls it gets no handshake and no version check, and
`protocolVersion` stays `0` on every envelope.

### Backward and forward compatibility

- **Handshaking client, server without the handshake.** The client's `"hello"`
  reaches the server's unrecognised-`kind` branch, producing
  `err "unknown envelope kind: hello"`. The client's `interpretHelloReply`
  recognises this exact message and returns `LegacyPeer` rather than throwing,
  and the caller proceeds without a negotiated version.
- **Client without the handshake, handshaking server.** The client never sends
  `"hello"`; the server never receives one and serves register/execute as
  usual.
- **New client, new server, incompatible versions.** The configured range
  lets a server narrow its accepted range (e.g. after a breaking
  `kProtocolVersion` bump and a deprecation window); a client outside it gets a
  clear `"protocol version unsupported"` refusal at connect time instead of a
  confusing failure on the first `execute`.

## Raw JSON bodies

`body` has two forms on the wire (`wire::BodyForm`). The **escaped** form is a
JSON *string* holding the body's text, so the body is escaped on write and
unescaped on read before the action codec parses it again (see
[The `body` double-parse hazard](#the-body-double-parse-hazard)). The **raw**
form writes that JSON text in place, as the value of the `body` key:

```
escaped:  {"kind":"ok","callId":7,"body":"{\"rows\":[{\"id\":1}]}"}
raw:      {"kind":"ok","callId":7,"body":{"rows":[{"id":1}]}}
```

Measured by `morph_bench_wire` on one machine (Release, clang 22, the raw form
modelled inside the benchmark), for an `ok` reply
around a 50-row table page of 15,182 payload bytes:

| | wire bytes | encode instructions | decode + parse instructions |
|---|---|---|---|
| escaped | 17,122 | 64.9k | 618.6k |
| raw | 15,214 | 5.0k | 395.9k |

The C++ shape is the same in both forms: `Envelope::body` is a `std::string`
holding JSON text, or empty for no body. Only its form on the wire differs.

### The body form

Both forms use the same key, `body`, and `decode` reads both on every
message. A `body` whose JSON value is a string is the escaped form, its
unescaped text the body; any other value — object, array, number, `true`,
`false`, `null` — is the raw form, its exact text the body. `decode` reads it
in one pass (`detail::WireBody`), whichever form it is.

A second key such as `rawBody` is not used: a decoder that does not know it
ignores it and reads an empty body, a silent wrong answer, where the same key
gives an old decoder a parse error it reports.

The raw form is a `"hello"` capability, `rawBody`, not `kProtocolVersion` 2,
for the reason `"cancel"` is one (see
[Negotiated through `"hello"`, not through a version bump](#negotiated-through-hello-not-through-a-version-bump)):
nothing is removed or retyped, and a version bump would refuse every client
announcing version `1` under the default range.

`encode(env, BodyForm)` writes the form asked for, under these rules, each
tested by name in `tests/test_wire_body_form.cpp`:

- **A string body is always escaped.** A body whose JSON value is a string,
  such as the result `"abc"` of an action returning `std::string`, is written
  in the escaped form in either form. Written raw it would read back as the
  escaped form of `abc`, a different body.
- **A body that is not exactly one JSON value is always escaped.** The writer
  validates the body before writing it raw (`detail::writesRaw`) and writes the
  escaped form when the check fails. Written raw, a body such as
  `1,"kind":"err"` would add keys to the envelope: a host's faulty
  `resultToJson` must never be able to change `kind`, `callId` or any other
  member. The check is one validating pass over the body; the escaped form
  also walks every byte.
- **A body with whitespace before or after its value is always escaped.**
  That whitespace sits between envelope tokens once written raw, and no reader
  keeps it, so it would not round-trip.
- **Raw text is kept byte for byte.** The decoder keeps the value's text as it
  arrived, whitespace inside it included; it never reformats. An event's
  `payload` is carried the same way (`glz::raw_json`).
- **The form is chosen per message, not per connection alone.** The rules
  above can force one message to the escaped form on a raw connection, so a
  reader never assumes one form for a connection.

`encode(env)` is `encode(env, BodyForm::Escaped)`. A raw envelope is written
in one allocation: every other member through glaze into a buffer reserved for
the body as well, then the body's text before the closing brace.

### Selecting the form per connection

- `encode` takes the form as an input, `encode(env, BodyForm)`, where
  `BodyForm` is a closed `enum class` of `Escaped` and `Raw`, dispatched by a
  `switch` that lists both. `encode(env)` means `Escaped`.
- A client lists `rawBody` (`kCapabilityRawBody`) in its `"hello"` request,
  as a `HelloOffer` in `body` (`makeHello(version, capabilities)`); a server
  that supports it lists `rawBody` in its reply's `ProtocolRange`. Each side
  writes the raw form to a connection only after that exchange named it on
  both sides; until then, and on a connection that never exchanged `"hello"`,
  both write `Escaped`. A server that predates the offer ignores the request's
  body and never lists `rawBody`, so neither side writes raw to it.
- `RemoteServer` keeps the form per connection (`settleBodyForm`), beside the
  connection's other negotiated state, and ends it with the connection
  (`closeConnection`). A reconnect is a new connection, so it starts
  `Escaped` until its own `"hello"`. A later `"hello"` on the same connection
  settles the form again: one without the offer returns it to `Escaped`. An
  unscoped message (`ConnectionId` `0`) keeps no form and is always answered
  escaped. `ServerConfig::rawBody` `false` leaves `rawBody` out of the reply,
  so every connection stays `Escaped`.
- The `"hello"` reply itself is written escaped; the form applies to what the
  server writes after it.
- An `execute`'s reply is written in the form its connection had when the
  call was **admitted**, read on the server strand. A call admitted before the
  `"hello"` replies escaped even when it finishes after the switch. Replies
  that carry no body, or one only the server builds (`register`, `err`,
  `schemas`, `instances`, a watch reply, an envelope service's reply), are
  written escaped.
- A `changes` event fanned out to many connections is encoded once per form
  in use among the recipients sent the same topics, so at most twice, never
  once per recipient (`detail::SharedChanges::events`). A `resync` event is
  written escaped.

*State and interleaving:* a message written before the switch arrives escaped
after it; the decoder reads both forms, so no message is misread across the
switch in either direction. Tested by `tests/test_remote_raw_body.cpp` (each
rule above by name, the reconnect and the call admitted before the `"hello"`
among them) and `changes_event_takes_each_recipients_body_form` in
`tests/test_push_watch.cpp`.

### Empty bodies

An empty `body` is no body, and is written by leaving the key out in both
forms, as [Omitted default fields](#omitted-default-fields) does. `null` is a
body: the text `null`, kept as such, never read as empty.

| C++ `body` | escaped form | raw form | decodes to |
|---|---|---|---|
| empty | key absent | key absent | empty |
| `null` | `"body":"null"` | `"body":null` | `null` |
| `"abc"` (a JSON string) | `"body":"\"abc\""` | escaped, by the string rule | `"abc"` |
| `{"a":1}` | `"body":"{\"a\":1}"` | `"body":{"a":1}` | `{"a":1}` |

**Decode into a live object.** `decode` builds a new `Envelope` from a
default-constructed one, so an absent `body` reads as empty and nothing of an
earlier message survives. A decode into an existing `Envelope` must clear
`body` when the key is absent; it may not keep the previous text.

**Round trip.** For every body, `decode(encode(env, form))` equals `env` in
every member, in both forms: a body the raw form cannot carry is written
escaped. `tests/test_wire_body_form.cpp`'s conformance case feeds the same
envelopes — every kind, events included, the rows of the table above, and the
bodies the rules force to the escaped form — through both forms and compares
the decoded `Envelope`s member by member, with each other and with the
original. That test is the one owner of the rule that the two forms agree.

### Limits

- **`kMaxEnvelopeBytes` bounds the bytes actually received,** in either form,
  checked before parsing. A message of exactly the cap decodes; one byte more
  is refused. The escaped form of a body is longer than its raw form (each `"`
  and `\` doubles; a control byte becomes six bytes), so a message under the
  cap raw can exceed it escaped, including when a string body or a failed check
  forces the escaped form. `encode` does not cap. The cap at its edge, in each
  form, and a body under it raw and over it escaped, are tested by
  `wire body forms: kMaxEnvelopeBytes holds at the cap and one past it, in each
  form`.
- **Depth: `kMaxRawBodyDepth` = 256, inclusive.** Checking that a body is
  one JSON value recurses once per level of arrays and objects, so the depth
  is counted first, in one iterative pass that skips brackets inside strings,
  before that check runs. `encode` writes a body nested deeper than 256 in the
  escaped form, whatever form was asked for, so an encoder never writes a raw
  body past the bound; `decode` must refuse a raw body nested deeper than 256.
  A body at exactly 256 is written and read raw. An escaped body is one string
  to the outer parse at any depth; the action codec's own limits still apply
  to its parse. Tested by `wire body forms: a body nested past
  kMaxRawBodyDepth is written escaped, and one at it raw` (including a body a
  million levels deep, under the size cap) and `wire body forms: decode
  refuses a raw body nested past kMaxRawBodyDepth`.
- **What decode accepts as a raw body.** Exactly one JSON value; whitespace
  after it belongs to the envelope and is not kept (`"body":true }` decodes to
  `true`); an empty value or text that is not one value (`"body":tru}`,
  `"body":,`) is refused. Tested by `wire body forms: decode drops whitespace
  after a raw scalar and refuses a raw body that is not one value`.

### morph's transports negotiate on every connect

`SocketBackend` and `QtWebSocketBackend` send `"hello"` on every connect, the
first included (`Config::helloOnConnect`, default on), offering `rawBody`
(`Config::rawBody`, default on) and `binaryFrames` (`Config::binaryFrames`,
default on; see [Binary frames](#binary-frames)). The hello is the first message on the
connection, ahead of the calls queued for it, so the server reads the offer
before any call it could answer raw. `negotiateProtocolVersion()` stays for an
application that wants the answer; it sends a hello of its own, with the same
offer, and once called the hello is re-sent on every reconnect even with
`helloOnConnect` off.

- **No latency.** Calls made before the reply go out escaped; the backend
  switches to the raw form when it reads a reply listing `rawBody`, and only
  if it offered it.
- **What the reply teaches.** `"cancel"` (`kCapabilityCancel`) and `rawBody`,
  both learned from every hello reply and both cleared on disconnect. A
  backend therefore sends cancels to a server that honours them without the
  application asking to negotiate.
- **A legacy server** answers `err "unknown envelope kind: hello"`, which
  `interpretHelloReply` reads as `LegacyPeer`; such a server logs that error
  on every connect and every reconnect, and the backend writes escaped. A
  deployment that wants that log quiet sets `helloOnConnect = false`.
- **A server outside the client's version range** answers
  `"protocol version unsupported"`. For the connect's own hello that answer is
  logged (`logWarn`) and the connection carries on as it would without a
  hello; it is never a failure of the connection. A `negotiateProtocolVersion`
  call still rejects with it.
- **A refused application release**, an `err` with a `refusal`, ends in every
  call of the connection failing with it ([`release.md`](release.md)).
- **Opting out.** `helloOnConnect = false` sends no hello until
  `negotiateProtocolVersion`; `rawBody = false` offers nothing, so the backend
  writes escaped whatever the server lists. Either way the backend reads both
  forms.

*Cost:* one extra message per connect.

Tests: `QtWebSocketBackend raw body: ...` in `tests/qt/test_qt_websocket.cpp`
and `SocketBackend raw body: ...` in `tests/net/test_socket_backend.cpp` — the
hello offers `rawBody` and executes go raw only once the reply names it; they
stay escaped when the reply does not list it or `rawBody` is off; with
`helloOnConnect` off no hello is sent; mixed peers (a client without `rawBody`
against a server with it, the reverse, and both) answer every call. The Qt
case `a reconnect writes escaped until the new hello reply` covers the
reconnect.

### Binary frames

The Qt transports convert each message between UTF-8 and `QString`'s UTF-16
on send and again on receive; a binary WebSocket frame carries the UTF-8 bytes
as they are and avoids both conversions. Whether a frame is text or binary
never changes what it carries: one encoded envelope.

- **Negotiated as `binaryFrames`** (`kCapabilityBinaryFrames`), in the same
  `"hello"` exchange and independent of `rawBody`: a peer lists it when it
  reads binary frames. A sender writes binary frames to a connection only once
  the exchange named it on both sides; until then, after a disconnect, and on
  a connection that never exchanged `"hello"`, it writes text frames.
- **Every receiver reads both opcodes, always** — `SocketServer`,
  `SocketBackend`, `QtWebSocketServer`, `QtWebSocketBackend` — whatever was
  negotiated, and treats a binary message's payload exactly as a text one's.
- **The same UTF-8 check on both.** RFC 6455 requires a text message to be
  valid UTF-8 and lets a binary one hold any bytes. Each receiver holds a
  binary message to the check a text one gets
  (`wire::detail::isValidUtf8`, the validator the socket transports' frame
  reader uses for text): the Qt transports close with 1007, as `QWebSocket`
  does for invalid text, and the socket transports end the connection, as
  their reader does for invalid text. A message refused as text is refused as
  binary.
- **Who sends binary.** The client backends, `QtWebSocketBackend` and
  `SocketBackend` (`Config::binaryFrames`, default on, offers it), and
  `QtWebSocketServer`. `SocketServer` lists it, because it reads binary
  frames, and always writes text frames.
- **The server's side.** `RemoteServer` lists `binaryFrames` in its reply
  unless `ServerConfig::binaryFrames` is off — off for a transport that reads
  text frames only — and, after each `"hello"` on a connection, tells the
  connection's writer whether the peer reads binary frames
  (`ConnectionWriter::binaryFrames`). It tells it after the reply is handed
  over, so the reply itself goes out as text. A writer without that callable
  writes text frames; one whose callable throws is logged and the connection
  carries on.

Tests: `QtWebSocketBackend binary frames: ...` and `QtWebSocketServer binary
frames: ...` (`tests/qt/test_qt_websocket.cpp`) — the offer, binary only after
both sides named it, text when either did not, a reconnect returning to text,
a binary reply settling its call, and a binary message that is not UTF-8
closing with 1007; `RemoteServer binary frames: ...`
(`tests/test_remote_raw_body.cpp`) — the reply's list, what the writer is told
after each hello, and a writer whose callable throws; `SocketServer binary
frames: ...` and `SocketBackend binary frames: ...` (`tests/net/`) for the
socket transports.

### Closed sets

- `BodyForm` has two values; a new one is a build error at every `switch`.
- A capability string a peer does not know is ignored; a peer never infers
  `rawBody` or `binaryFrames` from anything but the string itself.
- A data frame is text or binary; both carry one envelope. Control frames are
  handled as before.
- A raw `body` of any JSON value kind is accepted; which form it is is decided
  by the string-or-not rule above, never by guessing from its contents.

### Tests

- **Conformance, both forms.** `wire body forms: both forms decode to the
  envelope encoded, for every kind and every body` (`tests/test_wire_body_form.cpp`)
  and `changes_event_takes_each_recipients_body_form` (`tests/test_push_watch.cpp`)
  for events.
- **The two safety rules.** `wire body forms: a string body is always escaped`,
  `... a body that is not exactly one JSON value is always escaped`, `... a body
  built to inject a key cannot change any other member`, and over the server
  `RemoteServer raw body: a string body and a body that is not one value arrive
  escaped on a raw connection` (`tests/test_remote_raw_body.cpp`).
- **Empty bodies and limits.** `wire body forms: an empty body is no key in
  either form, and null is a body`, `... kMaxEnvelopeBytes holds at the cap and
  one past it, in each form`.
- **Selection per connection.** The `RemoteServer raw body: ...` cases: the
  hello reply lists `rawBody` unless `ServerConfig::rawBody` is off; only a
  connection whose hello offered it gets raw replies; the form ends with the
  connection; a call keeps the form it was admitted under.
- **Transports.** `QtWebSocketBackend raw body: ...` and `SocketBackend raw
  body: ...`: the hello on connect, raw only after the reply names it, mixed
  peers (a client without `rawBody` against a server with it, the reverse, and
  both) answering every call, a reconnect returning to `Escaped` until the
  new `"hello"` reply, and a server that refuses the hello on connect still
  answering calls, escaped.
- **Binary frames.** The cases listed under [Binary frames](#binary-frames).

Not applicable: accessibility — nothing here is shown to a person or operated
from a keyboard.

## Cancelling a call

A client that stops waiting for an `execute` — its deadline passed, its caller
was stopped, its bridge went away — tells the server with a `"cancel"`, so a
handler that can stop does, rather than running on for a reply nobody reads.

| `kind` | Direction | Fields used | Reply |
|---|---|---|---|
| `"cancel"` | request | `callId` (the cancel's own), `cancelCallId` (the `execute`'s `callId`), `session` | `"ok"` with the cancel's own `callId`, always |

### Negotiated through `"hello"`, not through a version bump

A server that honours `"cancel"` lists it in the `capabilities` array of the
`ProtocolRange` its `"hello"` reply carries:

```
{"min":1,"max":1,"capabilities":["cancel"]}
```

A client sends `"cancel"` only after a `"hello"` reply whose list names it
(`wire::helloAdvertises(reply, wire::kCapabilityCancel)`). Every other answer
— a legacy peer's `err "unknown envelope kind: hello"`, an `ok` whose body has
no `capabilities` key, a client that never negotiated — means it never sends
one. So a server without `"cancel"` never receives one, and works unchanged
with a client that knows the kind.

This is a capability, not a `kProtocolVersion` bump, for the reason the
[Action-evolution policy](#action-evolution-policy) sets the bar where it does:
nothing is removed or retyped. The `Envelope` member `cancelCallId` and the
`ProtocolRange` member `capabilities` are both additive, and a decoder that
ignores unknown keys reads either message unchanged. A version bump would also
refuse every client announcing version `1` under the default
`{kProtocolVersion, kProtocolVersion}` range, which a feature such a client
simply does not use gives no reason to do.

### Why the target travels in `cancelCallId`

A `"cancel"` is a request with a reply of its own, and every reply is routed by
its `callId` (see [Omitted default fields](#omitted-default-fields)). Had the
target's id travelled in `callId`, the server's `ok` to the cancel would be
matched by the client against the execute still pending under that id and
settle it with an empty result. With its own `callId` the cancel's reply is
routed like any other: a client that files nothing under that id drops it.

`cancelCallId` is payload, not identity, so `encode` omits it at its default
`0`, like every other addressing field the kind does not use.

### What the server does with it

`RemoteServer` keeps, for each admitted `execute` whose handler returns
`core::async::Task` and which arrived on a connection scope
([backend.md](backend.md#connection-scopes)), the run's stop source together
with what the execute was authorized on: its verified principal, its model and
action types, its instance and that instance's recorded owner. On a
`"cancel"`, on the server strand:

1. It stamps the verified principal onto the cancel's session
   (`stampVerifiedPrincipal`), exactly as for `execute` and `deregister`.
2. It looks the call up under **the connection the cancel arrived on** and
   `cancelCallId`. A connection reaches only its own calls: `callId`s are
   chosen by each client and are not unique across clients.
3. It requires the cancel's verified principal to equal the execute's, then
   runs the execute's own gates as the cancel's caller —
   `authorize(session, modelType, actionType)` and
   `authorizeInstance(session, modelType, actionType, modelId, owner)`.
4. Only if all of that holds does it request stop on the run's stop source
   and forget the call.

Then it replies `ok` with the cancel's `callId` — **the same reply in every
case**: the call was stopped, the id was never used, the call already
finished, the call belongs to another connection or another principal, or a
gate refused. A cancel therefore cannot be used to learn which calls exist or
whose they are.

The stop is the same one `LimitPolicy::executeTimeout` requests: a Task
handler unwinds at its next stop-aware `co_await` with
`core::async::OperationCancelled`, and the call replies `err` with that
exception's message, which a client that already gave up on the call drops. A
handler that is not a Task cannot be stopped, so its call is never filed; a
cancel naming it is a no-op like any other. A call still queued behind another
on its instance's action gate is stopped before it starts: its handler's token
is already stopped when it runs.

Two clients send it: `SocketBackend` and `QtWebSocketBackend`, after their
opt-in `negotiateProtocolVersion` has found the capability — see
[backend.md](backend.md#cancelling-a-remote-call-on-the-server) for when each
sends one.

An unscoped message (`ConnectionId` `0`, the two-argument `handle()`) names no
call: the server files no unscoped call as cancellable, because unscoped
callers share one id space and could not be told apart.

### Why the principal check, on top of the connection

The connection alone would let one principal stop another's call on a
connection several principals share — a gateway multiplexing its users onto
one socket — wherever `authorizeInstance` admits both, as it does for an
unowned or shared instance. Stamping alone would not close that either: the
comparison has to be with the principal *the execute* was admitted under,
which is why it is recorded at admission rather than recomputed. This is the
shape of the two `deregister` holes the server already closes: a request
checked against the client's claimed identity, and a connection reaching a
hold that is not its own. `tests/test_remote_cancel.cpp` pins both directions:
a cancel from another connection, and a cancel carrying a forged claim on the
owning connection, each leave the call to complete with its result.

## Serving action schemas

`morph::forms::schemaJson<A>()` renders one action as a JSON Schema document —
properties, a derived `required` array, `x-decimalPlaces`, `x-rules`, layout
hints. It is a *compile-time* function over a reflected action struct, so
without the `"schemas"` kind the document is reachable only from a caller
linked against the model's own C++ — leaving a WASM page, a third-party client,
or a scenario runner that wants to name the offending field *before* a round
trip with no way to ask.

### The `"schemas"` control kind

| `kind` | Direction | Fields used | Reply |
|---|---|---|---|
| `"schemas"` | request | `typeId` (the model type to describe), `session` | `"ok"` with `body` = a `{actionType: schema}` JSON object, or `"err"` |

`RemoteServer` answers from `ActionDispatcher`, which files one lazily-computed
`ActionDescription` per action at registration time:

- **One document, every action.** `ActionDispatcher::schemasJson(typeId)`
  concatenates the description of every action registered under `typeId`, keyed
  by action type-id and emitted in **sorted** order, so two calls — and two
  servers built from the same sources — produce byte-identical documents.
- **`{}` for a type with no registered actions.** Not an error: "this type
  exposes no actions" and "this type does not exist" are not distinguishable at
  this layer, and inventing the distinction would tell an unauthenticated
  prober which type ids are real.
- **Gated by `authorize(session, typeId, {})`** — the same type-level read hook
  `"instances"` uses. A description discloses field names, bounds, rules and
  the payload fingerprint of every action, so it must not be reachable by a
  caller the server would not let execute. A deployer can refuse *describing*
  a type without refusing *using* it.
- **Lazily computed, once per type per process.** The thunk defers
  `forms::schemaJson<A>()` (and its `UnsatisfiableFormError` throw path) off
  static-init, where a throw would abort before `main`; the value is cached in
  a function-local `static`, so the maps `ActionDispatcher` fills at
  static-init are read-only when a pool thread answers a request.

### The two extra keys

Each served schema carries two top-level keys `forms::schemaJson` does not
emit, in the same `x-` extension convention as `x-decimalPlaces`/`x-rules`:

| Key | Value | Why |
|---|---|---|
| `x-payloadFingerprint` | `morph::model::payloadFingerprint<A>()` — `"<scheme>:<16 hex digits>"` | The same discriminator the journal stamps on every recorded entry (see [journal.md](../journal/journal.md#payload-schema-fingerprint)) — **the same function, not a wire-specific reimplementation**, so a change to `kPayloadFingerprintScheme` moves both together and neither can drift from the other. A client linked against the action compares it with its own build's value in one string comparison. |
| `x-payloadShape` | `morph::model::payloadShapeString<A>()` — e.g. `(amountCents:i8,memo:s)` | A fingerprint mismatch is otherwise two opaque hex strings. The shape rendering says *which* member differs. |

A served description therefore looks like:

```json
{
  "Deposit": {
    "type": "object",
    "properties": { "amountCents": { "$ref": "#/$defs/int64_t", "x-order": 0 },
                    "memo": { "type": "string", "x-order": 1 } },
    "required": ["amountCents"],
    "x-payloadFingerprint": "2:821c7650a597bbdd",
    "x-payloadShape": "(amountCents:i8,memo:s)"
  }
}
```

The `2:` prefix is `kPayloadFingerprintScheme`, not a per-action version — it
tracks the fingerprint *algorithm* and moves for every action at once when that
algorithm changes. The value above is illustrative of the shape, not a pinned
constant.

Serving the journal's fingerprint also serves its **limits**, unchanged: a type
with its own `glz::meta` renders as the opaque `x`, so a retype between two
custom-codec types is invisible to both fingerprint and shape. See
[journal.md, "What the fingerprint does not catch"](../journal/journal.md#what-the-fingerprint-does-not-catch).
That boundary is inherited deliberately — one fingerprint scheme with one set
of known blind spots beats a second, wire-specific scheme that would have to be
kept in step with it.

### Why this, and not a fingerprint exchange at `"hello"`

The obvious alternative is to exchange per-action fingerprints during the
`"hello"` handshake. The fingerprints are the same either way — this reuses
`morph::model::payloadFingerprint<A>()` rather than defining a wire-specific
scheme — but the *carrier* is `"schemas"` for one reason: `"hello"` is
deliberately unauthorized ("carries no `session` and is not authorized —
orthogonal to `IAuthorizer`", [backend.md](backend.md)), and it has no model
type in it. A fingerprint map on the `"hello"` reply would therefore have to
enumerate every action the server hosts, to any peer that connects, before any
authorization has run. `"schemas"` asks per model type and is gated by the
type-level `authorize` hook, so the same material crosses the wire without
turning the handshake into an inventory disclosure.

What `"schemas"` does **not** do is refuse a mismatched peer automatically. It
carries the material; comparing it — and deciding whether a given difference is
additive (permitted) or a break (not) — is the client's, and a plain
fingerprint equality test cannot make that distinction on its own, which is why
`x-payloadShape` is served alongside it.

`SimulatedRemoteBackend::fetchActionSchemas(typeId)` sends the envelope over
the same synchronous control path as `registerModel`/`negotiateProtocolVersion`
and returns the raw document, throwing on an `"err"` reply. Like
`negotiateProtocolVersion()`, it is **opt-in**: nothing calls it for you.

## The UI service's kinds

The UI service (`morph::ui::UiService`, [ui/service.md](../ui/service.md))
adds six kinds through `RemoteServer`'s envelope services
([backend.md](backend.md#envelope-services)). `hello` and `kProtocolVersion`
are unchanged: `hello` is unauthorised and names no model, so it cannot carry
an application's inventory.

| Kind | Request `body` | `ok` reply `body` | Authorisation |
|---|---|---|---|
| `"ui-hello"` | `{vocabularies, qt, components, hostComponents, hostCommands, hostValues}` | `{application, version, vocabularies, digest}` | `authorize(session, "ui", "hello")`, the pseudo-action written `ui/hello`; an application with a login screen allows it for an empty principal. A client missing a vocabulary the bundle needs is answered `err "missing vocabulary: <v>[, <v>…]"`. |
| `"ui-catalog"` | empty | `{entries, permitted, models?, actions?}` | `authorize(session, "ui", "catalog")`, then `authorize(session, modelType, action)` for every action the filter asks about. |
| `"ui-fetch"` | `{hash}` | the file's bytes | The manifest and a public file: the `ui-hello` gate. Any other file: `authorize(session, "ui", "fetch")`, and for a screen the catalog's rule (available, every top-level query permitted). An unknown hash is answered `err "not found"` only past the `fetch` gate. |
| `"ui-evaluate"` | the action's JSON body, with `modelType` and `actionType` naming it | `{body, errors, ready}` | `authorize(session, modelType, actionType)`: as the action it evaluates. A body that does not decode is answered `err` with the decoder's reason. |
| `"ui-file"` | `{op, …}`: `begin` `{name, type, size, model, action}`, `chunk` `{upload, offset, data}`, `end` `{upload}`, `read` `{ref, offset, length}` | `{upload}`, `{received}`, `{ref}`, `{data, total, name, type}` | `begin`: `authorize(session, model, action)`, as the mutation that will reference the file. The rest: the upload id or reference belongs to the principal; another principal's is `not found`. Served only by a `UiService` with a file store. |
| `"ui-texts"` | empty; the locale is `session.locale` | `{locale, messages}`: each text by its message key | `authorize(session, "ui", "texts")`. A session with no locale, or one that is not a BCP 47-shaped tag of at most 35 bytes, is refused with the reason; a server given no text source answers `err "no texts are served"`. |

Every refusal is `err "unauthorized"`. A request body over 64 KiB, that is not
JSON, nests deeper than 80 levels or carries a must-understand (`!`) key is
refused with the reason.

**Additive, no version bump.** No `Envelope` member is added or retyped: the
requests and replies travel in `body`, and the session in `session`, both
existing members. A server without the UI service answers
`err "unknown envelope kind: ui-hello"`, which a client reads as "no UI
service" exactly as `interpretHelloReply` reads the same reply to `hello` as a
peer without the handshake. A client that does not use the UI service never
sends these kinds, and a server's `hello` reply is byte-for-byte the same with
or without the service.

## The `event` kind

`"event"` is the wire's one server-initiated kind: every other kind is a
request or the reply to one. Its `callId` is `0` and its `body` is an
`EventBody`, `{"topic": <string>, "payload": <JSON value>}`; `payload` is
carried verbatim (`glz::raw_json`), so the wire layer never interprets it.
`makeEvent(topic, payloadJson)` builds one; an empty `payloadJson` is sent as
`null`.

**Routed before reply matching.** `callId` 0 names no request, so an event that
reached reply matching would be counted as an orphaned reply. A client backend
therefore tests each decoded envelope with `backend::detail::routeEvent`
(`core/detail/reply_router.hpp`) first: an event goes to the handler installed
by `IBackend::setEventHandler(handler, exec)`, posted to `exec`, and is never
matched to a call. An event with no handler, or whose body does not decode, is
dropped. A pending call is never resolved by an event.

**Order.** Events on one connection are delivered in the order they arrived. No
order is promised between an event and any reply.

`LocalBackend` has no server and produces no events; `deliverEvent(EventBody)`
posts one to the installed handler, so the client's event path can be tested
without a transport.

## The watch, unwatch and changes bodies

A connection that negotiated events chooses what it hears about with two core kinds, `"watch"` and
`"unwatch"` (`kWatchKind`, `kUnwatchKind`). Both carry a `WatchBody`:
`{"records": [<record wire name>…], "instances": [{"modelType", "primary", "instance"?}…], "replace"?: bool}`.
`replace` is meaningful on `watch` only: the connection's whole watch set becomes the body instead of
growing by it. An `InstanceTopic` names an instance by type and directory key text (`primary`, empty for a
private instance); `instance` is the id and is 0 in a request that names the topic by type and primary.

The `ok` reply to a `watch` carries a `WatchReply`, `{"refusedRecords": […], "refusedInstances": […]}`,
naming the topics the server does not publish or the caller may not read; both lists are empty when
nothing was refused.

The payload of a `"changes"` event (`kChangesTopic`) is a `ChangesBody`:
`{"records": [{"record", "keys"?}…], "instances": [{"modelType", "primary", "instance"}…]}`. A record entry
without `keys` means the whole record type changed; `records` reuses `effects::RecordChange` from
`core/change_types.hpp`, which this header includes alone of the effects layer. A `"resync"` event
(`kResyncTopic`) tells the client events were withheld and it must re-read what it shows.

**Readers.** `readWatchBody`, `readWatchReply` and `readChangesBody` return
`std::expected<…, std::string>`. They refuse input longer than `kMaxEnvelopeBytes`, text that is not the
body, more than `kMaxWatchTopics` (4096) records or instances in one list, more than `effects::kMaxChangeKeys`
(4096, `core/change_types.hpp`) keys in one record entry, and any record name, model type or primary longer
than `kMaxTopicNameBytes` (1024); the message says which one. Unknown keys are ignored, so a newer peer may
add fields. The bounds keep a peer-supplied list from forcing an unbounded allocation and sit above any
real watch set. `RemoteServer` applies `kMaxWatchTopics` to a connection's whole watch set too
([backend.md, "Watches"](backend.md#watches)). The producer honours the key bound too: `deriveChanges` reports a record whose keys would
exceed it as a whole-type change (keys absent), so a change is never refused for its size.

## Action-evolution policy

The passive forward-compat contract (`error_on_unknown_keys = false` on
`wire::decode`) covers only the *outer* `Envelope`. The `body` field is opaque
JSON re-parsed a second time by each action's `ActionTraits::fromJson` (the
"body double-parse", above) — and that inner parse has its own, independent
forward-compatibility story:

- **`BRIDGE_REGISTER_ACTION`-generated code is forward-compatible.** The
  macro's generated `fromJson`/`resultFromJson` read with
  `glz::read<glz::opts{.error_on_unknown_keys = false}>` — the same convention
  `wire::decode` and `session_auth.hpp`'s claims parser already use — so a
  field a newer peer added is silently ignored by an older-compiled action
  struct. `toJson`/`resultToJson` are unaffected (writing is always
  exact-shape).
- **A hand-written `ActionTraits<T>::fromJson`/`resultFromJson` must opt into
  the same convention explicitly.** Plain `glz::read_json` defaults to
  `error_on_unknown_keys = true` (glaze's default `opts{}`) and throws
  `morph::model::detail::ParseError` on an unrecognised field. An action
  author who hand-writes the codec instead of using `BRIDGE_REGISTER_ACTION`
  must read with the lenient options to get the same forward compatibility:

  ```cpp
  static MyAction fromJson(std::string_view json) {
      MyAction action{};
      static constexpr glz::opts kLenient{.error_on_unknown_keys = false};
      if (auto err = glz::read<kLenient>(action, json)) {
          throw morph::model::detail::ParseError{glz::format_error(err, json)};
      }
      return action;
  }
  ```

With that convention in place (automatic via the macro, opt-in by hand), the
policy for evolving an action or result struct across client/server versions
is:

- **Additive-only within a major version.** New fields must be optional (a
  `std::optional<...>`, an empty-capable `Quantity`/`Timestamp`, or a type with
  a safe default) so an older peer that omits them decodes cleanly and a newer
  peer that receives them from an older sender sees the default. This is what
  the lenient `fromJson` convention above makes actually true, rather than
  aspirational.
- **Never renumber or rename protocol vocabulary.** Mirrors the existing unit
  enum rule ("Unit ids are protocol vocabulary: append enumerators, never
  renumber or rename," [ARCHITECTURE.md](../../ARCHITECTURE.md)). Renaming a
  field is a removal plus an addition — a break, not a rename, from the wire's
  point of view.
- **Deprecation window.** A field slated for removal is first marked
  deprecated (kept on the wire, ignored by new code, noted in the type's own
  spec) for at least one full library release, then removed only at a
  `kProtocolVersion` bump.
- **Removals or retypes require a `kProtocolVersion` bump.** Any non-additive
  change increments `kProtocolVersion`; a server that must keep serving
  pre-bump clients through their deprecation window is constructed with a
  wider `ServerConfig` protocol range, then with a narrower one once the window
  closes.

### Enforcing the policy

Without a check on the server, the four bullets above are enforced by nothing
but author discipline: a client that performed the forbidden rename *and*
skipped the mandated `kProtocolVersion` bump is accepted silently, because the
lenient inner decode reads an unknown key as absent and an absent one as
default-constructed. `validate()` cannot close that gap — it sees a
zero-valued action and cannot tell "the client sent nothing" from "the client
sent a legitimate zero". `PayloadCompleteness` is that check.

**What is mechanically checkable, and what is not.** Only the first bullet
states a machine-readable predicate: *new fields must be optional, so an older
peer that omits them decodes cleanly*. That makes optionality — and only
optionality — the wire's marker for **may be absent**, which turns the
contrapositive into a rule a server can enforce without knowing anything about
either peer's version history: **a field that is not optional may not be
absent**. The other three bullets are not decidable from a single message. A
rename is a removal plus an addition, so a renamed field and a newer client's
additive field are the *same* wire observation; distinguishing them needs a
second version's shape, not this message. And "optional" is itself only
partly machine-readable — the policy admits "a `std::optional<...>`, an
empty-capable `Quantity`/`Timestamp`, or a type with a safe default", and the
last clause is a judgement, not a predicate.

**The narrowest defensible rule** is therefore to enforce the one thing the
action already *publishes*: the `required` array of its served schema, which
`morph::forms` derives as "every member that is not a `std::optional<...>`,
not listed in the action's `optionalFields`, and not a computed field". That
list is the author's own declaration of what may be omitted, so the gate
enforces exactly what the schema told the client, and an author who considers a
non-`optional` type safely defaulted says so by adding it to `optionalFields`
rather than by hoping the wire agrees.

**The rule, as `RemoteServer` applies it.**
A `RemoteServer` constructed with `ServerConfig::payloadCompleteness =
PayloadCompleteness::RequireDeclaredFields` rejects an `"execute"` whose `body` carries no **key** for a field the action's
served schema lists in `required`, replying
`err "payload missing required field(s): <names>"`. Presence is judged on the
key, not on the decoded value, because that is precisely the question the
action codec cannot answer. Three deliberate non-behaviours:

- **A newer client's additive field is still accepted.** The check is a
  presence test over `required`, *not* `error_on_unknown_keys = true`. Strict
  decode would turn a legal additive payload into a parse error — a breaking
  protocol change dressed up as a hardening measure — and would still miss an
  empty `{}` body, which has no unknown key to trip over.
- **A body that is not a JSON object reports nothing missing.** There are no
  keys to test; `fromJson` raises the better diagnostic a moment later.
- **An action whose description cannot be produced contributes no rule.**
  `ActionDispatcher::requiredFieldsFor` returns `nullptr` there, meaning
  *nothing to check* — never *nothing is required*. An action that could not
  publish a requirement never published one.

**Why it is opt-in.** Turning the check on rejects payloads that clients built
against the lenient contract may send. That is a non-additive change to the
wire contract —
exactly what the fourth bullet says requires a `kProtocolVersion` bump. Making
it the default would break the policy in the act of enforcing it. A deployment
that has verified its clients enables it explicitly; a future
`kProtocolVersion` bump is the point at which the default could change.

**What this does not do.** It does not exchange per-action fingerprints during
the `"hello"` handshake and refuse a mismatched peer the way Qt Remote Objects'
`SignatureMismatch` does. The material for that crosses the wire — every
served schema carries `x-payloadFingerprint` and `x-payloadShape` (see
[Serving action schemas](#serving-action-schemas)) — but comparing them, and
deciding whether a given difference is additive or a break, is left to the
client.

## API reference

### `wire::Envelope`

| Field | Type | Default | Used by `kind` |
|---|---|---|---|
| `kind` | `std::string` | `""` | All — the discriminator. |
| `callId` | `uint64_t` | `0` | Every request and reply — correlation id for async matching; always written, `0` included. `0` on an `"event"`. |
| `typeId` | `std::string` | `""` | `"register"`, `"attach"`, `"assign"`, `"instances"`, `"schemas"` — model type id. |
| `contextKey` | `std::string` | `""` | `"register"`, `"attach"` — stable identity for the new instance. |
| `primary` | `std::string` | `""` | `"register"` (when `shared`), `"attach"`, `"assign"` — canonical string encoding of the instance's primary key. Empty means "no primary": the instance is anonymous and cannot be shared. Ignored on every other kind. |
| `shared` | `bool` | `false` | `"register"` — whether the register joins the shared instance directory. When set, the server returns the live instance for `(typeId, primary)` if one exists, otherwise creates it and enters it in the directory. |
| `modelId` | `uint64_t` | `0` | `"deregister"`, `"execute"`, `"ok"(register)`, `"attach"`, `"assign"` — instance id. |
| `modelType` | `std::string` | `""` | `"execute"`, `"ui-evaluate"` — routing key for `ActionDispatcher`. |
| `actionType` | `std::string` | `""` | `"execute"`, `"ui-evaluate"` — second routing key. |
| `body` | `std::string` | `""` | `"execute"`, `"ok"`, `"event"`, `"watch"`/`"unwatch"` and the `"ui-*"` kinds — serialized JSON payload; a `"ui-fetch"` reply's is the file's exact bytes. |
| `message` | `std::string` | `""` | `"err"` — free-text error message. From a `RemoteServer`, it is the server's own text, an `ActionRefusal`'s, or, for any other exception, a redacted text with a reference the server logged the exception under — never that exception's `what()` ([What an error text holds](#what-an-error-text-holds)). |
| `session` | `::morph::session::Context` | default | Every request but `"hello"` — authorization and routing context. |
| `protocolVersion` | `uint32_t` | `0` | `"hello"` — protocol version the sender speaks. `0` means unspecified/legacy peer; not otherwise inspected. |
| `cancelCallId` | `uint64_t` | `0` | `"cancel"` — the `callId` of the `execute` to stop. `0` names no call. |
| `refusal` | `Boxed<RefusalBody>` | absent | `"err"` — the code and arguments of the `ActionRefusal` an `execute` failed with. Omitted when absent. |

`RefusalBody` is `struct { std::string code; std::vector<model::RefusalArg> args; Boxed<QuestionBody> question; }`, with `RefusalArg` `{ std::string name; std::string value; }` (`core/action_refusal.hpp`). `Boxed<T>` (`core/boxed.hpp`) is an optional value on the heap: an envelope and its session are queued on every call, and few carry a refusal or an answer, so an absent one takes a pointer of room.

### Factory functions

| Symbol | Signature |
|---|---|
| `makeRegister` | `Envelope makeRegister(std::string typeId, std::string contextKey = {})` |
| `makeRegisterShared` | `Envelope makeRegisterShared(std::string typeId, std::string primary, std::string contextKey = {})` |
| `makeAttach` | `Envelope makeAttach(std::string typeId, std::string primary, uint64_t modelId = 0, std::string contextKey = {})` |
| `makeAssign` | `Envelope makeAssign(std::string typeId, std::string primary, uint64_t modelId)` |
| `makeInstances` | `Envelope makeInstances(std::string typeId)` |
| `makeSchemas` | `Envelope makeSchemas(std::string typeId)` |
| `makeDeregister` | `Envelope makeDeregister(uint64_t modelId)` |
| `makeHello` | `Envelope makeHello(uint32_t protocolVersion = kProtocolVersion, std::vector<std::string> capabilities = {})` |
| `makeCancel` | `Envelope makeCancel(uint64_t targetCallId)` |
| `makeEvent` | `Envelope makeEvent(std::string_view topic, std::string payloadJson)` |
| `readWatchBody` | `std::expected<WatchBody, std::string> readWatchBody(std::string_view)` |
| `readWatchReply` | `std::expected<WatchReply, std::string> readWatchReply(std::string_view)` |
| `readChangesBody` | `std::expected<ChangesBody, std::string> readChangesBody(std::string_view)` |
| `makeOk` | `Envelope makeOk(uint64_t callId = 0, std::string body = {}, uint64_t modelId = 0)` |
| `makeErr` | `Envelope makeErr(std::string message, uint64_t callId = 0)` |
| `makeRefusalErr` | `Envelope makeRefusalErr(const model::ActionRefusal& refusal, uint64_t callId = 0)` |
| `executeFailure` | `std::exception_ptr executeFailure(const Envelope& env, std::string ifEmpty = {})` — the exception a failed `execute` settles with: an `ActionRefusal` when `env.refusal` is set, a `NotRunError` when `saysNotRun(env.message)`, else a `std::runtime_error` |
| `NotRunError` | A `std::runtime_error`: the server refused the `execute` before it ran, because of its own condition, and the same call may succeed later. |
| `saysNotRun` | `constexpr bool saysNotRun(std::string_view message) noexcept` — `true` for `server busy`, `rate limited` and `server shutting down` |

### Protocol version negotiation types

| Symbol | Signature / shape | Notes |
|---|---|---|
| `ProtocolRange` | `struct { uint32_t min = kProtocolVersion; uint32_t max = kProtocolVersion; std::vector<std::string> capabilities; }` | A server's supported version range and the optional kinds it honours; serialized into a `"hello"` `"ok"` reply's `body`. |
| `ProtocolNegotiationResult` | `enum class : uint8_t { Negotiated, LegacyPeer }` | Outcome of `interpretHelloReply`. |
| `interpretHelloReply` | `ProtocolNegotiationResult interpretHelloReply(const Envelope& reply)` | Throws `std::runtime_error` if `reply` is an `"err"` other than `"unknown envelope kind: hello"`. |
| `helloAdvertises` | `bool helloAdvertises(const Envelope& reply, std::string_view capability)` | `true` only for an `"ok"` whose `ProtocolRange` lists `capability`; never throws on a body it cannot read. |
| `kCapabilityCancel` | `std::string_view` = `"cancel"` | The capability a server lists when it honours `"cancel"`. |
| `kCapabilityRawBody` | `std::string_view` = `"rawBody"` | The capability both sides list to write bodies raw; see [Raw JSON bodies](#raw-json-bodies). |
| `kCapabilityBinaryFrames` | `std::string_view` = `"binaryFrames"` | The capability a peer lists when it reads binary frames; a sender writes them once both sides listed it. See [Binary frames](#binary-frames). |
| `HelloOffer` | `struct { std::vector<std::string> capabilities; }` | The `body` of a `"hello"` request: what the client offers. |
| `helloOffers` | `bool helloOffers(const Envelope& hello, std::string_view capability)` | `true` only when the request's `HelloOffer` names `capability`; never throws on a body it cannot read. |

### Serialization

| Symbol | Signature | Throws |
|---|---|---|
| `encode` | `std::string encode(const Envelope&, BodyForm, const WireCodecOps& ops = defaultWireCodecOps())`, and `encode(const Envelope&, const WireCodecOps& ops = defaultWireCodecOps())` for the escaped form | `std::runtime_error` on serialisation failure |
| `BodyForm` | `enum class BodyForm : std::uint8_t { Escaped, Raw }` | — the form `body` takes on the wire; see [Raw JSON bodies](#raw-json-bodies). |
| `WireCodecOps` | `struct { std::function<glz::error_ctx(const Envelope&, BodyForm, std::string&)> writeEnvelope; }` | — the injectable write step; defaults to the real codec. `encode` passes it `Raw` only for a body the raw form can carry. |
| `defaultWireCodecOps` | `const WireCodecOps& defaultWireCodecOps()` | — a function-local static, so `encode` allocates no `std::function` per call. |
| `detail::kOmittableEnvelopeKeys` | `constexpr std::array<std::string_view, 13>` | — the envelope keys `encode` leaves out when the member is at its default (everything but `kind` and `callId`). |
| `detail::defaultValuedKeys` | `std::span<const std::string_view> defaultValuedKeys(const Envelope&, std::array<std::string_view, 13>&)` | — which of those keys this envelope omits; writes into the caller's array so the per-message path allocates nothing. |
| `detail::isDefaultSession` | `bool isDefaultSession(const ::morph::session::Context&)` | — whether the whole `session` object can be left out. |
| `decode` | `Envelope decode(std::string_view)` | `std::runtime_error` if the input exceeds `kMaxEnvelopeBytes` or is a syntactically malformed envelope. Unknown/extra keys are **ignored** (`error_on_unknown_keys = false`); duplicate keys do **not** throw (last-wins) — see [Parsing guarantees and hardening](#parsing-guarantees-and-hardening). |

### Constants

| Symbol | Type | Value | Meaning |
|---|---|---|---|
| `kMaxEnvelopeBytes` | `std::size_t` | `8 * 1024 * 1024` (8 MiB) | Maximum serialized envelope size `decode` will accept; larger input is rejected before parsing. |
| `kProtocolVersion` | `std::uint32_t` | `1` | Protocol version this build speaks; see [Protocol version negotiation](#protocol-version-negotiation). |

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| Single struct vs. discriminated union | **One `Envelope` struct; every kind's fields are members of it** | The C++ shape is fixed and predictable; callers populate only what their kind needs. Avoids a tagged-union complexity that would add no benefit over a single struct with a `kind` string. |
| Shrinking the serialized form | **Omit members at their default, rather than reshaping `Envelope`** | A 255-byte minimal reply is a *serialization* problem, not a struct problem. Omitting defaults needs no `std::optional` members (which would change every call site's `env.typeId = ...`), no variant, and no `kProtocolVersion` bump — a default-initialising, unknown-key-tolerant decoder cannot tell the two forms apart. 255 B → 44 B on a minimal reply. See [Omitted default fields](#omitted-default-fields). |
| `kind` as a string vs. enum | **`std::string`** | JSON naturally discriminates by string; avoids an enum-to-string mapping. The factory functions (`makeRegister`, etc.) ensure callers never set `kind` manually. |
| `"execute"` has no factory | **No factory** | `"execute"` envelopes are constructed by the client backends, not by end users. Adding a factory would be dead code at the wire layer. |
| Factory functions are `inline` | **Header-only** | The entire wire module lives in the header. Wrapping each factory as a named function keeps construction safe (correct `kind`, no forgotten fields) without a separate compilation unit. |
| Serialization via glaze | **`glz::write_json_exclude` / `glz::read<{.error_on_unknown_keys = false}>`** | glaze is the project's existing JSON library; no additional dependency. `decode` tolerates unknown keys for forward compatibility. Throws on failure rather than returning error codes because encode/decode at the wire boundary should fail loud and early. |
| `contextKey` vs. `modelId` for register | **`contextKey` is a separate field, not `modelId`** | `modelId` is server-assigned (a `uint64_t` handle); `contextKey` is a client-chosen stable identity string. They are semantically different and the server treats them differently (log attachment vs. instance routing). |
| `session` as a dedicated field | **`::morph::session::Context`** | Session context is a first-class concern for authorization and routing, not an opaque sub-payload in `body`. Keeping it at the Envelope level ensures every `"execute"` carries it without caller discipline. |
| Wire-layer size cap | **`kMaxEnvelopeBytes` (8 MiB), checked before parsing** | The `body` double-parse means depth/structure checks on the outer parse never reach the nested payload; a total-length bound is the one check that does cover the whole message (including `body`) and it is cheap. 8 MiB is generous for legitimate payloads while keeping a single message's peak allocation bounded. glaze 7.4 has no `max_depth` option, so a size cap is the only wire-layer depth mitigation available. |
| Duplicate JSON keys | **Accepted, last-wins (not rejected)** | glaze 7.4 exposes no option to error on duplicate keys and a correct hand-rolled JSON-aware scan would be complex and error-prone. Rather than a fragile mitigation, the behavior is documented and callers are told not to rely on rejection; a security-sensitive proxy must canonicalize duplicates upstream. |
