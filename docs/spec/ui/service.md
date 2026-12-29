# The UI service — design

The UI service delivers an application's screens to a generic client: a server registers its screen documents
and files in a `UiRegistry`, serves the built bundle through `UiService` as envelope kinds, and a client
fetches them with `UiClient`, verifying every byte against a manifest whose digest it got from the handshake.
It implements spec 5 §12 (delivery, versioning, discovery), §12b (the catalog filtered for the principal) and the
delivery half of §13 (`docs/superpowers/specs/2026-10-07-ui-document-design.md`), and spec 6 §8's catalog
entries.

| Header | What it holds |
|---|---|
| `include/morph/ui/bundle.hpp` | What both sides share: content hashes, the manifest, the request and reply bodies, their bounds and parsers |
| `include/morph/ui/service.hpp` | The server: `UiRegistry`, `ServedBundle`, `UiService` |
| `include/morph/ui/service_client.hpp` | The client: `IBundleStore`, `MemoryBundleStore`, `VerifiedCache`, `UiClient`, `LoadedBundle` |
| `include/morph/ui/dev_reload.hpp` | Development reload: `changedDocuments`, `reloadDocuments`, `MountedScreen`, `ReloadOutcome`, `DocumentMap` |
| `include/morph/ui/dev_tools.hpp` | `DevelopmentTools`, whether a client runs in development mode |

