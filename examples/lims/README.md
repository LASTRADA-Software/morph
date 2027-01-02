# lims — rung 2 of the [application ladder](../LADDER.md)

The ladder's large application, and **the rung that grows**: new screens,
modules and models are added here, so the ladder always has one application
whose size is what a real client faces (see [`LADDER.md`](../LADDER.md)).

**Status: built** — §1–§7 below are all implemented, with model tests under [`tests/`](tests) and its screens
under [`screens/`](screens); see [Definition of
done](#definition-of-done) for what that does and does not mean. Part A of the ERP
design (`docs/superpowers/specs/2026-11-09-lims-erp-design.md`) is built: modules, companies and sites, scoped
roles, declared authorization, scoped lists and the administration screens (decisions 21–27). Part B of the ERP
design is built: the posting contract, the ledger (accounts, periods, entries, rates, reports) and billing (prices,
billable lines from lab's events, invoices with approval, the edit lease, posting, the billing run) (decisions
28–41). Models 16, actions 150, screens 19, nine of them on sample data (registered models and actions, inventory's included, and `ui::screen(` calls, tests excluded;
the design estimates about 16 models and 115 actions after all four parts). A
lightweight Laboratory Information Management System:
register samples, assign analyses, capture results with real units and
detection limits on versioned forms, verify and publish, keep a regulatory
audit trail — with offline data capture in the field. The deepest test of
morph's headline claim ("exact values for financial/lab data") and of the
forms subsystem at full depth.

## Reference implementations

Three anchors, each for a different layer:

- **[SENAITE](https://github.com/senaite/senaite.core)** (Python/Plone, GPL) —
  the *domain* reference. Its code is Zope-era and not worth reading; its
  **requirements** are gold: sample → analysis request → result → verify →
  publish workflow, detection limits (`< LOD`, `> UDL`), instrument
  interfaces, and an immutable per-change audit trail built for 21 CFR Part
  11-style compliance. Mine the docs and data model, reimplement clean:
  <https://www.senaite.com/>
- **[InvenTree](https://github.com/inventree/InvenTree)** (Python/Django,
  MIT) — the *units* reference. It embeds the pint unit library end-to-end:
  parameter templates declare a base unit, users enter values in **any
  compatible unit** ("1500 mA against a template in A") and the system
  converts exactly, including in API filters; custom units are definable.
  Reproduce this flow with `morph::units::Quantity` +
  `UnitTraits<E>::relations` (entry-unit alternatives with exact ratios).
  Docs: <https://docs.inventree.org/en/latest/concepts/units/>
- **[ODK Central](https://github.com/getodk/central)** (Node, Apache-2.0) —
  the *forms + offline* reference. Its entire product is "upload a versioned
  form schema, clients render data-entry UIs from it, offline". Two features
  to reproduce:
  - versioned form definitions (XLSForm/XForms → here: versioned
    `morph::forms` schemas served by the model);
  - **offline Entities** (v2024.3+): field workers create *and update*
    shared records offline; every update carries a target **base version**;
    the server flags a conflict when the base is stale and a human resolves
    it. This is exactly morph's shared-instances + offline-queue + replay,
    with a published conflict-semantics answer to compare against. Design
    discussion: <https://forum.getodk.org/t/43272>, spec:
    <https://getodk.github.io/xforms-spec/>

## What to implement

Models: `SampleModel` keyed by sample id (shared instance — bench and office
clients attach to the same sample), `AnalysisCatalogModel` (analysis
definitions = form schemas, versioned) and `IgnitionModel` in the lab module;
`LimsAuthModel` (sign-in) and `OrgModel` (companies, sites, role assignments)
in the org module; `LedgerModel` and `LedgerReportModel` in ledger;
`PriceListModel`, `InvoiceModel`, `InvoiceEditModel` and `BillingRunModel` in billing. ~~`WorksheetModel`~~ — **struck
after the rest of the rung was built; see resolved decision 19 for the
reasoning.**

Entities: client/project, sample, analysis definition (name, unit, entry
units, decimal places, specification range, LOD/UDL), analysis result,
verification record, audit entry.

Build order:

1. Analysis catalog: define an analysis with unit, precision, and spec range
   → the served JSON Schema *is* the result-entry form (`x-decimalPlaces`,
   `ExtUnits`, `x-unitAlternatives`, bounds).
2. Sample registration + lifecycle state machine
   (registered → received → in-progress → to-be-verified → published), each
   transition a guarded, journaled action.
3. **Result entry with units**: `Quantity<Unit>` fields; entry-unit
   conversion (mg/L ↔ µg/L exact); empty-Quantity = "not measured";
   detection limits as typed values. **Resolved by the round-5 review — the
   forms palette has no sum types (closed by design)**: `ResultValue =
   quantity | belowLOD | aboveUDL` is implemented as the *multi-field
   encoding* (a `Quantity` plus a qualifier `Choice`) glued by
   `mutuallyExclusive`/`exactlyOneOf` `x-rules`; the rung proves that
   encoding round-trips distinguishably through wire, journal, and offline
   payloads (three "no number" meanings — D-test in the review). Native
   sum types go on the framework-gap ledger, not this rung's critical path.
4. **Schema versioning**: editing an analysis definition creates version
   N+1; old results stay bound to their version; clients render the version
   the result was captured with (ODK's form-version model). **Scope
   correction (round 5)**: serving stored v-N schema text renders fine (the
   client machinery is data-driven), but **validation, `x-rules`, and
   precision reconciliation always run against the *current compiled*
   struct** — "bound to their version" holds for rendering only; validating
   a v-N payload under v-N rules is a named framework gap. The
   render-v1/validate-v2 skew test (review D4) is mandatory and needs no
   socket.
5. Conditional form logic: fields required/visible depending on other
   fields (e.g. dilution factor only when diluted).
   `requiredWhen`/`visibleWhen`/`readonlyWhen` with single-node conditions
   exist and are enforced client- and server-side. The compound conditions
   `andOf`/`orOf`/`notOf` exist too, are documented in `docs/spec/forms/forms.md` ("Compound conditions"), and
   are usable both nested in a `when` clause and directly as a top-level
   rule. What remains true: the vocabulary is still closed (no application
   lambdas), a hidden field's draft value still travels (decide
   clear-on-hide), and comparison rules are vacuously true on unengaged
   operands while `equals` is false — test the parity suite on *served*
   schema data including a fail-closed unknown rule kind (review D8).
6. Verification + audit: four-eyes verify step gated by `IAuthorizer` role;
   the full audit trail rendered from the journal (SENAITE's immutable
   snapshot requirement).
7. **Offline field capture** — the rung's centerpiece: a WASM/desktop client
   takes samples in the field, disconnected; results queue in
   `SqliteOfflineQueue`; each queued update carries the sample's **base
   version**; on reconnect, replay detects stale bases server-side and flags
   conflicts for human resolution instead of silently merging (the ODK
   answer, implemented on morph primitives).

## morph subsystems exercised

Unit algebra + exact conversion end-to-end; runtime schema-driven forms at
their hardest (tagged unions, conditionals, versioning); shared sample
instances; offline queue with explicit conflict semantics; role-gated
transitions; journal as regulatory audit.

## Expected strain points

- Tagged-union result values and cross-field conditional logic are beyond
  plain JSON Schema — this rung maps the exact edge of `morph::forms`.
  Wire-level corollary: **three distinct "no number" meanings** (empty
  `Quantity`, `belowLOD`, `aboveUDL`) must round-trip distinguishably
  through glaze *and* through the offline queue's opaque payloads.
- Schema versioning: morph serves schemas from compiled C++ types; versioned
  catalogs mean schemas become *data*. Bridges toward runtime custom
  fields (`tests/test_extension_bag_spike.cpp`).
- **Journal payload evolution — this rung owns the ladder's answer
  [framework gap]**: replay decodes stored payloads with the *current*
  action structs; rename or retype a field and old entries decode
  leniently, silently dropping data — the "reconstructible from the journal
  alone" DoD is then false. Versioned analyses make this unavoidable:
  per-entry schema/app-version pinning plus a migration story (the journal
  format's `v` covers the line format only).
- **Stale-schema submission**: schema `required`/bounds are client-side
  only — the server runs whatever payload arrives. A v-N payload against a
  v-N+1 server (narrowed spec range) must be accepted-under-old-rules,
  rejected, or migrated — pick one and prove it. The *journal* half of real
  binary skew is now proven by two separately compiled binaries
  (`tests/compile_checks/journal_skew_probe.cpp`): an old build records, a
  new build replays, and a renamed field throws `SchemaMismatchError` rather
  than decoding a lab result to a default. An additive field throws there
  too — `replay()`'s gate is fingerprint equality, not compatibility — and
  is admitted by a pass-through migration. This rung's shipped code never
  calls `journal::replay()` and registers no `PayloadMigrationRegistry`, so the
  fields an action gains (`RegisterSample::siteId`, `HeaderSection::siteId`)
  need no migration here: entries recorded afterwards carry the new
  fingerprint, and only a deployment that replays an older journal registers a
  pass-through migration for the action. The *wire* half (an old
  `MORPH_CLIENT_ONLY` client against a new server) stays open: nothing
  mechanically enforces the action-evolution policy on that path: there is no
  per-action `hello` fingerprint to assert on.
- **Self-conflict in the offline chain**: one field client editing the same
  sample twice offline — the second queued update's base version must
  reference the first *queued* update, not the server state, or replay
  flags the client's own second edit as a conflict (ODK hit exactly this).
- **Precision through unit relations — the rule exists; test it, don't
  redesign it** (round-5 correction): conversion carries the dp tag through
  unchanged, the renderer always submits in the canonical unit at the
  schema's `x-decimalPlaces`, and alternative-unit display rounds half-up.
  What to test instead: (a) **retag-vs-round** — settled upstream:
  `reconcileDeclaredPrecision` re-rounds rather than
  retags; this rung keeps its own stricter rejection because the governing
  precision is the analysis version's runtime value, not the compile-time
  declared one (review D1, §7 below); (b) `x-unitAlternatives` lists
  **direct relation edges only**, so InvenTree-style "enter in any
  compatible unit" needs a deliberately complete relations array; chained
  ratios are not cross-checked; (c)
  `std::optional<Quantity<U>>` silently loses all unit annotations — use
  empty `Quantity`/`optionalFields`, and lint for the optional spelling.
- **Empty-principal audit entries**: a call the authorizer allows without
  vouching for the caller dispatches with a cleared principal; in a
  21-CFR-framed audit trail that is disqualifying. Models
  refuse empty principals on mutating actions.
- Base-version conflict detection is app logic today — evaluate whether a
  reusable morph primitive should exist.
- Offline field capture in the browser is out of scope: `SqliteOfflineQueue`
  needs a filesystem, which the single-threaded WebAssembly client does not
  have — desktop-first.

## Chat

The ignition tests screen (`lims.ignition`) is the proof of server-hosted chat (`docs/spec/ui/chat.md`). Each test stores
as soon as it changes, so a chat's change applies at once and appears through server push. Point `LIMS_CHAT_CONFIG` at a chat configuration file on
the server to turn the chat on (`docs/spec/ui/chat.md`, "Configuration"), and open the screen in the generic client.
"Add ignition test" and then "container 100, before 299, after 223" fill in a section, and
`lims_ignition_actions.jsonl` records each change with the mark `assistant` and the words that led to it.

The same screen works with no chat: **Add ignition test** adds a section, and its fields store on **Save**, journaled
with no mark. Each test shows `((before - after) - container) / (before - container)` once its three masses are known,
worked out on the server in exact arithmetic and shown to four places, so with a container of 100, before 299 and after
223 it reads `-0.1206`.

LIMS's sample entry screen does not yet work with a chat. It edits a working copy that a separate save stores, and its
flags are set by its own buttons, so an assistant's calls change the working copy without those flags following.

## Definition of done

- The "1500 mA vs A" InvenTree flow works with exact conversion in a
  generated form.
- Offline capture demo: two field clients update the same sample offline;
  reconnect flags exactly the stale-base update as a conflict.
- Audit trail passes the SENAITE-style test: every state a sample was ever
  in is reconstructible from the journal alone — **under the payload
  evolution scheme this rung defines**, verified by replaying a journal
  recorded before a schema migration.

## Modules

lims is built from modules, each its own library with its own include directory (`morph_add_rung`'s `MODULES`):

| Module | Holds | Links |
|---|---|---|
| `org/` (shared) | the error set, the model support every module uses, sign-in, companies and sites, role assignments, and declared authorization | nothing in lims |
| `posting/` (shared) | the posting contract: `PostingRequest` and `PostingResult`, and the port a poster reaches the ledger through | `org` |
| `lab/` | samples, analyses, results, verification, offline capture, ignition tests, instruments with their log and bookings, assay plates, stability studies, the lab overview | `org` |
| `ledger/` | the chart of accounts, the monthly periods and the journal entries (balanced, unrounded, immutable once posted, corrected by reversal; postings recorded once per source key; a closed period freezes its balances; dated exchange rates; the trial balance, account balance and account ledger reports) | `org`, `posting` |
| `billing/` | billing settings, billing clients, dated price lists with per-client prices, billable lines from lab's events, invoices with approval, the edit lease, posting to the ledger and the billing run | `org`, `posting` |
| `inventory/` | items with a stock unit, locations at a site, lots with an expiry, stock on hand per lot and the movements that change it, requisitions approved within a value limit, suppliers, purchase orders in the supplier's currency, and goods receipts that post their value | `org`, `posting` |
| `app/` | the server edge's `LimsAuthorizer` and the tables it reads (`declaredRequirements` and `openMutatingActions`), the server's own clients (`InternalClient`), the event relay, the ledger port and the billing schedule | every module |

The server (`src/server/`), the screens (`screens/`) and the suites (`tests/`) belong to the app and link every
module. A module that includes another module's header does not compile, and neither does one that includes a shared
module it does not use (`USES` names the shared modules each module links); the `lims.module_boundary.*` tests build
such an include and pass only when the compiler refuses it, beside a control that must build.

## Resolved design decisions

Recorded as they are taken, per the [`LADDER.md`](../LADDER.md) discipline
rule. §1–§7 are all built, with model tests under [`tests/`](tests) and
UI documents under [`screens/`](screens).

### 1. Analysis identity and analysis version are separate tables (§1)

`lims_analyses` holds the identity; `lims_analysis_versions` holds
everything a revision can change (unit, precision, spec range, LOD/UDL).
Version rows are **append-only**: `ReviseAnalysis` inserts N+1 and never
updates N. A result names a *version*, never an analysis. This is what makes
"an old result stays bound to the definition it was captured under" a
property of the data rather than a convention the code has to keep
remembering.

### 2. `UnitTraits::relations` spells out ng/L → mg/L directly (§1)

`Quantity`'s `convert` composes a path through the relation graph (BFS,
`detail::conversionRatio`), but `unitAlternatives()` — the source of the
schema's `x-unitAlternatives` — reports **direct neighbours only**. Leaving
the ng/L → mg/L edge to compose out of ng/L → µg/L → mg/L would keep the C++
conversion working while the generated form silently stopped offering ng/L
as an entry unit. The redundant-looking edge is load-bearing, and
`test_result_entry.cpp` guards it.

### 3. Every lifecycle edge is its own action type (§2)

Not a single `TransitionSample{target}`. A journal entry that cannot name
the operation is not an audit record. The guard itself is a free
`constexpr` function, `isLegalTransition(from, to)`, so the whole 6×6 matrix
is exhaustively testable with no database in the picture.

Self-edges are **illegal**: absorbing a repeated `ReceiveSample` as a no-op
would journal a transition that did not happen. `Published` and `Rejected`
are terminal. `ToBeVerified` goes forward to `Published` or back to
`InProgress` — a worked sample has results, and rejecting it outright would
discard them silently.

### 4. Refused transitions are journaled; unauthenticated ones are not (§2)

"Who tried to publish an unverified sample" is precisely the question a
21 CFR Part 11-style trail exists to answer, so a rejection appends an entry
with `Outcome::Failed` and the exception text. The single exception is
`EmptyPrincipalError`, checked *before* the recording block: an attempt with
no authenticated principal must produce no entry at all, because an audit
entry naming nobody is the failure mode this README's own "Expected strain
points" calls disqualifying. Both halves are tested and both fail if the
ordering is swapped.
Once refusals are the framework guard's, the sample's trail keeps this through `SampleModel::onGuardRefused` (decision 41).

### 5. The base version moves with **every** content change (§2, §3)

`lims_samples.version` is bumped by each transition *and* by each captured
result, inside the same transaction as the change itself. It is the value
§7's offline updates will target; a reader that could observe a new state at
an old version would have lost the property conflict detection depends on
before that code is written.

### 6. `ResultValue` is `exactlyOneOf(value, qualifier)` (§3)

The forms palette has no sum types (closed by design). The encoding is two
fields and one rule:

```
exactlyOneOf(&CaptureConcentration::value, &CaptureConcentration::qualifier)
```

A reading engages `value` and leaves `qualifier` empty; a non-reading does
the reverse, with `qualifier` carrying `notMeasured` / `belowLOD` /
`aboveUDL`. `exactlyOneOf` makes "0.5 mg/L, and also below the detection
limit" unrepresentable rather than merely discouraged, and one declaration
drives both sides: the renderer reads it from `x-rules`, the server re-runs
the same compiled rule list because `validate()` calls `allRulesSatisfied`.

The three "no number" meanings are three distinct strings in one `Choice`,
not one "empty" flag, which is what makes the required distinguishability
mechanical. `test_result_entry.cpp` proves it pairwise-distinct through the
wire codec, through a `LogEntry` line round trip, and through an offline
queue payload.

Decoding a qualifier code is **fail-closed**: an unknown code is rejected,
never resolved to `notMeasured`. Defaulting would turn "this client speaks a
dialect we do not know" into the lab asserting it never looked — a
fabricated claim rather than a parse failure.

### 7. Over-precise readings are rejected, not retagged (§3, review D1)

`x-decimalPlaces` "enforcement" could round the value, be advisory, or reject
an over-precise submission. The framework rounds: `reconcileDeclaredPrecision`
re-rounds on its wire dispatch paths, so storage and display agree there.

A reading finer than the method supports is a claim about the instrument, so
rounding it would record a measurement the analyst never made, and storing it
unrounded would put a number in the database that no display of it ever shows.
Either way storage and display disagree, which is disqualifying in a LIMS, so
this rung rejects the payload.

The precision it rejects against is the **analysis version's**, not the
compiled `Quantity<mg_per_L, 3>`'s. That is expressed as a
`morph::forms::InstanceConstraints` rather than a
hand-written check: the same declaration that decorated the served form's
`x-decimalPlaces` reports `precisionExceeded` here, so the number the
operator's renderer honoured and the number the server enforces are one
number. The check itself is still exact and overflow-free — `Rational` keeps
`gcd(num, den) == 1`, so a value is representable at `d` decimals exactly
when `den` divides `10^d`.

### 8. The action's unit is compile-time, so the definition's unit is checked (§3)

`CaptureConcentration::value` is a `Quantity<LimsUnit::mg_per_L, 3>`; the
only way it can be wrong about its unit is if the analysis version it names
is denominated in something else. The model checks
`version.canonicalUnit == Concentration::unitMeta().id` and refuses
otherwise — storing an amps reading in the mg/L column would be undetectable
afterwards.

### 9. Re-capturing one analysis version replaces its answer (§3)

A result is the lab's current answer for one analysis on one sample; two
live rows would make "the sample's results" ambiguous. The superseded value
is not lost — the journal holds every capture, which is exactly where a
21 CFR-style trail expects to find it.

### 10. Values are version-bound; structure is not (§4, review D4)

`GetAnalysisSchema{versionId}` serves the result-entry form for one version:
the compiled `CaptureConcentration` schema with that version's own precision
and specification range written into the framework's own keys
(`x-decimalPlaces`, `x-minimum`, `x-maximum`) via
`morph::forms::InstanceConstraints`, plus its detection limits as the
app-private `x-limitOfDetection` / `x-upperDetectionLimit`. The document
carries `x-instanceConstraints: ["value"]`, naming which keys came from the
row rather than from the compiled type. Revising an analysis leaves the old
version's served form byte-identical, which is the ODK property the README
asks for.

**Not a second key.** Serving the per-version precision as
`x-versionDecimalPlaces` beside the framework's `x-decimalPlaces` -- the shape
this needs without a framework seam, since overwriting the framework's key would
advertise a promise no code kept -- is two keys for one concept, with no way for
a renderer to know which to believe, and worse than either alone. The framework's
seam is what avoids it: one declaration both decorates the schema and checks the
submitted reading, so the advertised number and the enforced one cannot drift
apart.

The form's *shape* is still compiled and therefore identical for every
version: the `required` array and the `x-rules` list come from
`CaptureConcentration`, so a version wanting an extra field or a different
rule still cannot be served without recompiling. That boundary is unchanged,
and it is what runtime custom fields run into head-on.

`GetAnalysisSchema` **refuses** a version whose canonical unit has no
compiled result-entry action, rather than serving the mg/L form for an amps
analysis.

### 11. Replay is a dispatched action; neither half of the round trip uses a framework seam (§7)

**Corrected after the backend-mode matrix was written.** The classification
logic — base-version comparison, conflict flagging, at-most-once — lives in
`SampleModel::execute(QueuedCapture)`, a registered action. The *supported*
replay path is therefore a **re-dispatch**: a reconnecting client drains its
own queue and sends each item as an ordinary action through its authenticated
`Bridge`. `test_backend_matrix.cpp` runs that across all three deployment
modes.

`SampleModel::onBackendChanged()` is also implemented, and it is what
`docs/spec/offline/offline.md` names as the seam for exactly this. It cannot
be the primary path here: `switchBackend` *posts* the call onto the model's
own strand, where `session::current()` is null, so every queued item is
refused for want of a principal. A lab reading replayed with no identified
author is what this README calls disqualifying, so failing closed is right —
but it does mean the framework's own replay seam cannot carry an
authenticated replay. `docs/spec/offline/offline.md`'s "Conflict resolution on
replay" says so. It is only visible when replay is driven through
`switchBackend` rather than by calling the hook directly: the §7 suite's own
helper calls it from a thread that has a session installed, which the framework
never does.

The write half could not use a framework seam either: there is no
enqueue-on-failure hook, and the machine that must make the decision (a
disconnected field client) has no model on it at all.
`lab/include/lims/lab/offline/field_outbox.hpp` is the app-layer answer, and it is
app-layer by design rather than by omission: `IMPLEMENTATION.md` rule 1
carries a named carve-out for this seam, and `FieldOutbox` is the shape it
points at (`docs/spec/offline/offline.md`, "Disposition: app-layer by design").

So neither end of the offline round trip goes through a framework seam. That
is the honest summary of §7's framework story.

### 12. A conflict is a returned outcome, not a thrown error (§7)

`execute(QueuedCapture)` returns `ReplayOutcome::Conflicted` rather than
throwing. Throwing would abort the replay of every later item in the queue
and lose the very flag the run exists to raise. `IMPLEMENTATION.md`'s "never
encode failure as a magic value in a result DTO" is about *failures*; a
stale-base update is a legitimate business outcome that a human must see, so
it is an enumerator of the result.

Genuine errors still throw: an envelope that does not validate, an author who
is not the authenticated principal, a sample or analysis version that does not
exist.

### 13. Replay runs as the operator who captured the reading (§7)

`QueuedCapture::capturedBy` must equal the authenticated principal, or replay
refuses with `Forbidden`. A queued reading is replayed *as* the operator who
took it and nobody else — in a 21 CFR Part 11-style trail the author of a
reading is not a field a client may assert freely. `ApplyAnyway` resolution
keeps that attribution: the stored result names the field operator, the
conflict row names the resolver, and the journal has both.

### 14. Conflict reasons are ordered most-specific-first (§7)

A sample that has left `InProgress` has also moved on in version, so both
`LifecycleClosed` and `StaleBase` are true. The flag says `LifecycleClosed`,
because "somebody submitted this for verification while you were away" is a
more actionable thing to tell a human than "your base was stale".

### 15. At-most-once is enforced by the consumer, in a durable table (§7)

`lims_replayed_ops` records every operation key this server has *decided* —
applied **or** flagged — so a redelivery is skipped rather than acted on
twice. Without it, a second delivery would bump the version again and then
start flagging the client's own later updates as stale.

This is where `docs/spec/offline/offline.md` puts the enforcement ("the queue
… never interprets, requires, or enforces uniqueness on it — enforcement is
the replay consumer's job"), and it is also the only way to be correct on all
three shipped queues, which disagree about whether they dedup at enqueue
time.

The operation key is a minted random 128-bit id, per the spec's own
recommendation. A counter was tried first and was wrong: `FieldOutbox` holds
it in memory, so a device switched off at the end of a shift restarts the
count at zero and mints keys colliding with genuinely different earlier
edits — replay would then silently *skip* a real reading. The rung's own
self-conflict test caught it.

### 16. Four eyes is two rules, enforced in two places (§6)

The verifier must **hold the role** and must **not be the analyst who
captured the reading**. Only the first is a type-level fact, so only the first
can be checked before dispatch: `lims::auth::LimsAuthorizer` does it at the
`RemoteServer` edge, and `SampleModel` re-does it on every dispatch path
(because no authorizer runs in `Local` mode at all), checking the role at the
sample's site; decision 25 declares both rules. The second is a row-level
fact `IAuthorizer` structurally cannot express — it is handed the model and
action type ids and the caller's session, never the result — so it lives only
in the model. Neither check stands in for the other, and both are tested.

Roles are **not hierarchical**: a supervisor who must also verify is granted
`Verifier` explicitly. An implicit hierarchy is how somebody ends up being the
second pair of eyes on their own work without anyone deciding they should be.

`LimsAuthorizer` derives from `SigningAuthorizer` rather than
`AllowAllAuthorizer` because a role gate needs an
authenticated principal: a non-authenticating authorizer makes `RemoteServer`
*clear* `Context::principal` before dispatch, leaving nothing to key on. Roles
come from the `org_role_assignments` table, not the token's `roles` claim — a token
lives for its expiry, so a role revoked mid-shift would keep working until it
aged out.

**The bootstrap carve-out.** A lab with no supervisor cannot appoint its
first one, so the first `AssignRole` is allowed whoever makes it. The exception
closes the instant any supervisor exists and the assignment is journaled like every
other, so it is visible in the journal rather than a back door.
`LimsAuthorizer` deliberately does *not* mirror the carve-out — duplicating a
security exception is how the two copies drift — which means the very first
assignment must be made locally, never remotely against an empty lab.

**Publishing requires verification.** A four-eyes control nothing depends on
is theatre, so `PublishSample` refuses while any captured result is
unverified.

### 17. The audit trail is reconstructed from the journal, and only the journal (§6)

`execute(GetAuditTrail)` reads the attached action log and opens no
`DataMapper` at all. That is what makes the definition of done — "every state
a sample was ever in is reconstructible from the journal alone" — a claim the
method can support rather than assert, and the test asserts it the only honest
way: it deletes every row the sample has and reconstructs anyway.

An entry this build cannot interpret becomes an `AuditStepKind::Unreadable`
step, **never a skipped one**. Skipping is the tempting implementation and the
wrong one: a trail that quietly omits what it could not read looks complete,
so nobody discovers the omission.

**What that does not cover, stated plainly.** `Unreadable` catches an unknown
action id and a result that does not parse. It cannot catch a payload that
parses into something *else* — a renamed field decodes to a default, silently,
so a trail reconstructed across a rename is confidently wrong rather than
visibly incomplete. The framework's answer to that is
`journal::replay()`, which stamps every entry with a
payload-shape fingerprint and refuses to replay across a mismatch instead of
degrading to defaults (`docs/spec/journal/journal.md`). This rung's own
reconstruction above does not go through `journal::replay()` — it decodes
each entry's stored result with `ActionTraits<X>::resultFromJson` directly —
so it still has the gap the framework itself no longer has; adopting
`journal::replay()`'s fingerprint check here is unmade work, not an unmade
decision.

### 18. Conditional logic is declared once and evaluated twice, and this rung proves it (§5)

`CaptureConcentration` gains the README's own example: a dilution factor
required, and shown, only when the preparation says the aliquot was diluted.
Both rules are declared — `requiredWhen` **and** `visibleWhen`, over the same
`equals(dilution, "diluted")` condition — because neither implies the other,
which is the framework's stated contract rather than an oversight.

**Clear-on-hide: decided as "do not".** A hidden field's draft value still
travels; the framework says so and this rung does not fight it. Instead the
*server* ignores a dilution factor whose preparation says `neat`, so an
operator who selects `diluted`, types a factor, then switches back to `neat`
gets 2.4 mg/L rather than 24 — and gets it whether or not their renderer
bothered to clear the field. Clearing client-side would have made the outcome
depend on renderer behaviour the server cannot verify.

**The factor is load-bearing.** The model multiplies the reading by it,
exactly (`Rational`, never a `double`), so a mis-declared dilution changes the
reported concentration. A conditional field nothing depends on would test the
rule vocabulary and nothing else.

`requiredWhen` can insist a field is filled in; it cannot insist the number
means anything, so the model separately refuses a factor of zero or less, and
fail-closes on an unknown preparation code exactly as it does for an unknown
qualifier code.

**The parity suite.** `test_conditional_logic.cpp` evaluates the *served*
`x-rules` JSON with a generic, data-driven evaluator — the one a client outside
morph has to write — and asserts it agrees with the compiled `allRulesSatisfied`
across all 24 points of the rule state space, with the matrix asserted to
contain both verdicts so a client that always says yes could not pass. It also
pins the two behaviours D8 names: `equals` is **not** vacuous on an unengaged
field (unlike the comparison kinds), and an unrecognised rule kind **fails
closed on evaluation** while **deferring on enforcement** — the client does not
claim the rule holds, but still submits, because a client that blocked on an
unknown rule could not talk to a newer server at all.

That evaluator is the third implementation of one closed vocabulary the
framework owns; the shared corpus is what keeps the three honest.

### 19. `WorksheetModel` is not built, and the model list is corrected (§ model list)

A worksheet, in SENAITE's sense, groups analyses drawn from *several* samples
so one analyst can run them together — twenty nitrate determinations from
twenty samples on one plate. It is a work-organisation unit, not a data one.

It is not built, and the "What to implement" list above is corrected rather
than left carrying an unfulfilled promise. The reasoning, so a later reader
can disagree with it on the merits:

**Nothing in the rung's definition of done needs it.** The three DoD items are
the InvenTree unit flow, the offline conflict demo, and the audit trail; a
worksheet appears in none of them.

**It would exercise no morph surface this rung has not already stressed.**
Every subsystem the README's own "morph subsystems exercised" list names —
unit algebra, schema-driven forms at depth, shared sample instances, the
offline queue's conflict semantics, role-gated transitions, the journal as
audit — is covered without it.

**Its one genuinely interesting property is neutralised by a decision this
rung already took.** A worksheet writes results for samples whose own
`SampleModel` instances may be live, which is exactly where the
cross-*instance* staleness hazard lives: a model that caches rows does not see
another instance's writes to them. It does not arise here: this rung's models cache nothing
but the id they are attached to and re-read the store on every call, so a
second writer is visible immediately. Building a worksheet to demonstrate a
hazard the design already forecloses would demonstrate nothing.

**The one gap it would re-hit is already filed.** A batch assignment
(`vector<SampleAnalysis>`) is an array-of-objects field, which the forms engine
renders as an `ObjectArray`. Building one costs a model and a table and
produces no new finding.

**What would change the answer.** A worksheet becomes worth building the day
this rung needs an operation that is *atomic across several samples* — one
transaction covering rows owned by several keyed instances. That is a real
framework question (morph serialises per instance, not across instances) and
none of §2–§7 raised it. If this rung grows a feature that needs
cross-instance atomicity, the worksheet is the natural place to put it, and this decision should be
revisited then rather than treated as settled.

## The client

lims' screens are UI documents served by the framework (spec 4), authored with the C++ builders in
[`screens/lims_screens.cpp`](screens/lims_screens.cpp), [`screens/org_screens.cpp`](screens/org_screens.cpp) and
[`screens/shell_screens.cpp`](screens/shell_screens.cpp):

- **`lims.register`** registers a client, then a sample for it, through mutations over a private
  instance of `SampleModel`, and opens the new sample's lifecycle.
- **`lims.lifecycle`** (`sampleId`) attaches the keyed `SampleModel` instance with `OpenSample` and
  shows the sample from a `GetSample` query that each transition's reply updates. Each of the four
  transitions is a serial mutation enabled only in the state that allows it.
- **`lims.results`** (`sampleId`) captures a concentration through a `form` node over
  `CaptureConcentration`, built from the schema the registry serves, lists the results with their
  exact decimals, verifies a result, and counts the offline conflicts.
- **`lims.sample`** (`sampleId?`) edits one sample through a private working copy held by its own
  `SampleModel` instance: `LoadSample` or `NewSample` fills it, and each section (header, sampling, and
  the optional turbidity and nitrate readings) is a `form` whose submit edits the copy and nothing else.
  `SaveSample` commits it. A refused save is a reply (`SaveError`), shown as one message per reason, not
  an error. The dilution series, with each step's recovery and its limit check, is computed by the
  model with exact decimals and shown through the `SeriesGrid` and `RecoveryCurve` host components,
  whose built-in fallbacks are what a client without them shows. A "choose project" dialog picks from
  `ListProjects`, which the table engine sorts, filters and pages. The screen's identity is its sample,
  and it is dirty while the working copy holds unsaved edits.

- **`lims.org.companies`** lists the companies and sites the viewer's roles reach and creates either through its
  action's form.
- **`lims.org.access`** lists the users and role assignments the viewer's roles reach, assigns a role through
  `AssignRole`'s form (the first assignment on a lab with no supervisor needs none) and revokes one per row.
- **`lims.login`** signs in, **`lims.ignition`** edits ignition tests (see [Chat](#chat)), and **`lims.about`** names
  the application and its version.

Each action declares what it changes beside its registration (`BRIDGE_REGISTER_EFFECTS` in
`lab/include/lims/lab/models/`): a transition updates its `Lims_Sample`, a capture changes `Lims_Result`, the sample-entry
actions change their instance's working copy, and `OpenSample` changes nothing. A reply refreshes the queries it
changed, so the screens declare no refreshes; `lims_bundle_loads_without_warnings` keeps it so.

A model's refusal reaches the screen as the mutation's own error. Every typed field is schema-driven:
the `x-rules` of `CaptureConcentration` run in the forms engine, not in hand-written UI code.

The screens target links morph and the rung's models only. Its tests run on the screen harness
([`screens/tests/`](screens/tests)), and the render smoke ([`screens/render_smoke/`](screens/render_smoke))
mounts every screen on Qt Quick offscreen. `morph_examples_client --app lims` runs the rung in
process over a local database (`--db`, default `lims.db`).


### 20. Model coverage is 99.60%, and measuring it found a real defect (§ coverage gate)

`codecov.yml` has one component per module (`lims_lab`, `lims_org`, `lims_ledger`, `lims_billing`), each scoped to
that module's model paths (`examples/lims/<m>/src/models/**` and `examples/lims/<m>/include/lims/<m>/models/**`) —
the paths `examples/IMPLEMENTATION.md` rule 5's bar names — with a target 0.5 points below the module's own coverage
as Codecov counts it (below). Inventory is Part C's and joins when Part C is measured; posting has no model.

Measured the way CI measures: the `clang-coverage` preset configured with `MORPH_LADDER_RUNGS=lims` (CI passes `all`;
the other rungs' binaries execute none of these sources), the whole tree built, and every test but the stress cases
run (`ctest --preset clang-coverage -LE stress`, 5186 tests, all passed, with `LLVM_PROFILE_FILE=%p.profraw` so that
each test process writes a profile of its own). The profile is a merge of runs, not of one clean run: the tests ran
in slices, the tests of a slice that timed out were run again, and the profiles of all of them were merged with
`llvm-profdata merge -sparse` (counters only add, so a rerun cannot lower a figure). The ledger-report tests were run
once more after the last test was added, and their profiles were merged into the earlier one. `scripts/coverage.sh`
then reports over all fifteen binaries in `coverage_objects.txt`. The line counts are llvm-cov's; the branch counts
are llvm-cov's per instantiation, so they are higher than the aggregated figure the branch gate reports.

Two figures describe each module, because llvm-cov and Codecov count differently. llvm-cov counts a line as covered
when it runs. Codecov, as `codecov.yml` documents for its core components, counts `hits / (hits + misses +
partials)`, where a line that runs but holds a branch arm never taken is a partial and not a hit. The Codecov figure
is computed from the `coverage.lcov` that CI uploads: a line with `DA` 0 is a miss, a line with `DA` above 0 and any
`BRDA` entry taken 0 times or `-` is a partial. It is a computation from the local file, not an observed Codecov
report. **The targets follow the Codecov figure**, because that is the number Codecov compares them with; each is 0.5
points below it, rounded down to one decimal, so that a small change which adds one partial line does not turn the
status red.

| Module | llvm-cov lines | llvm-cov branches | Codecov hits / misses / partials | Codecov | Target (project and patch) |
|---|---|---|---|---|---|
| lab | 1284/1299 = 98.85% | 336/354 | 1266 / 8 / 16 | 98.14% | 97.6% |
| org | 591/591 = 100.00% | 198/216 | 554 / 0 / 11 | 98.05% | 97.5% |
| ledger | 1144/1146 = 99.83% | 312/330 | 1092 / 0 / 14 | 98.73% | 98.2% |
| billing | 1750/1752 = 99.89% | 441/466 | 1580 / 0 / 20 | 98.75% | 98.2% |
| the four | 4769/4788 = 99.60% | 1287/1366 | | | |

llvm-cov warns `10020 functions have mismatched data` over the merged profile. The cause is inferred, not shown: the
warning is the one llvm-cov gives when functions from different binaries carry different counter layouts, which fits
fifteen binaries that instantiate the same inline and template functions differently; llvm-cov does not name the
functions, and none was identified. A control argues that no model function is among them: a profile written by
`ladder_lims_tests` and `ladder_lims_screen_tests` alone, each running one test, loads with no warning, and the
*totals* of instrumented lines and functions for all seventeen model files equal the merged run's, file for file. Equal
totals show that no model function is missing from the report. They do not show that no binary's counts for a model
function were discarded, which could only lower a figure. That control was run on an earlier revision and not
repeated on this one. The profile set was empty before the tests ran, so no stale profile is in the merge.

**The rule for what is left uncovered.** A line stays uncovered only if no caller can reach it. A caller, here, is
any of: an action through the bridge; a direct call to a handler (`execute`), which bypasses the scope guard and so
reaches every not-found arm a guard would have refused first; a call to a public function; a row the test writes,
changes or deletes below the model (the lims connection does not enforce foreign keys, so a dangling reference is a
one-statement setup); and a database that refuses a statement, which a trigger raising an error, or ignoring the row,
produces from the model's own real statement (`FailingStatements`, `SkippedStatements` and `ScopedTrigger` in
`tests/lims_test_support.hpp`; `isBusy` decides on the driver's native error code first, 5 or 6, and falls back to
the message, so a failure message containing "database is locked" is read as a busy database by that fallback. The
triggers raise `SQLITE_CONSTRAINT`, so the busy tests exercise the message fallback and not the code branch). Every
arm those reach has a test that asserts its behaviour. The same rule applies to every arm, whatever its kind (a
validation arm, a not-found arm, a stored enumerator out of range, a failed write that is not the lost race, a busy
database, an update that changes no row): none is exempted because it looks defensive.

What the rule leaves is the 8 lines below, each of which needs something the callers above cannot do: an input the
library generates or validates before the line, a branch with no other case to take, or a guard its only caller has
already satisfied. That each is unreachable is judged by reading the code, not shown by a test. llvm-cov counts 19
uncovered lines (4788 - 4769); the other 11 are lines that also run but hold a region never entered, such as the
row-id lambda of a table plan. Seven of the 11 were looked at and are such lambdas and one ternary; four were not
identified.

*lab*
- `analysis_catalog_model.cpp:93-94` malformed-JSON arm of `renderSchemaFor`; its input is `schemaJson<A>()`, which the
  library generates.
- `sample_entry.cpp:218-219` a working copy that does not encode; the encoder cannot fail on that type.
- `sample_model.cpp:612-613` the `default` arm of `checkValue`, which has no other kind to reach; `:717-718`
  `alreadyDecided`'s empty-key guard: the function is private and its one caller has already refused an empty key.

*ledger* has no uncovered line.

*billing* and *org* have none either.

The tests that cover the arms the rule reaches: not-found arms of the handlers by direct call (`RegisterSample`,
`SaveSample`, `CreateSite`, `RevokeRole`, `SetValueLimit`, `CreateAccount`, `OpenPeriod`, `BeginClosePeriod`,
`PostEntry`, `ReverseEntry`, `ClosePeriod`, `SetExchangeRate`, `CreatePriceList`, `SetPrice`, `DraftBillingRun`,
`RecordBillableLine`, `CreateInvoice`, `SubmitInvoice`, `ResolveConflict`, `VerifyResult`, a report on a company that
is gone, the price-list lookup of `storePrice`, which is public, `settingsOf` and `findInvoiceRecord` with an empty
id, `ListPendingApprovals` with no principal); a stored state, currency or side out of range for entries, periods,
rates, price lists, billing lines, invoices and runs; a company, sample, entry, line, run, invoice or analysis row
removed behind the model; and a write the database refuses (busy and not busy) for postings, rates, price lists,
billing settings, display names, billable lines, runs and the invoice posting's two ways; and a ledger report whose
read fails with a message the busy check matches. The overflow guard on a foreign gross, the posting date with no
rate, the December period's end, the price-list lookup of `storePrice` and the company lookup after the posting
update were each shown to fail their test when the guarded line is mutated (the last two by changing the refusal's
type, which the test asserts). The overflow guard's check reads `converted.value()`, so a removed guard fails as an
unexpected `bad_optional_access` and not through undefined behaviour. The other tests assert the refusal's type,
which a removed check would change to success or to another error; that is reasoning, not a run.

Measuring rather than assuming was worth it twice. The first measurement came in at 93.27%, and the gap was not
padding: `AnalysisCatalogModel::attachActionLog` had no caller at all, so the catalogue's entire journaling path was
unverified — and the audit trail's `VerifyResult` branch was **dead**, because verifications were journaled under an
*empty* entity key. That was a real defect rather than a coverage artifact: a sample's audit trail silently omitted
the second pair of eyes, which is the one thing a four-eyes record exists to show. Fixed by rekeying the journal to
the result's own sample (same for conflict resolutions), and pinned by its own test.

### 21. lims is built from modules, and the boundary is a link boundary

Each module is a library whose include path holds its own headers and the shared modules' only, so a module that
includes another module's header fails to compile rather than drawing a lint finding. ERP modules are written by
different teams, and the property under test is whether morph lets them cooperate without knowing each other; a
boundary that only a reviewer enforces would not test it. All modules keep the `lims` namespace and every action id,
record name, table and migration they had: the split changed where code lives, not what it does, and the suites ran
unchanged apart from their include lines. `posting`, the second shared module the design names, is added with the
first module that posts.

The boundary is deliberately a header boundary and not a data boundary. Four couplings are accepted and stated here
so they are not mistaken for leaks:

- lab's schema uses org's `SiteRecord` table name for the foreign key from `lims_samples.site_id`, because a foreign
  key names its target table and org owns the table;
- the one-time role migration writes `org_role_assignments` by raw SQL from lab's migrations, because it moves lab's
  own `lims_operators` rows into org's table and Lightweight's builder cannot copy rows;
- org's `db/` headers are on every module's include path, since a module that names an org table needs its record;
- migrations from different modules are ordered by their global timestamps, so a new module's migrations must carry
  timestamps after those of every migration they depend on.

### 22. Companies and sites live in org, and every sample is at a site

A company has a base currency and a fiscal-year start; a site belongs to one company. The first org migration seeds
one company and one site, because every record that existed before companies needs one to belong to, and the lab
migration that adds `lims_samples.site_id` puts every existing sample at the seeded site.

The site is on the sample, and on nothing hanging off it: results, verifications, conflicts and the entry record reach
their site through their sample, so a second copy of the site could only disagree with the first. Clients and
analysis definitions are reference data the whole lab shares and are not at a site; billing gives clients their
company when it needs to bill them. Ignition tests are the chat's proof and sit outside the sample workflow, so they
are not at a site either; a lab that needs them per site changes this.

A registration names its site, and a missing site is a validation error, not a default: a sample registered nowhere
would be visible to nobody once lists are scoped. Sample entry refuses a save without one as `noSite`, a reply like
its other refusals.

### 23. A role is held in a scope: a company or a site

A role assignment is `(principal, role, scope)`, kept by `lims/org` in `org_role_assignments`, and made with
`OrgModel`'s `AssignRole` and `RevokeRole`. A role held at a company holds at every site of the company; a role held
at a site holds there only. Roles themselves stay non-hierarchical (decision 16): the scope is the only thing that
nests. Grants made before scopes existed were for the whole lab, so the migration moves them to the seeded company.

The bootstrap carve-out moves with the action: the first assignment on a lab with no supervisor anywhere is allowed,
and the carve-out closes as soon as any supervisor exists. Revoking a company's last supervisor assignment is refused
(decision 24).

A local client starts on a fresh database with no assignments, and every write on a sample needs a role, so
`lims::screens::prepareLocal(user)` appoints the local user (`--user`) Supervisor at the seeded company by dispatching
the ordinary bootstrap `AssignRole` as that user, through a bridge over a local backend that carries the user's
session. It applies only while the lab has no supervisor; once one exists, roles are assigned as for any lab and
`prepareLocal` leaves them alone. The appointment is a dispatched action like any other, so it appears in the audit
trail as an `AssignRole` entry whose principal is the local user, who is also the assignment's maker.

Assignments are not a sample's history, so a sample's audit trail no longer shows them. `OrgModel` is journaled by
the framework's dispatcher, which records every loggable action it runs, and `AssignRole` and `RevokeRole` are
loggable: a successful assignment is an `Outcome::Succeeded` entry naming the caller, and a refused one (a model
refusal such as `Forbidden` or `NotFound`) is an `Outcome::Failed` entry with the exception text. Only a call that
reaches the dispatcher is journaled: `OrgModel::execute` called directly records nothing, and the lists
(`Loggable::No`) are never recorded. A `GrantRole` entry an older build wrote into a sample's journal reconstructs as
an `Unreadable` step, as any entry this build cannot interpret does (decision 17).

An assignment is decided before anything is looked up. A caller who holds `Supervisor` in no scope is refused with
`Forbidden` whether or not the scope or the assignment it names exists, so it cannot probe which ids exist; a
supervisor naming a scope that does not exist gets `NotFound`.

### 24. A company's administration is seeded by its creator and is never left empty

Roles are not hierarchical (decision 16) and nothing sits above a company, so the only people who can assign roles at
a company are its own supervisors. A company created with none could never be given a role again, and a company that
loses its last one is in the same state.

`CreateCompany` therefore appoints the calling principal `Supervisor` at the new company, in the same transaction as
the company's row: either both exist or neither does. `RevokeRole` refuses to remove a company's last `Supervisor`
assignment at that company's scope, however many supervisors exist elsewhere. A supervisor at one of the company's
sites does not count: a site role cannot administer the company scope, so it would leave the company's administration
empty all the same.

Two rules look across companies. The bootstrap carve-out applies while no `Supervisor` exists anywhere, and
`RevokeRole` refuses to remove the last `Supervisor` assignment anywhere, whatever its scope: revoking
it would reopen the bootstrap carve-out to whoever acted next.

### 25. Authorization is declared per action and checked in the model (hypothesis 6, first instance)

An action's authorization is declared once, beside its registration, by the module that owns it
(`lims::Authorization<Action>`): the role it needs, the scope its payload names, an optional value limit, and an
optional separation-of-duties pair. Capture and verify are the first declared pair: verifying a reading needs the
verifier role at the sample's site (a role at the site's company holds there), and the verifier must not be the analyst
who captured it. `lims::requireAuthorized` checks a declaration inside the model, on every dispatch path; the server
edge checks only that the principal holds the declared role somewhere, from a table the app composes from every
module's declarations (`lims::app::declaredRequirements`).

`CreateCompany` declares `Supervisor` in any scope, because a new company has no scope yet, and is refused while no
supervisor exists anywhere, so the bootstrap `AssignRole` stays the first administrative act. A supervisor at only a
site may therefore create a company; that is intended, since the rule is "a Supervisor somewhere". `CreateSite`
declares `Supervisor` at the site's company.

Every write on a sample declares that the caller holds some role, whichever, at the sample's site (a role at the
site's company counts): `RegisterSample` at the site its payload names, the lifecycle transitions,
`CaptureConcentration` and `DeleteSample` at the site of the sample the handler is attached to, `QueuedCapture` at the
site of the sample it names, `ResolveConflict` at the site of the sample the conflict belongs to, and `SaveSample` at
the site its header names and, when it updates a stored sample, at the site that sample is stored at, so moving a
sample needs a role at both sites. A principal of another company is refused on all of them. `QueuedCapture` replays
as the operator who captured the reading (decision 13), so the check applies to that operator at replay time: an
operator who has lost their role at the site is refused a new operation when the queue reaches the server, whatever
role they held when they took the reading, while a redelivery of an operation already decided still answers
`Skipped`.

Every scoped lab write follows the order decision 23 gives role assignments, one rule for the mechanism: a caller who
holds no role anywhere is refused with `Forbidden` before anything is looked up; a site, sample or conflict that does
not exist is `NotFound`; a role held only at another site is `Forbidden`. `LoadSample` stays a read. The remaining
sample-entry sections and ignition tests are open, listed in `lims::app::openMutatingActions`; ignition tests belong
to no site (decision 22).

**Hypothesis 6 (authorization cannot see the payload) is confirmed for this instance.**
`IAuthorizer::authorize(ctx, modelType, actionType)` decides before the payload is decoded: its signature
(`include/morph/session/session.hpp`) takes the session context and the two ids, never the payload. The scope (the result's sample's
site), the pair (who captured the result) and any value limit are facts about rows the payload names, so they can only
be checked where the payload is decoded and the rows are readable: in the model, by `requireAuthorized`. Measured in
`tests/test_declared_authorization.cpp`: a verifier whose role is at another site of the same company is allowed by
`LimsAuthorizer` and refused by the model in `Local`, `LocalSingleThread` and `Socket` mode alike, and a verifier at
the sample's company goes through the same edge and the same model.

This is instance 1 of 2; with billing's approval pairs and value limit as the second, the check is the framework's action guard (decision 41).

### 26. A list shows only what the caller's scopes reach

`ListSamples`, `ListCompanies`, `ListSites`, `ListRoleAssignments` and `ListUsers` answer only records in scopes where
the caller holds a role: a role at a company reaches the company and all its sites, a role at a site reaches that
site and, through it, its company, including the company's own role assignments, so a site's staff can see who
supervises their company. A principal with no role, and an unauthenticated call, sees nothing. A company's creator is
assigned `Supervisor` at it in the same transaction, since a company nobody holds a role in would be listed to nobody.

`ListAnalyses`, `ListProjects` and `ListIgnitionTests` list unscoped reference data and are deliberately not
filtered: an analysis, a project and an ignition test belong to no company or site, so there is no scope to filter
by, and every authenticated caller needs them to enter a sample.

Reading one record by id (`OpenSample`, `GetSample`, the per-sample lists) is not scope-filtered in Part A: those are
not list queries, and an action that changes a record is authorized by its declaration (decision 25). Which records'
*changes* reach a principal of another company is hypothesis 7, measured with billing.

**Finding: a shared module's action cannot declare effects on another module's records.** Assigning or revoking a
role changes which samples a principal sees, so `AssignRole` changes the rows `ListSamples` answers. But `AssignRole`
belongs to `org`, which cannot name lab's `SampleView`, and a second `BRIDGE_REGISTER_EFFECTS` for the same action
from `app` is refused as "declares different effects in two registrations". `BRIDGE_ADD_EFFECTS` from `app` is the
way to declare it (decision 39). Until it does, a screen listing samples does not refresh when its viewer's roles
change; it refreshes on the next sample change or reload. Registering `SampleView` as
derived from the role-assignment record would give the same refresh, but the registry refuses a derived record that has
a key (`include/morph/core/effects.hpp`, the "is derived from other records but has a key" check), and `SampleView`
has one. Inferred from reading `include/morph/core/effects.hpp` (`addEffects`, the two-declarations check, and the
derived-record check); not reproduced on a screen, because no Part A screen lists samples. A second module needing the
same (billing's lines on a role change) makes it a framework gap to file against `include/morph`.

### 27. The organisation is administered from two screens

`lims.org.companies` lists the companies and sites the viewer can see and creates either; `lims.org.access` lists
the users and role assignments the viewer can see, assigns a role and revokes one. Every form is its action's schema
and every list refreshes from the declared effects of the action that changed it, so neither screen says what to
refresh. A user is a principal holding an assignment: lims keeps no user store, and whoever signs in is a principal.
A refused revoke (the last supervisor's) shows its reason in words. The screens are functional, not finished; the
production GUI rebuilds them against the org mockups.

### 28. Money is one unit whose currency is a field beside it

An amount is `lims::Amount`, a `Quantity` over the single `ErpUnit::money` unit and an exact `Rational`, and its
currency is a `CurrencyCode` field on the same record. A unit per currency would let the type refuse adding yen to
euros, but a `Quantity`'s unit is a template argument, and the currency of a price list, an invoice or a ledger line
is known only from its row. So the models check what the type cannot: amounts they combine share a currency, and an
amount fits its currency's minor unit (JPY has none). Posters round with `lims::roundToCurrency`, half away from zero
— half-up for the positive amounts they round. Totals are summed with `lims::ExactSum`, which refuses an overflow
instead of saturating, over `Rational` values rather than `Quantity` ones, because a `Quantity` records a provenance
node per addition while `MORPH_QUANTITY_PROVENANCE` is 1 (the default). The ids billing refers to (client, sample,
analysis, result) moved from lab to org, unchanged on the wire and in the journal.

### 29. An approver's roles and ceiling are set by someone else, and a limit is confidential

Separation of duties starts before an invoice: a principal who could grant themselves `InvoiceApprover` or raise
their own value limit would hold a ceiling nobody else chose. `AssignRole` and `SetValueLimit` therefore refuse a
caller who is the subject of the action, with `Forbidden`, after the role check and before any write. It is a declared
rule beside the others (`notOnSelf` and `subjectOf` in `lims::Authorization`), judged by `requireAuthorized` in the
model. The edge sees no payload, so it cannot judge it; the model's check is the authoritative one.

Two self-assignments remain by design, and neither goes through the declared rule: the bootstrap `AssignRole` on a lab
with no supervisor anywhere (decision 23), including `prepareLocal`'s appointment of the local user, and the
appointment of a company's creator as its first supervisor by `CreateCompany` (decision 24).

A value limit is one row per principal, company and role, kept by a unique index on `(principal, company_id, role)`;
`SetValueLimit` updates the row when there is one and inserts otherwise. `ListValueLimits` returns a limit only to the
supervisors of its company and to the principal it belongs to, not to every holder of a role there.

### 30. The ledger validates and never rounds, and its totals are exact or refused (hypothesis 8, first instance)

A journal entry is recorded only if it has two or more lines whose debits equal their credits in the transaction
currency and in company currency, each amount a whole number of its currency's minor units (`lims::entryProblem`).
The ledger rounds nothing: a poster converts and rounds, half-up, line by line, and adds an explicit rounding line
where that leaves a difference. A posting is recorded once per company and source key through an `IReplayLedger` over
`ledger_posting_sources`, in the entry's own transaction, so a retry answers the first entry. Entries are immutable
once posted; a correction is a posted reversal naming the original. A period is open, closing (no new drafts;
postings and posting of existing drafts continue) or closed (nothing more is recorded; each account's totals are
frozen in `ledger_period_balances`), and closes only with no draft left in it. An exchange rate is entered per
company and currency pair from an instant (a unique index keeps one rate per pair and instant); the rate on a date is
the latest one starting on or before it, and a foreign-currency posting must state exactly that rate.

The reports (`LedgerReportModel`: trial balance, account balance as of an instant, account ledger over a range) total
posted entries only, in company currency, with `ExactSum`. A closed period that lies wholly inside the range
contributes its frozen per-account totals instead of its lines; a period the range ends inside is totalled from its
lines. A total, a balance or a running balance that does not fit `int64` is `OutOfRange`.

**Hypothesis 8, first half (magnitude): refuted for the summation.** Measured by `Stress: Hypothesis 8: ...` in
`tests/test_ledger_reports.cpp`, on the `linux-everything` Release build (clang), one run:

- 10^7 lines of pseudo-random size up to 10^9 minor units each (total 4,708,027,407,079,500 minor units, inside
  `int64`) summed through `lims::ExactSum` (`checkedAdd`) in 780 ms; every `add` reported success and the total equals
  the independently accumulated `int64` sum exactly.
- Two values of 5 * 10^18 under `ExactSum`: the first `add` succeeds, the second returns `false` and leaves the total
  unchanged.
- The same two values under `operator+` answer `9223372036854775807/1` (`INT64_MAX`) with no signal to the caller: the
  hypothesis' premise about `Rational` is true, so exactness depends on every lims total using `ExactSum`, which the
  reports and the ledger do and which nothing in morph enforces.
- A trial balance over two such postings throws `OutOfRange` instead of answering a number, both when one account's
  total does not fit and when every account fits and the company's total does not; the same holds for an account
  balance and for an account ledger's running balance.

The design's hypothesis-8 condition is met for two things: the summation step (the 10^7-line `ExactSum` case above) and
the refusal of an over-range total through the real reports. The 10^7 in-memory loop alone would also pass with plain
`operator+`, because its totals stay near 5 * 10^15; the over-range control is what distinguishes checked from unchecked
arithmetic.

The trial balance through the database was measured separately by `Stress: Hypothesis 10: ...` (same file), on the
same build: 1,000 entries of 200 lines each (2 * 10^5 lines of up to 10^9 minor units, total 47,076,604,421,980 minor
units) posted through `LedgerModel::record`, then `TrialBalance` through `LedgerReportModel`. The totals equal the
independently accumulated sum exactly. Posting took 68,135 ms and the trial balance 216 ms. Extrapolated linearly to
10^7 lines, the trial balance is about 11 s (inferred, not measured: it assumes the report's cost per line stays
constant and that 10^7 lines fit in memory). What limits it is not the summation but that the report loads every posted
line into memory with one query per posted entry (`postedLines`); that is hypothesis 10's subject, and the design states
the 10^7-line trial balance as part of it. Posting dominates the case's time (every posting is its own durable
transaction), which is why it posts few large entries and not 10^5 small ones: 50,000 two-line entries did not finish
in 590 s. On the `gcc-debug` build (the nightly's configuration) the 10^7 summation took 2,091 ms and the database case
92 s (posting 91,275 ms, trial balance 653 ms). Not measured: other hardware.

The two stress cases carry the ctest label `stress` and a 600 s limit (the rung's other tests have 120 s; the database case
needs 92 s on Debug, too near that for a loaded runner). A local `ctest -L ladder-lims` and a direct run
of the binary include them; CI's ladder legs and its coverage leg leave them out, and `nightly-slow-checks.yml` (Debug,
every test) runs them.

`ctest -L ladder-lims` needs two more executables than the rung's test, screen, render-smoke, server and client targets:
`lims_cross_module_effects_accepted` and `lims_cross_module_effects_control`, the probes behind the two
`lims.cross_module_effects.*` tests. Build them (or the whole tree) before the run, or those two tests report "Not
Run".

**Exchange rates are facts entered by hand.** A rate for each direction of a pair is its own row, entered separately;
the opposite direction is never derived as a reciprocal. A rate is not edited: a correction is a new rate with a later
start.

**One transaction currency per entry.** An entry carries one transaction currency, and balances in it and in company
currency. The design allows an entry to "sum to zero per transaction currency", which admits one entry mixing
several; lims's posters each post one document in one currency (an invoice in its client's, a receipt in its
supplier's), and a single currency per entry keeps the rate one fact of the entry rather than one per line, so
`PostingRequest` carries one `currency` and one `rate` and `entryProblem` checks that one. A document in several
currencies would post one entry per currency; nothing in Parts B and C produces one.

### 31. A price is read from the list in force, and a new list replaces the old one whole

A client is billed at a company in the currency it is registered with there (`RegisterBillingClient`); lims's client
record has no company or currency, since clients are reference data the whole lab shares (decision 22). A price list
belongs to a company, has a currency and a date it applies from; the list in force on a date is the latest that
applies by then, in the client's currency. In it, the client's own price for the analysis wins over the list's. A list
in force with no price for an analysis prices nothing: an older list is never consulted, so retiring a price is
making a list without it. A company has one list per currency and start, one price per list, analysis and client
(the list's own price is stored with client 0, since a NULL would be distinct from every other NULL in a unique
index), and one registration per client and company; each is a unique index, and a concurrent insert that loses the
race to it is answered as a `Conflict`, like the lookup that precedes it. A company's billing settings (its
receivable, revenue, tax and rounding account codes, its flat tax rate from 0 to 1 with at most six decimals, how many
hours an approval may wait, 1 to 720, and the day of the month the billing run drafts invoices, 1 to 28 so that every
month has it) are a supervisor's; setting them again replaces them. The account codes are text: billing does not read
the ledger's chart, and the ledger refuses a posting that names a code it lacks. A list stays open to new prices, including one already in
force; a price is never changed (a second one for the same analysis and client is a `Conflict`), and a correction is
a new list with a later effective date. A client id is above zero wherever one is given, since 0 is the stored key of
the list's own price.

### 32. Lab's events reach billing through an outbox, morph's relay and a dispatched consumer (hypothesis 2, first instance)

`PublishSample` writes one `lab.AnalysisPublished` row per result into `lims_outbox`, in the transaction that
publishes, with the event id `lab.AnalysisPublished:<result>:<sample version>`; a unique index refuses a second row
with the same id. `lims::app::relayLabEvents` runs one `morph::journal::OutboxRelay` pass: `drainOutbox` and
`markRelayed` are lab's (`drainLabOutbox`, `markLabOutboxRelayed`, which deletes the delivered rows), and the sink is
the `morph::journal::EventRouter` that `lims::app::labEventRouter` builds, whose route for the event decodes it and
dispatches `RecordBillableLine` through
`lims::app::InternalClient`. The client is a `Bridge` over `SimulatedRemoteBackend` into the server's own
`RemoteServer`, acting as `system:events` with a token the server mints from its own secret, so the line is written
inside a dispatch: authorized at the edge and by its declared rule (the service role at the site's company, and a
`system:` principal, so a person given the role still cannot send it), journaled, and fanned out to watchers. A
`system:` principal is one no sign-in yields (`LimsLogin` refuses the namespace) and holds `LimsRole::Service` at a
company through `AssignRole` like any role; the server grants itself nothing. The bridge belongs to a one-thread
executor of its own, where every call is issued and settled, so `call` may block a relay pass without blocking the
thread that delivers its answer. That owner is an `OwnerStrand` over a one-thread pool, because a `Completion`'s
owner must be serial and a bare `ThreadPoolExecutor` is not, even with one worker. Billing records each event id in
`billing_consumed_events` through an `IReplayLedger`, in the line's transaction, so a redelivery answers the line it
made; two deliveries that race past the lookup are settled through `morph::offline::applyOnce`: the unique index makes
the loser's record report `AlreadyRecorded`, so its line rolls back and it answers the winner's line. A result with no price in force (or a client not registered for billing at the company) is billed `Unpriced`
with no amount rather than refused, because a consumer that refuses an event stops the relay at it. The server relays
once a second, on a background thread a `QTimer` posts to.

**Hypothesis 2 is refuted for this instance.** The criterion, set before measuring, was the design's: each event
received exactly once in effect across a restart, with only wiring code in `lims/app` and no per-consumer delivery
loop or cursor. Measured in `tests/test_domain_events.cpp`: a relay that delivers and then dies before marking leaves
one line and the event still in the outbox; a fresh relay over the same database redelivers it, billing answers the
same line (same id), and the outbox is then empty. The delivery loop is `OutboxRelay`'s and the cursor is the
outbox's own rows. What `lims/app` holds for this consumer is wiring: `BillingEventSink` (decode, dispatch, 55 lines
with `relayLabEvents`), the relay's configuration, and the principal's names. The only `for` in `event_wiring.cpp` is
`entries()`'s filter over what was delivered (the `IActionLog` read API, not delivery); a search of `app/` and billing
for cursor, last id, position and offset finds nothing; billing's only delivery-related table is the replay ledger
every consumer of an at-least-once source needs. The internal client is 177 lines in `app/` (118 header, 59 source) and
is shared by every background job. With `lineOfEvent` made always empty, the redelivery is refused at the unique index
and the relay throws, so the redelivery case fails (three checks); with the lookups and the unique index both removed,
the restart no longer leaves one line (measured: the redelivery case fails on its line count). The consumer-side
idempotence code billing hand-wrote is separate from that wiring and counted apart: about 70 lines, being the
`ConsumedEvents` adapter (36), `lineOfEvent` (14), the race catch in `storeLine` (11) and the table and unique index in
the migration (8). `billing_consumed_events` duplicates `billing_lines.event_id`; a unique index on the line's own
event id would let the line be the dedup record. The verdict stands (the design requires idempotent consumers and
excludes only a delivery loop or cursor), and Part C's second consumer is to be compared against this cost: if it
copies the adapter, the lookup and the race catch, that is a framework seam to promote, a ledger morph provides over a
consumer's own table.

Not measured, and the limits of the verdict. One consumer reads this outbox. `OutboxRelay` has one sink and
`markLabOutboxRelayed` deletes a batch whole, and `BillingEventSink` throws on an event type it does not consume
(skipping it would lose it for its real consumer once it is deleted). So a second event type in `lims_outbox`, or a
second consumer of the same event, needs a routing sink that fans one drained batch out to several consumers, which is
wiring but has to be written; that is inferred from reading `OutboxRelay`, not measured, and the second instance
decides it. A consumer that refuses an event holds back every event after it: `OutboxRelay` delivers in drain order
and marks only a whole batch (measured, same file). Exactly-once here is at-least-once delivery plus a consumer that
dedups by event id; the dedup table is the consumer's, which the design requires, and is what `IReplayLedger` is for.

### 33. An invoice is one client's lines at one site, in the client's currency; the type does not know which (hypothesis 8, invoice half of instance 2)

`CreateInvoice` collects every unbilled line of a client at a site and marks them invoiced in the same transaction, so
a second draft finds none (`Conflict`). Each line is claimed by a conditional update that requires it still
Unbilled, so a draft racing another for the same line is a `Conflict` too and its invoice row is rolled back with
it. The site must be a site of the named company, and the company must have billing settings and the client be
registered for billing there. Tax is the company's flat rate on the net total, rounded
half-up once to the currency's decimals, and the gross is net plus tax; rounding each line's tax and summing would
drift from the rate on the whole. The site is the invoice's because its approval is judged there (decision 35).
Every sum, product and the tax are the checked operations (`ExactSum`, `checkedMul`, `checkedAdd`,
`roundToCurrency`): an invoice whose lines, tax or gross do not fit an `int64` is refused as `OutOfRange` and leaves
its lines unbilled, never saturated. `GetInvoice` answers `NotFound` for an invoice of a company the caller cannot
see, and `ListInvoices` lists nothing for one.

**Hypothesis 8's runtime-currency half is confirmed for invoices.** Measured in `tests/test_invoices.cpp`: with the
currency known only from the record, the amount is a `Quantity` over the one money unit, so a yen line among a euro
client's lines is refused by `draftInvoice`, not by the type, and the served schema of a JPY price's form still
advertises `x-decimalPlaces: 2`, because the declared precision is the type's. What keeps currencies apart is model
code: `draftInvoice` refuses a line in another currency and `fitsCurrency` refuses fractional yen. `Quantity` holds the
amount exactly; it cannot hold its currency. Purchase orders in a supplier's currency (Part C) are the second
instance; a form that follows a record's currency is Part D's (`morph::forms::InstanceConstraints` serves
per-instance decimals and is the existing seam to try there).

### 34. The billing run is a job per run, started by a daily schedule (hypothesis 4, first instance)

A run belongs to a company and a calendar month (`YYYY-MM`), at most one per pair: `StartBillingRun` refuses a
second with `Conflict`, and a unique index refuses the second of two starts that raced. Starting it writes one item per
client and site with unbilled lines, and the row of the job that drafts them, in one transaction, so there is no run
without a job and no job without its run. A step of the job, `DraftBillingRun`, drafts one item's invoice and marks the
item done in one transaction, so an interruption anywhere leaves every item wholly done or wholly pending. Two
guarantees keep an invoice from being drafted twice, and they are separate: the claim of the invoice's lines (decision
33) is what refuses a second invoice for the same lines, and the item's state is what gives the run its progress and lets
a repeated step skip what is done. An item is claimed by a conditional update that requires it still pending, and its
invoice's lines by the update decision 33 describes; a step whose claim fails throws, its item still pending, and is
tried again after a wait, and an item whose lines were all invoiced since the run started is done with no invoice.
Progress is the run's done items of its total, counted from the items.

The schedule is `lims.billing` (`lims::app::jobsConfig`): `StartDueBillingRuns` at 00:05 UTC as
`system:billing-schedule`. It starts the run of every company that is due (the day of the month has reached its billing
day and the company has no run for the month) and where its principal holds `LimsRole::Service`, so what it may do is in
the role assignments. One start makes up for the days the server was down. A clerk's `StartBillingRun` queues the same
job as the clerk, who then is its invoices' creator. One item per step, each step an action, is what makes progress
observable: each step's `changes<BillingRunView>` reaches a watching clerk.

A refusal by the domain while drafting an item (a currency mismatch, an invoice total that does not fit) rolls that
item's draft back and marks the item `failed` with the refusal's text; the item is skipped for the rest of the run and
the other items go on. `BillingRunView` carries `failed` (a count) and `lastError` (the text of the failed item with the
highest id). A run with no pending item left ends `Finished` when every item is done and `FinishedWithFailures` when any
failed, so a failure stays visible on a run that has stopped; its failed items' lines stay unbilled and the next
month's run picks them up. Any other exception (a database failure, a server stopping) is not the item's fault: it
leaves the item pending and the step is tried again, 20 times with a wait that grows from a second to ten minutes. A job
that fails for good is removed within the day, and the next day's start gives the unfinished run a new one. A run that
starts with nothing to draft is `Finished` at once. A month the server was down for entirely gets no run; its lines go
to the next month's run. The day is the UTC day, as is the month.

The jobs are in the table `jobs` of the application's database (`SqlJobStore`, held to `jobStoreConformance`), beside
`job_schedules`, which holds the last occurrence.

**Hypothesis 4 is refuted for this instance.** Measured in `tests/test_billing_run.cpp`: the run starts on its day
and once; each step drafts one item, and a clerk watching `Billing_Run` is told after each; a run failed after its
first invoice shows 1 of 3 done, and a fresh server after the "restart" finishes it with one invoice per client. Nothing
of the trigger, the resume or the waiting is written here: the application states a schedule and two actions and keeps
the rows. What stays billing's own is its record of what was billed. The hand-written part is the store, which any
application with a database writes once. Approval escalation, the design's second candidate, is not scheduled work
(decision 35), so this is the one instance Part B has.

### 35. Invoice approval is ordinary actions on the invoice's row, and escalation is its deadline (hypothesis 5; hypothesis 4 mis-framed for escalation)

`SubmitInvoice` and `ApproveInvoice` move an invoice from draft to submitted to approved; the state, who submitted and
approved it, the approval deadline and the gross in company currency are columns of its row. The deadline is the
submission time plus the company's approval hours. Before it, the approver's role is judged at the invoice's site (a
role at the company holds there too); from it, only at the company: an approver at the site no longer can, and
`ListPendingApprovals` shows the invoice to whoever could approve it now, through the same declared rule
(`authorizationFactsOf`). The design's lifecycle names no way back from submitted, so there is none. Each transition is
a conditional update that requires the state the action read, and a statement that matches no row is a `Conflict`, so
two clerks submitting one invoice, or two approvers approving it, cannot both succeed. Approving an invoice that is
not submitted is an `IllegalTransition` for everyone, asked before the rule so that it never names who created it.
A foreign-currency invoice has no value in its company's currency until the ledger's dated rate values it, so
`SubmitInvoice` refuses one. `SubmitInvoice` declares `changes<InvoiceView>` and not `updates`: it moves a row into the
approvers' filtered list, which held no entry for its key, and `updates` refetches only the entries that hold the key.
An action that moves a row into a filtered list declares `changes`; `screens/tests/test_lims_approval_inbox.cpp`
mounts an inbox showing no pending invoice, submits, and waits for the invoice to appear.

**Hypothesis 5 is refuted for this instance.** Measured in `tests/test_invoice_approval.cpp`: an invoice submitted
by one principal on one rig is approved by another a day later on a new rig, in `Local`, `LocalSingleThread` and
`Socket` mode; four eyes and the value limit hold. The lifecycle needed no state outside the row and no code shared
with lab's verification but the declared authorization (`lims::Authorization`, `requireAuthorized`,
`authorizationFactsOf`, `authorizationVerdict`). Requisition approval in Part C is the second instance.

**Hypothesis 4 is mis-framed for escalation.** The design listed approval escalation as hypothesis 4's second
instance, but escalation is not scheduled work: it is a deadline the rule reads when an approver acts or lists, so
nothing has to start at the deadline or resume after a restart. Measured in the same file with the clock before and
after the deadline. The one consequence is an effects question, not a scheduling one, measured in
`screens/tests/test_lims_approval_inbox.cpp`: a site approver's inbox, mounted before the deadline, must drop the
invoice when the deadline passes. No action runs at that instant, so no effect fans out; the model reports the instant
instead. `NextApprovalDeadline` answers the earliest deadline still ahead and is registered with
`BRIDGE_REGISTER_CHANGES_AT` for `InvoiceView`; the server owns the clock, tells every watcher of the record when the
clock reaches the instant, and asks again. The test moves the clock without sleeping and asserts that the open inbox
shows "0 pending". Hypothesis 4 therefore has one instance in this design, the billing run
(decision 34), and the design's row says so. Part C's requisition escalation is expected to take this shape.

### 36. Billing's approval pairs and the approver's value limit are declared, and checked in the model (hypothesis 6, second instance)

`Authorization<ApproveInvoice>` declares the invoice approver role in a scope its payload's invoice decides (site or,
past the deadline, company), a value limit (the invoice's gross in company currency, recorded at submission, against
the approver's limit at that company, `SetValueLimit`), and two separation-of-duties pairs: with `CreateInvoice`, and
with `SubmitInvoice`, so an invoice the billing run drafted, its creator the schedule's service principal, still
needs a second person. `lims/org/authorization/declared.hpp` holds a form for several pairs (`separations`,
`firstPerformersOf`) beside lab's single one, and `authorizationFactsOf` gathers the facts a rule is judged on so the
pending list and `requireAuthorized` judge by the same ones. The limit is compared with the invoice's gross by an exact
comparison; no sum or conversion happens in the check, and a submission that recorded no company-currency gross
refuses the approval.

**Hypothesis 6 is confirmed for its second instance.** Measured in `tests/test_invoice_approval.cpp`:
`LimsAuthorizer` allows both the invoice's creator and an approver over their limit (it sees the principal, the model
and the action), and the model refuses both, in every mode; the clerk who submitted a run-drafted invoice is refused
too. The same hand-rolled guarantee recurred: each declared action's handler calls `requireRoleSomewhere` and
`requireAuthorized` itself (32 and 28 call sites in the modules' sources), the edge's table restates every
declaration by hand (37 entries), and the coverage test lists every mutating action by hand because nothing
enumerates a model's actions publicly. Together they are the case for a framework seam.

### 37. A draft invoice is leased to its editor, and the lease lapses with the editor's instance (hypothesis 3, first instance)

`InvoiceEditModel` is one private instance per editor. `LeaseInvoice` writes a lease row — the invoice, the holder,
the instance's token, an expiry fifteen minutes after the last edit — and refuses another editor's live lease in words
naming its holder; `GetInvoiceLease` shows the holder to anyone who can see the invoice. Each edit (removing a line,
setting the client reference) requires the instance's own live lease and renews it in the same conditional update. An
expired lease is free to the next `LeaseInvoice`, so the timeout needs no timer. Taking a lease is a write conditional
on the row as it was read, and the table has a unique index on the invoice, so two editors taking one lease at once give
one success and one `Conflict`. `ReleaseInvoice` declares `changes<InvoiceLeaseView>`, so a second clerk watching
`Billing_Lease` is told when the holder lets go — measured on a second connection.

**Hypothesis 3 is refuted for this instance, through an existing hook that is not a lease hook.** Measured in
`tests/test_invoice_lease.cpp` over a real `RemoteServer`: closing the holder's connection frees the lease, and the
second clerk takes it without waiting for the timeout. The hook is the instance's destructor: `closeConnection`
erases a private instance, and `~InvoiceEditModel` deletes its lease by token. What that costs, stated plainly: the
release does database work in a destructor, on whatever thread drops the last reference (inferred from
`closeConnection`'s documentation, not measured: the server strand when a connection closes with nothing in flight,
the model strand after the action when one is). On the server strand the blocking SQLite delete, up to the busy
timeout, stalls routing for every connection, which is the cost a framework-level release hook would have to avoid. A
failure there can only be logged; a crash that kills the process releases nothing, and the
timeout is then the only lapse. And the lapse is not told: a second clerk watching `Billing_Lease` hears of a release
but not of a lapse on disconnect, because the destructor is not an action and nothing derives a change from it —
measured on the same second connection; the clerk learns of it only by asking. The lease guards the editor's own two
edits, and `SubmitInvoice`, which refuses with `Conflict` naming the holder when it finds another principal's live
lease on the draft (a submitter's own lease is no obstacle); no other `InvoiceModel` mutation consults it. That check
and the submission's write are two steps, so a lease taken between them is not refused; nothing is lost by it, because
submission writes conditionally on the gross it read (a line removed in between is a `Conflict`, not a stale approval
amount) and the editor's later edits fail their draft check. A lease outlives submission and the holder's role until
it lapses. Decision 47 is the second instance.

**The release on reclaim is an action.** `BRIDGE_REGISTER_RECLAIM(lims::InvoiceEditModel, lims::ReleaseInvoice)`
has the server run `ReleaseInvoice` on an editor's instance when it reclaims the instance, on the instance's strand and
as the principal it was registered for; its destructor's release then finds nothing, and stays for a local backend.
The lapse on disconnect is therefore told: in `tests/test_invoice_lease.cpp` (hypothesis 3) the second clerk's
connection hears `Billing_Lease` before it acts. Decision 47's reservation is moved onto the same registration.

### 38. Posting an invoice: two commits in sequence keep each module's action; one transaction gives the ledger's up (hypothesis 1, first instance)

`PostInvoice` builds the invoice's `PostingRequest` (`lims::postingFor`: receivable debit, revenue and tax credits,
each converted at the ledger's dated rate and rounded half-up on its own, and a line to the company's rounding account
for the difference, whole yen in a yen company) and hands it to the ledger through the port the app installs
(`lims::app::installLedgerPort`). Billing then assigns the next number of the company's fiscal-year series
(`INV-<fiscal year>-<six digits>`, the fiscal year of the entry's date, named by the calendar year it begins in),
marks the invoice posted with its entry, and commits. The number is assigned in billing's commit, so no failure leaves
a hole in the series. The port reaches the ledger one of two ways, and both were measured in
`tests/test_invoice_posting.cpp`. Dispatched, the ledger's half is `RecordPosting`, the ledger's own action, sent by
the app's internal client as `system:posting`: it is authorized by its declared rule (the service role at the
company), journaled, and its `Ledger_Entry` change reaches a watching accountant, and it commits alone, so a failure
before billing's commit leaves the ledger holding an entry for an invoice that is approved, unnumbered and unposted.
In one shared transaction, the port writes the entry through billing's own mapper (`recordPostingIn`) and both halves
commit once: a failure at either fault point leaves nothing, and no hole. The server posts dispatched.

**Hypothesis 1 is confirmed, with the workaround's cost.** The database can make the two halves one fact, and lims
did, with seams that exist, which is the design's refutation condition on its letter. But only by not running the
ledger's half as the ledger's action. Measured, in the shared transaction: no `Ledger_Entry` change reached the
watching accountant (it did in the dispatched posting); the posting succeeded with the posting principal holding no
role, where the dispatched posting was refused (at the server, by the declared role table or the ledger's rule; the
test does not separate the two); and the journal holds no `LedgerModel` `RecordPosting` for it (it does for the
dispatched posting). With the ledger's half as its action, the window is real: a failure at either fault point leaves
the entry committed and the invoice approved, unnumbered and unposted, and no number is spent. What morph lacks is a
way to run two models' actions as one fact while keeping each one's authorization, effects and journal. The server
keeps the dispatched posting until that seam exists. Goods receipt in Part C is the second instance, and the seam is
designed against both.

Three costs of the dispatched posting that only measuring showed:

- **A retry numbers the invoice against the entry already recorded.** The ledger answers a repeated source key only
  for an identical request, and a request built again is not identical once the day, the company's receivable account
  or a back-dated rate has changed: the key comes from the invoice, so the ledger would refuse it for good. A dispatched
  `PostInvoice` therefore asks the ledger first (`FindPosting`) for the entry under the invoice's key and, if there is
  one, numbers and posts the invoice against that entry without building the posting again, in the fiscal year of the
  entry's date, which can be the year before the retry's. What it relies on rather than checks: the key is billing's
  own and is looked up in the invoice's company, and the entry was built from the invoice's totals, which cannot change
  once it is approved. The retry then fails only for what stops the second commit itself (a busy database, the invoice
  posted meanwhile). The shared transaction needs none of this: nothing outlives a failure.
- **The ledger's transaction takes the write lock first.** SQLite turns a transaction that read and then wrote away at
  once, without waiting, when another holds the write lock, so two postings at once failed with a raw "database is
  locked". `recordPostingIn` opens with a statement that writes nothing and takes the lock, and a database that is
  still busy after the ledger's retry is a `Conflict`, as it is in billing's numbering transaction. Two clerks posting at
  once get consecutive numbers; the test holds both postings between the halves so that their numbering transactions
  overlap.
- **Posting is conditional on the state it read.** The invoice moves from approved to posted by a conditional update,
  and the series advances only from the number read, so a second posting of one invoice changes nothing and spends no
  number.

`SubmitInvoice` is a Task handler that awaits the same port's `GetRateOn` to value a foreign-currency invoice at the
ledger's rate on the submission date, so the approver's limit is judged against its worth in the company's currency; it
refuses with a `ValidationError` when no ledger is wired or no rate is valid. `GetRateOn` refuses a caller that cannot
see the company (`Forbidden`) rather than answer "no rate": until an administrator grants `system:posting` the service
role at a company, a foreign-currency submission there fails for the grant, not for missing data. `FindPosting` answers
empty for such a caller, which cannot mislead, since recording the posting refuses the same caller with the reason.

### 39. One module's write reaches another module's watcher only as that module's own dispatched action

Two causes, measured apart in `tests/test_cross_module_effects.cpp` and by the `lims.cross_module_effects.*` probes.

**(i) An action cannot declare an effect on another module's record, so the composing code adds it.** `PostInvoice`
posting in one shared transaction (decision 38) writes the ledger's `Ledger_Entry` inside billing's action. Billing
cannot name the ledger's record (it does not include the ledger), and a second `BRIDGE_REGISTER_EFFECTS` is refused.
The app, which includes both, states it with `BRIDGE_ADD_EFFECTS` in `app/src/ledger_wiring.cpp`; the addition is
unioned with billing's own `updates<InvoiceView>`, and an accountant watching `Ledger_Entry` hears the posting. The
`accepted` probe checks that the union holds both effects, the `control` probe that the configuration resolves without
the addition.

**(ii) A write outside any action derives no changes — confirmed, and not a gap.** `RecordBillableLine` run in process
outside any dispatch writes the line and no watcher of `Billing_Line` is told; the same write dispatched through the
events client is heard. Changes are derived from executed actions by design: the backend fans out "after an
`execute` succeeds" (`docs/spec/core/backend.md`, Fan-out), and effects "are declared, not computed"
(`docs/KEEPING-SCREENS-CURRENT.md`). The internal client is how a reaction becomes an action (decision 32).

The measured miss exists only in the shared-transaction mode. The shipped server posts dispatched, and there the
ledger's half runs as the ledger's own `RecordPosting`, which a watching accountant hears (decision 38's test). The
shared transaction is itself the workaround for hypothesis 1's missing seam — two modules' actions as one fact, each
keeping its effects — and if that seam lands this instance goes with it. Decision 26's case, still inferred: org's `AssignRole` changes which samples lab's list returns, a change of visibility rather than a
write, which neither dispatching nor a multi-action seam would make lab's screen hear. The one existing mechanism that
carries a change from one record to another, `record::derivedFrom`, is refused on a keyed record, and both
`Ledger_Entry` and `SampleView` are keyed. `BRIDGE_ADD_EFFECTS` in `app` could state it, as it does for `PostInvoice`;
`app` does not declare it for `AssignRole`. A screen over these
records, rather than a raw watching connection, was not measured; its refresh is driven by the same `changes` events,
so it is inferred to behave the same.

### 40. An invoice change in one company reaches another company's watching clerk (hypothesis 7, first instance)

**Hypothesis 7 is confirmed for invoices, and what leaks depends on the effect the action declares.** Measured in
`tests/test_two_company_effects.cpp` over a real `RemoteServer`, with the first company's clerk watching
`Billing_Invoice` on a connection of her own and the second company's clerk watching it on another as the control:

- `CreateInvoice` declares `changes<InvoiceView>`. Company B creates an invoice; company A is sent the record without
  any key ("sent to company A: Billing_Invoice as a whole", printed by `-s`). It learns that the second company's
  invoices changed, and when.
- `ApproveInvoice` declares `updates<InvoiceView>`. Company B approves an invoice; company A is sent the record with
  the invoice's id ("sent to company A: Billing_Invoice with key 1", the same key company B's own clerk is sent).
  `Billing_Invoice` is registered without `record::privateKeys`, so nothing strips the key. Declaring
  `changes<InvoiceView>` on `ApproveInvoice` instead makes the same case fail (the approval is then sent as a whole
  record to both companies).

This is the framework's documented design and not a defect: record events are type-level, a watch is admitted and
re-authorised by whether its principal may still run some action that returns the record, and nothing in that path
sees the row. docs/spec/security.md, "What an event reveals": "Those keys are ids of rows the recipient could list
through some action returning that record, but not necessarily the same rows: a model may filter rows per principal";
`privateKeys` is the documented way to withhold them. Leaving `privateKeys` off a tenant-owned record therefore
discloses its ids across tenants whenever an action declares `updates<>` on it. The lists stay scoped by the
company in `ListInvoices`' payload and the visibility check the model runs on it (inferred from the handler; the
refetch was not measured here). Hiding
the event itself needs a row-company judgement in the fan-out, which only the model has (inferred from the fan-out's
documentation). If Part C's stock instance needs the same workaround (per-company record names, or `privateKeys` on a
tenant-owned record), a per-tenant scoping seam for record events becomes an enhancement against `include/morph`;
until then it is not filed.

