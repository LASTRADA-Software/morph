# AGENTS.md

Working agreements for any agent or contributor making changes in this
repository. Applies to every tool — the filename is the cross-tool convention,
not a Claude-specific one.

## File what you find — inside the bar

**A finding that clears the bar below gets an issue, even when it is outside the
task you are on.** A defect noticed in passing and left unrecorded is a defect
nobody will find again on purpose — the conditions that surfaced it were
incidental, and they will not recur to order.

### The bar

This repository tracks **defects in shipped library behaviour** — `include/morph`
and `src`. Everything else is fixed in place when it blocks you, and not tracked.

| Finding | What to do |
|---|---|
| A defect in `include/morph` or `src` | **File it.** |
| CI, build or lint *configuration* | Fix it in the change that needs it. **Do not file.** |
| A defect in an `examples/` rung | Fix inline if you are already there. **Do not file.** |
| The *same* example defect in a second place | **File it against `include/morph`** — it is a missing framework seam, not two bugs. |
| A fix smaller than the issue describing it | Make the fix. **Do not file.** |

`examples/` is a **detector, not a product**. It exists to prove the framework
works and to surface framework gaps. Keep it building and its unit and GUI tests
green; do not maintain it to production quality, and do not open tickets against
it. When a rung needs the same hand-rolled guarantee twice, that is the signal
the framework is missing something — promote it (morph#789 is the worked
example) rather than repairing the rung again.

**Why this bar exists.** It was measured on 2026-09-23: one day's landed changes
ran roughly **6:1 scaffolding to library** — `examples/` +2658 lines, `scripts/`
+1923, `tests/` +1809, against `include/morph` +1171 — and 7 of the 9 open
`area: ci` issues had been filed that same day. An unbounded filing rule makes
the backlog self-replenishing: it closes and regenerates at the same rate, so
merging pull requests stops reducing it.

### Inside the bar, file the awkward cases especially:

- **Findings that contradict the work you are doing.** If a fix reveals the
  issue it closes was mis-framed, say so in the issue rather than quietly
  shipping around it.
- **Findings with weak evidence.** File them with the evidence you actually
  have, and label it as weak. "Observed once in CI, not reproduced in 25 local
  runs on another platform" is a useful record; silence is not.
- **Findings you cannot size.** An unquantified report beats an unrecorded one.

Do **not** fold an unrelated finding into the current change. File it, link it,
and keep the change you are making about one thing. If it belongs to the change,
it is not a separate finding. The same defect in another place belongs to the
change; see "Fixing a defect everywhere it occurs".

### What a filed issue must contain

- **A verification status, stated plainly.** Say what you measured, on what
  revision, and what you did *not* verify. Distinguish "reproduced" from
  "inferred from reading the code" — both are legitimate, conflating them is
  not.
- **Real output**, not a paraphrase of it, wherever a claim rests on a
  measurement.
- **What would change the verdict** — the condition under which the issue should
  be closed, or re-opened.

### Labels

Apply descriptive labels (`bug`, `enhancement`, `documentation`, `area: *`).

**Do not apply a `triage: *` label by hand.** That verdict is the output of an
assessment, not a self-assessment by whoever wrote the issue — it is assigned by
running the `triage-issue` skill (`.claude/skills/triage-issue/`). An author
labelling their own issue `triage: valid` records only that they thought it
worth filing, which every open issue already implies.

## Keep each pull request reviewable

A pull request is small enough that a reviewer can read every changed line of it.
Above that size only the automated checks look at the details: of the 772
findings in the second bug hunt of December 2026, about a third trace back to one
pull request of 152,000 added lines.

- **Aim for at most 1,000 changed lines in `include/morph` and `src`.** Tests,
  specs, generated files and pure moves do not count. The number is a guide,
  not a CI check. A larger pull request says in its description why it cannot
  be split.
- **Plan the split before writing the code.** List the pull requests in order in
  the feature's issue or plan. A feature normally divides into its types and
  rules, then the server side, then each front end on its own.
- **Each part stands alone.** It builds, passes the tests, and carries the tests
  and the part of the spec for what it adds. Tests are not left for a later part.
- **An unfinished feature is refused, not ignored.** Until the part that
  implements a key, mode or action is merged, using it is an error. Input that is
  accepted and has no effect is a defect.
- **Moves and renames go separately** from changes in behaviour, because a moved
  file hides the lines that changed inside it.
- **A batch of fixes is split by subsystem**, so that each part can be reviewed by
  reading one spec.

## Comments and documentation

A comment, and a page under `docs/`, states **what the code does now and why**.
Nothing else.

- **No history.** Not what the code used to do, not what was tried and
  abandoned, not what a change replaced. `git blame` and `git log` hold that
  accurately and permanently; a comment holds a copy that starts rotting the
  moment the next change lands. Reach for blame when you need the story.
