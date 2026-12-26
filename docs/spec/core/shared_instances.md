# Keyed, shareable model instances — design

## Contents

- [Why instances are keyed](#why-instances-are-keyed)
- [Mechanisms it builds on](#mechanisms-it-builds-on)
- [Declaring a primary key](#declaring-a-primary-key)
- [Where the key comes from](#where-the-key-comes-from)
- [`AllowShared` — opting a handler into sharing](#allowshared--opting-a-handler-into-sharing)
- [Re-pointing, not re-keying](#re-pointing-not-re-keying)
- [The instance directory](#the-instance-directory)
- [Enumerating live instances](#enumerating-live-instances)
- [Wire requests](#wire-requests)
- [Register-or-attach and attach go through the bind rule](#register-or-attach-and-attach-go-through-the-bind-rule)
- [Ownership and authorization](#ownership-and-authorization)
- [Watching a keyed instance](#watching-a-keyed-instance)
- [Lifetime: an attachment is a reference](#lifetime-an-attachment-is-a-reference)
- [Reclaim actions](#reclaim-actions)
- [API reference](#api-reference)
- [Design decisions](#design-decisions)
- [Failure modes](#failure-modes)
- [Limitations](#limitations)
- [Non-goals](#non-goals)
- [Cross-references](#cross-references)

## Why instances are keyed

A plain `BridgeHandler<Model>` (`NoSharing`) always gets a new model instance of
its own: it cannot name an instance, ask for one that already exists, or find
out which ones are alive. Several screens showing one entity through plain
handlers therefore hold one instance each — and, where each model opens its own
database connection, one connection each — for what is logically one thing.

Once models hold state, that stops being wasteful and starts being wrong: five instances of account 42
are five divergent copies of that account's balance. Keyed, shareable instances
let every handler naming account 42 reach the one instance that holds it.

## Mechanisms it builds on

- **A stable per-instance identity.** `HandlerBinding::contextKey` is the
  "stable identity of this model instance (e.g. an account id)" and travels in
  the `register` wire envelope ([wire.md](wire.md)). It is used **only** for
  journal entity keys and server-side log attachment; `wire.md`'s
  design-decision table states that `contextKey` plays no part in instance
  routing, and the primary key below is a separate field.
- **Structural trait detection is an established pattern.**
  [views.md](../forms/views.md) detects `kind`, `query`, `title`, `rowKey`
  and friends "via a `requires`-expression, not inheritance or a marker base".
  `KeyedModel` is detected the same way, over either the deduced
  `ModelKeyTraits<M>` or an explicit nested alias.
- **Per-instance authorization.** `IAuthorizer::authorizeInstance` is
  consulted on every `execute` and every `deregister`, carrying the instance id
  and its recorded owner ([session.md](../session/session.md)).
- **One strand per instance** gives a shared instance the serialisation
  it needs; sharing an instance changes nothing about how its actions run.

## Declaring a primary key

**A model's own class body says nothing about keys.** One line beside the
registrations the author is already writing designates the action that defines
the key, and the key's *type* is deduced from the member it names:

```cpp
class AccountModel {                       // a plain C++ class — unchanged
public:
    dto::AccountInfo execute(const dto::GetAccount&);
    dto::CommandResult execute(const dto::CloseAccount&);
};

BRIDGE_REGISTER_MODEL (AccountModel, "AccountModel")
BRIDGE_REGISTER_ACTION(AccountModel, GetAccount,   "GetAccount")
BRIDGE_REGISTER_ACTION(AccountModel, CloseAccount, "CloseAccount")

BRIDGE_MODEL_KEY(AccountModel, GetAccount, &GetAccount::id);  // key type deduced: std::int64_t
BRIDGE_KEY_FROM(CloseAccount, &CloseAccount::id);             // also carries it
```

`BRIDGE_MODEL_KEY` appears **once per model** — it is an explicit
specialisation of `ModelKeyTraits<Model>` and cannot be repeated. Every *other*
action naming the same entity uses `BRIDGE_KEY_FROM`, which records only that
the action carries the key. Most models need just the one line, because most
have a single loader action and the rest are keyless.

A key type must be one morph can carry on the wire and use as a map key. Two
kinds qualify:

- **`RawModelKey`** — an integral type (excluding `bool`, which carries one bit
  of identity and is far more likely to be a mistake) or `std::string`.
- **`WrappedModelKey`** — a *strong id* wrapping one of those: any type with
  `hasValue()` and an `operator*` yielding a `RawModelKey`, and constructible
  back from that raw value. Detected structurally, like every other trait here,
  so a strong id needs no declaration to become usable as a key.

The second exists because `examples/IMPLEMENTATION.md` rule 3 *requires* entity
identity to be a per-entity strong id exposing `hasValue()`, so it joins the
forms palette as an empty-capable field. Were `ModelKey` to admit only raw
scalars, those two rules could not both be obeyed: a rung following rule 3
could not use `BRIDGE_MODEL_KEY`/`BRIDGE_KEY_FROM` at all, and would have to
hand-write `ModelKeyTraits`/`ActionKeyTraits` instead — each copy re-stating
the `*id` unwrapping the macro exists to hide, and each dereferencing a
possibly-empty strong id in the process. lims, whose `SampleModel` keys on its
`SampleId`, uses the macros.

A strong id encodes as **whatever it wraps**, so it shares a directory entry
with the raw key of the same value; the directory stays one map keyed on
strings.

**An empty strong id is refused, not encoded.** `keyToString` throws for an id
with no value. Encoding it as `""` or `"0"` would route every caller holding an
unset id to a single shared instance — silently, and looking like it worked.
`BridgeHandler` turns that throw into a rejected `Completion`, so it surfaces
where the caller can see it.

A model may still declare `using PrimaryKey = …` in its own body, and that wins
over the deduced type — *infer by default, declare to override*, the same rule
the rest of `morph::forms` follows. It is useful only when the key type differs
from the field's type: a model whose keyed actions do not all carry the *same*
strong id — say, most naming it by a `LedgerId` and one by a `ReportJobId`.
Such a model keys on the raw `std::int64_t` those ids share, declared in its
own body, and uses `BRIDGE_KEY_FROM` on every action purely for the
unwrapping; deducing either strong id would make `primary()` claim a type that
is wrong for the other actions. Where every keyed action names one entity —
`SampleModel` — the deduced strong id is the right key type and nothing
overrides it.

### Attachment is automatic

A handler names a key exactly once, in a keyed action; everything after it
follows the handler:

```cpp
BridgeHandler<AccountModel, AllowShared> first{bridge, gui}, second{bridge, gui};

first .execute(GetAccount{.id = 32});   // no instance for 32 → constructs one
second.execute(GetAccount{.id = 32});   // 32 is live → attaches, constructs nothing

first .execute(Deposit{.amountMinor = 100});  // keyless → instance 32
second.execute(GetBalance{});                 // keyless → instance 32, sees the 100
```

## Where the key comes from

A keyed action declares which of its fields carries the key. Different actions
spell it differently, which is why the declaration is per action rather than per
model — one of them additionally defines the model's key type:

```cpp
BRIDGE_MODEL_KEY(AccountModel, GetAccount, &GetAccount::id)  // defines + carries
BRIDGE_KEY_FROM(Deposit,      &Deposit::accountId)           // carries
BRIDGE_KEY_FROM(CloseAccount, &CloseAccount::id)             // carries
```

An action that *creates* the entity has no key to carry — it produces one. Such
an action sources the key from its **result**, exactly as a database insert
returns its generated primary key:

```cpp
BRIDGE_MODEL_KEY_FROM_RESULT(CustomerModel, OpenAccount, &dto::AccountInfo::id)
```

Actions with neither declaration are **keyless**, and most actions are: they run
on whichever instance the handler is currently attached to and say nothing about
identity. This is the common case, not the exception — a stateful model's whole
point is that its actions operate on state the instance already holds.

A handler may also attach explicitly, without going through an action:

```cpp
handler.attach(42);
```

## `AllowShared` — opting a handler into sharing

Sharing eligibility is a **static** property of the handler, expressed as a
template parameter. The primary key is discovered **dynamically**, from
whichever action first supplies one.

```cpp
BridgeHandler<AccountModel, AllowShared> a1{bridge, gui};   // no primary yet
BridgeHandler<AccountModel, AllowShared> a2{bridge, gui};   // no primary yet
BridgeHandler<AccountModel>              a3{bridge, gui};   // opts out

a1.execute(GetAccount{.id = 42});   // sets primary 42 → modelId 1
a2.execute(GetAccount{.id = 42});   // primary 42 already live → attaches to modelId 1
a3.execute(GetAccount{.id = 42});   // sets primary 42 → modelId 2, deliberately separate
```

`BridgeHandler<Model>` is `BridgeHandler<Model, NoSharing>`: its own instance,
never entered into the directory, never handed to anyone else. Sharing is
opt-in, so a handler that does not name `AllowShared` is unaffected by it.

Because a shared handler starts with no primary, **it registers nothing at
construction**. The `register` envelope is deferred until the handler knows
which instance it wants. A handler that only ever runs keyless actions gets a
private instance created on first execute; see
[Failure modes](#failure-modes).

## Re-pointing, not re-keying

A primary is **not** write-once. A handler already attached to account 42 may
execute a keyed action naming 43:

```cpp
a1.execute(GetAccount{.id = 42});   // attached to the instance for 42
a1.execute(GetAccount{.id = 43});   // now attached to the instance for 43
```

This **re-points the handler** to the instance holding key 43, creating that
instance if it does not exist. The instance for 42 is untouched — it keeps its
identity and its state, and survives if any other handler is still attached.

Instances never mutate their own identity. That is a deliberate simplification
and it is what makes the rule total: because a key always maps to exactly one
instance and an instance never changes key, there is no collision case to
resolve, no merge semantics to define, and no window in which the directory
disagrees with itself. Re-pointing gives the account-switching behaviour a GUI
actually wants, without any of that.

Re-pointing a handler does **not** cancel its in-flight calls. A call dispatched
against instance 1 completes against instance 1 and delivers its result
normally; only subsequent calls go to the new instance.

## The instance directory

The directory lives **server-side**, in `RemoteServer`, so instances are
reusable across clients. Two connections that attach to key 42 reach the same
instance — that is what distinguishes this from a client-side handle cache.

**"The same instance" means shared state, not shared notifications.** Both
handlers are pointed at one underlying instance, so each read/write round trip
observes the same durable state, and a write by one client is visible to the
other *on that other client's next action*. There is no push: `subscribe<R>`
fans out only to handlers on the same `Bridge` (in-process), never across
connections or processes, so a change one client causes is not observed by
another until that other client asks again — unless it watches the instance
(see [Watching a keyed instance](#watching-a-keyed-instance)). Shared attachers
share state, not a propagation guarantee.

**The directory is per-process, and that is load-bearing for the claim above.**
`_instances` (a `detail::InstanceDirectory`), `_connectionScopes` and `_nextId`
are ordinary non-static members of a single `RemoteServer` object.
There is no membership protocol, no shared store, and no placement layer, so
**two `RemoteServer` processes behind one logical endpoint have independent,
non-communicating directories**: a client attaching to key 42 on server A and a
client attaching to key 42 on server B get two divergent instances — the exact
divergence keyed sharing exists to prevent, reintroduced one layer up, and
silently (no crash and no error, just two copies of "the same" entity). Keys are
not deduplicated across processes. A deployment that needs one instance per key
across replicas has to provide that itself, by routing every key to a fixed
process.

The directory maps `(modelTypeId, primaryKey) → ModelId`, and it is an index
over the very record that owns the instance rather than a map beside it: one
`detail::Instance` per live model carries its holder, its recorded owner
principal, its attach count, its directory key and its hydration state together,
so directory membership cannot desync from instance existence. The whole
structure belongs to its backend's owner — the `Bridge`'s owner for
`LocalBackend`, the server strand for `RemoteServer` — and `InstanceDirectory` has no
synchronisation of its own, because the `maxLiveModels` admission check and the
connection-scope update beside it must not be able to straddle a directory
change ([backend.md](backend.md), "Connection scopes").

`listInstances` is served from a per-type index inside the directory rather than
by scanning it, so enumerating one model type does not cost the size of every
other type put together.

Only instances created by an `AllowShared` handler are entered. A plain
handler's instance is invisible to the directory and unreachable by key.

In local mode (`LocalBackend`) the directory lives in the backend rather than
the server, with identical semantics — and it is the *same* `InstanceDirectory`
type, not a second implementation of it. The call site is unchanged between the
two, as morph requires everywhere.

## Enumerating live instances

```cpp
handler.instances()                       // Completion<std::vector<AccountModel::PrimaryKey>>
    .then([](std::vector<std::int64_t> keys) { /* {42, 43, 71} */ });
```

**This must be asynchronous.** The directory is server state, so in remote mode
answering it is a round trip. morph's core rule is that a call site is identical
local and remote, so the local implementation returns an already-resolved
`Completion` rather than the API returning a bare `std::vector` that only works
in-process.

The result is a snapshot, not a live view, and it is stale the moment it
arrives — another client may attach or release between the reply being built
and the callback running. Callers must treat a returned key as "was live
recently", never as a guarantee that a subsequent `attach` finds the same
instance.

Only *shared* instances are enumerable. Plain handlers' instances are absent by
construction.

## Wire requests

Sharing uses two `register` fields and three request kinds. All follow the
additive-only evolution policy in [wire.md](wire.md), whose lenient decoding
lets a peer ignore a field it does not understand.

- **`register`'s `primary` and `shared`.** `primary` is the key as a string
  (integral keys are decimal-encoded); `shared` is a bool. A `register` with
  `shared: true` is a *register-or-attach*: the server returns the existing
  `ModelId` for that `(typeId, primary)` if one is live, otherwise creates one
  and enters it in the directory. `shared: false` or absent registers a
  private instance.
- **The `attach` request.** Re-points an existing binding at a different
  primary without tearing down and recreating it, returning the target
  `ModelId`. Semantically a `deregister` + `register` pair, made atomic so a
  re-pointing handler cannot lose its slot to `LimitPolicy::maxLiveModels` in
  between. Atomic both ways: when the target must be created, admission counts
  the slot the caller's release would free (it frees one only when the caller
  holds the last reference to its current instance), and a re-point refused at
  the cap releases nothing, so the caller still holds the instance it had.
- **The `assign` request.** Files an already-live, still-anonymous `modelId`
  under a primary key, in place. This is what makes a result-sourced key work
  without losing state: an action that creates its own entity runs on a
  not-yet-keyed instance, and only the reply carries the generated key, so the
  instance the action ran on is promoted rather than abandoned for a fresh
  one. Promotion only ever applies to an instance that has **never** held a
  key: the existing holder of a key always wins (promoting onto a taken key is
  a silent no-op, never a displacement), and an instance that already holds a
  *different* real key is left exactly where it is (also a silent no-op) —
  instances never change key, so `assign` never reaches for one still in use
  elsewhere. "Never held a key" is deliberately stronger than "holds no key
  right now": an instance evicted from its key as poisoned (see
  [Failure modes](#failure-modes)) is unfiled but not anonymous — it was
  created for that key and told so once, permanently, via
  `IModelHolder::attachIdentity` — so `assign` leaves it alone too rather than
  handing later attachers a model that identifies itself as a different entity.
  The instance must also be of the key's model type: an `assign` naming
  another type's key (or an unregistered one) is refused with an `err` and
  files nothing, because a key resolves to its type's model, and an instance
  of another type under it would fail every action that type sends while
  holding the key against the real instance.
- **The `instances` request.** Takes a model type id, replies with the live
  primary keys for it. Subject to `authorize` like any other request; see below.

`contextKey` is **not** overloaded as the primary. The two coincide in
practice — a keyed model will normally set `contextKey` to its primary so
journal entries carry the entity key — but conflating them would make every
caller that sets `contextKey` for journal purposes opt into sharing without
asking, which the framework's opt-in discipline forbids.

## Register-or-attach and attach go through the bind rule

Every keyed acquire
`Bridge` makes is a `bindModel` with the owner as the delivery executor (see
[backend.md](backend.md), "The structural registration surface", and
[bridge.md](bridge.md#registration-readiness--the-bind-rule)):

| `BindRequest` shape | Issued by |
|---|---|
| `primary` non-empty, `current` zero | a shared handler's first attach, a reconnect's or switch's re-bind |
| `primary` non-empty, `current` non-zero | an attach that re-points the handler |
| `primary` empty, `current` zero | a result-keyed action's first, anonymous bind |

A backend that can settles the bind before returning (`LocalBackend`,
`SimulatedRemoteBackend`); `QtWebSocketBackend` and `SocketBackend` settle it
when the reply arrives. Replies route through the existing `callId`-keyed
pending map, which is verb-agnostic: `register` (shared or not) and `attach`
all reply `ok` with a `modelId`, or `err`. An empty `primary` with a live
`current` degrades to a private bind.

**What callers see.** A payload-keyed `execute()` waits for any bind already in
flight for its handler, attaches (or re-points) if the handler does not already
hold the key, and dispatches once the attach has settled; a refused attach
rejects the call's `Completion` rather than throwing out of `execute()`. A
result-keyed `execute()` gives an unbound handler an anonymous instance first,
dispatches, and promotes the instance under the key its result carries — on the
owner, before the caller's `.then` runs. On a WASM main thread none of this
nests an event loop.

**`attach()` never throws or waits.** The standalone `handler.attach(key)` is
the same posted bind with no dispatch: issued after any bind in flight for the
handler, it returns at once. A refused attach is logged, leaves the handler on
the instance it held, and is recorded on the handler: a call held behind it is
rejected with its error when the handler has no instance to fall back to, and
otherwise runs on the instance the handler still holds.

**An empty key is refused on every attach path.** A `std::string` key of `""`
reads as "no primary" (see [Limitations](#limitations)), so attaching to it
would hand the handler a private instance that a switch or reconnect could not
tell from "never attached". `handler.attach("")` is refused through the channel
above, with `std::invalid_argument`; a strong id with no value is refused the
same way, with `keyToString`'s `std::runtime_error`. A payload-keyed
`execute()` whose action names `""` is rejected through its `Completion`, and
the raw `Bridge::attach` throws `std::invalid_argument`. A server answers an
`attach` or a procedure's `acquire` naming `""` with an `err`. None of them binds
anything.

**A text that is not a key of the type is refused.** Both backends accept a key
for `attach`, `assign` and a procedure's `acquire` only when decoding it to the
model's primary key type and encoding it again gives the same text
(`ModelRegistryFactory::requireKey`). `"007"` is therefore no key of an integer
key type: it would be a second name for record 7, and a text that does not decode
at all would be listed to every client of the type, none of which could read it.
A model without a primary key accepts any text. `BridgeHandler::instances()`
leaves out, with a `warn` line, a key its own type cannot read, so one such text
from another version of the program does not cost the caller the others.

**Attaches for one handler are serialised.** A keyed call made while an attach
is in flight for its handler is held until that attach settles, then finds the
handler already on the key and dispatches without a second attach. Two
back-to-back keyed calls for the same key therefore issue one `attach`, and the
server records one attachment.

**Promotion.** The promote half of a result-keyed action goes through
`IBackend::promoteModel`
([backend.md](backend.md#the-structural-registration-surface--bindmodel-and-promotemodel)),
which `QtWebSocketBackend` and `SocketBackend` implement natively; there is no
synchronous branch.

## Ownership and authorization

`RemoteServer` records an `ownerPrincipal` for each instance at register time
and consults `authorizeInstance` on every execute, with the documented typical
policy being `ownerPrincipal.empty() || ownerPrincipal == ctx.principal`
([session.md](../session/session.md)).

Under that policy, a second client attaching to an instance the first client
created would be **rejected**. Cross-client sharing and per-instance ownership
are therefore mutually exclusive, and the design says so rather than letting an
authorizer silently defeat the feature:

- **A shared instance is ownerless.** Its `ownerPrincipal` is empty, so the
  standard policy admits every principal, and gating access to it is the job of
  `authorize` (per model type and action) or of the model itself. That holds
  for an instance `assign` files as well: it was registered privately, with its
  creator as owner, and filing it under a key clears that owner, so a key
  reached through a result-keyed create admits the same principals as one a
  shared register created. Only a caller the owner check admits can file it
  (below).
- **`authorizeRegister` still gates creation.** An authorizer that refuses
  `register` for a model type refuses it whether or not the request is shared.
- **`attach` and `assign` are gated by `authorizeRegister` too**, the same
  hook `register` uses. Filing an instance into the directory — whether by
  creating it (`register`, `attach`) or by promoting one already live
  (`assign`) — is bounds-checked identically; there is no path that reaches
  the directory without it.
- **`assign` also checks the instance it files.** It names a live instance by
  id, and filing that instance under a key lets every later attacher reach it
  and keeps it alive past its creator, so the server asks
  `authorizeInstance(session, typeId, {}, modelId, ownerPrincipal)` first, as
  `execute` and `deregister` do; a refusal replies `err "unauthorized"` and
  files nothing. A scoped connection, besides, files only an instance it holds
  a reference to: an id learned elsewhere is not enough, even under an
  authorizer that records no owners. That case files nothing and replies `ok`,
  like the other no-op cases above.
- **`instances` is gated by `authorize`** for the model type with an empty
  action id, so an authorizer can refuse enumeration without refusing use. It
  leaks the set of live keys to anyone permitted to call it, which is a
  meaningful disclosure for key spaces that are themselves sensitive.

An application that needs per-instance ownership on a shared model must enforce
it inside the model, from `Context::principal`, which is the same advice
[security.md](../security.md) gives for security-critical checks.

## Watching a keyed instance

A client watches a keyed shared instance it reads, so that a write to it can be
announced to every connection that shows it. The `watch` topic is
`(modelType, primary)`, the key the alias binds with, and `RemoteServer` stores
it by that key without looking it up in the directory: the watch is sent before
the fetch that may create the instance, so the instance may not exist yet. It
matches whichever instance holds that directory key, from the moment the
instance is keyed, by construction or by `assign`. A key no instance comes to
hold never matches.

Admission requires the model type to be registered, the principal to be
allowed at least one of the model's actions by `authorize`, and
`authorizeInstance(session, modelType, {}, 0, "")` to admit it: no instance
id, because there may be none, and an empty owner, because a shared instance is
ownerless. Ownership therefore protects nothing here; what protects the topic
is the authorizer's rule for the model type's actions, as it is for an execute
on a shared instance. A private instance needs no watch, since the server knows its
owner. See [backend.md, "Watches"](backend.md#watches).

## Lifetime: an attachment is a reference

A connection scope does not own the instances recorded in it. If
`closeConnection(cid)` erased every model in `cid`'s scope, it would destroy a
shared instance another live client is still attached to, so a scope entry is a
**reference**, not ownership:

- Each attach — from any connection — increments an instance's attach count.
- `deregister`, handler destruction, and `closeConnection` each decrement.
- The instance is destroyed when the count reaches zero, at which point it
  leaves the directory.
- `closeConnection` remains idempotent and still bypasses `IAuthorizer`; it
  decrements once per attach a connection made (`noteScopeAttach`
  tracks a per-`(connection, instance)` count, so a connection that attached
  the same instance from two handlers releases two references, not one) —
  a duplicate attach never leaks, it always unwinds fully at connection close.

Unshared instances have exactly one attacher by construction, so their count
reaches zero on the one event that releases them: `deregister`, handler
destruction or connection close.

There is no idle grace period: a shared instance whose count reaches zero is
destroyed at once, even if another client is about to re-attach.

`LimitPolicy::maxLiveModels` counts instances, not attachments, so sharing
strictly reduces pressure on it.

## Reclaim actions

An instance can hold a claim on rows other instances and other principals see:
an edit lease on a record, a reservation of stock. The claim is the instance's
own state, so it ends when the instance does, and the instance ends outside any
action: a connection closes, a screen deregisters its handler. A destructor can
delete the claim's rows, but a destructor is not an action, declares no effects,
and its release reaches no watcher; it also runs on whatever thread drops the
last reference, which is the server strand when a connection closes with
nothing in flight. `BRIDGE_REGISTER_RECLAIM(M, A)` makes the end of an
instance an action:

```cpp
BRIDGE_DECLARE_ACTION(lims::InvoiceEditModel, lims::ReleaseInvoice, "ReleaseInvoice")
BRIDGE_REGISTER_EFFECTS(lims::ReleaseInvoice, ::morph::effects::changes<lims::InvoiceLeaseView>)
BRIDGE_REGISTER_RECLAIM(lims::InvoiceEditModel, lims::ReleaseInvoice)
```

The rules, each tested in `tests/test_remote_reclaim.cpp`:

- **When it runs.** `RemoteServer` must run the reclaim action of `M` on an
  instance exactly when a release destroys that instance: the release by
  `closeConnection`, by `deregister`, or by an attach undone because its
  connection closed, whichever drops the last reference.
  A release that leaves the instance alive (a shared instance another
  connection still holds) never runs it. A model with no reclaim action is
  destroyed where the release happens.
- **How it runs.** The action is dispatched as `A{}` (the body `{}`), through
  the same dispatcher an `execute` uses, on the instance's strand, through its
  action gate: an action in flight on the instance when it is reclaimed always
  finishes first. It runs under the principal the instance was registered for
  (`session::current()->principal`; empty for a shared instance, which has no
  owner) and with the origin `reclaim` (`session::currentOrigin()->kind`), so
  the model and its journal can tell it from a client's call of the same action.
- **What it announces.** On success the action's declared effects are derived
  from its result and fanned out exactly as an execute's are, with no caller
  connection: every connection watching a changed record is told, once per
  reclaim. An `updates<R>` effect announces only the rows the result holds, so
  a reclaim that releases nothing can announce nothing.
- **Failure.** A reclaim action that throws is logged (`[reclaim] ...`),
  announces nothing, and the instance is destroyed anyway. Nobody is waiting
  for it: there is no reply and no retry. The claim then lasts until it lapses
  by its own rule (a lease's expiry, which `BRIDGE_REGISTER_CHANGES_AT`
  announces).
- **Lifetime.** The directory forgets the instance at the release, so no new
  request reaches it: an `execute` against its id is answered
  `model not found` while the reclaim is still queued. The instance itself is
  destroyed on its strand, in a task of its own after the reclaim action.
  The server keeps itself alive until that task has run.
- **Validation (closed set).** On the first read of the effects registry, a
  reclaim action that is not a registered action, one that declares no effects
  or only `none` (it would release in silence, which a destructor already
  does), and a model that registers two different reclaim actions are each
  refused with `EffectsRegistrationError`. The same registration repeated is
  one registration. The action must be default-constructible and one `M`
  executes, which the macro checks at compile time.
- **Key scope.** One reclaim action per model type. The registration is
  process-wide, like every action registration; two models may name actions
  with the same reclaim shape, each its own.

What it does not do:

- **A Task handler is not run.** The reclaim has no caller to resume and no
  timeout to stop it, so a reclaim action whose handler is a Task is logged and
  skipped, and the instance goes without it.
- **Not on `LocalBackend`.** A local backend has no watchers to tell, and its
  `deregisterModel` destroys the instance where it is called. A model that
  must release a claim there too does it in its destructor, which on a
  server runs after the reclaim action and finds nothing left to release.
- **Not at server teardown.** Instances still live when the `RemoteServer` is
  destroyed go with it; no reclaim action runs.
- **No timeout and no in-flight slot.** A reclaim is not counted against
  `LimitPolicy::maxInFlightExecutes` and is not ended by `executeTimeout`.
- **The claim's identity is the model's.** The framework does not issue a
  token per instance; an instance names its claim with state of its own, which
  is still there when its reclaim action runs.

## API reference

| Symbol | Signature | Meaning |
|---|---|---|
| `BRIDGE_MODEL_KEY(M, A, &A::f)` | macro | Designates `A` as the action defining `M`'s key, and deduces the key type from `f`. Once per model. |
| `Model::PrimaryKey` | optional nested alias | Overrides the deduced key type. Any `ModelKey`: a raw scalar (integral or `std::string`) or a strong id wrapping one. |
| `morph::bridge::AllowShared` | tag type | Second template argument of `BridgeHandler`. Opts the handler into the directory. |
| `morph::bridge::NoSharing` | tag type | The default. An isolated instance, never entered into the directory. |
| `BRIDGE_KEY_FROM(A, &A::field)` | macro | Declares that a further action `A` also carries the key. |
| `BRIDGE_MODEL_KEY_FROM_RESULT(M, A, &R::field)` | macro | As `BRIDGE_MODEL_KEY`, but the key comes from `A`'s *result*. |
| `BRIDGE_KEY_FROM_RESULT(A, &R::field)` | macro | A further creating action whose result establishes the key. |
| `handler.attach(key)` | `void` | Attaches (or re-points) without executing an action. Never throws or waits; a refused attach, an empty key included, is logged — see [Register-or-attach and attach go through the bind rule](#register-or-attach-and-attach-go-through-the-bind-rule). |
| `handler.primary()` | `std::optional<PrimaryKey>` | The handler's current primary; empty if unattached. |
| `handler.instances()` | `Completion<std::vector<PrimaryKey>>` | Snapshot of live shared keys for this model type. |
| `BRIDGE_REGISTER_RECLAIM(M, A)` | macro | Registers `A` as the action an instance of `M` runs when the server destroys it — see [Reclaim actions](#reclaim-actions). Once per model. |
| `handler.execute(keyedAction)` | `Completion<R>` | The same signature and contract as an unkeyed `execute`. Its **attach** step (payload-keyed), and the **bind** and **promote** steps of the result-keyed path, go through `IBackend::bindModel` / `promoteModel`, so none blocks on a round trip. See [Register-or-attach and attach go through the bind rule](#register-or-attach-and-attach-go-through-the-bind-rule). |
| `IBackend::bindModel` | `Completion<ModelId>` | The one non-blocking acquire verb; its `BindRequest`'s shape selects private / register-or-attach / re-point. The default implementation has no directory: it binds a private instance for every shape through `registerModelWithContext`, releases a non-zero `current` once the replacement is acquired, and settles before returning. |
| `IBackend::promoteModel` | `Completion<ModelId>` | Files a live, anonymous instance under a key. The default calls `assignPrimary` and settles before returning. |

## Design decisions

- **Sharing is static, identity is dynamic.** Whether a handler *may* share is a
  compile-time property, so it is visible at the declaration and cannot vary per
  call. Which instance it shares is a runtime property, because that is what the
  user is choosing at runtime.
- **The key type is deduced, not restated.** Writing it in the model class as
  well as in the action field would be the same fact in two places, free to
  drift. `BRIDGE_MODEL_KEY` reads it off the member pointer it is already given,
  which is why a keyed model's class body is indistinguishable from an unkeyed
  one's.
- **The directory is server-side.** A client-side cache would solve the
  one-connection-per-handler problem but not the one that matters — two clients diverging
  on the same entity. Server-side is the whole reason this needs wire changes.
- **Instances never change key.** Re-pointing the handler achieves the same user
  goal with none of the collision, merge, or directory-consistency cases.
- **`contextKey` is not reused as the primary.** It already means "journal
  entity key"; overloading it would silently opt every caller that sets it into
  sharing.
- **Shared instances are ownerless.** The alternative — teaching
  `authorizeInstance` about a set of owners — makes a simple hook substantially
  more complex to serve a case the model layer can handle.
- **`instances()` is async even locally.** Local/remote call-site symmetry is
  the framework's most load-bearing promise; a synchronous convenience overload
  would be the first place it broke.

## Failure modes

- **A shared handler that runs a keyless action while unattached** gets a
  private instance with no primary, which can never enter the directory. It is
  then an `AllowShared` handler that shares nothing. The recommended discipline
  is *keyed action, or `attach`, first*; `primary()` returning empty after a
  successful execute is the observable signal.
- **Attaching to a key whose entity does not exist.** The directory happily
  creates an instance; hydration fails inside the model and the action
  completes through `onError`. The instance must not be handed to a *new*
  attacher in that half-hydrated state, so its very first action's outcome is
  tracked: if it fails, the instance is marked and evicted from the directory
  **the next time anyone else attaches to that key** — not immediately. The
  marking happens *before* anything that could attach gets to run: hydration is
  settled the moment the outcome is known, ahead of the trace sink's `endSpan`,
  ahead of the metric sink and ahead of the reply or `Completion` callback, each
  of which is host code free to attach to that key. It is one atomic cell moved
  by one compare-exchange, so a reader can never land between "the first action
  has settled" and "…and it failed". Only an action that reaches the
  instance counts: a call refused before it, such as one naming an action no
  handler is registered for or one whose payload does not decode or fails a
  check of the payload alone, never settles the first action's outcome, on
  `LocalBackend` as on a server. An action that ran and could only not be
  recorded in the journal did hydrate the instance, so it settles it as
  healthy while its caller gets the failure. The
  instance itself is not destroyed; it stays alive (and still counts against
  `LimitPolicy::maxLiveModels`) until whoever created it releases it
  normally, the same as any other instance. The handler that hit the failure
  does not self-heal: its primary is already set to the poisoned key, so
  retrying the same keyed action re-points nowhere (`attachHandler`'s
  no-op-on-same-primary guard skips the backend entirely) — it keeps its
  broken instance until it releases and re-attaches from scratch. Nor can it
  be re-keyed out of the problem: `assign` refuses an instance that was ever
  filed under a key, evicted or not, so promoting the poisoned instance onto a
  second key is a silent no-op and that key stays free for a healthy instance.
  A *different* handler attaching to the same key afterward is unaffected and
  gets a fresh instance.
- **`instances()` raced against `attach`.** Documented as inherent: the snapshot
  is stale on arrival. An `attach` to a key from a stale list is not an error —
  it simply creates the instance again.
- **Re-pointing with calls in flight.** In-flight calls complete against the old
  instance (see [Re-pointing, not re-keying](#re-pointing-not-re-keying)). A
  caller that assumes `.then` runs against the newly attached instance is wrong.
- **One connection attaching an instance twice.** The scope records two
  references (`noteScopeAttach` keeps a per-`(connection, instance)` count), so
  closing the connection releases both rather than leaking one.

## Limitations

- **No activation on demand from persistence.** An instance exists because a
  handler asked for it, not because the key exists in a database. There is no
  "the instance always exists, virtually" guarantee.
- **No idle deactivation.** Zero attachments destroys immediately; there is no
  keep-alive, no LRU, no eviction policy.
- **No key derived from the session principal.** A per-user model must be
  attached explicitly after login.
- **One key per instance.** No secondary keys, no alternate indexes, no
  querying the directory by anything but model type.
- **An empty-string primary key means "no primary".** `primary.empty()` is the
  sentinel every layer (`LocalBackend::bindModel`/`assignPrimary`,
  `Bridge::assignHandlerPrimary`, `RemoteServer`'s directory operations) uses
  for "anonymous, therefore unshareable" — there is no separate encoding for
  "a real key whose value happens to be the empty string". The bridge
  therefore refuses `""` on every attach path (see [Register-or-attach and attach go
  through the bind rule](#register-or-attach-and-attach-go-through-the-bind-rule)), and a result-keyed
  action whose result carries `""` leaves its instance anonymous. A model whose
  `PrimaryKey` is `std::string` and whose legitimate key value is `""` cannot
  share that instance; choose a non-empty key encoding (e.g. reserve a sentinel
  string, or key on something that is never empty) if this applies to your
  model.
- **Enumeration is per model type and unfiltered.** No paging, no predicate; a
  model type with very many live instances returns all of them.
- **`instances()` discloses live keys** to any principal `authorize` admits.
- **A second attacher can still land on an instance whose first action is
  still in flight.** Poisoning is only checked at attach time, against
  instances whose first action has already settled and failed; it is not
  retroactive. Two attaches racing the same not-yet-existing key can both
  reach the same instance while its first action is still running, and only
  learn together whether it succeeded.

## Non-goals

- **Not virtual actors.** No perpetual existence, no placement, no clustering,
  no activation-on-message-to-a-cold-key. The directory tracks what exists; it
  does not conjure it.
- **No cross-instance transactions.** Two shared instances are two strands; an
  operation spanning both is a domain concern.
- **No state persistence provider.** What an instance holds and how it is loaded
  is entirely the model's business.

## Cross-references

- [the lims example](../../../examples/lims/README.md) — its `SampleModel` is keyed
  by the sample and shared by every client that has it open.
- [bridge.md's subscription semantics](bridge.md#subscription-semantics) — how attached handlers
  learn that a shared instance changed.
- [bridge.md](bridge.md) — `HandlerBinding`, `contextKey`,
  `registerHandler`, and `switchBackend`'s re-registration path.
- [backend.md](backend.md) — `RemoteServer`, connection scopes, and
  `LimitPolicy`.
- [wire.md](wire.md) — the envelope, additive evolution, and the
  `contextKey`-vs-`modelId` decision.
- [session.md](../session/session.md) — `authorizeInstance`,
  `authorizeRegister`, and the recorded owner principal.
- [security.md](../security.md) — the per-instance ownership hook and the
  trust boundary the ownerless-shared-instance decision sits inside.