### 41. Declared authorization is the framework's action guard (hypothesis 6, resolved)

Every action with a `lims::Authorization` rule declares `using guard = ::lims::DeclaredRuleGuard;`
(`docs/spec/core/action_guards.md`), and the framework runs that guard on the decoded action on every dispatch path,
after its validator and before the handler: the principal, the role somewhere, then the rule — in the scope the
payload names, or, for the nine writes on a sample the handler holds (the six transitions, `CaptureConcentration`,
`SaveSample`, `DeleteSample`), in every scope the model resolves from its attached sample or working copy, read
`const` before the handler runs. The rules stay lims's. No handler calls the check, with two kinds of exception:
`QueuedCapture` declares no guard and keeps its check, because it answers a redelivery before the role (decision 25);
and five handlers judge their rule again just before their write: `BeginClosePeriod`, `PostEntry`, `ReverseEntry` and
`ClosePeriod` (the scope is read from the row once more) and `ApproveInvoice` (the scope, the recorded gross and the
performers are read once more). The second judgment reads on the rule's own connection, so it sees committed rows and
not the handler's transaction, which has written nothing yet; what it adds is that a role or limit changed since the
guard ran is seen. `SubmitInvoice` is judged once, by the guard: its only write is a conditional update on the
invoice's state and gross, which refuses a stale submission by itself; a role revoked while it awaits the rate lookup
is not seen, and the submission stands. `ApproveInvoice` judges committed rows rather than its own transaction's
because a submitted invoice's gross and performers cannot change: there is no way back to `Draft`, and every edit is
conditional on `Draft`. Its conditional update from `Submitted` then binds what was judged to what is written, and is
also what makes it safe against a concurrent approval, not the second judgment. The first role assignment on a lab with no
supervisor is exempt in the guard (`Authorization<AssignRole>::bootstrapOpen`).