- **No issue numbers, no commit hashes.** A reader should not have to leave the
  file — or reach a tracker — to understand the line in front of them. If a
  ticket's reasoning is worth keeping, keep the *reasoning*, in the reader's
  own words, at the place it applies.
- **Reasoning stays, and is the point.** "Why this and not the obvious
  alternative", "this bound is what the hardware gives us", "this order matters
  because the lock is held" — none of that is history. It is a current fact
  about a current constraint, and it is the most valuable thing a comment
  carries.

Length follows from the rules rather than from a limit: once the history and the
citations are gone, a block that ran for eighty lines is usually five.

The one exception is **public API documentation**, which is exempt from brevity
and not from the rules above. Doxygen runs with `WARN_AS_ERROR =
FAIL_ON_WARNINGS`, so every public symbol keeps complete
`@param`/`@tparam`/`@return` — write those fully, and still without a ticket
number in them.

A worked contrast:

```cpp
// BAD — history, a citation, and a reader sent elsewhere
// Until morph#604 this used notify_one, which lost a wakeup when two
// waiters blocked on different predicates (see also morph#489's comment).
// Restored to notify_all in a1b2c3d.
_cv.notify_all();

// GOOD — the current constraint, in place
// notify_all, not notify_one: waiters block on different predicates, so a
// single wakeup can land on one whose predicate is still false and be lost.
_cv.notify_all();
```

## Verify rather than assert

A control that reports success while measuring nothing is the failure mode this
repository has hit most often — an invalid coverage config, a sanitizer job with
no instrumentation, a filter over an invariant body, a conformance suite that
drove neither implementation, a compiler cache reporting 97% over half the
build.

So, before claiming something works:

- **Ask whether the check would still pass if the feature did nothing.** If it
  would, it is not evidence. Mutate the feature and confirm the check fails.
- **Compare against what the thing is supposed to cover**, not just against its
  own report. A cache reporting a hit rate says nothing until you know how many
  compilations it was offered.
- **Run the measurement on a configuration where the feature can appear.**
  Measuring a rung-4 feature on a rung-2 build proves nothing about the feature.

State results as measured or as inferred, and never round the second up to the
first.

## Designing the tests for a library change

Line coverage records that a line ran, not that anything checked what it did,
and it cannot see code that was never written. A defect that is a *missing*
roll-back, catch, check or case sits on lines every test already executes. On
2026-12-11, twenty bugs from one sweep were reproduced against a tree with ~90%
line coverage, and the whole open backlog after them: 137 confirmed defects.
In most of them an existing test ran the faulty line. What they slipped past:

| Defects | Escaped past |
|---|---|
| 43 | **State and operation** — a combination nobody tested (a call in flight and a second operation, a restart after a rotate) |
| 41 | **Spec rules** — the spec stated the rule; no test enforced it |
| 17 | **Limits and closed sets** |
| 8 | **Spec gap** — the spec never said what should happen |
| 7 | **Key scope**, 7 **Platform**, 5 **Failure halfway**, 5 **Fails without the fix**, 2 **Host code throws**, 2 **Decode into a live object** |

Most of these are decided when the spec is written, not when the test is: a
spec that names its states, limits and failure behaviour hands the test author
the cases. So the questions below apply twice — to the spec, when it is written
or changed (see "Writing a spec" under *Design specs*), and to the tests of
every change to `include/morph` or `src`. The pull request description says how
each one is covered: the test that covers it, or `n/a — <why the case cannot
arise here>`. A bare `n/a` is not an answer.

- **Spec rules.** Every spec sentence the change touches that says *must*,
  *never*, *always* or *agree* has a test that names it. A rule that holds for
  every implementation of an interface goes in that interface's conformance
  suite, not in one implementation's tests, or the next implementation is free
  to miss it.
- **Fails without the fix.** The new test was seen failing before the change,
  or against a deliberately broken copy of it. A test that would pass if the
  feature did nothing is not evidence: a secrecy test whose input never holds
  the secret, a fault test that injects only the fault the code already
  handles.
- **Failure halfway.** For every call that can throw or fail, especially I/O
  and anything after the first mutation: what state is left behind? Assert on
  the state after recovery — reopen the file, rebuild the model, count the
  rows — not only that the call threw. A completion must settle on every exit.
- **Host code throws.** Every callable a host supplies (callback, dependency,
  queue verb) is either documented no-throw or guarded, and a test makes it
  throw.
- **State and operation.** List the fields that change an operation's meaning —
  an outcome, an engaged/empty flag, a sealed/active segment, a restart — and
  cross each with each operation. Tests built only from the success value of a
  field test half the type.
