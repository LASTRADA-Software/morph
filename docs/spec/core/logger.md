# The `morph::log` logging system — design

`morph::log` is a lightweight, thread-safe logging facility built on C++23
`<print>` and `<format>`. It provides a global log sink, runtime level
filtering, structured records a host can filter and match to a call, and a RAII
guard for test isolation.

There is no logger object to construct — the API is a set of namespace-scope
free functions operating on a hidden `LogState` singleton.

## Contents

- [Log levels](#log-levels)
- [Global state](#global-state)
  - [The default level](#the-default-level)
- [Log-injection sanitisation](#log-injection-sanitisation)
- [Structured records](#structured-records)
- [Level helpers](#level-helpers)
- [Scoped override](#scoped-override)
- [Thread safety](#thread-safety)
- [Failure modes](#failure-modes)
- [Lifetime](#lifetime)
- [API reference](#api-reference)
- [Design decisions](#design-decisions)
- [Limitations](#limitations)
- [Cross-references](#cross-references)

## Log levels

Five severity levels, ordered from most to least verbose:

| Enumerator | Value | Meaning |
|---|---|---|
| `debug` | 0 | Fine-grained diagnostic output |
| `info` | 1 | General informational messages |
| `warn` | 2 | Recoverable conditions worth noting |
| `error` | 3 | Errors that should be investigated |
| `off` | 4 | Suppresses all output when set as minimum level |

The ordering is used for runtime filtering: a message is emitted only when
the sink is non-null **and** `level >= logState().minLevel` (the `uint8_t`
value comparison). Setting `minLevel` to `off` silences everything, and
installing a null sink (`setLogger(nullptr)`) suppresses all output without
crashing.

The level comparison is the hot path and is deliberately made cheap: `minLevel`
is a `std::atomic<LogLevel>`, so the reject decision is a single relaxed atomic
load with **no mutex acquisition** (see [Thread safety](#thread-safety)).

## Global state

A single `detail::LogState` singleton holds:

- **`sink`** — a `RecordSink` (`std::function<void(const LogRecord&)>`) called
  for every record that passes the level filter. Default: a text sink writing
  `[LEVEL] message` to `stderr`, held wrapped as every text sink is, so it
  receives the escaped message (see
  [Log-injection sanitisation](#log-injection-sanitisation)). A text sink
  installed with `setLogger` is held here wrapped in a record sink (see
  [Structured records](#structured-records)). Guarded by `mtx`.
- **`minLevel`** — the minimum `LogLevel` to emit, as a
  `std::atomic<LogLevel>`. Default: `warn` (see
  [The default level](#the-default-level)). Read/written lock-free with relaxed
  ordering; **not** guarded by `mtx`.
- **`mtx`** — a `std::mutex` protecting `sink` and serialising sink invocation.
- **`dropped`** — a `std::atomic<std::uint64_t>` counting records discarded
  because emitting them failed (see [Failure modes](#failure-modes)); read
  through `droppedLogRecords()`.

`minLevel` and `sink` have different concurrency disciplines:

- **`minLevel` is lock-free.** `setLogLevel` is a relaxed atomic `store` and
  `getLogLevel` is a relaxed atomic `load` — neither touches `mtx`. This makes
  the level a cheap, contention-free fast path that both `detail::log` and
  `detail::logFormat` consult before doing any expensive work.
- **`sink` is mutex-guarded.** `setLogger` acquires `mtx` to swap the sink, and
  destroys the replaced one after releasing it, so a sink's destructor may log;
  `detail::log` holds `mtx` for the duration of the sink call, so sink
  invocations are serialised with respect to each other and to `setLogger` /
  `ScopedLoggerOverride`.

The relaxed memory order is intentional: level filtering is advisory (a message
racing a concurrent `setLogLevel` may be emitted or dropped depending on
timing), so no cross-thread happens-before relationship on the level is needed,
and relaxed is the cheapest correct choice.

### The default level

`minLevel` defaults to `warn`: linking morph must not hand the framework a
consumer's `stderr`. The framework traces at `debug` — `RemoteServer` writes a
line for every request it decodes — so a lower default would make every
application that links morph inherit that tracing without asking, enough to
bury the application's own output.

`warn` is deliberately **one value in every build configuration**, not keyed on
`NDEBUG`. `minLevel` is a default member initializer in a header, so a
configuration-dependent one gives translation units compiled with different
settings two definitions of `LogState` — an ODR violation nothing diagnoses,
which would leave the observed default to whichever translation unit constructs
the state. A debug build therefore does **not** enable
debug logging by itself; `setLogLevel(LogLevel::debug)` is the one line that
does, and it is the only documented way to change the level.

morph's own test binaries go further and default to `off`, since expected
error-path records are still noise in a test run. That is a property of the
test harness (`tests/testkit/log_level.hpp`, exposed as `--log-level` and
`$MORPH_TEST_LOG_LEVEL`), not of this library — a consumer sees `warn`.

## Log-injection sanitisation

A log message is a single logical record, and a text sink — the default one
among them — typically writes it as one physical line (`[LEVEL] msg\n`).
User-controlled text containing a newline could otherwise **forge a log line** —
a message like `"login ok\n[ERROR] breach"` would appear as two lines, the
second a fabricated `[ERROR]` record — or corrupt a line-oriented log parser
with embedded control bytes.

**Every text sink receives the escaped message.** The one place that escapes is
the wrapper that holds a text sink as a record sink (`detail::textSink`), which
`setLogger`, `ScopedLoggerOverride` and the default `stderr` sink all go
through. It passes the message through `detail::sanitizeLogLine`:

- `\n`, `\r`, `\t` become the C-style escapes `\n`, `\r`, `\t`.
- Any other control byte (`< 0x20`, or `0x7f` DEL) becomes a `\xHH` escape.
- Printable text — including non-ASCII UTF-8 bytes (`>= 0x80`) — passes
  through untouched.

Rules, each tested:

- A text sink never receives a control byte (`< 0x20` or `0x7f`) in a message,
  whatever the message held.
- A text sink receives a message with no control byte exactly as written: the
  same bytes, and no copy is made (`detail::isCleanLogLine` is checked first).
- A record sink receives `message` unescaped, as written. A structured target
  escapes in its own format, losslessly; escaping first would hand it `\n`
  where the message held a newline.

A host whose text sink wants raw bytes installs a record sink instead and reads
`record.level` and `record.message`.

## Structured records

A sink installed with `setRecordSink` receives each record as a `LogRecord`:

| Field | Type | Holds | Empty when |
|---|---|---|---|
| `level` | `LogLevel` | The record's level. | never |
| `time` | `std::chrono::system_clock::time_point` | The wall-clock time the record passed the level filter, read before `mtx` is taken. | never |
| `category` | `std::string_view` | The subsystem that wrote it (table below). | the record was written without fields: every `logDebug`/`logInfo`/`logWarn`/`logError` call that takes no `LogFields`, the framework's own sites outside the table included |
| `message` | `std::string_view` | The text as written. A `setLogger` sink receives it escaped (see [Log-injection sanitisation](#log-injection-sanitisation)); for text with no control byte that is the same bytes. | the text is empty |
| `requestId` | `std::string_view` | The call's `Context::requestId` ([session.md](../session/session.md)). | the record is not about a call, or the call carries no request id |
| `modelType` | `std::string_view` | The call's model type, as its envelope names it. | the record is not about a call, or the envelope names none (a `register` names a `typeId`, not a `modelType`) |
| `actionType` | `std::string_view` | The call's action type, as its envelope names it. | as `modelType` |

Every `std::string_view` in a record is valid only for the duration of the sink
call; a sink that keeps one must copy it.

**The request id is the call's.** A record about a call must carry the call's
own `Context::requestId` — the value `TraceSink::beginSpan` receives for the
same call — on every path that writes one: the dispatch line, a failure on the
model's strand, a failure in admission, and a failure deriving the call's
changes. It is never another call's, and never the wire `callId` (which is
unique only per connection). A host matches a record to a call, and to its
span, by this field without parsing `message`. The one record about a call that
carries no call fields is a failure to post an already admitted call to its
model's strand (an allocation failure): by then the envelope has been moved
into the run that could not be posted, and its call fields are cleared, so the
record's are empty rather than whatever a moved-from string holds. They are not
copied beforehand because that would cost every successful call a copy of each.

**Call fields are the client's text.** `requestId`, `modelType` and
`actionType` come from the envelope as the client sent it. On a record from
admission they are not yet checked; after admission, `modelType` and
`actionType` name a registered pair. None is escaped: a sink that writes them
to a line-oriented target must escape them, and `message` too (see
[Log-injection sanitisation](#log-injection-sanitisation)).

**Call fields are bounded: `kMaxLogFieldBytes` = 256 bytes, inclusive.** A
record never carries a `requestId`, `modelType` or `actionType` longer than
256 bytes plus the marker. A field of at most 256 bytes reaches the sink
unchanged; a longer one reaches it as its first 256 bytes followed by `...`.
The bound is applied where the record is built (`detail::log`), so it holds
for every site, including the per-request line written before admission. It
truncates rather than refuses, as `RemoteServer` already does for the
undecodable-envelope line (a 256-byte prefix and `...`): the record still
names the call, and refusing an over-long field at admission would not bound
the records written before admission. The cut is by bytes, so it can split a
multi-byte UTF-8 character; a sink that needs valid UTF-8 must not assume it.
Only an over-long field costs an allocation. `RemoteServer`'s per-request
`debug` line, whose text names the envelope's `kind`, `typeId`, `modelType` and
`actionType`, cuts each of them the same way (`detail::boundedField`). Tested
by `morph::log: a call field at kMaxLogFieldBytes reaches a record sink whole,
and one past it truncated with a marker` and `RemoteServer: the per-request
debug log line cuts the client's names to kMaxLogFieldBytes`.

**Categories the framework writes.** A closed list for the framework's sites;
a host's own records may use any category, or none:

| `category` | Written by | Call fields |
|---|---|---|
| `remote.dispatch` | `RemoteServer`: the per-request `debug` line every decoded envelope produces; an envelope that does not decode | The envelope's `requestId`, `modelType`, `actionType` on the per-request line; none for an undecodable envelope |
| `remote.error` | `RemoteServer`: the full text of an exception a reply redacts, under its error reference, and a throwing `ServerConfig::errorText` | The failed envelope's: an execute's on its model's strand, in admission and in `executeWithOrigin`; any other kind's in `dispatchEnvelope` |
| `remote.fanOut` | `RemoteServer`: an execute's changes that could not be derived; a change observer that threw | The execute's when deriving its changes; none for an observer, which is told of a fan-out, not a call |

**Old sinks are unchanged.** `setLogger(std::function<void(LogLevel,
std::string_view)>)` keeps its signature and its behaviour: it installs a
record sink that calls the text sink with `record.level` and `record.message`,
escaped (see [Log-injection sanitisation](#log-injection-sanitisation)). A
message with no control byte reaches a text sink byte for byte as it did
before structured records existed; one with a control byte reaches it escaped,
as it always reached the default sink. Installing either kind replaces the other: there is one sink.

**Threading is unchanged.** A record sink is called the way a text sink is:
under `mtx`, one call at a time, with the same rules — it must not re-enter
`morph::log` and should not block. Because `time` is read before the lock, two
threads' records can reach the sink out of `time` order.

**What a structured record does not change.** The level filter, the drop
counter and `noexcept` apply to records as to text: a record sink that throws
is counted in `droppedLogRecords()` and the record is lost. Escaping is done
for text sinks only, so a record's `message` is the text as written (see
[Log-injection sanitisation](#log-injection-sanitisation)).

## Level helpers

Eight public free functions — four taking a plain `std::string_view`, and four
overloaded on `std::format_string` + variadic args — each hardcoding one level:

```cpp
logDebug("message");                     // plain string
logInfo("count: {}", n);                 // format string
logWarn("timeout after {}ms", ms);
logError("{}: {}", err.what(), code);
```

The format variants delegate to `detail::logFormat`, which checks the level
against `minLevel` **before** calling `std::format` and returns early if the
message is suppressed — so a call like `logDebug("… {} …", expensiveArgs)`
under a higher `minLevel` pays no `std::format` and no string-allocation cost;
only the (already-evaluated) argument expressions and the atomic load are paid.
When the level passes, `logFormat` formats and forwards to `detail::log`, which
re-checks the level (again lock-free) before taking the mutex.

The plain (`std::string_view`) variants call `detail::log` directly, which
performs the same lock-free level reject before locking.

Four more format overloads take a `LogFields` first —
`logError(const LogFields&, std::format_string<Args...>, Args&&...)` and its
`debug`/`info`/`warn` siblings — and fill the record's `category`,
`requestId`, `modelType` and `actionType` from it. A `LogFields` holds views:
what it names must outlive the call. The text a `setLogger` sink receives is
the same as the overload without fields would give it.

## Scoped override

`ScopedLoggerOverride` is a RAII guard that swaps the global sink and level
for the lifetime of the object, restoring them in the destructor. Designed for
tests that want to capture log output without leaking the custom sink into
other tests.

Two constructors:

- **Default** — snapshots the current sink and level without changing them.
  Use when test code will install its own sink mid-test via `setLogger()` /
  `setLogLevel()` and just wants automatic restoration.
- **Explicit** — takes a new sink and optional level (defaults to `debug`).
  Installs them immediately; restores the previous values on destruction.

Copy and move are deleted — the guard is not copyable.

## Thread safety

The design splits work between a lock-free fast path and a mutex-guarded slow
path:

- **Drop counter — lock-free.** `droppedLogRecords()` is a relaxed atomic
  `load`, and the increment on the failure path is a relaxed `fetch_add`. It is
  outside `mtx`, so counting a drop cannot itself block or fail.
- **Level check — lock-free.** Both `detail::log` and `detail::logFormat`
  compare `level` against `minLevel.load(relaxed)` and bail out before touching
  the mutex or doing any formatting. `setLogLevel` / `getLogLevel` are a relaxed
  atomic `store` / `load`. Reading or changing the level never contends with
  logging on another thread.
- **Sink invocation — serialised under `mtx`.** When a message passes the
  level check, `detail::log` takes `state.mtx` and calls the sink **while
  holding the lock**. This means at most one sink call runs at a time, and it
  cannot race a concurrent `setLogger` or a `ScopedLoggerOverride`
  construction/destruction (all of which also take `mtx`). The default
  `stderr` sink is independently thread-safe, but serialising also keeps
  interleaved messages from arbitrary user sinks intact.

Because the sink runs under the global, **non-recursive** `std::mutex`, a sink
**MUST NOT** call back into `morph::log` from within its own invocation:

- calling any `logDebug`/`logInfo`/`logWarn`/`logError` (or `detail::log`
  directly) — the nested `detail::log` would try to re-lock `mtx`;
- calling `setLogger` / `setLogLevel`-via-sink paths that lock `mtx`;
- constructing or destroying a `ScopedLoggerOverride`.

Any of these re-enters the held mutex and **self-deadlocks** (`std::mutex` is
not recursive — re-locking from the same thread is undefined behaviour, in
practice a hang). Note `setLogLevel` / `getLogLevel` alone are safe to call
from a sink because they do not take `mtx` — but there is no legitimate reason
to, and doing so is still poor form.

A sink should also **not block for long**: it stalls every other thread trying
to log (they queue on `mtx`) for the full duration of the call. Do expensive or
blocking work (network, disk with fsync, cross-thread handoff) off the logging
thread.

## Failure modes

- **A single string argument is never a format string.** `logInfo(s)` for a
  `std::string`/`std::string_view`/`const char*` `s` binds the plain
  `std::string_view` overload, not the `std::format_string` template. Any `{}`
  in `s` is therefore emitted **literally** and cannot throw
  `std::format_error` — the text is passed straight through to the sink. Use
  the variadic overload (`logInfo("{}", s)`) only when you actually want `s`
  treated as a format string with arguments. This is why untrusted or
  brace-containing strings are safe to pass as the sole argument.
- **Emitting a record never throws.** Every logging entry point --
  `logDebug`/`logInfo`/`logWarn`/`logError`, both the `string_view` and the
  variadic overloads, and `detail::log`/`detail::logFormat` beneath them -- is
  `noexcept`. Three things inside can fail: `std::mutex::lock`
  (`std::system_error`), the sink itself, and any allocation performed while
  formatting or sanitising. All three are caught and the record is discarded.

  This is a guarantee to the *caller*, and it is what makes logging legal from
  a `noexcept` function or a destructor -- where an escaping exception is
  `std::terminate`, not a catchable error. The alternative — letting a sink's
  exception propagate into whatever code happened to be logging — would put
  the burden on the sink, which no caller can verify, since the sink is
  installed by unrelated code.

- **A discarded record is counted, not ignored.** `morph::log::droppedLogRecords()`
  returns the number of records lost this way since process start: monotonic,
  never reset, thread-safe. It counts *failures* only -- a message below the
  minimum level is suppressed, not dropped. Compare two reads to attribute
  drops to a region of code.

  The cost of this design is stated plainly: swallowing hides bugs in the
  sink. The counter is what keeps that from being silent, and the sink
  contract already constrains sinks heavily (they must not re-enter
  `morph::log`, and should not block).
- **Format-time errors (variadic overload).** Argument formatting is checked at
  compile time by `std::format_string`, so mismatched placeholders are a build
  error, not a runtime one. A runtime `std::format_error` is only possible from
  a dynamically-constructed format string, which this API does not accept.

## Lifetime

`detail::logState()` returns a reference to a function-local
`static LogState` — a Meyers singleton, defined once in the compiled library
(`src/ui/process_state.cpp`) so that every module of a process shares it.
First-use initialisation is
thread-safe (the C++ runtime guards the static's construction), and the object
lives until static-destruction at program exit.

**Do not log from static-destruction paths.** Once `LogState` itself is
destroyed, any later `morph::log` call (e.g. from another static object's
destructor, or an `atexit` handler ordered after `LogState`) touches a
destroyed `std::mutex`/`std::function`/`std::atomic` — a use-after-free with
undefined behaviour. There is no destruction-order guarantee between `LogState`
and other translation-unit statics, so avoid logging from any code that can run
during static teardown.

## API reference

### `LogLevel`

| Member | Signature | Notes |
|---|---|---|
| `debug` | `enum class LogLevel : std::uint8_t` | Value 0 |
| `info` | | Value 1 |
| `warn` | | Value 2 |
| `error` | | Value 3 |
| `off` | | Value 4 |

### Configuration functions

| Symbol | Signature | Notes |
|---|---|---|
| `setLogger` | `void setLogger(std::function<void(LogLevel, std::string_view)>)` | Replaces the global sink with a text sink. Thread-safe: **takes `mtx`**. Pass a no-op lambda (or `nullptr`) to silence all output — a null sink is skipped by the emit path. |
| `setRecordSink` | `void setRecordSink(RecordSink)` | Replaces the global sink with a record sink (see [Structured records](#structured-records)). Thread-safe: **takes `mtx`**. `nullptr` silences all output. |
| `setLogLevel` | `void setLogLevel(LogLevel)` | Sets the minimum level. Messages below this level are silently dropped. Thread-safe and **lock-free** — a relaxed atomic `store`, does not take `mtx`. |
| `getLogLevel` | `LogLevel getLogLevel()` | Returns the current minimum level. Thread-safe and **lock-free** — a relaxed atomic `load`, does not take `mtx`. |
| `droppedLogRecords` | `std::uint64_t droppedLogRecords() noexcept` | Records lost to a throwing sink or a formatting error since process start; level-suppressed messages are not counted. Never reset. Thread-safe. |

### `LogRecord` / `LogFields` / `RecordSink`

| Symbol | Signature | Notes |
|---|---|---|
| `LogRecord` | struct: `level`, `time`, `category`, `message`, `requestId`, `modelType`, `actionType` | What a record sink receives. See [Structured records](#structured-records) for each field and when it is empty. |
| `LogFields` | struct: `category`, `requestId`, `modelType`, `actionType` | What a log site knows beyond its text; all empty by default. |
| `RecordSink` | `using RecordSink = std::function<void(const LogRecord&)>` | Sink type for structured records. |

### Level helpers

| Symbol | Overloads | Notes |
|---|---|---|
| `logDebug` | `(std::string_view)` / `(std::format_string<Args...>, Args&&...)` | Emits at `LogLevel::debug` |
| `logInfo` | `(std::string_view)` / `(std::format_string<Args...>, Args&&...)` | Emits at `LogLevel::info` |
| `logWarn` | `(std::string_view)` / `(std::format_string<Args...>, Args&&...)` | Emits at `LogLevel::warn` |
| `logError` | `(std::string_view)` / `(std::format_string<Args...>, Args&&...)` | Emits at `LogLevel::error` |
| `logDebug`, `logInfo`, `logWarn`, `logError` | `(const LogFields&, std::format_string<Args...>, Args&&...)` | Emit at their level with the record's fields from the `LogFields` |

### `ScopedLoggerOverride`

| Member | Signature | Notes |
|---|---|---|
| default ctor | `ScopedLoggerOverride()` | Snapshots current sink + level; does not change them. The **sink** snapshot/restore is serialised under the global mutex against `setLogger` and `detail::log`. The **level** is the lock-free atomic `minLevel`: it is read/written inside the same critical section but that does **not** serialise it against `setLogLevel`/`getLogLevel` (which never take the mutex), so a concurrent `setLogLevel` racing an override's save/restore is a last-writer-wins atomic race, not a mutually-exclusive one. Keep level changes on one thread while an override is live. |
| explicit ctor | `ScopedLoggerOverride(std::function<void(LogLevel, std::string_view)>, LogLevel = debug)` | Installs the given sink and level; saves previous values. Same guarantee as above: the sink swap is mutex-serialised; the level swap is an atomic store not serialised against lock-free `setLogLevel`. |
| dtor | `~ScopedLoggerOverride()` | Restores saved sink and level. Thread-safe. |
| copy/move | deleted | Not copyable or movable. |

### Internal detail (not for direct use)

| Symbol | Signature | Notes |
|---|---|---|
| `detail::levelName` | `constexpr std::string_view levelName(LogLevel) noexcept` | Returns `"DEBUG"`, `"INFO "`, `"WARN "`, `"ERROR"`, `"OFF  "` (padded to 5 chars). Falls back to `"?    "` for any out-of-range enum value. |
| `detail::Logger` | `using Logger = std::function<void(LogLevel, std::string_view)>` | Text sink function type, what `setLogger` takes. |
| `kMaxLogFieldBytes` | `inline constexpr std::size_t` = 256 | Longest call field a record carries before it is truncated with `...`; see [Structured records](#structured-records). |
| `detail::isCleanLogLine` | `constexpr bool isCleanLogLine(std::string_view) noexcept` | Whether the text holds no control byte (`< 0x20`, `0x7f`), so a text sink can be handed it as it is. |
| `detail::sanitizeLogLine` | `std::string sanitizeLogLine(std::string_view)` | Escapes newline/CR/TAB (as `\n`/`\r`/`\t`) and other control bytes (`< 0x20`, `0x7f`) as `\xHH`, leaving printable/UTF-8 text intact. On already-clean input it returns a plain copy. |
| `detail::textSink` | `RecordSink textSink(Logger)` | Holds a text sink as a record sink: calls it with the record's level and its message, escaped when the message holds a control byte, the record's own view otherwise. Null for a null text sink. The one place text sinks are escaped. |
| `detail::log` | `void log(LogLevel, const LogFields&, std::string_view)`, and `void log(LogLevel, std::string_view)` with no fields | Internal emit entry point. First does a **lock-free** `level >= minLevel` check (relaxed atomic load) and returns early if suppressed; only then acquires `mtx` and calls the sink if it is non-null. The sink runs **while `mtx` is held** (see [Thread safety](#thread-safety)). |
| `detail::logFormat` | `template<typename... Args> void logFormat(LogLevel, const LogFields&, std::format_string<Args...>, Args&&...)`, and the same without `LogFields` | Checks `level >= minLevel` **before** calling `std::format` (lock-free) and returns early if suppressed, so a filtered formatted call pays no formatting/allocation cost. When the level passes, formats via `std::format` and forwards to `detail::log`. |

## Design decisions

| Decision | Choice | Why |
|---|---|---|
| API surface | **Namespace-scope free functions, no logger object** | The simplest possible integration — no dependency injection, no global instance to manage. A single hidden `LogState` singleton is sufficient for application-level logging. |
| Level filtering | **Runtime `uint8_t` comparison, not template-based** | Levels are known at runtime from configuration; a virtual dispatch or template per level adds complexity with no benefit. The `>=` comparison on the enum's underlying value is branch-predictable and cheap. |
| Sink type | **`std::function<void(const LogRecord&)>`, with `setLogger`'s `std::function<void(LogLevel, std::string_view)>` wrapped into it** | Erases any callable (lambda, function pointer, callable object) without requiring the user to subclass an interface. The cost of a `std::function` invocation is negligible relative to I/O. One slot holding a record sink keeps a single emit path: a text sink is a record sink that reads two fields. |
| Call fields given by the log site | **`LogFields` passed explicitly, not read from a thread-local** | The sites that know the call hold its envelope; a thread-local current call would be wrong on the server strand, which logs for many calls, and after a Task handler resumes elsewhere. |
| Thread safety | **Split: lock-free `std::atomic<LogLevel>` for the level, `std::mutex` for the sink** | The level is the per-call hot path, read on every log call; making it an atomic keeps filtering contention-free and lets a suppressed formatted call reject before `std::format`. The sink is a `std::function` that cannot be swapped atomically, so it keeps the mutex — which also serialises sink calls. The default `stderr` sink is independently thread-safe, but serialising keeps arbitrary user sinks' output from interleaving. Consequence: the sink runs under a non-recursive mutex and must not re-enter `morph::log` (see [Thread safety](#thread-safety)). |
| Default sink | **`std::println(stderr, "[{}] {}", levelName(lvl), msg)`, held through `textSink`** | C++23 `std::println` is the modern replacement for `fprintf` — type-safe, no format string mismatch, and it appends a newline automatically. The `[LEVEL]` prefix is concise and grep-friendly. It is a text sink like any other, so it gets the escaped message from the same wrapper (see [Log-injection sanitisation](#log-injection-sanitisation)). |
| Where escaping happens | **In the wrapper every text sink goes through; record sinks get the text as written** | A text sink is a line-oriented target far more often than not, and leaving each one to escape for itself left every custom sink open to forged lines. A record sink feeds a structured target that escapes in its own format, where pre-escaped text would be wrong. Clean text, the common case, is passed on as the record's own view: no copy. |
| Format support | **Two overloads per level: `std::string_view` and `std::format_string` + variadic args** | The plain overload avoids forcing `std::format` on callers with a raw string; the variadic overload provides type-safe formatting. `std::format_string`'s `consteval` constructor checks the format args at compile time. |
| `ScopedLoggerOverride` | **RAII guard with two constructors (snapshot-only and install), deleted copy/move** | The default constructor enables a pattern where test fixtures set up their own logger mid-test and still get automatic restoration. The explicit constructor is the common case. Deleted copy/move prevents double-restore. |
| No `operator<<` | **`std::format` / `std::print` only** | Consistent with C++23 direction — no iostreams dependency, no ADL pitfalls, no locale contamination. |
| No compile-time level filtering | **All levels compiled in; filtering is runtime only** | The system is small enough that the dead code from unused levels is negligible. A compile-time toggle would require `if constexpr` at every call site or a macro-based approach, neither of which is justified here. |

## Limitations

These are deliberate scope choices, not defects — but they bound where this
logger is the right tool:

- **One global sink, one serialised call.** There is a single process-wide
  sink invoked under `mtx`, so all logging from all threads funnels through one
  serialised call. A slow or blocking sink stalls every other thread's logging
  for the duration of each call. There is no fan-out to multiple sinks and no
  async/queued handoff — if you need those, wrap them inside your own sink
  (and keep the part that runs under `mtx` short).
- **A record carries only the fields in [Structured records](#structured-records).**
  No source location and no thread id. A text sink installed with `setLogger`
  receives only the level and the message.
- **No compile-time level elision.** Every call site is compiled in and reaches
  at least the atomic level check at runtime; the argument expressions of a
  formatted call are always evaluated even when the message is suppressed
  (only the `std::format` step is skipped). There is no macro or `if constexpr`
  that removes suppressed call sites from the binary.
- **A record sink is not escaped.** `message` and the call fields reach a record
  sink as written. One that writes them to a line-oriented target must escape
  them itself (it may reuse `detail::sanitizeLogLine`). See
  [Log-injection sanitisation](#log-injection-sanitisation).
- **`ScopedLoggerOverride` swaps *global* state.** The override replaces the one
  global sink/level, so it isolates only tests that run **serially**. Two tests
  running concurrently (or code on a background thread) share the same override
  window and will see each other's sink. It is a serial-test-isolation helper,
  not per-thread or per-scope logging.

## Cross-references

- [completion.md](completion.md) and [ARCHITECTURE.md](../../ARCHITECTURE.md)'s *Error propagation* section — the
  error-handling path is a primary user of this logger: an abandoned
  `Completion` with no `.onError` handler logs the pending exception through the
  configured sink from its destructor (non-`std::exception` types are logged as
  `"unknown exception"`). This is exactly the kind of destructor-time logging
  the [Lifetime](#lifetime) note warns about — safe during normal execution,
  but not from static-destruction ordering after `LogState` is gone.
- **`ScopedLoggerOverride` usage** — the standard pattern for capturing log
  output in tests without leaking a sink across cases; it mirrors
  `morph::journal::ScopedActionLog` (see [journal.md](../journal/journal.md)), which applies the same
  RAII save/restore idiom to the action-log sink. Because both swap global
  state, tests using them must run serially (see [Limitations](#limitations)).
- [ARCHITECTURE.md](../../ARCHITECTURE.md) *Logger* section — the one-paragraph framework-level summary:
  all framework internals route through `morph::log::detail::log`, and
  applications call `setLogger` once at startup to redirect to spdlog, Qt
  logging, or a test spy.
- [observability.md](observability.md) — the `morph::observe` metrics/trace seam copies this
  file's replaceable-sink pattern (global `std::function` sink, mutex-guarded
  swap, lock-free hot-path check) for structured numbers and spans that this
  logger's `(LogLevel, string_view)` sink signature cannot carry (see
  [Limitations](#limitations)).