**Unknown ids.** A caller who names a row that does not exist, and holds a role somewhere, is refused in words rather
than told the row is missing, because the guard runs before the handler looks the row up and a missing row resolves to
a scope that holds no role. The rule applied throughout is that an id that names nothing and one the caller has no
role over are refused with the same exception type, `Forbidden`, so the type does not tell them apart. The cases that
changed from `NotFound` to `Forbidden`: `VerifyResult` and `ResolveConflict` of an unknown id; `SaveSample` naming a
missing site or updating a sample whose row is gone; `DeleteSample` of a sample whose row is gone; `RegisterSample` at a
missing site; `CreateSite`, `CreateItem`, `CreateLocation`, `CreateInvoice`, `SetExchangeRate` and the price-list
writes naming a missing company or list; `OpenPeriod`, `BeginClosePeriod`, `ClosePeriod`, `PostEntry` and
`ReverseEntry` of an unknown id; `DraftBillingRun` and `SubmitInvoice` of an unknown run or invoice; `RevokeRole` of an unknown assignment; and `QueuedCapture` of a missing sample, whose replay judges its own
rule and used to be the one scoped write that still answered `NotFound` where the sample's site was refused. Decision 23
promised `NotFound` for these; it now holds only for a handler attached to nothing, which names no id. The words are the same too:
a rule whose scope is read from a row (every rule that looks something up, and every model-scoped write) names no
scope, so a missing id and a record in a scope the caller holds nothing in both read "... does not hold the verifier
role where this applies". Only a rule whose payload spells out its scope (`scopeInPayload`: a company or site the
caller wrote) repeats it, "at company 3", because that tells the caller nothing new. The decision is made in
`judgedFactsIn`, so a rule that does not declare `scopeInPayload` hides its scope by default.