- **Decode into a live object.** A type with state beside its wire members is
  read into an already-populated object, not only into a default-constructed
  one. That is how models and state structs are normally decoded.
- **Key scope.** A new registry or map key: what is it unique *within* — per
  process, per model, per principal? Test two owners with the same name.
- **Platform.** `long`, `wchar_t`, `long double`, `std::filesystem::path::string()`,
  locale and code page, and rounding through floating point all differ
  between the platforms CI runs. A behaviour documented as
  platform-independent gets a checked-in expected value, so the platform
  that disagrees fails. Platform-specific code is built on its platform by
  some CI leg, or the gap is filed.
- **Limits and closed sets.** A limit is enforced before the resource it
  bounds is spent, and a test shows it. A dispatch over node kinds or ops is a
  `switch` over an `enum` that lists every enumerator, so `-Wswitch-enum` names
  it when a kind is added; never a fallback that silently accepts a new kind.
  The build also runs `-Wswitch-default`, so the switch keeps a `default:`
  beside the last case, with a comment saying it is there only for that
  warning. The
  return of every C call that can fail (`sqlite3_step`, `fflush`, `fsync`) is
  checked.

## Fixing a defect everywhere it occurs

The case that was reported is one example of a mistake, and the same mistake is
usually made in more than one place. Of the 772 findings in the second bug hunt
of December 2026, 46 named a finding of the first, mostly as a case its fix had
missed: a read error handled in one journal function and not in the repair path
beside it, Enter with a modifier fixed for buttons and not for inputs or menus.
The test that fails without the fix passes in all of these, because it only
covers the case that was reported.

So every fix to `include/morph` or `src` does the following:

1. **State the pattern**, not the symptom, in one sentence: "a read that fails
   part way is treated as end of file", not "`entries()` loses rows".
2. **Search for every other place that has it.** Look at the other callers and
   overloads, the sibling operations of the same type, the other kinds of the
   same enum, every other implementation of the interface, every front end
   (Qt Quick, terminal, recording backend), and the second copy of a rule that
   both client and server apply.
3. **List each place in the pull request description**, with what was done:

   | Place | Result |
   |---|---|
   | `path/to/file.cpp`, `function` | fixed, tested by `<test case name>` |
   | `path/to/other.cpp`, `function` | not affected: `<why the defect cannot occur here>` |

   Say how you searched, so that a reviewer can repeat it. If there is no other
   place, write that, with the search that showed it. A bare "none" is not an
   answer.

Every place that has the defect is fixed in the same pull request, with its own
test or its own row in a shared one. These places belong to the change, so the
rule against folding in unrelated findings does not apply to them. If fixing them
all would make the pull request too large to review, file an issue that lists the
rest and link it from the description.

## Running the tests

Run the tests a change can break, not the whole suite. CI runs every test on
every platform; the local run exists to catch a break before a push, and the
full suite costs most of an hour of CPU to say the same thing.

```sh
cmake --preset cl-qt-release      # once; any Ninja preset whose legs the change touches
python3 scripts/affected_tests.py --build build/cl-qt-release --build-first --run
```

`scripts/affected_tests.py` measures the change against the merge-base with
`origin/master` (`--base` to change it, `--files` to name paths), builds only
the test binaries the change reaches, and runs only the test cases it can
reach, through `ctest`. It decides that from the build's own records, not from
a hand-kept map:

- a changed test source runs the cases defined in it;
- a changed header runs every case whose translation unit includes it;
- a changed library source counts as a change to the header it implements
  (the one of its name beside it or in its module under `include/morph`,
  never another module's header of the same name), and every library source
  that includes a changed header counts as changed too, so a test that
  reaches the code through another header is still run.

Breaking `TableViews::find` and running two whole test binaries showed 11
failing cases; all 11 were in the script's selection of 1444 of 2585.
`--build-first` never builds a target that a ctest case builds itself, such
as a link check that must fail.

Rules:

- **Read what the script reports, not only its exit code.** A file listed as
  *not built in this configuration* (a Qt file in a Qt-off build, POSIX code
  on Windows) has no local test at all. Configure a preset that builds it, or
  say in the pull request that only CI tests it.
- **A build-system change runs everything.** When `CMakeLists.txt`, `cmake/`,
  `CMakePresets.json` or `vcpkg.json` changed, the script exits 2 and selects
  nothing; re-configure and run the full suite of the binaries you changed.
- **Run a new test on its own first**, failing before the fix and passing
  after (*Fails without the fix* above): `ctest --test-dir <build> -R "<name>"`.
- **Qt tests run off screen.** `QT_QPA_PLATFORM=offscreen` must be set for
  any Qt or Qt Quick test binary run by hand; the script sets it when it is
  unset. Without it the tests open windows on the desktop.
- **Build only named targets**, `cmake --build <build> --target <binary>`,
  never the default target: it builds every example and test binary.
- **Compile as few times as you can.** A build here takes minutes to hours.
  Reading, writing and reasoning about code takes seconds. So make the whole
  change first: library, tests, spec, and every call site it moves. Then
  build once. Don't rebuild to check one edit at a time. Read the code to
  settle a question about it rather than compiling an experiment. The
  exceptions are the runs a fix needs: the new test failing before the fix,
  then passing after it.
- **Compare failures by name against the base** when a binary already fails
  on the base in this environment (font metrics under `offscreen`); a count
  hides a swap.

The selection follows includes, so a test that reaches the changed code only
through a callback or a type-erased handle made elsewhere is missed, and so is
a library source whose header has another name and no private header beside
it that only sources of other names implement. That is the trade for not
running everything; CI is the complete check.

## Adding or changing an action

An action that changes data declares what it changes (`BRIDGE_REGISTER_EFFECTS`, beside its
`BRIDGE_REGISTER_ACTION`), and screens never say what to refresh. Work through the checklist in
[`docs/KEEPING-SCREENS-CURRENT.md`](docs/KEEPING-SCREENS-CURRENT.md) for every new or changed action.

## Design specs (`docs/spec/`)

One file per public type or subsystem. There is **no size limit** on spec
files — a spec should be as long as precision requires. These are the
**authoritative design reference** — before making any change to a public type
or subsystem, read its spec file first. The spec captures the reasoning,
invariants, API surface, and design decisions that the code alone doesn't
document. If a change invalidates any part of a spec, update the spec (not
the other way around).

### Writing a spec

A spec is where most defects are prevented or planted: what it leaves unsaid,
each implementation decides on its own, and no test can be written against it.
When writing or changing a spec, state each of the following, or say in the
spec why it does not apply. These are the questions of "Designing the tests for
a library change", asked one step earlier.

- **Normative rules, written to be tested.** Each rule is one sentence with
  *must*, *never*, *always* or *agree*, precise enough that a test can name
  it. "Keys are not repeated", "display and `toDouble` agree on the last
  digit" — and then a test that does exactly that.
- **One rule, one owner.** When two pieces of code implement the same rule —
  a loader and an interpreter, an emitter and a reader, a client engine and
  the server's compiled rules, several execution paths — the spec names which
  one is authoritative and requires a test that feeds both the same input and
  compares them. Without it the copies drift.
- **States and their interleavings.** List the states that change what an
  operation means (outcome, engaged/empty, in flight, sealed/active,
  connected/closed, open/closed screen) and say what every operation does in
  each — especially when a call is still in flight and the next operation,
  a close, a key change, a reconnect or a destroy, arrives.
- **Limits, with their exact edge.** Every bound: its value, whether it is
  inclusive, what happens at the bound and one past it, and whether it is
  checked before the resource it protects is spent. Include the implicit ones:
  integer range, nesting depth, string length, date range, element count.
- **Failure behaviour.** For each operation that can fail or throw: what state
  is left, what the caller is told, and that every completion settles. Which
  host-supplied callables may throw, and what the framework does when they do.
- **Lifetime.** When each thing the subsystem creates — an instance, a file, a
  token, a lease, a subscription — ends, and who ends it.
- **Key scope.** For every key, id or name: what it is unique within (process,
  model, principal, document), and what happens when two owners use the same
  one. For an id that grants access: which check decides, on every path that
  accepts it.
- **Decode and round-trip.** What decoding into an already-populated object
  does, and whether load-then-save returns the input unchanged — for every
  value the type admits, including the awkward ones (separators inside
  values, empty items, finer precision, out-of-range values).
- **Platform.** Anything that differs between the platforms CI runs — type
  widths, path encoding, locale, key events, floating-point rounding — and
  which behaviour the spec guarantees.
- **Closed sets.** Where the spec lists kinds, ops, keys or shapes, say what
  happens to one not in the list — refused, never silently treated as the
  nearest known one.
- **Accessibility**, for anything a user sees or operates: how it is
  announced, and how it is reached and operated from the keyboard.

A spec review checks this list before it checks the prose.

## CI notes

- The Docs workflow runs Doxygen with `WARN_AS_ERROR = FAIL_ON_WARNINGS`:
  every public symbol needs complete `@param`/`@tparam`/`@return` docs or
  the build fails. Reproduce locally with
  `cmake -S . -B build -G Ninja -DMORPH_BUILD_DOCUMENTATION=ON -DMORPH_BUILD_TESTS=OFF -DMORPH_BUILD_EXAMPLES=OFF`
  then `cmake --build build --target doc`.