The seam it plugs into is `RemoteServer`'s envelope services ([`../core/backend.md`](../core/backend.md#envelope-services));
the kinds are in the wire kind table ([`../core/wire.md`](../core/wire.md#the-ui-services-kinds)).

## Contents

- [The kinds](#the-kinds)
- [Content addressing](#content-addressing)
- [Authorisation](#authorisation)
- [The catalog](#the-catalog)
- [Bounds](#bounds)
- [Versions and must-understand keys](#versions-and-must-understand-keys)
- [The registry](#the-registry)
- [The client](#the-client)
- [Design decisions](#design-decisions)
- [Evaluation](#evaluation)
- [Files](#files)
- [Texts](#texts)
- [Development reload](#development-reload)
- [Not yet](#not-yet)

## The kinds

| Kind | Request `body` | `ok` reply `body` |
|---|---|---|
| `ui-hello` | `HelloRequest`: `{vocabularies, qt, components, hostComponents, hostCommands, hostValues, events?, release?}` | `HelloReply`: `{application, version, vocabularies, digest, events?}` |
| `ui-catalog` | empty | `CatalogReply`: `{entries, permitted, models?, actions?, views?, wizards?}` |
| `ui-fetch` | `FetchRequest`: `{hash}` | the file's exact bytes |
| `ui-evaluate` | the action's JSON body; `modelType` and `actionType` name it | `EvaluateReply`: `{body, errors, ready}` |
| `ui-file` | `FileRequest`: `{op, …}`, one step of an upload or a download | `FileReply`: the members its `op` answers |
| `ui-texts` | empty; the locale is the session's | `TextsReply`: `{locale, messages}`, the application's texts by message key |

Every request carries the envelope's `session`; the server stamps the verified principal onto it before the
service sees it. `ui-hello` refuses a client that does not speak every vocabulary the bundle needs with
`err "missing vocabulary: <v>[, <v>…]"`; the bundle always needs `expr/1` and `ui/1`, and whatever the
registry adds (`requireVocabulary`). `hello` and `kProtocolVersion` are unchanged.

**Application releases.** `UiService::acceptClients(policy)` refuses at `ui-hello` a client whose stated `release` the
policy does not accept, judged against the bundle's application and version; `UiClient` takes a policy of its own and
judges the application and version of the reply. Either refusal is a `ConnectError` of kind `Refused` that carries the
code and arguments (`ConnectError::refusal`). Without a policy every release is accepted. The rules, codes and
arguments are those of [`../core/release.md`](../core/release.md).

**Negotiating events.** `ui-hello` is where a connection negotiates server-sent `event` envelopes, since the generic
client already opens with it, on the same connection as its executes. `HelloRequest::events: true` offers them;
the service accepts every offer on a hello it answers `ok`, says so with `HelloReply::events: true`, and records it
by setting `ConnectionFacts::events` on the connection the hello arrived on
([core/backend.md, "Envelope services"](../core/backend.md#envelope-services)). Core reads that flag; it never parses
a `ui-*` body. Both keys are additive and default to `false`, so a client that never offers sees the protocol it
saw before, and an old client reading a new reply ignores the key.

- A hello that does not offer events leaves the connection's flag as it is, so a later hello on the same connection,
  such as a development reload's poll, does not withdraw what the first negotiated. The flag goes with the
  connection; a reconnect is a new connection and negotiates again.
- A refused hello (`unauthorized`, `missing vocabulary`, a release, a body it cannot read) negotiates nothing.
- A hello handled with no connection behind it is still answered `events: true` when it offers them, and the
  acceptance is recorded nowhere: there is no connection to send events on.
- `UiService` therefore overrides both `handle` overloads; the two-parameter one answers with throwaway facts, as
  `reply` does.
- The generic client (`morph::client`'s `clientHello()`, [`../client/client.md`](../client/client.md)) offers events on every `ui-hello` it sends. `UiClient`
  sends the `HelloRequest` it was given, unchanged.

## Content addressing

- A **content hash** is `sha256:` and the 64 lower-case hexadecimal digits of the SHA-256 digest
  (`contentHash`, `isContentHash`), the spelling a document's `qml` component reference already uses. The digest
  is `session::detail::sha256`, the repository's own FIPS 180-4 implementation, checked against the standard
  vectors, so no dependency is added.
- The **manifest** is `{application, version, files: [{id, kind, hash, size, public}]}`, its files sorted by kind
  then id, written by glaze. Equal bundles therefore have equal manifests and equal digests. The kinds are
  `screen`, `app` (the app document), `theme`, `messages`, `component` and `icon` (SVG text of a theme's icon set, at
  most `kMaxIconBytes`).
- The **digest** is the content hash of the manifest's text, and travels in the `ui-hello` reply.
- The client hashes what it received: a `ui-fetch` reply's `body` is the file's bytes, not a re-encoding of
  them. It checks the manifest against the digest, and each file against its manifest entry, before it keeps or
  uses either. One changed byte refuses the bundle (`ConnectError::Kind::Unverified`).
- The digest is only as trustworthy as the channel that carried it, as spec 5 §12 says: content addressing
  protects against a corrupted cache and a corrupted or substituted file, not against a peer that controls the
  handshake.

## Authorisation

Every kind calls the authoriser. The pseudo-model is `ui`.

| Request | Gate |
|---|---|
| `ui-hello` | `authorize(session, "ui", "hello")` — spec 5's pseudo-action `ui/hello`. An application that serves a login screen allows it for an empty principal. |
| `ui-catalog` | `authorize(session, "ui", "catalog")` |
| `ui-fetch` of the manifest or a public file | the `ui-hello` gate |
| `ui-fetch` of any other file | `authorize(session, "ui", "fetch")`; for a screen, also the catalog's rule below |
| `ui-evaluate` | `authorize(session, modelType, actionType)`: a principal who may not run the action may not evaluate it |
| `ui-file` `begin` | `authorize(session, model, action)`: as the mutation that will reference the file |
| `ui-file` `chunk`, `end`, `read` | the upload id or file reference belongs to the session's principal |
| `ui-texts` | `authorize(session, "ui", "texts")`; `isUiServiceRead` admits it beside `hello`, `catalog` and `fetch` |

A refusal is `err "unauthorized"`. An `IAuthorizer` that switches on its model type sees `ui` for `ui-hello`,
`ui-catalog`, `ui-fetch` and `ui-texts`, the screen's own model types for the catalog's rule, and the action's model
type for `ui-evaluate` and a `ui-file` `begin`.

- **The manifest is public to the `ui-hello` gate.** A client needs it before sign-in to find a public login
  screen. It lists the ids and hashes of every file, not their contents. A deployment that must not disclose
  screen ids before sign-in refuses `ui-hello` to an empty principal, and serves no public screen.
- **A screen the catalog would not list as available is not served.** `ui-fetch` of a non-public screen admits
  the principal only when the entry is available and every query the document declares at its top level is
  permitted — the catalog's own rule — so a hidden or denied screen's document is not reachable by its hash.
- **No hash oracle.** A hash the bundle does not hold is answered `err "not found"` only to a caller the `fetch`
  gate admits; anyone else gets `unauthorized`, so the gate decides before the lookup's answer is disclosed.
- **Two entries with equal bytes are one file.** It is served when any entry that names it admits the caller.
  Equal bytes disclose nothing the admitted entry does not.
- The server still authorises every call a screen makes; the catalog and `can` decide only what is shown
  (spec 5 §12b).

## The catalog

For each registered entry, in registration order:

1. An entry registered `available: false` (not built yet) is listed as it is, with its own `reason`.
2. Otherwise the principal may see the screen when it may run every query the document declares at its top level
   (`authorize(session, modelType, action)`). A host screen has no document and no query, so it is always listed.
3. A screen it may not see is omitted when `whenDenied` is `hide` (the default) and listed with
   `available: false, reason: "denied"` when it is `disable`.

- `permitted` is every action any served document names — a query, a mutation or a model-bound node such as a
  `form`, at any scope, and the app document's — that the principal may run. A model's table (`model` and `table`)
  names its two actions, `Table.<table>` and `Table.<table>.describe`, so a screen with one loads with the served
  facts; no node names an empty action. `{"can": …}` reads it.
- `models` and `actions` carry the `ui::Catalog` facts (`ModelInfo`, `ActionInfo`) the registry's catalog gave,
  for the documents the principal may fetch: the app document, and every listed screen that is available or
  public. They are absent when the registry had no lookup, which leaves the client's lookup empty and skips its
  rules, as on the server. `ActionInfo` carries each action's `effects` and `records` as optional keys: a reply
  without `effects` reads as no declared effects (a read), one without `records` as none. `CatalogReply::facts()` turns them into the lookups `loadDocument` takes.
- `views` and `wizards` carry the forms documents a `collection` or `wizard` node builds from, keyed by
  the action the node names, for the same documents. The registry takes them from its catalog's `view`
  and `wizard` lookups, for every action a document names. The author builders put them there
  (`collection<View>`, `wizard<Wizard>`). `facts()` turns them into `Catalog::view` and
  `Catalog::wizard`.
- A query's model type is its alias's, resolved through the enclosing scopes. Load-time validation has already
  resolved every alias and requires each to name a type, so the walk cannot miss.
- **`permitted` and admission as functions.** `permittedActions(bundle, session, authorizer)` is the `permitted` list,
  from `allActions`, and `screenAdmitted(screen, session, authorizer)` is whether a screen admits the principal.
  `ui-catalog` and the custom screens model ([`custom_screens.md`](custom_screens.md)) both use them, so they answer
  the same set.
- **Component fallbacks are walked.** The actions a document names, and so `ServedScreen::actions`,
  `ServedScreen::modelTypes`, `allActions` and `permitted`, include those a delivered component's fallback view names,
  with its aliases resolved in a scope of its own: a fallback sees nothing of the screen around it, at load and at
  runtime. A screen whose only use of an action is in a fallback therefore lists that action as permitted when the
  principal may run it.
- **The app shell.** The app document is one file for every user, cached and verified by one hash (§12b); the
  catalog carries no shell of its own, and the client's shell omits from its menu what the catalog omits.

## Bounds

| What | Bound | Checked by |
|---|---|---|
| A request body (`ui-hello`, `ui-fetch`) | 64 KiB (`kMaxRequestBytes`) | the server, before parsing |
| A file | 4 MiB (`kMaxFileBytes`), and its escaped `ok` reply within `wire::kMaxEnvelopeBytes` | the registry; the client, before hashing |
| Files in a manifest, entries in a catalog | 4096 (`kMaxBundleFiles`) | the registry; the client's parser |
| `permitted`, model, action, view and wizard facts | 16384 each (`kMaxCatalogFacts`) | the client's parser |
| Vocabularies; host components, commands, values | 256 each (`kMaxListItems`) | both parsers; the registry |
| A name: id, kind, vocabulary, host name, application id or version | 256 bytes (`kMaxNameBytes`) | both parsers; the registry |
| JSON depth | 64 (`kMaxJsonDepth`) | every parse, before the parser runs |
| A `ui-texts` reply: its body; its texts; a key | 1 MiB (`kMaxTextsBytes`); 16384 (`kMaxTextEntries`); 1 to 256 bytes | the server (`fieldTextsFor`); the client's parser |
| The locale a `ui-texts` request names | 35 bytes (`kMaxLocaleBytes`), BCP 47-shaped (`isLocaleTag`) | the server; the client's parser, for the reply's |

A file's escaped size matters because the reply carries it as a JSON string: a control byte is six bytes on the
wire, so a 4 MiB file of them would not fit an 8 MiB envelope. The registry refuses such a file, so a reply never
exceeds what the client's `wire::decode` accepts.

- **The bound holds for every call id.** A file is admitted exactly when its `ok` reply fits `kMaxEnvelopeBytes`
  with the widest call id a request can carry, so no request's reply to it can overflow; a file at the bound is
  admitted and one byte more is refused.
- **The size is counted, not encoded.** `detail::okReplyBytes` measures the reply's frame once with `wire::encode`
  and counts the body by `wire::encode`'s escaping, so registering a file costs no copy of it. `wire::encode` owns
  the escaping: the count and `wire::encode(...).size()` must agree on every body, and a test feeds both every byte
  value and awkward bodies (quotes, backslashes, control bytes, non-ASCII and invalid UTF-8, the empty body, a file
  at `kMaxFileBytes`).

## Versions and must-understand keys

Within a vocabulary version, changes are additive: every parser ignores a key it does not know. A key that begins
with `!` in an object this layer defines — a message's top level, a manifest file, a catalog entry, a model's or
action's facts — is must-understand: a parser that does not know it refuses the whole message. The client reports
that as `Unsupported`. A document's own `!` keys are the document loader's (`loadDocument`), which refuses the
document; the registry runs the loader at registration, so such a document is a registration failure on the
server, never a surprise on a client.

| Case | What happens |
|---|---|
| An old client, a new server | It sends none of the `ui-*` kinds. Its `hello` reply is byte-for-byte what a server without the service gives, and `register`, `execute` and the rest are unchanged. |
| A new client, a server without the UI service | `err "unknown envelope kind: ui-hello"`; `UiClient` reports `NoUiService` ("the server serves no UI"). |
| A client missing a vocabulary the bundle needs | The server answers `err "missing vocabulary: <v>"`; `UiClient` reports `Unsupported` with that message. A reply that names a vocabulary the client lacks is refused by the client too. |
| A newer server adds an optional key | Ignored. |
| A newer server adds a `!` key | Refused, `Unsupported`, naming the key. |

## The registry

`UiRegistry(ApplicationInfo, ui::Catalog)` collects, then `build()` freezes:

- `addScreen(entry, text)` loads the document with the registry's catalog (spec 5 §11's load-time validation),
  and refuses it when the entry id is empty, too long, registered already or not the document's id, when
  `whenDenied` is neither `hide` nor `disable`, when the entry names a `host`, when the document is the app
  document, or when the text cannot be served. The text is served byte for byte.
- `addEntry(entry)` lists an entry with no document: a host screen, or one not built (`available: false`).
- `addFile(BundleFile{kind, id, bytes, isPublic})` adds the app document (`app`, loaded and validated, id `app`), a theme, a
  message catalogue or a delivered component. A message catalogue's id is `i18n/<locale>.json`, and one whose shape
  `parseCatalogue` refuses or that has a pattern outside the `ui/1` subset is refused
  ([`catalogue.md`](catalogue.md)). A theme file is a theme index or a DTCG token file, refused when it does not
  parse; `build` refuses a theme some combination of which does not resolve ([`theme.md`](theme.md)).
- `requireVocabulary(v)` adds a vocabulary the bundle needs.
- `build()` refuses a screen that names a delivered component (`qml`) whose hash no `component` file has, a theme
  index whose icon set names a file that is not an `icon` file of the bundle ([`theme.md`](theme.md#icons)), and a
  bundle over the bounds. `addFile` refuses an `icon` that is not SVG text or is larger than `kMaxIconBytes`. It returns a `std::shared_ptr<ServedBundle const>`: the manifest, the digest, every file
  by hash, the screens with their top-level queries and named actions, and the facts.
- **Tours are checked against the bundle.** `build()` refuses, with the tour and the step in the reason
  (`the tour `getting-started`, step 3 rings `samples_tabel`, ...`), a tour's `screen`, a step's `screen` or
  `advanceOn.screen` that is not a registered screen, and a `target` that nothing the window can show carries. A step's
  *effective screen* is the screen the active tab shows when the step shows: its own `screen`, else the latest of an
  earlier step's `screen` and an earlier step's `advanceOn.screen`, else the tour's `screen`. A target is accepted when
  it is a shell id the declared parts produce (`shell_search`, `shell_inbox`, `shell_help`, `shell_principal_menu`,
  `shell_brand_title`, `shell_context`), `shell_tours` (a tour is declared), `chat_input` (whether chat is offered is the
  chat service's, which the registry does not see; a client without chat shows the card centred), `nav_<id>` for a
  registered screen that has a document and is not public, a literal `testId` anywhere in the effective screen's
  document (its components' fallbacks included), or `action_<id>` for one of its head `actions`. A host screen, which
  has no document, offers only shell ids. A `tour.start` host command whose `args` names a tour as a literal
  (`{"obj": {"id": "..."}}` or `{"lit": {...}}`) in any registered document or the app document must name a declared
  tour; a computed id is reported at run time. The checks of one tour are `detail::checkTour` (`src/ui/tour_checks.hpp`),
  the same function a runtime registration of a tour calls. The shape of `tours` is checked when the app document is
  added ([document.md](document.md#the-app-documents-tours)). An app document that no longer loads at build, because
  the catalog changed after it was added, refuses the build, naming the app document and the load error: its tours
  cannot be checked.
- **Runtime tours.** `TourRegistry` checks a tour added while the server runs with the same per-tour check
  (`detail::checkTour`) the build runs, against the bundle served then
  ([tours.md](tours.md#registering-tours-at-runtime)).
- **The client's own ids are reserved.** An entry id that is one of `kReservedClientIds` (`client_ids.hpp`: the chat
  panel's `morph.chat`, the tour card's `morph.tour`) is refused: `the id `morph.tour` is the tour card's`.
- **`custom:` is reserved.** An entry id that starts with `custom:` (`kCustomScreenIdPrefix`) is refused, by
  `addScreen` and `addEntry` alike, because that prefix names a person's custom screen.
- **The bundle keeps its catalog.** `ServedBundle::catalog` is the catalog every document was loaded with, so a
  document checked after the build is loaded against the same facts.
- **The bundle keeps each screen's load.** A `ServedScreen` with a document keeps the `Document` its registration
  gave (`document`: the registry's own load, or the earlier load it took instead) and the record of that load
  (`record`); an entry without a document keeps neither. They live as long as the bundle.
- **A client in the same process takes that load when it would repeat.** `servedDocument(bundle, screenId, text,
  catalog)` answers the kept document when `loadRepeats(record, text, catalog)` holds, and null otherwise, so a
  changed text, a missing or extra lookup, or any recorded question answered differently (a schema compared byte for
  byte) makes the caller load the text itself. The client's catalog is authoritative: the kept document is used only
  when the client's own load would have given it, so every rule the client's load enforces, a schema rule included,
  still decides at mount. `LocalSource` is the only caller ([client.md](../client/client.md#sources)); a source whose
  bundle crosses a transport has no `ServedBundle` and always loads.

`UiService(bundle)` serves one built bundle and never changes it, so it needs no lock on the server strand.

**Feeding it from authoring.** A screen written with the C++ builders is added by its emitted text: the
authoring registry's `RegisteredScreen{id, text, document, record}` goes in as
`addScreen(entry, registered.text, registered.document, *registered.record)`, or as `addScreen(entry, registered.text)`.
Neither registry depends on the other: the record is `ui::LoadRecord` from `document.hpp`.

- **A screen already loaded is not loaded again when that load would repeat.** The four-argument `addScreen` takes
  the document an earlier load of the same text gave and that load's record. When `loadRepeats` holds for the text
  and the registry's catalog, the document stands for the registry's own load; otherwise the text is loaded. The
  outcome, a refusal included, is always the two-argument `addScreen`'s.
- **Which load decides.** The registry's catalog is authoritative: an earlier load is taken only when the record shows
  the registry's catalog would have given the same answers. A load depends on its text, its expression profile and the
  catalog's answers, and nothing else: the record holds the text, which lookups the catalog had, and every question
  asked with its first answer; both registries load with the default profile. A lookup present on one side only
  refuses the shortcut even when no question was asked of it, because its absence skips rules. `loadRepeats` asks the
  registry's catalog each recorded question once, so a registration that takes the shortcut asks no more questions
  than the record holds, and a test counts them. The lookups must answer a question the same way each time.
- **When the shortcut does not apply.** An authoring registration loads each screen against its own facts and the
  earlier screens'; a question about a fact a later screen added, or a `view` or `wizard` lookup the registry's
  catalog has and the screen's facts did not, makes the registry load the screen itself.
- **Schemas agree with a client's.** A client always has a `schema` lookup, so a registration whose catalog has none
  could never be taken at mount. An authoring registration's facts answer each action's schema as a client of the same
  process is answered it ([author.md](author.md#the-catalog)): both read the schema through `actionSchemas`, which
  writes it again as compact JSON, so the two answers are equal byte for byte. A test feeds the same action to both
  and compares them. A hand-written registry catalog without a `schema` lookup still registers; its screens are
  loaded again at mount.

## The client

`UiClient(exchange, hello, store)` opens a bundle over a transport the caller supplies. `Exchange` is a function
that sends one `wire::Envelope` and calls back once with the reply, or with why the transport could not deliver
it; it assigns the request's `callId` and matches the reply. `exchangeOver(transport, cbExec)` is the exchange over
a wire transport's `IEnvelopeTransport::request` (`SocketBackend`, `QtWebSocketBackend`;
[`../core/backend.md`](../core/backend.md#envelope-requests--ienvelopetransport)): the reply, `ok` or `err`, is the
exchange's reply, delivered on `cbExec`, and a failure to deliver is the error, as its message. The transport is
borrowed, so a caller that may destroy it while a reply is still queued guards the exchange itself. A local client
answers the exchange in process with `UiService::reply`, which runs the same verification and hands back the reply
envelope itself: `handle` is `wire::encode` of `reply`, so the two must agree byte for byte on every kind,
answered or refused, and a test holds them to it. `LocalSource` uses `reply`, so a document it opens is neither
escaped into an envelope nor parsed out of one.

`open(session, done)`:

1. `ui-hello`. A transport failure is `Unreachable`; `unknown envelope kind: ui-hello` is `NoUiService`;
   `missing vocabulary: …` is `Unsupported`; any other refusal is `Refused`; a reply it cannot read is
   `Unsupported`. A vocabulary the reply needs and the client lacks is `Unsupported`, naming it.
2. The manifest: from the cache by the digest, or fetched by it and verified.
3. `ui-catalog`.
4. Every file the principal may use that the cache does not hold, fetched together rather than one round trip
   each, and each verified: the app document, themes, message catalogues, components when the client loads them,
   and the screens the catalog lists as available or public. A kind the client does not know is not fetched.
5. `done` with a `LoadedBundle`: the `ui::Bundle` the shell mounts (`applicationId`, the digest's hexadecimal
   digits, the documents by id), the hello reply, the manifest, the catalog and every verified file by hash.

`done` is called exactly once, from whichever thread the exchange calls back on. The fetches of step 4 may be
answered on different threads; what they change is guarded by the run's mutex. Each run holds what it needs, so it
outlives the `UiClient` that started it.

- **The cache.** `VerifiedCache` over an `IBundleStore` hands out only bytes that hash to their key: a store entry
  that no longer verifies is dropped and fetched again. An unchanged manifest fetches nothing; a principal who
  may now see more fetches only the new screens. `MemoryBundleStore` is the in-memory store; a persistent one is
  the application's.
- **Offline.** `openOffline(applicationId)` rebuilds the last bundle the store verified (`lastDigest`), from the
  cache alone, leaving out files that no longer verify. Its catalog is empty: the catalog is per principal and
  is not content-addressed.

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| Where the kinds are dispatched | An envelope-service seam in `RemoteServer`, implemented in `morph::ui` | Core must not include the UI layer; built-in kinds stay first, so a service cannot take one over. |
| Where request fields travel | In `body`, as JSON | `Envelope` keeps its fourteen members and its omission rule; the change stays additive. |
| How a file travels | Its exact bytes in the reply's `body` | The client hashes what arrived; a re-encoding could not be checked against the manifest. |
| The manifest's audience | Public to the `ui-hello` gate | A client needs it before sign-in to find the login screen; it discloses ids and hashes, not contents. |
| A hidden screen's document | Not served | Otherwise anyone who read the manifest could fetch a screen the catalog hides. |
| The app shell | The app document, one hash for everyone | §12b keeps documents the same for every user so they are cached and verified once; the client filters the menu against the catalog. |
| The catalog's facts | Only for documents the principal may fetch | They name model types and actions; a hidden screen's should not be disclosed. |
| Fetching | All missing files at once | One round trip of latency, not one per file. |
| SHA-256 | The repository's implementation | No new dependency; integrity needs only a correct SHA-256, which the known-answer test pins. |
| Where the texts' locale travels | The session's `locale`, not the request body | Every envelope already carries it, so the chat's turns and the models know the person's language without a field of their own. |
| A server with no text source | `err "no texts are served"`, the kind still served | A client tells "this server translates nothing" from a refusal it should report, and an older client never asks. |
| Who may read the texts | The `texts` pseudo-action, a UI-service read | A login screen's fields are translated before sign-in; the texts are the application's words, as a bundled catalogue holds them, not data. |

## Evaluation

`ui-evaluate` answers spec 5 §7's preview: a query that names `evaluate` instead of `action` asks the server for
the action's body with its computed fields filled and its field errors, without running it.

- **On the server**, `UiService` hands the body to `ActionDispatcher::evaluate` of the dispatcher it was built
  with — the server's own, so it knows exactly the actions the server runs. That decodes, reconciles, recomputes
  and checks, and never calls `Model::execute`: no instance, no journal or action-log entry, no effect.
  `forms::fieldErrors` gives the errors: `required`, `out of range` (a `Quantity` outside its unit's bounds) or
  `out of bounds` (a declared `minimum`, `maximum` or `multipleOf`), by field name. `ready` says whether an
  `execute` of the same body would reach the model. A body that does not decode is `err` with the decoder's
  reason; a body the checks refuse is an ordinary `ok` answer.
- **Limits.** An evaluation runs synchronously on the server strand, like the other kinds, so it never holds an
  in-flight slot (`LimitPolicy::maxInFlightExecutes` counts executes that wait on a model strand). The server has
  no per-principal rate limit; spec 5 §7's "rate limits per principal" has nothing to count against until one
  exists.
- **On the client**, `evaluatorOver(exchange, session, cbExec)` sends each evaluation as one `ui-evaluate`, and
  `BridgeDispatcher` takes it as its `Evaluator`. The query's value is `evaluationValue` of the reply: the body's
  members, with the field errors under `errors` and the verdict under `ready`, so `errors.<field>` attaches each
  error to its element. An action field named `errors` or `ready` is shadowed by them.

`watcherOver(exchange, currentSession, cbExec)` is the client's route for the cache's `watch` and
`unwatch` (spec 8 §7), which `RemoteServer` handles itself rather than `UiService`. Each request goes
through the exchange with the session `currentSession` returns when it is sent: the exchange does not
stamp one, and the server refuses an unsigned `watch`. An `ok` resolves with its body (the topics the
server refused); a transport failure or an `err` rejects with its reason. A remote source builds it
beside its evaluator and hands it to the shell as `SessionOptions::watcher`.

## Files

The file store is the path for large files. A document may also move a file's bytes inline, in a mutation's body or
a value it holds (`upload` into bytes, `download` from bytes), under the session's cap
(`SessionOptions::maxInlineFileBytes`, 1 MiB by default, at most `kMaxInlineFileBytes`); above it, the file goes
through the store, whose chunked transfer has no such bound (`docs/spec/ui/interpreter.md`, "Commands").

`ui-file` is the file side channel of `files/1` (spec 6 §18). A server serves it when its `UiService` is built with
an `IFileStore` (`ui/file_store.hpp`); without one, `ui-file` is an unknown kind.

| `op` | Request | Reply |
|---|---|---|
| `begin` | `{name, type, size, model, action}` | `{upload}`: an upload id |
| `chunk` | `{upload, offset, data}`: `data` is base64url without padding | `{received}`: the bytes received so far |
| `end` | `{upload}` | `{ref}`: the file's reference |
| `abort` | `{upload}` | `{}`: the upload is dropped (`IFileStore::discard`), also when there is none |
| `read` | `{ref, offset, length}` | `{data, total, name, type}` |

- **Authorisation.** An upload is authorised as the mutation that will reference it: `begin` names that mutation's
  model type and action, and the server asks `authorize(session, model, action)`. A download is authorised by its
  **reference**, a capability: `file:` and 32 hex digits read straight from `std::random_device`, unguessable,
  issued for one principal. Presenting it as that principal is the authorisation; as any other principal it is
  `not found`, exactly as a reference that does not exist, so a reference cannot be probed.
- **Who issues a reference.** An upload's `end` issues one to the uploader. A server that returns a file in a reply
  issues it with `IFileStore::issue(principal, info, bytes)` for the principal the reply is for, and puts the
  reference in the reply. A model does not know the principal, so the issuing is done where the server knows it:
  the handler or service the application builds around the store.
- **Chunks.** A chunk carries at most `kMaxFileChunkBytes` (256 KiB) of file, and a `ui-file` request body is at
  most `kMaxFileRequestBytes`. A chunk's `offset` must be the bytes received so far (`bad offset` otherwise), so a
  repeated or reordered chunk is never applied; bytes past the size `begin` announced are `too large`; `end` before
  every byte arrived is `incomplete`. A `read` returns at most `kMaxFileChunkBytes` from `offset`.
- **What the client holds the server to.** `FileTransfer` fails an upload whose `received` is not the bytes it has
  sent, and a download whose `read` is empty before `total`, instead of asking for the same bytes for ever. An upload
  that fails sends `abort`, so what arrived of it does not count for the person's quota until the store expires it.
- **A request refused for its rate is sent again.** `exchangeOver` sends a request the server answered with
  `rate limited` again after 250 ms, up to 60 times, before it hands the refusal on: such a request did not run, and
  the first requests of a client or the chunks of a file come faster than a small `messagesPerSecond` admits.
- **A reference is immutable.** `IFileStore` has no operation that changes a filed file, and one filed
  again under a job's key gets a new reference, so the bytes a reference names
  are always the same ones. A client may keep what it fetched by reference for as long as it likes; the interpreter does,
  while an image shows it, so one reference shown twice is fetched once. A reference is random per issue, so a server that
  issues a new one for each render gives a client nothing to reuse; only one that reuses a reference for unchanged
  bytes saves the transfer. The interpreter's `InterpreterHost::fetchFile` reads a file by reference through
  `FileTransfer::download`.
- **A file lives until its principal's last session closes.** Rules:
  - *Sessions.* A connection of a `UiService` with a store is a **session** of the verified principal of its UI
    requests, from the first request the service answers on it. A connection that never sends a UI request is no
    session. A request with another principal moves the connection to that principal: the old principal's session
    ends there and then, exactly as if the connection had closed. A request with no connection behind it (`cid` 0,
    as in process) opens no session.
  - *Who ends a file's life.* The service counts each principal's open sessions. When a principal's count falls to
    zero, at a connection's close (`IEnvelopeService::connectionClosed`) or at a change of principal, the service
    must call `IFileStore::releasePrincipal(principal)` once. Nothing else ends a filed file's life: not a close
    while the principal has another session open, and not the close of a connection that was no session.
  - *A file a job left* is filed with `IFileStore::keep` and outlives the sessions: neither `releasePrincipal` nor
    `discard` frees it, only `discardKept`, which the server calls when the job is removed
    ([jobs.md](../core/jobs.md#results-and-files)). A store says with `keepsFiles` that it can.
  - *What a release frees.* `MemoryFileStore::releasePrincipal` frees every upload in progress and every file of that
    principal that no job left, under the store's lock. A file issued from another thread before the release is freed with the rest;
    one issued after it is kept until the next release.
  - *What a read of a released file answers.* `not found`, exactly as a reference that never existed, so a client
    cannot tell a released file from one it never had. A chunk or `end` of a released upload is `not found` too.
  - *Key scope.* A release never touches another principal's files, whatever sessions that principal has.
  - *A session that opens while a release is in flight.* The count and the release run on the server strand, which
    also dispatches every request, so a request of the same principal is answered either before the close (it keeps
    the count above zero, and nothing is freed) or after the release returned (it opens a new session and a new
    count; the files the release freed stay gone, and what it files from then on lives until that count next falls
    to zero).
  - *A server that does not authenticate.* Its visitors are one principal, `""`, whose count reaches zero only when
    the last of them leaves. The service therefore remembers what each such connection uploaded and drops it with
    `IFileStore::discard(principal, held)` when that connection closes. `discard` does nothing for an id that is
    unknown or another principal's, and by default nothing at all.
  - *The default.* `IFileStore::releasePrincipal` does nothing by default, so a store that does not override it
    keeps its files for as long as it lives.
  - *A throw.* What a store's `releasePrincipal` throws is logged and goes no further: the close, or the request that
    changed the connection's principal, is not failed by it, and the session it ended stays ended.
  - *In process.* A `Source` that answers in process has no connections, so its `MemoryFileStore` keeps every file
    for the run.
  - *A request on a closed connection.* The server hands a request that arrives for a connection already closed the
    connection's id with throwaway facts, and the service cannot tell it from an open one: such a request opens a
    session that no close ends, and its principal's files are then kept like a store's that never releases.
- **`MemoryFileStore`** bounds a file (`maxFileBytes`, and `maxDescriptionBytes`, 1024 by default, for its name and
  type together) and a principal (`maxBytesPerPrincipal`, counting the sizes of its uploads in progress, and
  `maxFilesPerPrincipal`, 4096 by default, its files and uploads in progress, so zero-byte files count too), and drops
  an upload that goes `uploadTtl` without a chunk. Each bound is inclusive and checked before anything is stored: a
  description past it is `TooLarge`, a file past either principal bound `OverQuota`, and a refused call keeps
  nothing. It is thread-safe: the service calls it on the server strand while an application issues references from
  its models' strands.
- **The client.** `FileTransfer(exchange, session)` uploads bytes (`upload(info, bytes, model, action, progress,
  done)`) and downloads a reference (`download(ref, progress, done, maxBytes)`; a file larger than `maxBytes`, no bound by
  default, fails), one chunk in flight, with progress after each.
  Reading the file the user picked is the platform's: a host's `InterpreterHost::uploadFor` reads it, then hands the
  bytes to `FileTransfer`. The interpreter calls `uploadFor` with an `UploadRequest` that names the mutation of the
  document's `{"upload": e, "to": "m"}`; its default calls `upload(file, …)`, so a host that overrides only that
  keeps working.

## Texts

The server owns the application's texts, and a thin client, the browser build included, ships no catalogue of its
own. `ui-texts` hands it the texts in the person's language, so a form's labels, help and placeholders are translated
while the schema stays free of language and is cached once for everyone ([../forms/forms.md](../forms/forms.md#the-catalog-seam)).

- **The source.** `UiRegistry::setFieldTexts(FieldTextSource)` stores the host's source in the bundle
  (`ServedBundle::fieldTexts`). A `FieldTextSource` is `(bcp47Locale) -> FieldTexts`, the texts by message key: the
  keys `forms::i18n` derives (`<actionTypeId>.<field>.label`, `.help`, `.placeholder`, or a field's `x-i18nKey` stem
  with the same suffixes), and any other key the application translates. The host owns the storage and the language
  fallback; the source is called on server threads, so it must be safe to call concurrently.
- **The locale.** It travels with the session: `session::Context::locale`, which every envelope carries. The request
  body is empty. The client's source sets it from the shell's locale, so the chat's turns and the models' calls carry
  it too.
- **The answer.** `fieldTextsFor(bundle, locale)` builds the reply, and both `ui-texts` and the chat's read tools use
  it. It refuses, with the reason as the `err` message: a session with no locale (`the session names no locale`); a
  locale that is not `isLocaleTag` (subtags of 1 to 8 ASCII letters and digits joined by `-`, the first of 2 to 8
  letters, at most `kMaxLocaleBytes`), which the source never sees; a bundle with no source (`kNoTextsReason`, "no
  texts are served"); a source that throws (logged at warn, `the texts for <locale> could not be read`); and an answer
  over the bounds: more than `kMaxTextEntries` texts, an empty key or one over `kMaxNameBytes`, or a reply over
  `kMaxTextsBytes`. A locale the source has no texts for is an `ok` reply with no texts.
- **The client.** `Source` asks for the texts in `textsLocale()` (the session's locale, `en` while it names none)
  each time it loads a bundle, after the schemas, and again from `setLocale` when the locale changes. `parseTextsReply`
  checks the reply's bounds and must-understand keys. The answer is kept as one catalogue (`Source::texts()`); a
  refusal other than `kNoTextsReason`, or a server that does not know the kind, is a problem the shell reports once.
  The shell installs `layeredProvider(texts, catalogues)` ([catalogue.md](catalogue.md#texts-from-the-server)).
- **What a form shows.** A mounted form's field texts follow the session's translations and locale
  ([../forms/engine.md](../forms/engine.md)), so texts that arrive after a form mounted, as after a locale change,
  show on it at once, without a remount.

## Development reload

A client in development mode follows the server's documents as they change (spec 5 §12, spec 6 §21). The pieces
every such client needs are in the library (`service_client.hpp`, `dev_reload.hpp`, `host.hpp`). The loop and the
switch are the client's.

1. **The poll step.** `UiClient::poll(session, knownDigest, done)` sends `ui-hello`. When the reply's digest is
   `knownDigest`, as `HelloReply::digest` spells it, `done` gets nothing and no other request is sent. Otherwise
   the poll runs as `open` does from the hello on, fetching only what the cache does not hold, and `done` gets the
   changed `LoadedBundle`. A transport failure or a refusal is the error, as `open`'s is.
2. **What changed.** `changedDocuments(before, after)` compares two manifests and names every screen and app
   document whose hash differs, or that one of them lacks. A document names a delivered component by its hash, so
   a changed component changes the documents that use it. A theme or a message catalogue is not a document and is
   not named.
3. **Remounting.** `reloadDocuments(changed, bundle, loadOptions, documents, host, mounted)` loads each changed
   screen document with the catalog facts. Each one that loads is remounted, through
   `DocumentScreenHost::remount`, on every mounted screen that shows it.
   - A document that does not load is refused, and the old one stays, in the host's document map and on screen.
   - A remount the interpreter refuses, such as a new param the mounted instance lacks, keeps that screen and the
     map on the old document too.
   - A changed id equal to the chat panel's id, and a document that names an id other than its screen's, are
     refused the same way: reported, and the old document stays (`served_document.hpp`).
   - Every refusal is returned as a `Refusal` naming the document, for the client to report.
   - The app document is not remounted: no `DocumentScreenHost` mounts it.
   - A screen showing a draft is left as it is; the draft is checked against the new bundle at its next preview or
     save.
4. **What a remount keeps.** `DocumentScreenHost::remount(handle, document)` mounts the new document with the
   params and the container of the old screen, then destroys the old screen (its `onUnmount` runs, and the new
   screen's `onMount`).
   - The handle is the same object. Its `title`, `dirty` and `identity` follow the new screen, and a call it answers
     stays tied to it, so the screen keeps its identity and its tab.
   - Each state of the new screen's own scope whose name the old screen's own scope declared, with the same type
     (its name, `int` and `int?` being different types, untyped being `any`), and whose value the type admits,
     starts from the old value (`MountOptions::keepStateOf`). Every other state starts from its init.
   - A nested scope (a dialog's or drawer's content, a switch case, a row) is made again from its inits when it next
     mounts. Matching it to the old screen's would need the two documents compared node by node, not by name.
   - A remount is refused while a close or a save is waiting, and on a closed screen.

**The generic client** ([`../client/client.md`](../client/client.md)). `--dev`, or `MORPH_UI_DEV=1` in the environment, turns development mode on
(`client::Args::dev`, `client::ShellOptions::dev`). The shell then calls `client::Source::poll` every second. The source
keeps one poll in flight at a time, and once a changed bundle and its schemas are current, the shell hands the changed
ids to `reloadDocuments` with every open tab's screen and reports each refusal as a problem. Without development mode
nothing polls, and the digest is read once per connection, by the `open` that loaded the bundle.

**In every build.** The reload is compiled into every client and runs only in development mode; nothing in the build
turns it on or off. The library functions above live in the `morph` library, and a client links them only where it calls them.

## Not yet
- **Several vocabulary versions of one screen.** There is one vocabulary version, `ui/1`; the registry keeps one
  document per screen.