**`ApproveInvoice` is judged in a fixed order**, and it differs from the other rules because an approval is the one
write whose refusal must reveal nothing about an invoice outside the approver's reach: first the role, held where the
invoice is visible (`Forbidden`, with the same words for an unknown id and for another company's invoice, naming
neither the scope nor the invoice); then the invoice's state (`IllegalTransition`); then separation of duties and the
value limit. This is done through the rule's optional `checkState` hook, which runs once the role is held. An approver
therefore learns the state of an invoice only if they could see it.

**`SaveSample`'s `SaveError` now follows the guard.** The handler used to describe an incomplete working copy in the
result (`noClient`, `noReference`, `noProject`, `noSite`) before it asked for any role. The guard now runs first, so a
caller who holds no role is refused with `Forbidden` and is not told what the copy lacks; a caller who holds a role
somewhere still gets the in-band `SaveError`, and a header that names no site contributes no scope, so `noSite` is
still answered by the handler. The rule is the one above: nothing about the model's contents reaches a caller the
guard would not let write.

A guard's refusal is journaled by the framework as any refused execute is, whatever the principal, wherever a holder
carries a log. The sample's own audit trail hears a refusal through `SampleModel::onGuardRefused`, which records what
the handlers recorded before — a refused verification or transition — and never an unauthenticated attempt, so
decision 4 holds for the trail.

**The edge keeps its per-id role table** (`declaredRequirements`): on the server it refuses a principal without the
role before decoding, and it is what admits watches, which run no action and so no guard. `authorize` is not told
whether it answers an execute or a watch, and `RemoteServer` admits a watch on a record when the principal is
authorized for some action holding that record, and a watch on a model's instances when it is authorized for any of the
model's actions, so the table is not narrowed.

**The watch measurement.** `RemoteServer` answers a watch with an `ok` reply that names the records it refused, so
refusal is read from the reply's body, not its kind. Measured over a socket backend with `mallory`, who holds no role,
and `alice`, an accountant, watching `Ledger_Entry` and `Billing_Invoice`, against the edge as it stood before this
change (a test-local copy of that `authorize` body):

```
BASEMEASURE record=Ledger_Entry principal=mallory kind=ok body={"refusedRecords":[],"refusedInstances":[]}
BASEMEASURE record=Ledger_Entry principal=alice kind=ok body={"refusedRecords":[],"refusedInstances":[]}
BASEMEASURE record=Billing_Invoice principal=mallory kind=ok body={"refusedRecords":[],"refusedInstances":[]}
BASEMEASURE record=Billing_Invoice principal=alice kind=ok body={"refusedRecords":[],"refusedInstances":[]}
```

The per-id answer admitted a principal with no role to both records, as reading the code predicted:
`effects::actionsHolding` counts every action whose result holds a record, reads included, so `Ledger_Entry` is held by
`GetEntry`, `ListEntries` and `ListEntriesPage`, and `Billing_Invoice` by `GetInvoice`, `ListInvoices` and
`ListPendingApprovals`, which declare no rule, and the edge answered `true` for them after the signature check. The
edge's answer for every action of the ledger, ledger-report, price-list, invoice, invoice-edit and billing-run models
that declares no rule is therefore "holds some role anywhere" (`holdsAny`), reads included; the sign-in exemptions stay
first. The tightening closes **executing** `GetEntry`, `GetInvoice` and the list actions by id for a principal with no
role as well as watching them: the leak was never specific to watches. No existing case changed: the full ladder-lims suite passed with the tightened edge, so no case read these models as a role-less principal. The lab, org
and inventory models keep the open answer for their reads (`GetSample`, `ListSamples` and the rest): a watch on a
sample, a company or a stock record is still admitted to any signed-in principal, and what a caller sees there is
narrowed by the handlers' own visibility rules (decision 26); that is not changed here.

Coverage of "every action is guarded, deliberately open, or a declared read" is proved by enumerating the dispatcher
(`morph::model::isGuarded`, `effects::effectsOf`) over the org, sample, analysis-catalog, ignition, ledger, ledger-report,
price-list, invoice, invoice-edit, billing-run and stock models, failing closed: a read is
registered `Loggable::No` and declares no effect (48 of the models' actions; `ListAnalyses` and `GetAnalysisVersion`
gained `Loggable::No` for it), and a writer is loggable unless it says otherwise, so an undeclared writer matches no
class and fails. A read cannot instead declare `effects::none`: in a ui document a query's action must declare no
effect, and `none` is a declaration, so the action would run as a mutation (measured: the lims render smoke failed with
"a query reads, so its action declares no effects; `ListSites` declares `none`, so it runs as a mutation"). The table is proved to list exactly the guarded actions and `QueuedCapture`. `LimsAuth`'s sign-in is not listed:
the edge exempts it and it declares no rule.

**Hypothesis 6 is resolved by the seam** for execution: a declared rule that sees the payload or the instance is
checked once, by the framework, for every module. It is not resolved for reads: watch admission still needs the
edge's id-level answer.

### 42. Stock is held in the item's unit, and a quantity's unit travels beside it

An item has one stock unit, chosen when it is created, and every lot of it holds its stock on hand in that unit. A
quantity entered in another unit of the same dimension is converted exactly before it is stored (250 mL of a reagent
stocked in L is 0.25 L), by `lims::convertStock`, which reads the relation from `UnitTraits<StockUnit>::relations`; a
quantity in another dimension is refused. A lot's stock on hand changes only through a movement written in the same
transaction, and the lot's update is conditional on the stock on hand that was read, so a lot's movements always sum
to it and two movements on one lot cannot both apply to the same read. A lot number names one lot of an item. An
opening lot, for stock a company held before lims, posts nothing: its value is the accountant's opening entry.

**The runtime-unit shape of hypothesis 8 recurs for stock.** Measured in `tests/test_stock.cpp`: `Quantity` converts
250 mL to 0.25 L exactly when both units are template arguments, and an action cannot use that, because an item's
unit is a fact of its row. The quantity is therefore a `Measure` (an exact decimal in a carrier unit) with a
`StockUnit` field beside it, and the conversion is inventory's own walk over the same relations — 30 lines in
`units.cpp`. This is the shape decision 28 gave money, for the same reason: a `Quantity`'s unit is a compile-time
tag. Purchase orders in a supplier's currency (decision 44) are hypothesis 8's named second instance; this is a third
place the same shape is needed, recorded here and weighed with both when the seam is decided.

### 43. A requisition is approved as an invoice is, with its own limit, and nothing shared but the declared rule (hypothesis 5, second instance)

A requisition is raised at a site by anyone who holds a role there, and only its requester adds lines and submits
it. Each line is an item, a quantity converted to the item's unit, and an estimated line total in the company's
currency; the requisition's total is their exact sum, and an estimate or a total that does not fit is refused.
`SubmitRequisition` records the submitter, the deadline (now plus the company's approval hours) and requires the
total it read, so a line added meanwhile is a `Conflict` and not a stale amount for the approver's limit.
`ApproveRequisition` is a purchase approver's, at the requisition's site before the deadline and at its company from
it, within their limit for that role, and never the requester's or the submitter's. Each transition is a conditional
update on the state read; two approvers acting at once give one approval and one `Conflict`, measured over ten
rounds of two threads with no other failure. A value limit belongs to a principal, a company and a role, because one
person approves invoices and requisitions up to different amounts; limits set before roles had them are the invoice
approver's.

**Hypothesis 5 is refuted for its second instance.** Measured in `tests/test_requisitions.cpp`: a requisition
submitted on one rig is approved on another a day later in `Local`, `LocalSingleThread` and `Socket` mode; four eyes
and the limit hold. The lifecycle needed no state outside the row, and shares no code with invoice approval but the
declared authorization: each lifecycle wrote its own transition helper, pending list and escalation predicate
(`requisitions.cpp`, 320 lines; `invoice_approval.cpp`, 250). Escalation is again a deadline the rule reads, not
scheduled work (decision 35); and again an approver's open inbox had to be told when the deadline passes. That is
measured on a site approver's watching connection: `NextRequisitionDeadline` reports the instant, and the connection
hears a change of `Inventory_Requisition` when the clock reaches it. It is the same gap in a second module, which is
why the framework took it: the model reports the instant and the server owns the timer.

**Declared authorization, third module.** The rule is declared once beside each action
(`inventory_authorization.hpp`) and the framework's guard runs it; no handler makes the first authorization call.
`ApproveRequisition` judges its rule again just before its write, as `ApproveInvoice` does (decision 41), and for the
same reason: a role or limit changed since the guard ran is seen. Its order is the invoice's: the role where the
requisition is visible, then its state, then the pairs and the limit. A requisition that does not exist and one the
caller cannot see are refused in the same words, because the role refusal of a rule with a state check is spelled "...
where this applies" and names no scope. Measured: declaring `scopeInPayload` on the rule changes nothing, since that
refusal never reads it; appending the scope to those words makes the two refusals differ and the case fail.

### 44. A purchase order is in its supplier's currency; the type does not know which (hypothesis 8, orders half of instance 2)

An approved requisition becomes one purchase order to one supplier, in the supplier's currency. The purchaser prices
every requisition line per stock unit; a line total is the quantity times the unit price, rounded half-up once to the
currency's decimals, and the order total is their exact sum, every product and sum checked and an order that does not
fit refused as `OutOfRange`. Ordering moves the requisition from approved to ordered by a conditional update in the
order's transaction, and a unique index on the requisition settles two orders that raced: a requisition is ordered
once. Ordering judges the purchaser's rule again before that write, as approving a requisition does (decision 43).

**Hypothesis 8's runtime-currency half is confirmed for its second instance.** Measured in
`tests/test_purchase_orders.cpp`: a unit price of 850.50 for a yen supplier is refused by the model (`fitsCurrency`),
and the served form of `CreatePurchaseOrder` still advertises `x-decimalPlaces: 2`, for its nested price, because the
declared precision is the type's. The currency is known only from the supplier's row, as an invoice's is from its
client's (decision 33), and a stock quantity's unit from its item's (decision 42). Three places in two modules now
carry an amount beside a field naming its unit and check the pair by hand.

### 45. A goods receipt posts its value as an invoice does, and meets the same choice (hypothesis 1, second instance)

`ReceiveGoods` takes a delivery against an open order: each line a new lot at a location of the order's site, its
quantity converted to the item's unit, several lots to one order line allowed, and never more than was ordered. The
receipt is valued at the order's prices in the supplier's currency, each line rounded half-up once, and posted
through the one ledger port the app installs (which now lives in `posting`, because two posters reach it: an
amendment of the design's "request and result DTOs only" for that module): a debit to stock per line, converted at the
ledger's rate on the receipt's date and rounded per line, against one credit to goods received not invoiced for the
total, rounded once, and a line to the rounding account for what the per-line rounding left. A lot's unit cost is its
line's company-currency value over its quantity, exactly. The number, `GR-<fiscal year>-<six digits>`, is gap-free per
company and fiscal year, assigned in inventory's commit. A receipt is refused without a rate on its date, for a lot
number the item already has, and beyond what was ordered, each before the ledger is called; two receipts against the
last of an order line give one receipt and one `Conflict`. A dispatched attempt that fails after the ledger call is
retried under the same source key with the same body (the body carries no lot number, so a corrected lot number
converges on the recorded entry), and a retry with other lines is refused naming the entry, never posted twice.

**Hypothesis 1 is confirmed for its second instance.** Measured in `tests/test_goods_receipt.cpp`: in one shared
transaction a failure between the halves leaves nothing and no hole in the receipt numbers, but the ledger's entry is
not heard by a watching accountant and not journaled as the ledger's own action, and is not refused by the ledger's
rule (a receipt succeeds both with the posting principal holding no role and with it holding the role at another
company only, where the dispatched receipt is refused, in the first case by the edge's role table and in the second by
`RecordPosting`'s own rule at the receipt's company); dispatched, the ledger keeps all three, and a failure between the
halves leaves an entry for goods that are not on hand until the receipt is retried, which converges on the same entry
by its source key. The two postings needed the same
thing and neither has it: two models' actions committed as one fact, each keeping its authorization, effects and
journal.

### 46. A captured result consumes reagent from the first-expiring lot, through the same relay, routed by type (hypothesis 2, second instance)

An analysis's reagent use is declared in inventory, per company: a quantity of an item per analysis, referring to the
analysis by its shared id, because lab cannot know items. Lab writes `lab.ResultCaptured` into its outbox in the
capture's transaction (every capture path writes it: entry, replayed offline capture, a conflict applied anyway), with
the event id `lab.ResultCaptured:<result>:<sample version>`, so a re-capture is a new event and consumes again. The
relay's one sink, the `morph::journal::EventRouter` of `lims::app::labEventRouter`, hands each event to the consumer its
type is routed to, analysis-published to billing and result-captured to inventory, and refuses a type with no route
rather than let the relay delete it unconsumed. `RecordConsumption`, sent only by the server's own client, takes each recipe line from the
lots of the item at the event's site that have not expired (a lot is usable through its expiry instant), first-expiring
first, each lot's movement conditional on its stock as read; what the lots cannot cover is a shortfall movement (a
negative quantity naming no lot), not a refusal, because a refused event holds back every event behind it. The cost of
a consumption is the sum, per lot taken, of the quantity times the lot's unit cost, rounded half-up per lot to the
company's currency; it is posted through the one ledger port as a debit to the consumption account against a credit to
stock, under the source key `inventory.consumption:<event id>`, and fixed by the committed consumption, never
recomputed. A redelivery whose cost is still owed first asks the ledger for the entry under that key and, when there is
one, stores it without building the posting again, because the accounts come from the settings and a change to them
between the deliveries would make the ledger refuse the repeat as another body. In
`PostingMode::SharedTransaction` the entry commits with the consumption; in `PostingMode::Dispatched` the consumption
commits with its cost and no entry, then the handler (a `Task`) awaits the ledger and stores the entry by a conditional
update, and a redelivered event whose consumption holds a cost and no entry is posted then: the consumer's answer to a
redelivery includes "the posting is still owed". A consumption with a cost and no ledger wired is refused with nothing
moved, because committing it would owe a posting nobody makes; a recipe is refused for a company with no inventory
settings for the same reason.

**Hypothesis 2 is refuted for its second instance.** The criterion is decision 32's: each event received exactly once
in effect across a restart, only wiring in `lims/app`, and no per-consumer delivery loop or cursor. Measured in
`tests/test_consumption.cpp`: a relay that delivers both events and dies before marking, then a fresh relay over the
same database, leaves each lot as the first delivery left it, the books with the two entries the first delivery made,
and the outbox empty. There is no delivery loop or cursor: the only `for`s in `event_wiring.cpp` are the router's search
for the route of an event type, the sinks' filters over what they delivered (the `IActionLog` read API) and the router's
pass over its sinks for `flush` and `entries`; a search of `app/` and inventory for cursor, last id, position and offset
finds nothing. The word "wiring" does not describe all of `event_wiring.cpp`, which is 58 lines for this consumer:

- `InventoryEventSink` is 30 of them, a near-verbatim copy of `BillingEventSink` (31): check the event type, decode the
  payload, dispatch one action through the internal client, record the entry as delivered, and an `entries()` filter
  that is identical. Only the event type, the payload type and the action's fields differ. That is a per-consumer
  dispatch adapter, hand-written for each consumer of a multi-type outbox, which is what the hypothesis names
  ("delivering events to a model consumer needs hand-rolled code per consumer"), not configuration of morph's relay. It
  has no loop and no cursor, so it does not change the verdict word the criterion gives; it is the first half of the
  seam below.
- The router and `labEventRouter` are the rest. `OutboxRelay` has one sink, so a second event type needs a sink that
  chooses by type; the router refuses an event type it has no route for (measured, same file) rather than let the relay
  delete it unconsumed.

What inventory hand-wrote for idempotence is 35 lines, counted as billing's 70 were: `consumedRow` and
`consumptionOfEvent` (24; billing's adapter and `lineOfEvent` were 50), the race catch in `storeConsumption` (8;
billing's 11) and the unique index with the event id column (3; billing's table and index 8). The 35 is a lower bound.
It leaves out what exists only so that a redelivery can be answered with the original consumption: the movement's
`event_id` column and its index, `MovementRecord::eventId`, `moveLot`'s event id parameter and its plumbing, and the
`event_id` filter in `consumptionView`, about 14 more lines by a hand count of the diff. Billing needed none of them,
because its line is its own record of the event. So "35 against 70" is not half the cost.

Decision 32 said that if the second consumer copies the adapter, the lookup and the race catch, that is a framework seam
to promote. This instance copied two of those three parts, the lookup and the race catch, in the same shape
(`storeConsumption` is `storeLine` with the names changed, comment included). It took no consumer-side adapter: it took
the cheaper form decision 32 named, in which the consumption's own row is the dedup record. The adapter that was copied is the sink, a
different adapter, one level out. Read literally the condition is therefore met in part; read for what it is for,
whether the same hand-rolled guarantee is needed twice, it is met, and the verdict on the hypothesis is not changed by
the difference.

Task 8 must specify both halves of the seam, not the second alone:

- Delivering an event to a model action: the dispatch adapter, with the router that chooses it by event type. Two
  sinks differ only in event type, payload type and action.
- The consumer-side once-only record: look an event id up before the write, settle a lost race by a unique index, and
  answer the winner's result. It has been needed twice, over two different rows.

That a consumer of another outbox (bookmarks, a CRM) would need both unchanged is inferred from the shape of the two
copies; it was not measured. The once-only half is `morph::offline::applyOnce`, which both consumers and the ledger's
postings run; the delivery half is not built here.

### 47. A sample's lots are reserved by the bench that will use them, and the reservation lapses with the bench's instance (hypothesis 3, second instance)

`ReservationModel` is one private instance per bench. `ReserveForSample` reserves, for one sample, what each recipe line
of its analyses will consume: per item, the first-expiring lot at the sample's site whose available stock (on hand less
every other sample's live reservation) covers the item's need, summed over the analyses. The rows carry the holder, the
instance's token and an expiry an hour after the last reservation; a lapsed row counts for nothing, so the hour needs no
timer. A bench that reserves again replaces its own earlier rows, and its own hold on a lot does not count against it.
Contention for a lot is ordered by its `reservation_version`, the first write of each reservation's transaction, a
conditional update on the version and the stock on hand that were read: two benches racing for the last lot give one
reservation and a `Conflict` naming the holder. A bench that loses a lot, to whoever, plans again (up to three
attempts): another lot, or the same one, may still cover its need, and planning refuses with the named `Conflict` only
when none does. The refusal naming the holder of the lost lot is what a bench gets when the attempts run out.
A capture consumes its sample's reservation first, shrinking the row by what it took and deleting it when nothing is
left, and then the first-expiring order, each lot's take capped at what no other sample has reserved.

Inventory cannot check that a reserved sample exists or is at the site the payload names: no module reads another's
tables, and lab tells inventory of a sample only when a result is captured. A reservation for a sample that does not
exist holds stock until it lapses; the caller's analyst role at the named site is what authorizes it. Reservation is a
bench action of its own rather than a side effect of assigning analyses: the assignment is lab's, inventory cannot see
it, and lab may not call inventory, so the bench reserves when it assigns. `ReleaseReservation` declares no role: it
deletes only the rows of the instance that sends it.

**Hypothesis 3 is refuted for its second instance, through the same hook.** Measured in `tests/test_reservation.cpp`
over a real `RemoteServer`: closing the holder's connection frees the reservation, and the second bench takes the lot
without waiting for the hour. The race was measured over ten rounds of two threads with both benches alive: one
reservation and one named refusal each round, and no other failure. The hook is again the instance's destructor, with
again its costs (decision 37): database work on whatever thread drops the last reference (inferred, as in decision 37,
from `closeConnection`'s documentation; not measured for either lease), a failure that can only be logged, and nothing
released by a crash. And again the lapse is not told: a bench watching `Inventory_Reservation` and `Inventory_Lot` hears
nothing of a lapse on disconnect over a one-second window, measured on the same connection; a release, which is an
action, is heard.

The release on reclaim is now an action too: `BRIDGE_REGISTER_RECLAIM(lims::ReservationModel, lims::ReleaseReservation)`,
as in decision 37, and `tests/test_reservation.cpp` (hypothesis 3) measures the second bench hearing
`Inventory_Reservation` and `Inventory_Lot` when the holder's connection closes.

The second lease copied the first's mechanism. By a hand count, 42 lines: the token generator (8: `newToken` in
`inventory/src/models/reservation_model.cpp`), the destructor's release (17: `ReservationModel::~ReservationModel`), the
moved-on check adapted to the lot's version (13: `lotMovedOn`) and the expiry rule (4: the lease-length constant in the
same file, and the two expiry filters in `inventory/src/db/inventory_store.cpp`); `isBusy` is org's and was called, not
copied. None of them is about stock. That is the same hand-rolled guarantee in a second module: a lease tied to a
connection, released on close, and not told to watchers as a change.

The verdict stands: the condition was a release through an existing hook without a timer of the model's own, and that
was measured. What follows from it is that two modules now hand-roll a lease, and both lapses reach no watcher: a
screen watching `Inventory_Lot` keeps showing a `reserved` quantity that has lapsed, and nothing tells it to refresh.
The lapse at the hour is as untold as the lapse on disconnect: it is a rule applied when rows are read and runs no
action, so nothing declares an effect for it (inferred from reading the code; the measurement above covers only the
disconnect).

Task 8 must specify the seam: a lease that morph holds for a model, whose lapse, by disconnect or by expiry, is
announced to watchers as the model's declared effect. It would replace the token, the destructor's release, the
moved-on check and the expiry rule, and give the lapse a place to be told from. Nothing is built for the seam here.

### 48. A stock change in one company reaches another company's watching stock keeper (hypothesis 7, second instance)

**Hypothesis 7 is confirmed for its second instance, and what leaks is the same as decision 40's `changes<>` case.**
Measured in `tests/test_two_company_stock.cpp` over a real `RemoteServer`, with company A's stock keeper watching
`Inventory_Lot` and `Inventory_Movement` on a connection of her own: a lot recorded by company B's stock keeper is
heard on company A's connection ("sent to company A: Inventory_Lot as a whole" and "sent to company A:
Inventory_Movement as a whole", printed by `-s`), so company A learns that the other company's lots and movements changed, and when, not which lot. A lot
recorded at company A is heard (the control). `RecordOpeningLot` declares `changes<LotStockView>` and
`changes<StockMovementView>`, which is why no key is sent; `Inventory_Lot` is registered with a key
(`record::key<&LotStockView::lot>`) and without `privateKeys`, so an action of inventory that declares `updates<>` on
it would send company A the lot's id, as `ApproveInvoice` does for invoices (inferred from decision 40's measurement
of the same fan-out; no inventory action declares `updates<>` on a stock record, so it was not measured for stock).

What is measured is the company-granularity leak: that the other company's lots and movements changed, and when.
The row half (a lot's id through `updates<>`) is inferred for stock, as above. That the fan-out re-authorizes each
watcher at the model and action level and never asks whether the record is in a scope the watcher can see is
inferred from the fan-out's documentation, as in decision 40. Decision 40 judged this the framework's documented
design, not a defect, and named the trigger for a seam: stock needing the same workaround (per-company record names,
or `privateKeys` on a tenant-owned record). Stock needed neither, and `privateKeys` would not hide a keyless
`changes<>` event. Whether existence and timing leaking across two modules warrants a seam is the question Task 8
decides. A screen over these records, rather than a raw watching connection, was not measured.

### 50. lims's screens are held to committed mockups through a kit, two catalogues and side-by-side grabs

Every screen formats money, balances, days, quantities and states through `screens/kit/`, so no screen shows a raw
id, an enum name or an unformatted number; English and German catalogues, kept per module and merged into the bundle,
must hold the same keys. The width-class helpers are morph's (`ui::widthClass`, `ui::byWidth`): every screen lays out
through them. `LIMS_SCENARIO=1` seeds the mockups' scenario through the models, and
`scripts/shoot_lims.sh` grabs each screen at both widths beside its mockup; each module's screens, scenario,
catalogue and grabs live in files of their own, so screen tasks merge without touching each other's lists. The design
names the invoice editor, the goods-receipt dialog and the print view as hypothesis 9's instances in its table and
calls them hypothesis 10's in its Part D text; they are hypothesis 9's (an action spanning several models, a
document layout), and hypothesis 10 is the large lists; the design's sentence now says 9. `IMPLEMENTATION.md` rule 2
exempts lims's look, and only lims's.

### 51. A person has a display name, kept by org beside the principal

A principal is a login; org keeps a display name per principal (`org_people`), set by the person or by a supervisor of
one of their companies (`SetDisplayName`), and every user view carries it. Screens name a person by mapping a
principal through the users list (`kit::personName`), and fall back to the login where no name is set; a refusal that
names a person carries the name the server resolved (`OrgModel::displayNameOf`). The rule relates two principals,
which the declared table's role and scope cannot say, so the model checks it and the action is listed as open. A
person who holds no role anywhere is named by no supervisor, because no company is theirs yet; they name themselves.

### 52. A refusal reaches a screen as a code with its arguments, and the screen words it

Every lims error is a `morph::model::ActionRefusal`: its class gives a default code (`lims.refusal.conflict`, ...) and
a refusal a screen shows gives a specific one with its arguments (`lims.billing.invoiceLeased`, holder). A person
named in a refusal is named by the display name the server resolved. The code travels in the `err` envelope beside
the message; a screen shows `refusalText`, the catalogue's words for the code in the user's locale, or its class's
sentence, and never the message, which stays what lims logs and its tests read. Every code a module throws is listed
beside it, and a test holds both catalogues to the list. A refusal that withholds a scope or a record's existence
(`Forbidden` and `NotFound` from the declared authorization) keeps its class code and carries no argument, so the
words say no more than the message does.

### 53. The shell's switcher, counts, search, inbox and principal menu are declared, and morph draws them

lims declares its shell as data (`ShellParts`, `screens/lims_shell_parts.cpp`): the scopes the caller can see
(`ListMyScopes`), each module's open work through that module's own count (`CountSamplesToVerify`,
`CountOpenInvoiceWork`, `CountClosingPeriods`, `CountPendingRequisitions`), a search action per module
(`SearchSamples`, `SearchInvoices`, `SearchAccounts`, `SearchStock`), the approvals inbox's sources
(`CountPendingApprovals`, `CountPendingRequisitions`), and the signed-in person's name and roles
(`GetSignedInUser`). One action type belongs to one model, so the counts are four actions composed by the
declaration, not one action in four modules. morph's shell draws each part on both frontends and hands the chosen
scope to every screen as `env("context")`. Nothing in morph knows a company, a module's work or a record kind.

A scope is a company, which departs from the mockup's switcher: it offers a company and a site ("Rheinlab Analytik
GmbH · Köln", with "All sites" beside each). The context is one JSON string or integer, and every list a screen reads
is keyed by company, so the option's value is the company's id and a screen passes `env("context")` into a
`CompanyId` member as it is; a value that named a company and a site would need a structured context, which
`env("context")` is not. The option's second line is the company's base currency and how many of its sites the caller
can see (`EUR · 2 sites`, worded from the catalogue in the session's language), and a person who holds a role at one
site of a company sees that company with that one site counted. Where a screen needs a site, it asks for it itself.
`kit::pageHead` reads the context today: the eyebrow names the module and the chosen company. No list
passes it into a query yet.

A count is a `Count`: `OpenWork<Source>` carries one, which a client reads as a whole, non-negative number whether it
arrives as a plain integer or as the bare exact value `{num, den, dp}` that a `Count` is written as. `OpenWork<Source>`
and `SearchHits<Source>` are defined once in org and instantiated per module with the record the answer is derived
from, so a count is its own keyless, derived record: a sample's change refreshes the lab's count and no other
module's.

A count and a search answer about the companies the caller can see and nothing about the others: a company the caller
cannot see counts zero and finds nothing, the same as a company with no work. A search matches the start of a
reference, number, code or lot number (and of a client's or account's name), ignoring case, answers at most eight
hits and the exact total. A hit names the screen that opens the record and its params; those screens are
`lims.lab.sample`, `lims.billing.invoice`, `lims.ledger.accounts` and `lims.inventory.stock`, and nothing checks a
hit's screen yet, because the server cannot read a screen named inside a reply.

The bundle declares a module's count and search only when the module lists a screen, and the inbox only when
`lims.approvals` is registered. The registry refuses a part whose module no registered screen has, or whose inbox
screen is not registered, when the parts are set, so a part cannot be declared ahead of its screens. A person the
catalog hides a module from (a person with no role has no billing or ledger screens) is drawn the shell without that
module's count, search source or inbox, and the client reports nothing.

The grabs of the org screens beside `Shell.dc.html` (expanded and compact, `scripts/shoot_lims.sh`) differ in these
ways. Domain: the scope is a company, as above; the person's second line is empty, because a role is an enum name here
and the mockup's "Lab director" is a title no model holds. Pending: the global search, the approvals inbox, the
module groups with their counts and icons, and the page head appear as the module screens land, since the real
bundle declares them only then. Framework: the chevron, the product mark, the help button, the person's avatar and the
connection and version footer are drawn; the help button is a wide `?` where the mockup has a square icon button, the
mark is round, the person's menu has no title line, and the product's "ERP" tag is not drawn. Screen: the switcher's
second line shows the currency and the number of sites, where the mockup shows the chosen site and the currency.

### 58. The journal and the trial balance load every row they page or total (hypothesis 10, first instance)

**Hypothesis 10 is confirmed for the journal and the trial balance.** Measured in `tests/test_ledger_scale.cpp` on the
`linux-everything` Release build (clang `-O3`, SQLite on disk, one process, rows written through `DataMapper` in
transactions of 10,000): `ListEntries` over 10^6 posted two-line entries took 527,574 ms with every entry loaded
(resident memory 46 MB to 1,907 MB, peak 46 MB to 2,777 MB), and a page of 50 through `table::apply` over what it
returned took 140 ms. A trial balance over 10^7 posted lines (5 * 10^6 entries of up to 10^9 minor units) took
168,209 ms and peaked at 10,857 MB; its totals equal the independently accumulated `int64` sums exactly, so it
answers, but by loading every line, which is not the production criterion. The inference in decision 30 (about 11 s at
10^7) was a time estimate that assumed the lines fit in memory; the measured time is 168 s and the memory it left out is
10.9 GB. `ListEntries` then made about five queries per entry, so most of its time was that pattern. It now reads the headers
in one query, the accounts once and the lines 500 entries per query: on the Windows `cl-qt-release` build with
SQLite's ODBC driver, a `ListEntriesPage` of 50 at offset 500,000 of 10^6 entries took 34,902 ms. Writing the rows took 25 s and 121 s. Not measured: other hardware, other databases.

The first case's run was 592 s against a 600 s ctest limit, so a case named for a 10^6 or 10^7 table has a 1,800 s
limit (`cmake/morph_add_rung.cmake`); both are `Stress:` cases and outside `ctest -L ladder -LE stress`.

The sample and ledger lists (`ListSamples`, `ListEntriesPage`) read the caller's rows with one query and answer
with `table::apply`, so their order, filters and total are the engine's on every surface. The total is the count up
to `QueryLimits::totalCap` (100,000 rows) and omitted above it, so the 10^6-entry page has none.

The trial balance sums `company_num` per account, side and denominator in the database and adds the few sums per
account exactly. This is not the brief's sum of minor units: the ledger's own tests hold 5 * 10^18 whole units as a
figure that reports exactly, which is 5 * 10^20 minor units and does not fit `int64`. The boundary it keeps is the old
one up to the denominator: a sum of numerators of one denominator past `int64` is refused even where it would reduce
to a representable value. SQLite's `SUM` raises `integer overflow` rather than wrapping (measured by a test, not read
from the manual), and the ledger reports that as `OutOfRange`.
The trial balance over 10^7 lines took 3,885 ms with peak memory 41 MB, one run on the same build and machine as
above; its totals equal the independently accumulated sums exactly.

### 59. Instruments, plates, stability studies and the lab overview each show something the sample screens do not

Each has its own model in the lab module, keyed records, declared effects and a screen under `screens/lab/`. They are
kept because each is the only example in lims of one thing:

| Screen | Model | What it shows |
|---|---|---|
| `lims.lab.instruments` | `InstrumentModel` | A view that changes by the clock. A calibration falls due and a booking ends with no action run, so the model declares when with `BRIDGE_REGISTER_CHANGES_AT`, and an open screen shows the new badge on its own. One dialog runs four actions. |
| `lims.lab.plates` | `PlateModel` | Editing locally and saving whole. The screen keeps a draft only while there are unsaved edits, sends it with the version it was edited from, and the model refuses a layout that somebody else saved meanwhile. Drag and drop, selection and arrow keys are expressions over lists. |
| `lims.lab.stability`, `lims.lab.stabilityStudy` | `StabilityModel` | A wizard whose steps end in one create, so a study is stored with all its pulls and tests or not at all. The screen warns about a rule (the containers) that the model checks again. |
| `lims.lab.console` | `LabOverviewModel` | Aggregates. `LabOverviewView` and `ControlChartView` are keyless records declared as derived from samples, results and roles, so a result captured on another screen refreshes them and no action names them. The chart's mean and standard deviation are `expr/1` functions. |

Registering an instrument needs the supervisor role at its site; every other write needs any role there. What these
screens leave out: an instrument holds no qualification record and is not tied to the results it measured, a
plate has one template (`lims::plate`) and no readings, and a stability pull is recorded as taken but opens no sample.

The names of the wizard's steps and its buttons are English in every locale, because `StepperStep::label` and the
button labels of `StepperOptions` are plain strings that no catalogue reference fits in.

### 60. The lab's screens run on `SampleModel`

The sample list, sample receipt, result entry, review and approval, and the audit trail (`screens/lab/`, ids
`lims.lab.*`) are the lab module's screens over samples. Each lists samples through `ListSamples`, filtered on the server by the
table query, and works on the chosen sample through its keyed `SampleModel` instance, attached with `OpenSample`, so
every screen showing a sample shares its instance. Every write is one of the sample's own actions, and the model alone
decides what is allowed: the screens offer an action only in the state it applies to, and show the model's refusal
when it is refused anyway. What they do not do yet:

- Receipt records no condition of the container (temperature, seal, storage location): `ReceiveSample` takes none,
  so the screen asks for none.
- Review verifies and publishes without an e-signature.

The audit trail is the journal `GetAuditTrail` reads. The server attaches one file log, `lims_sample_actions.jsonl`, to
every `SampleModel` instance (`attachSampleLog`), to the model and not its holder, so each action is written once; the
log belongs to the server's main thread, and `GetAuditTrail` awaits its entries there.

### 61. An e-signature is checked and stored by `SigningModel`

The e-signature (`screens/lab/esignature.cpp`, id `lims.lab.esignature`) signs a record with a meaning (approved,
reviewed, authored) and a reason, through `SignRecord`, which needs the verifier role. The signer proves it is them
with a signing password of their own, which they set with `SetSigningPassword` and a supervisor clears with
`ResetSigningPassword` (never their own). lims has no sign-in password, so the signing password is the only secret it
keeps: one row per person in `org_signing_credentials`, holding a random 16-byte salt and a PBKDF2-HMAC-SHA256 digest,
compared in constant time. Every check claims an attempt before it compares, by a conditional update of the count, so
attempts made at once are each counted; a right password clears the count, and after five wrong ones in a row the
person can neither sign nor change the password until a supervisor resets it. A wrong password is refused with
`lims.sign.wrongPassword` and the attempts left; the screen sends the password and shows that refusal, and never
judges a password itself. A signature is a row in `org_signatures`, never updated or removed.

The password members of `SignRecord` and `SetSigningPassword` are `morph::Secret`, so their journal entries show
`[secret]` where the password was, and neither action is queued offline or offered as a chat tool. The review screen does not ask for a signature yet.

## Findings raised by this rung

- **A data migration that copies rows needs raw SQL.** Lightweight's migration builder inserts literal rows only, so
  moving `lims_operators` into `org_role_assignments` is one `RawSql` `INSERT ... SELECT`
  (`lab/src/db/schema.cpp`, migration `20261109000004`), under IMPLEMENTATION.md rule 4's escape tier. Upstream: a
  search of LASTRADA-Software/Lightweight's issues for "migration insert select" finds none for this; none was filed.
  Dropping an index by its name is raw SQL too: the migration builder drops an index by column
  (`org/src/db/org_schema.cpp`, migration `20261120000003`).

- **A conditional UPDATE is the query builder, not the DataMapper.** The ledger changes an entry's state or its
  reversed mark only where the row still holds what the action read (`state` is Draft; `reversed_by_id` is NULL), and
  a statement that matches no row is a `Conflict`, so two callers acting on one read cannot both succeed.
  `DataMapper::Update` writes by primary key alone and has no WHERE of its own, so `ledger_entries.cpp` builds the
  statement with `Connection().Query(table).Update().Set(...).Where(...)` and counts the rows the cursor reports. That
  is the typed query tier, not raw SQL. The race is simulated, not run concurrently: the tests make a trigger mark
  the original between the read and the mark, which fails with the guard removed; the post guard's condition has no
  such seam, so only its zero-row handling is tested.
  Billing's `draftInvoice` claims each line the same way (`state` is Unbilled) and counts the rows. Billing and
  inventory each hold the two-line helper that executes the builder's statement and counts the rows (`changedRows`);
  it is Lightweight usage, not a morph seam, so it is copied rather than promoted.

- **A source key is bound to one posting body.** The ledger records a posting once per company and source key. A
  repeat of the same request (date, source reference, currency, rate, and every line's account, side and amounts,
  compared by value) answers the first entry and writes nothing, even after the dated rate or the period has
  changed; a repeat with a different body is a `Conflict`, because answering the first entry would tell the poster
  its changed document was booked. Two simultaneous first calls with one key record one entry: the second waits for
  the first's write lock, finds the key recorded and answers as a repeat, and a record that still loses to the
  unique index reports `AlreadyRecorded`, so that call rolls back and answers the winner's entry.

- **SQLite foreign keys are not enforced on the lims connection.** `PRAGMA foreign_keys` answers 0 there (measured by
  a test), so the foreign keys the ledger migration declares (line to entry, line to account, entry to period) are
  declared but not enforced. What keeps a line on its own company's chart is the company filter in the ledger's
  account lookup, and a read of a line whose account is gone is refused rather than shown with an empty code.

- **`ModelKey` rejected strong id types. Closed upstream.** `BRIDGE_MODEL_KEY`
  routes the key through `keyToString`, whose concept admitted only
  `std::integral` or `std::string`, while `IMPLEMENTATION.md` rule 3 mandates
  a strong id struct for entity identity. `ModelKey` admits a strong id wrapping a raw key
  (`WrappedModelKey`) now, so no rung carries a hand-written block —
  `SampleModel` keys on `SampleId` itself, and an empty id is refused
  by `keyToString` instead of dereferenced.
- **a forms schema is a pure function of the compiled action type.**
  **Partly closed upstream.** Per-instance *values* now reach the framework's
  own keys through `morph::forms::InstanceConstraints`: the two analysis
  versions declaring 3 and 1 decimal places serve `"x-decimalPlaces":3` and
  `"x-decimalPlaces":1`, and a reading outside the served specification range
  is flagged (`ResultView::outOfSpec`) instead of being stored with nothing
  recording it. What remains is the structural half — the schema's *shape* is
  still a function of the compiled type, so a rung whose definitions are data
  needs one compiled action per unit family rather than per analysis. That is
  what runtime custom fields run into head-on.
- **a journal entry from an older build decodes leniently to defaults, with no
  signal.** **Closed at the framework level; this rung's own audit
  reconstruction has not adopted it.** `journal::replay()` now stamps every
  entry with `morph::model::payloadFingerprint<Action>()` and throws
  `SchemaMismatchError` when a recorded entry's shape disagrees with what the
  running build decodes it as, instead of silently degrading to defaults (see
  `docs/spec/journal/journal.md`, "Payload schema fingerprint"). This rung's
  own `SampleModel` audit-trail reconstruction
  (`sample_model.cpp`) calls `ActionTraits<X>::resultFromJson` directly rather
  than `journal::replay()`, so it still has no fingerprint check and a renamed
  field still decodes to its default with no signal — decision 17's
  "What that does not cover, stated plainly" is accordingly still
  live for this rung specifically, even though the framework question it
  raised is answered. (Filed; closed upstream.)
- **A schema's `required` array can silently contradict its own `x-rules`.**
  **Closed.** `schemaJson`'s required-by-default rule put both
  `value` and `qualifier` in `required` while the `exactlyOneOf` entry beside
  them said at most one may be engaged — an unsatisfiable form. `schemaJson<A>()`
  now rejects exactly this at generation, throwing
  `morph::forms::UnsatisfiableFormError` from `detail::rejectUnsatisfiableRules`
  (called from `mergeSchemaExtras`, the one place both halves are in hand), so
  the contradiction is a loud generation-time error instead of a silent one —
  documented in `docs/spec/forms/forms.md`, "Unsatisfiable declarations", whose
  worked example is this rung's own `CaptureConcentration`. The sanctioned
  escape (`optionalFields`) is still what makes the rule the only gate on the
  pair; `CaptureConcentration`'s own doc comment
  (`lab/include/lims/lab/dto/result_dto.hpp`) explains why it is still needed even
  though omitting it is now a loud error rather than a silent one. Guarded
  here by a test asserting `required` is exactly `["analysisVersionId"]`.
- **the three shipped `IOfflineQueue`s disagree about repeated idempotency
  keys.** **Closed.** `InMemoryOfflineQueue` admits the duplicate;
  `FileOfflineQueue` and `SqliteOfflineQueue` dedup — a deliberate
  strengthening the base contract permits but did not document. The
  interface header (`include/morph/offline/offline_queue.hpp`) now states the
  hit semantics explicitly: a dedup hit is first-write-wins with silent
  payload loss, matching what `docs/spec/offline/offline.md` already said.
- **the offline write path has no model-side seam.** Rule 1 says all domain
  logic lives in models; the offline spec says enqueue-on-failure is the
  application's job at the dispatch site; and a disconnected field client has
  no model to put it in anyway. `FieldOutbox` is this rung's app-layer answer,
  and it carries a real invariant (a client's own successive offline edits must
  chain), not glue. **Dispositioned as app-layer by design:** rule 1 names the
  carve-out and `docs/spec/offline/offline.md` records the reasoning and the
  boundary; a framework primitive is reconsidered when a third rung grows its
  own enqueue path.
- **`MORPH_BUILD_OFFLINE_SQLITE=ON` breaks the build on macOS with a non-Apple
  clang.** `FindSQLite3` resolves the SDK's whole `/usr/include`, which is then
  injected as `-isystem` ahead of libc++'s own headers. The repo's own
  `morph_offline_sqlite_tests` target fails identically, which is why the
  durable queue had never been built here before.
- **`x-rules` has one client-side evaluator and no shared corpus.** **Closed.**
  A shared corpus pins the compiled evaluator
  (`morph::forms::allRulesSatisfied`) to the forms engine's: one checked-in
  file, `tests/data/rule_corpus.json`, is driven through both —
  `tests/test_forms_rule_corpus.cpp` on the compiled side,
  `tests/test_forms_engine_corpora.cpp` on the client side — so a rule kind
  added to one evaluator and not the other fails a shared test instead of
  shipping silently divergent. A client outside morph still has to
  reimplement the vocabulary; the corpus is what keeps that reimplementation
  honest against the compiled evaluator's behavior.
- **a ladder test whose name contains a semicolon never gets its
  `ladder-<rung>` label.** **Closed.** `catch_discover_tests` applies the rung
  label to every case itself. Only the `journey` and `stress` labels come from
  a step that iterates `IN LISTS`, which splits such a name, so
  `morph_add_rung` refuses a `Journey: ` or `Stress: ` name with a semicolon at
  configure time.
- **a `Quantity`'s exact decimal can only be rendered with its unit appended.**
  **Closed.** `toDecimalString(quantity)` (`include/morph/util/quantity.hpp`)
  is now the public decimal-only renderer — the exact numeric half of
  `toString`, no unit suffix, `"N/A"` for an empty quantity — so a view that
  places the number and the unit separately (a table with the unit in its
  column header, a right-aligned suffix) asks for the two halves independently
  instead of concatenating them and chopping the suffix back off.
- **`Model::onBackendChanged()` runs with no session.** **Closed as a
  documentation correction, not a code gap.** `LocalBackend` never consults an
  authorizer at all, so no version of this hook could ever carry a *verified*
  principal — a session-plumbing fix was the wrong ask. `switchBackend` still
  posts the hook onto the model's strand where `session::current()` is null,
  and `docs/spec/offline/offline.md`'s "Conflict resolution on replay" section
  now says so explicitly instead of implying the seam can authenticate a
  replay. Found by driving replay through `switchBackend` rather than calling
  the hook directly — the §7 suite's own helper had been supplying a session
  the framework never does.
- **Models cannot self-journal without the registry/dispatcher path.**
  `IModelHolder::recordIfAttached` fires only for holder-constructed models,
  so a plain-constructed one — the only kind a unit test has, and what
  `IMPLEMENTATION.md` rule 5 requires the audit trail to be tested through —
  records nothing, so a model that journals carries its own
  `attachActionLog`/`logAction` pair; this rung shares one copy between its
  two models (`lab/include/lims/lab/core/self_journal.hpp`). Not
  filed as a separate finding pending a decision on whether "models do not
  journal, dispatchers do" is the intended contract — but if it is, the
  contract makes the "reconstructible from the journal alone" DoD untestable
  at the model level, which is worth stating in
  `docs/spec/journal/journal.md` either way.
- **One compiled action type per unit family, not per analysis.**
  `Quantity`'s unit and precision are template parameters, so a catalogue
  whose analyses are *data* cannot produce a result-entry action per
  analysis. `CaptureConcentration` covers every mg/L-denominated analysis
  and a second family (amps, temperature, pH) needs a second action type.
  This is the concrete shape of the README's "schemas become data" strain
  point and it bounds §4 as well.
