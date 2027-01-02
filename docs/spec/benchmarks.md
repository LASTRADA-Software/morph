# Benchmarks

One benchmark suite, one result format, one command to compare two runs and
one command to render a set of runs as an HTML report.

## Pieces

| Piece | Path | Role |
|---|---|---|
| Harness | `tests/bench/bench_harness.hpp` | warm-up, repetitions, statistics, one JSON Lines record per metric |
| Registration | `morph_add_benchmark()` in `cmake/MorphBenchmark.cmake` | adds a target, defined anywhere in the tree, to the build manifest the runner reads |
| Manifest | `<build>/tests/bench/bench_manifest.json` | every benchmark binary and the arguments it runs with |
| Runner | `scripts/bench/run.py` | runs the manifest, stamps the run, writes one `.jsonl` |
| Comparison | `scripts/bench/compare.py` | two result files, Markdown table, exit status for the count gates |
| PR gate | `scripts/bench/pr_gate.py` | `compare.py` over counts only, with a baseline that may be missing |
| Results branch | `scripts/bench/results_branch.py` | fetch a platform's newest result, publish one to `bench-results` |
| Report | `scripts/bench/report.py` | the result files of one run, one self-contained HTML page |

The scripts are Python 3.10+ standard library only, so a CI runner and a
developer machine need nothing installed to use them.

## Building and running

```sh
cmake --preset bench                       # clang, Release, MORPH_BUILD_BENCHMARKS=ON
cmake --build --preset bench
python3 scripts/bench/run.py build/bench -o bench-$(git rev-parse --short HEAD).jsonl
python3 scripts/bench/compare.py old.jsonl new.jsonl
python3 scripts/bench/report.py new.jsonl -o report.html
```

`MORPH_BUILD_BENCHMARKS` builds `tests/bench` and needs `MORPH_BUILD_TESTS`
(the benchmarks link Catch2 and the test fixtures). `MORPH_BUILD_LOAD_TESTS`
still builds it too, together with the soak tests. The `bench` preset is
Release because a Debug figure measures the debug build: inlining, iterator
checks and assertions move a wall time by an order of magnitude and an
instruction count by a factor of eight, and none of that ships.

### The benchmark binaries

Every binary registers with `morph_add_benchmark()` and is run by `scripts/bench/run.py`. The hidden Catch2 cases are
selected by the `[.benchmark]` tag the manifest passes.

| Binary | Needs | Suite | Measures |
|---|---|---|---|
| `morph_bench_observe` | | `exec` | strand task throughput with and without empty metric and trace sinks, by threads |
| `morph_bench_pool` | | `exec` | `ThreadPoolExecutor` throughput by producers, workers and task body, and its voluntary context switches per task |
| `morph_bench`, `morph_bench_alloc`, `morph_bench_instr`, `morph_bench_teardown`, `morph_bench_scaling` | | `dispatch`, `exec` | dispatch latency, allocations and instructions per call, teardown scaling, model strand throughput; `morph_bench_alloc` also counts allocations and tasks posted to the owner and the worker for a typed call with and without a subscription on another handler for a result type the call never produces |
| `morph_bench_table` | `MORPH_BUILD_UNIT_TESTS` | `table` | the table engine, wire pages, caches and window, on the calling thread and in process; an update batch of 1 and of 1,000 rows at 1,000 to 100,000 rows with no sort and with one numeric, one text and four sort keys, which is what the key columns' repair costs beyond the source write |
| `morph_bench_wire` | | `wire` | bytes on the wire, allocations, retired instructions (hardware counter or callgrind) and time per encode and per decode of an `ok` reply around a 50-row and a 200-row table page and of a `changes` event, for the escaped body the library writes and a raw-JSON body modelled in the binary, beside the page codec alone |
| `morph_bench_fanout` | | `fanout` | one changed record fanned out to W = 0 and 5 watching connections while C = 10, 100 and 1,000 connections hold watches: time and allocations per change, events delivered per change |
| `morph_bench_exec` | | `exec` | instructions per task posted to the owner's queue and run by its drain (hardware counter and callgrind), and instructions per remote execute at 1, 2, 4 and 8 calls in flight over a pool of four workers (hardware counter only) |
| `morph_bench_remote` | | `remote` | allocations, bytes and time of one remote execute handed to `RemoteServer::handle`, for an action with and without declared effects and for an empty and a realistic session |
| `morph_bench_session_auth` | | `session` | what a signed token costs: allocations and time of one `SigningAuthorizer::admit`, and executes per second and allocations per execute through `RemoteServer` with and without the authorizer |
| `morph_bench_ws_frame` | `MORPH_BUILD_NET` | `ws-frame` | one WebSocket frame of 64 bytes to 1 MiB: encode (masked and unmasked) against a plain copy of the same bytes, decode, and the time per frame of draining 100 to 10,000 buffered frames, with allocations per frame |
| `morph_bench_ws_roundtrip` | `MORPH_BUILD_NET` | `ws-roundtrip` | the latency distribution of one small request and reply over a loopback WebSocket, one call at a time |
| `morph_bench_offline_drain` | `MORPH_BUILD_OFFLINE_SQLITE`, POSIX | `offline` | enqueueing, draining and draining after one refusal per item a backlog of 100, 1,000 and 10,000 items through the in-memory, file and SQLite (`synchronous` normal and full) queues: time, items per second, syncs to the file system per item, and for the file queue bytes written per item |
| `morph_bench_table_net` | `MORPH_BUILD_NET`, `MORPH_BUILD_UNIT_TESTS` | `table-net` | the table over a socket: many clients on one view, a bounded view cache, a sort and a filter with 50 ms each way, a values list, a window waiting on a slow level; the view cache is bounded to 8 MiB, so fifty views evict one another and every request that shares a view computes it once |
| `morph_bench_interpreter` | `MORPH_BUILD_UNIT_TESTS` | `interpreter` | a `ui/1` document with a table mounted on the recording backend, a rows table's sort and edit, a collection of 20,000 rows (its sort also records the backend operations, child moves and property writes it takes), the engine behind a rows table, the query cache, and the memory of a held rows table |
| `morph_bench_mount` | | `mount` | mounting a table of 500 to 20,000 rows on the recording backend, a multi-cell row against a one-cell row; a column of 1,000 texts, its mount and the one signal write they all follow, with the property writes the backend logs; a keyed list of 1,000 to 20,000 rows brought into another order (reversed, one row moved, shuffled), with the child moves the backend logs |
| `morph_bench_reactive` | | `reactive` | one computed over 10 to 10,000 sources (first read, recompute after one write) and the teardown of 1,000 to 100,000 observers of one signal, oldest first and newest first; each with the time per source or per observer, which is flat down the sweep when the cost is linear |
| `morph_bench_startup` | `MORPH_BUILD_CLIENT`, Linux | `startup` | a local source on the recording backend from building 1, 10 and 40 screens to the first screen mounted, by phase, with the loads of screen documents counted by wrapping the loader at link time, and the share of the first frame they take |
| `morph_bench_tui_frame` | `MORPH_BUILD_TUI` | `tui` | one terminal frame (fit, then draw) over a tree of about 50, 500 and 5,000 widgets, idle, with a spinner and with one widget changed, with the widgets measured and the measure calls counted by probe widgets |
| `morph_bench_qt_quick_table` | `MORPH_BUILD_QT_QUICK`, `MORPH_BUILD_UNIT_TESTS` | `qt-quick` | mount time, widgets alive, frame CPU time over a 120-frame scroll and the memory of a realized row, for a rows table of 2,000 x 300 and a source table of 100,000 x 300 with the column window, on the offscreen platform and the software scene graph (set by the binary itself) |
| `morph_bench_qt_quick_rows` | `MORPH_BUILD_QT_QUICK`, `MORPH_BUILD_UNIT_TESTS` | `qt-quick` | a `rows` table of 20,000 and a collection of 20,000 mounted from a document (header click and rename to the frame, the list's reply, a sort); the cost of a scroll step against the rows the table has measured, for a document table and for a table the author's code gives; a table below the threshold at 100 to 400 rows (mount, sort, one row added, removed, moved, the rows reversed, every row removed) |
| `morph_bench_qt_quick_layout` | `MORPH_BUILD_QT_QUICK`, `MORPH_BUILD_UNIT_TESTS` | `qt-quick` | a stack and a grid of 50 to 400 children (mount, one child hidden and shown, the window resized, `place()` calls queued to the event loop), and 1,000 texts, short and wrapping |
| `ladder_lims_bench`, `ladder_lims_bench_qt` | see [the application benchmarks](#the-application-benchmarks) | `lims`, `lims-qt` | the lims application as a whole |

Each binary records a wall time as a distribution of repeated runs, and every quantity that does not depend on the
machine as a count or a size: widgets realized, rows and cells held, bytes held, views computed, requests a change
costs. A count a benchmark records is one a second run of the same build reproduces; an RSS-derived size carries a
`tolerance`.

`morph_bench_startup` counts loads from outside the library: it links with `--wrap` on `morph::ui::loadDocumentText`
(GNU ld and lld), so every call from the library is tallied by a function in the benchmark and forwarded to the
loader. Nothing in `include/morph` or `src` is instrumented. A renamed or re-signed loader leaves
the wrapped name undefined, so the link fails rather than counting nothing. `morph_bench_tui_frame` builds a tree of probe widgets that count the times they are asked
for a natural size; the figures are the leaves' calls, and the containers' own measuring is seen through them.

### The bookmarks load benchmark

`scripts/scenario/bench_bookmarks.py` starts a `ladder_bookmarks_server`, drives it with simulated users over real
sockets and reports sessions and actions per second, latency per step, failures, server CPU and memory. It needs a
built server and spends seconds of wall time per user count, so it is not in the build manifest and `run.py` does not
run it. Run it by hand and let it write records:

```sh
python3 scripts/scenario/bench_bookmarks.py --build-dir build/ladder --users 32 --duration 30 \
    --bench-out bookmarks.jsonl
cat bench-old.jsonl bookmarks.jsonl > old-with-bookmarks.jsonl     # records from several processes concatenate
python3 scripts/bench/compare.py old-with-bookmarks.jsonl new-with-bookmarks.jsonl
```

`--bench-out FILE` appends one case per user count (`concurrent users, <workload> workload`, with `users`,
`workload`, `transport`, `store` and `client_processes` as params) to `FILE` in suite `bookmarks`: `action latency`
and each step's latency as a `time` distribution over the measured window (every request is a sample);
`sessions` and `actions` per second as `rate`; `failures` as a `count`, so any refused request fails `--gate`; `server
cpu per action` as `time` in microseconds; `server rss idle`, `server rss peak` and `database` as `size` with a
`tolerance` of 10%. The stamp comes from `MORPH_BENCH_RUN`, `MORPH_BENCH_COMMIT` and `MORPH_BENCH_HOST` when set, as the
C++ harness reads them, and the build type and compiler from `--build-dir`'s `CMakeCache.txt`. Each record is checked
against schema 1 before the file is written to.

### The application benchmarks

`examples/lims/bench` benchmarks the lims example as a whole application, in memory: the models run in process
through local mode over an in-memory SQLite database (a shared-cache `file:lims_bench?mode=memory&cache=shared`
database, kept alive by one connection held open for the run; `MORPH_LIMS_BENCH_STORE=shm` puts it in a file under
`/dev/shm` instead), the mockups' scenario is written through the app's own set-up, and the screens mount through the
client's shell. Every record carries a `store` param naming which store ran. The second pass adds
`MORPH_LIMS_BENCH_EXTRA` samples (2,000 unless set), each with results, through the models' own actions.

| Binary | Needs | Suite | Measures |
|---|---|---|---|
| `ladder_lims_bench` | `MORPH_BUILD_LADDER`, `MORPH_BUILD_EXAMPLES`, `MORPH_BUILD_BENCHMARKS` | `lims` | each screen's mount and settle, widgets and backend operations (counts), four user flows step by step, the lab's list and search actions |
| `ladder_lims_bench_qt` | the above and `MORPH_BUILD_QT`, `MORPH_BUILD_QT_QUICK` | `lims-qt` | each screen's first frame and its item count (a count), and the same flows with the frame each step needs, on the offscreen platform and the software scene graph (set by the binary itself) |

A step's time ends when the owner has run the work that makes the step's effect visible; the harness checks that
condition after each task, so the figure is the latency and not a multiple of a polling slice.

## Record format (schema 1)

A result file is JSON Lines: one object per line, one line per metric. Lines
from several processes and several runs may be concatenated; every line
carries enough to be read on its own.

```json
{"schema":1,"suite":"table","case":"sort one column","metric":"wall","unit":"ms",
 "kind":"time","better":"lower","value":12.4,
 "n":15,"min":11.9,"p10":12.0,"median":12.4,"p90":13.1,"max":14.0,"mean":12.5,"stddev":0.5,
 "params":{"rows":100000},
 "run":"20261209T101500Z-3f2a","commit":"c3dd568af...","build_type":"Release",
 "compiler":"clang 22.1.8","os":"linux","host":"ci-runner","timestamp":"2026-12-09T10:15:02Z"}
```

| Field | Type | Meaning |
|---|---|---|
| `schema` | int | `1`. A reader refuses a line with a schema it does not know rather than guess at it. |
| `suite` | string | the subsystem: `dispatch`, `table`, `exec`, ... |
| `case` | string | the scenario, human-readable, stable between commits — with `metric` and `params` it is the comparison key |
| `metric` | string | what was measured in the case: `wall`, `allocations`, `instructions`, `throughput`, `ratio`, `bytes` |
| `unit` | string | `ms`, `us`, `ns`, `count`, `ops/s`, `bytes`, `ratio` |
| `kind` | string | `count`, `time`, `rate` or `size` — decides how two values are compared (below) |
| `better` | string | `lower` or `higher` |
| `value` | number | the headline: the exact figure for a count, the median for a distribution |
| `n`, `min`, `p10`, `median`, `p90`, `max`, `mean`, `stddev` | number | the distribution; present when the metric has more than one sample |
| `tolerance` | number | optional, counts only: relative band within which a change is not a regression (instructions use it; allocations do not) |
| `params` | object | optional: the scenario's size and shape (`rows`, `threads`, `concurrency`), string or number values |
| `gate` | object | optional: the ceiling (`{"max": 9.0}`) or floor (`{"min": 500}`) the binary itself enforces, so a report can draw it |
| `run` | string | identifies one invocation of the runner; every line of one run shares it |
| `commit`, `build_type`, `compiler`, `os`, `host`, `timestamp` | string | where the figure came from |

`(suite, case, metric, params)` is the identity of a series: one scenario
measured at 1, 4 and 8 threads is three series. Two lines with the same
identity and the same `run` are the same measurement repeated; the reader
keeps the last.

### Statistics

Percentiles interpolate linearly between the two nearest ranks (the method
NumPy and R call type 7): for sorted samples `x[0..n-1]` and quantile `q`,
`h = q*(n-1)`, `p = x[floor h] + (h - floor h)*(x[ceil h] - x[floor h])`.
`stddev` is the sample standard deviation (`n-1`). A metric with one sample
writes `value` and `n: 1` and omits the rest.

Warm-up repetitions are run and discarded. They exist so the first timed
repetition does not pay for page faults, lazy initialisation and a cold
instruction cache that no later repetition pays.

### Stamping

The harness fills `commit`, `run`, and `host` from `MORPH_BENCH_COMMIT`,
`MORPH_BENCH_RUN` and `MORPH_BENCH_HOST` when they are set — the runner sets
all three — and otherwise from the commit CMake recorded at configure time,
`"adhoc"`, and the machine's host name. `build_type` and `compiler` are
compiled in. A binary writes records only when `MORPH_BENCH_OUT` names a file,
and then appends to it; without it the binary prints its usual text and
writes nothing, so running one benchmark by hand is unchanged.

## Comparing two runs

`compare.py OLD NEW` pairs series by identity (taking the newest record of each when a file holds several runs) and prints one Markdown table per
suite. How a pair is judged depends on `kind`:

| kind | Verdict |
|---|---|
| `count` | any change is reported; worse than `old` (beyond `tolerance` if the line has one) is a **regression** |
| `size` | as `count` |
| `time`, `rate` | the ratio of medians; **noise** when the two `p10..p90` intervals overlap or the medians differ by less than 3%, otherwise faster or slower. With one sample on either side there is no interval: within 5% is noise, beyond it is **one sample**, unjudged |

Wall time is recorded and reported and never gates: on a shared or hosted
runner a wall time moves with the neighbours, and a gate loose enough to hold
there catches nothing. Counts — allocations, instructions, bytes, cells read,
widgets realised — move with the code and not with the machine, so they are
what a gate reads. `compare.py --gate` exits 1 when any count regressed and
0 otherwise (`--counts-only` leaves the rows of times and rates out of the tables); without `--gate` it always exits 0 after printing.

A series present on one side only is listed as added or removed, never
silently dropped.

## Instruction counts

Wall time depends on the machine, and a hosted CI runner is the least stable one there is, so the gate reads retired
instructions: a change that makes an operation execute 10% more instructions shows as 10% on any machine. A record
`instructions per <operation>` is a `count` with unit `instructions` and a `counter` parameter naming the source. The
two sources count different things and are two series that are never compared with each other.

| `counter` | Source | Needs | Reproduces |
|---|---|---|---|
| `perf` | the hardware counter, user space only (`bench_instruction_counter.hpp`) | `perf_event_open`, which a hosted runner and most containers refuse | to a fraction of a percent on one machine; follows the CPU, the kernel's vDSO and the libc's string routines |
| `callgrind` | Valgrind's count of guest instructions, over a region the binary brackets with client requests | `valgrind` and its header | to the instruction for a single-threaded region on any x86-64 machine, up to about 2% where allocator or thread-pool decisions differ |

Valgrind's string routines are loops, so a region that copies kilobytes counts more instructions than the hardware
does (draining 1,000 buffered WebSocket frames is 35,147 under callgrind and 2,224 on the hardware). The figures are
comparable between runs of one source and not between sources.

`bench_instruction_meter.hpp` opens whichever source the process can read (`InstructionMeter::open`; Valgrind's when
the process runs under it) and `recordInstructions` counts one region: it runs the region once uncounted over fresh
state, builds the state again, counts the second pass and records the instructions per operation with a tolerance
per source. The state is built before the region, so the figure is the operation. A check inside a region aborts
instead of asserting, because Catch's assertion machinery would be counted.

**CI uses `callgrind`.** `run.py --valgrind` runs the binaries that registered `VALGRIND_ARGS` in
`morph_add_benchmark()` (the cases tagged `[instructions]`) as `valgrind --tool=callgrind --instr-atstart=no`, with
`MORPH_BENCH_CALLGRIND_OUT` naming the output pattern and `MORPH_BENCH_INSTRUCTIONS_ONLY=1` set. A binary that sees
`instructionsOnly()` leaves out its wall times and allocation censuses, which measure the VM under Valgrind. After each
region the meter reads the `totals:` line of the dump callgrind wrote for it, so the harness writes the same records
it writes for the hardware counter. `benchmark-gate` and the nightly `benchmarks` job install `valgrind` in the CI
image, run the subset after the ordinary run and append its records to the same result file. The subset is the
single-threaded hot paths plus the two thread-pool regions whose spread is stated below; it takes about 30 s on a
workstation.

**Timing never gates.** A wall time is recorded and reported, and the gate reads counts only.

The regions and the tolerance each carries (the band within which a change is not a regression), set from the spread
of the figure over 20 runs of the hardware counter and 10 runs of the callgrind leg:

| Suite | Metrics | Spread `perf` | Spread `callgrind` | Tolerance `perf` / `callgrind` |
|---|---|---|---|---|
| `table` (10,000 rows) | per sort (numeric, text), filter (text, numeric, group), distinct values list, row update while sorted | at most 0.001% | 0% | 2% / 0.5% |
| `interpreter` | per mount of a 200-row document, per state change, per collection mount and sort (5,000 rows) | at most 0.001% | at most 0.007% | 2% / 0.5% |
| `mount`, `reactive` | per row, text, observer and source | 0% | 0% | 2% / 0.5% |
| `ws-frame` | per frame encoded and decoded, per buffered frame drained | at most 0.2% | at most 0.05% | 2% / 0.5% |
| `wire` | per decode and parse, per read and write of a page | at most 0.4% | at most 1.3% | 3% / 2% |
| `wire` | per encode | up to 8.8% (a small payload: the alignment of the buffers its copies run over) | up to 6.4% | 20% / 5% |
| `offline` | per item enqueued and drained, three queues | at most 0.5% | at most 0.7% | 2% / 2% |
| `session` | per admit | 0% | 0% | 2% / 0.5% |
| `session` | per remote execute (two pool threads) | 4.0% without an authorizer, 9.5% signing | 2.3% without an authorizer, 0.5% signing | 10% and 20% / 6% |
| `fanout` | per change, per event delivered (two pool threads), lowest of 7 passes | up to 2.4% in one pass | up to 2.3% | 6% / 6% |
| `exec` | per task posted to the owner's queue and run | 0% | 0% | 2% / 0.5% |

The `fanout` region takes the lowest of several passes, each over a server built anew (`recordInstructions`' `passes`).
Every change frees and allocates a block too large for the allocator's per-thread cache, and the heap that building the
server left behind decides whether those blocks are merged each time. In one pass this moves the figure by up to 8%
between runs of one binary. Work added to the region is in every pass, so it still raises the lowest.

These spreads are of one build run again. Another build can count differently for the same work, because where the linker
places a constant matters: the C library compares two strings more slowly when one of them crosses a page boundary, and
`dynamic_cast` compares type names. The mount of the 200-row document moves by 0.05% when the constants are shifted
through a page in steps of 32 bytes. One cast per cell is enough to make that 0.63%, more than its tolerance, so a
table's mount keeps the row's widget typed as the container its cells go into and makes no such cast.

The wide wire-encode band lets a regression of a few percent in a small encode through; the large payloads' encodes
share the band, and a change that size is caught by the decode, read and write series beside them.

### Instructions per task by thread count

`morph_bench_scaling` and `morph_bench_exec` count instructions with the hardware counter opened before the pool and the
producer threads exist, so `inherit` covers every thread of the process from the first post to the last completion: the
tasks, the producers' posts, idle spinning, retried claims and wake-ups. The total divided by the tasks run is
`instructions per task`, recorded at every thread count the benchmark sweeps with `threads` as a parameter (and
`concurrency` for the remote execute). A figure that is flat across thread counts means the work is the only cost; a
rise is contention. Valgrind serialises threads, so it cannot show this and these records are `perf` only: where the
counter cannot be opened they are not written.

Median over 20 runs of `morph_bench_scaling` (each run is the median of five trials), instructions per task:

| Body | Executor | 1 thread | 2 threads | 4 threads | 8 threads |
|---|---|---:|---:|---:|---:|
| empty | bare pool | 366 | 371 | 376 | 378 |
| empty | strands | 952 | 1,949 | 2,257 | 2,261 |
| ~1 us | bare pool | 5,221 | 5,211 | 5,123 | 4,926 |
| ~1 us | strands | 5,852 | 5,822 | 5,657 | 5,529 |
| ~5 us | bare pool | 24,112 | 24,009 | 23,736 | 22,630 |
| ~5 us | strands | 24,770 | 24,668 | 24,275 | 23,180 |

The bare pool is flat with an empty body: 366 instructions per task on one thread and 378 on eight. The strand layer
costs 952 on one thread and more than doubles to 1,949 on two and 2,261 on eight (the cause is not measured; strand hand-offs between
workers are the likely one). The spinning bodies include the clock reads of the spin, so they follow the clock speed; the strand layer's extra
cost there is 530 to 660 instructions at every thread count, with no rise with threads.

The remote execute through a server on a pool of four workers, with 1, 2, 4 and 8 calls in flight, is 27,234, 23,137,
21,535 and 21,138 instructions per execute: it falls as the window grows (the reason is not measured; a likely one is that
a call issued while the workers are busy needs no wake-up).

The bands are 5% (bare pool and strands on one thread, empty body), 25% (strands on two or more threads, empty body, whose
spread over 20 runs is 7% to 12%), 10% (spinning bodies, up to 4.7%) and 20% / 12% (remote execute at one call in flight
and above, 9.0% and up to 5.2%). Every variant held within those, so none is recorded ungated.

## WebAssembly

Two legs run the benchmark code in WebAssembly: the table engine's cases under Node, and the Qt Quick pages of
`tests/qt_quick/wasm` in a headless browser. Both write the same schema-1 records.

**Toolchain.** Emscripten 4.0.7 and Qt 6.10.0 (the desktop `gcc_64` kit as `QT_HOST_PATH`, and `wasm_singlethread`)
are the versions the demo workflow uses, and Qt for WebAssembly is built against exactly that Emscripten. A machine
with none of it sets it up in one directory, with no system-wide install:

```sh
python3 -m venv tc/venv && tc/venv/bin/pip install aqtinstall playwright
git clone --depth 1 https://github.com/emscripten-core/emsdk tc/emsdk && tc/emsdk/emsdk install 4.0.7 && tc/emsdk/emsdk activate 4.0.7
tc/venv/bin/aqt install-qt linux desktop 6.10.0 linux_gcc_64 -O tc/qt -m qtwebsockets
tc/venv/bin/aqt install-qt all_os wasm 6.10.0 wasm_singlethread -O tc/qt -m qtwebsockets
PLAYWRIGHT_BROWSERS_PATH=tc/browsers tc/venv/bin/playwright install chromium
source tc/emsdk/emsdk_env.sh      # before every Emscripten or Qt-wasm configure and build
```

`wasm_run.py` runs under the venv's Python (it needs Playwright; the other scripts need nothing) with
`PLAYWRIGHT_BROWSERS_PATH` set to the same directory.

**The table engine under Node.** `morph_bench_table` is the native table benchmark, built with Emscripten
(`tests/bench/CMakeLists.txt` stops after it: the other benchmarks need a thread pool). It links with
`NODERAWFS`, so the harness appends to `MORPH_BENCH_OUT` on the real file system, and `run.py` runs a manifest entry
whose path ends in `.js` under `node`.

```sh
emcmake cmake -S . -B build-node -G Ninja -DCMAKE_BUILD_TYPE=Release -DMORPH_BUILD_TESTS=ON \
      -DMORPH_BUILD_EXAMPLES=OFF -DMORPH_BUILD_BENCHMARKS=ON
cmake --build build-node --target morph_bench_table
python3 scripts/bench/run.py build-node -o wasm-table.jsonl
python3 scripts/bench/compare.py native.jsonl wasm-table.jsonl      # the factor, wasm / native
```

The harness adds the param `platform=wasm` to every record of a program compiled with Emscripten, and its `os` is
`wasm`. The suite stays `table`: it is the same scenario, so the two platforms sit next to each other in a report,
and a native record, which has no `platform` param, keeps the identity it always had, so no native history is
orphaned. `compare.py` pairs by identity, so the two files' series do not meet by default. `--drop-param platform`
removes that param from both sides before pairing, which turns the comparison into native (old) against WebAssembly
(new): the ratio column is the factor, and a time never gates. Cases that need threads are tagged `[threads]` and
are not run.

**The Qt Quick pages.** `wide_rows_baseline` and `u8_scrolls` print their records to the browser console, one JSON
object per line, through the harness's console sink (`MORPH_BENCH_OUT=-`, which the page sets itself since a
browser has no environment). The suite is `qt-quick-wasm`. `scripts/bench/wasm_run.py` serves the build tree over
HTTP, opens each page in Chromium, reads the console, stamps the records with the run, commit and host, and writes
them.

```sh
$QT/wasm_singlethread/bin/qt-cmake -S . -B build-qt -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel \
      -DQT_HOST_PATH=$QT/gcc_64 -DMORPH_BUILD_EXAMPLES=OFF -DMORPH_BUILD_TESTS=ON \
      -DMORPH_BUILD_QT=ON -DMORPH_BUILD_QT_QUICK=ON
cmake --build build-qt --target wide_rows_baseline u8_scrolls
python3 scripts/bench/wasm_run.py build-qt -o wasm-qt.jsonl --build-type MinSizeRel
```

| Case | Metrics |
|---|---|
| `first frame: <page>` | `since_navigation` (fetch, compile and instantiate the module, then the first frame) and `since_main` (time) |
| `<table>: mount` | `mount` (time, one sample), `realized_rows` (count) |
| `U1: rows 20000`, `U2: rows 20000` | `handler` (click to the end of the owner's work) and `frame` (click to the frame showing the result), time, one sample each; the page reports `failed:` when the first row has not changed after 600 frames |
| each scroll | `work` (per-frame work, one sample per frame, `gate` at the p50 budget of 8 ms) and `interval` (time between two swapped frames) |

Each page reports `failed:` for a guard of its own, for an exception that escapes `main` and for a stall of two
minutes without a frame (a scene that did not change swaps no frame, so a step that waits for one asks the window to
render). `--echo` prints every console line.

A page that writes no record, whose guard prints a `failed:` line, or that does not print `done` within the
timeout makes `wasm_run.py` exit 1. A figure's value never does: a time is recorded and never gates, and the `gate`
on `work` is drawn by the report and read by nothing. A time to the first frame is one sample per page load, so
`compare.py` calls a change beyond 5% "one sample" and not a direction.

The pages run on the software scene graph over SwiftShader WebGL, so their frame times are a CPU figure for the
machine they ran on, and say nothing about a GPU.

### WebAssembly build flags

`scripts/bench/wasm_flags.py VARIANT...` configures one build tree of `morph_bench_table` per flag set under
`build/wasm-flags/`, runs it under Node, and writes the records with the param `flags=<variant>` plus a size record
of the variant's `.wasm`. `--list` prints the variants and their CMake options; `--no-run` only builds. The exception
model is the cache variable `MORPH_WASM_EXCEPTIONS` (`js`, the default, is `-fexceptions`; `wasm` is
`-fwasm-exceptions`).

| Variant | Differs from `demo` | `.wasm` bytes | Median time against `demo` (geometric mean of the cases, range) |
|---|---|---:|---|
| `demo` | `MinSizeRel` (`-Os`), JavaScript exceptions, no LTO: what the demo workflow builds | 3,613,947 | 1.00 |
| `demo+asyncify` | `-sASYNCIFY` at link time, which the client needs | 6,237,966 | 1.04 (0.41 to 2.22) |
| `demo+wasm-exceptions` | `-fwasm-exceptions` | 3,112,628 | 0.60 (0.06 to 1.63) |
| `demo+lto` | `-flto` | 3,408,947 | 1.03 (0.21 to 1.81) |
| `O2` | `Release` with `-O2` | 4,357,084 | 0.90 (0.42 to 2.04) |
| `O3` | `Release` (`-O3`) | 4,331,869 | 0.76 (0.30 to 1.36) |

One run of each, 60 to 65 time cases paired by identity, on a shared workstation, so the ranges are wide and a
single case moves by a factor of two between two runs of the same build; the geometric mean is the figure to read, and
only the size column is exact. What follows from them:

- Asyncify adds 73% to the module. Its time is within the noise.
- Native WebAssembly exceptions make the module 14% smaller and the benchmark's time lower. Why is inferred, not measured: JavaScript
  exceptions unwind through the JavaScript runtime, which every refusal and failed call the benchmark throws pays for.
- `-Os` gives the smallest module of the optimization levels, `-O3` the fastest, and `-O2` sits between them at the
  size of `-O3`.
- LTO shrinks the module by 6% and does not make it faster.

Two combinations do not build, and they are the ones the Qt client would need:

- **`-fwasm-exceptions` against the Qt for WebAssembly kit.** The `wasm_singlethread` 6.10.0 kit is built with
  JavaScript exceptions (`-fexceptions`) and has its `wasm-exceptions` and JSPI features off. Every object and
  library of a link must use one model, so a morph target with `-fwasm-exceptions` does not link against it; only a
  build without Qt, such as the table benchmark, can use the option. Moving the client to it needs a Qt kit built with
  `-feature-wasm-exceptions`.
- **`-sASYNCIFY` with `-fwasm-exceptions`.** `wasm-opt --asyncify` stops with `UNREACHABLE executed at
  Asyncify.cpp:1146`, and `em++` warns beforehand that "ASYNCIFY=1 is not compatible with -fwasm-exceptions". The
  client uses Asyncify, so the pair is closed to it for now.

## Qt Quick rows and layout

`morph_bench_qt_quick_rows` and `morph_bench_qt_quick_layout` mount documents on the offscreen platform and the
software scene graph, as `morph_bench_qt_quick_table` does. A time runs from the change to the end of the frame that
follows it; every quantity a second run reproduces is a count and gates. Param names carry the scaling dimension, so
a sweep is one series per size.

| Case | Params | Metrics |
|---|---|---|
| `U1`, `U2`, `U5` | | click to handler and to frame, `rows realized`; U5 is a collection of 20,000 with the list's reply and a sort |
| `R1 scroll step against rows measured` | `table` (`document` or `authored`), `rows`, `rows per step`, `rows scrolled`, `pass` | time per scroll step and per frame (p50), `rows measured` (count, tolerance 5%) |
| `R2 rows table below the threshold: <change>` | `table`, `rows`, `columns` | time, and `rows realized` at mount |
| `L1 stack`, `L2 grid` | `container`, `children` | mount, one child hidden and shown, the window resized; `widgets alive`; for the grid `place passes`, the times the mount (and a toggle) lay its cells out |
| `L3 texts` | `texts`, `kind` | the mount of 1,000 texts, short or wrapping; `widgets alive` |

A `rows` table of a document goes through the table engine as a source table: it measures no rows (`rows measured` is
0 throughout) and a scroll step costs the same at every depth. The cost the scroll step has against measured rows is
that of a table built from the author's code (`table=authored`), whose measured rows grow with the rows scrolled, so
the authored table is measured at 2,000 rows with a step of 40 rows.

The `place()` calls that run synchronously are not countable from outside the backend; the count is the calls that
reach the event loop.

## Sizes

`scripts/bench/sizes.py` writes records of suite `size`, kind `size`, unit `bytes`, from build trees:

```sh
python3 scripts/bench/sizes.py -o sizes.jsonl --native-build build/bench --wasm-build build-qt --wasm-build build-node
```

One record per `.wasm` module of each WebAssembly tree (`platform=wasm`) and one for the native `libmorph.a`
(`platform=native`). The tolerance is 2%: a source change moves a module by bytes, while linking a dependency that
was not there before (a stream library, a locale table) moves a 5 MB module by more than 100 kB, so the band leaves
the first alone and catches the second. `compare.py --gate` exits 1 when a size grew past it. A size depends on the
build type and the toolchain, so two files are comparable only when built alike; the record's `build_type` says
which.

## The report

`report.py FILE...` writes one HTML file with no external requests (styles,
script and charts inline), readable offline and attachable to a CI run. It
shows **one run**: every input must come from the same commit, and inputs from
more than one commit are refused with exit status 2. A run may span several
files, such as the native suite and the WebAssembly legs of one commit.
Comparing runs is `compare.py`'s job, so the page carries no deltas or
verdicts.

- **A strip** with the finding: how many series, how many are exact counts and
  sizes, how many are timings, and how many of those spread over 20% of their
  median.
- **Every series at a glance**: one square per series, grouped by suite and
  platform. Counts and sizes are exact; a timing is shaded by its `p10..p90`
  spread as a share of its median (under 5%, 5% to 20%, over 20%, or one
  sample), which is how far one run of it can be trusted. A key filters the
  squares and the tables; a square jumps to its row.
- **Scaling**: every case measured at three or more values of one numeric
  parameter (threads, rows, connections, screens, observers, sources). One large
  chart per category and parameter puts all its cases on the same log-log axes:
  each line is the metric divided by its value at the smallest size, against
  the size divided by the smallest size, with dashed guides for flat, linear and
  quadratic. Rates are drawn as time per operation, except a throughput by
  threads or concurrency, which gets its own chart of speed-up against the
  perfect-speed-up diagonal. Each line is coloured by a reading:
  - a total is good up to a fitted slope of 1.25 (n log n over a hundredfold
    range fits about 1.1 to 1.25), borderline up to 1.5, poor beyond;
  - a cost per one unit of the size itself (`wall per row`, by rows), and any
    cost by threads or concurrency (`instructions per task`, by threads), is
    expected flat, with the same margins above 0: more threads sharing a fixed
    job should not add work, so a rise is contention;
  - a speed-up is good from 70% of linear, poor under 35%.
  A ranking under each chart lists the lines worst first, with the sizes, the
  growth, the fitted slope and the reading. Native and other platforms share a
  chart; other platforms are dashed.
- **Widest spreads**: the timings one run says least about.
- **Against native**: where a series was also measured with a `platform`
  parameter, that platform's time over native time for the same case, with the
  median per platform.
- **One section per suite**, rows grouped by case: the headline value, its
  spread, the `p10..p90` and min–max range bar, and the sample count.
- **The run**: each part's run id, start, build and host.

## In CI

Three workflows run the suite, and a git branch keeps what the nightly one and the WebAssembly one measure on master.

| What | Where | Trigger | Gates |
|---|---|---|---|
| `benchmark-gate` | `.github/workflows/ci.yml` | pull requests | the `bench` ctest ceilings, then the counts against the base commit's |
| `benchmarks` | `.github/workflows/nightly-slow-checks.yml` | 03:17 UTC, and manual dispatch | the `bench` ctest ceilings; a failed run files an issue like the other nightly jobs |
| `wasm-bench` | `.github/workflows/wasm-bench.yml` | pull requests and pushes to master that touch the library, the benchmarks or the build, and manual dispatch | none; it fails when a leg writes no record |

**Per pull request.** `benchmark-gate` builds the `bench` preset (core benchmarks only: the lims application benchmarks
need the ladder and Qt Quick) inside the shared CI image, builds just the targets the manifest names, and then:

1. runs `ctest -L bench`, the absolute ceilings registered in `tests/bench/CMakeLists.txt` and `tests/bench/core/CMakeLists.txt`
   (dispatch latency and throughput, allocation and instruction budgets, teardown scaling, thread pool context
   switches). The instruction budget skips itself where the runner has no hardware counter;
2. runs `run.py`, then checks out the base commit, builds it in the same directory and runs its benchmarks the same way
   (`scripts/ci_bench.sh` is the recipe for both trees);
3. runs `scripts/bench/pr_gate.py`, which is `compare.py --gate --changes-only` with the rows of times and rates left
   out (`--counts-only`): it writes the Markdown to the job summary and exits 1 when a count or size regressed.
   Wall times are in the HTML report and never gate;
4. uploads the run's JSONL, the base commit's and the HTML report of the run as the `bench-pr` artifact.

The base commit is the first parent of the merge commit GitHub checks out for a pull request, so the two trees differ
by the pull request alone, and what another change did to a count on master never appears in the comparison. Each tree
is built and run with its own benchmarks and scripts. The base's result is cached under its commit, the CI image and the
recipe, so another push on the same base measures only the pull request.

A base commit that does not build, or one of whose benchmarks fails, does not block the pull request that repairs it: the
job writes a warning annotation and gates on the counts that were recorded. When there are none, the summary says "No
baseline: nothing was gated".

**Nightly.** `benchmarks` builds the `bench` preset with the lims application benchmarks on (Qt, Qt Quick, the ladder),
runs `ctest -L bench` and the whole manifest, uploads the JSONL and the report as the `bench-nightly` artifact, and, on
master only, publishes to `bench-results`. A dispatch from another branch measures that branch and publishes nothing.
It has `contents: write`.

**WebAssembly.** `wasm-bench` runs the two legs above and `sizes.py`, and uploads the three files as the
`wasm-bench-<commit>` artifact. On master, and only when every leg wrote its records, the `publish` job adds them to
`bench-results` as one run. That job alone in the workflow has `contents: write`, and it builds nothing. A run on
master is never cancelled by a newer one; a run still waiting is, so several merges in quick succession may share a point.

**The `bench-results` branch** is an orphan branch with no source on it:

```
results/<UTC stamp>-<short sha>.jsonl     one native run, as run.py wrote it; names sort oldest first
report/index.html                         report.py over the newest native run
wasm/<UTC stamp>-<short sha>.jsonl        one WebAssembly run: the table, the Qt Quick and the size records
report/wasm.html                          report.py over the newest WebAssembly run
```

The two platforms are kept apart because they run at different times and on different commits: the newest native run
is the baseline of a native comparison, and a report shows one commit. `--platform wasm` selects the WebAssembly side
of `publish` and of `fetch`; without it both mean the native one. The parts of one run must be of one commit, or
nothing is published.

`scripts/bench/results_branch.py publish` adds a file and regenerates the report in one commit by `github-actions[bot]`.
It creates the branch when the remote has none, never forces, and when another run pushed first it starts again from
the branch's new tip (a rebase would conflict on the regenerated report every time, a rebuilt commit cannot). It gives
up after five rejected pushes. A result file the reader refuses is not published.

**Comparing with the newest nightly result locally**

```sh
git fetch origin bench-results
git show origin/bench-results:report/index.html > report.html         # the newest run
python3 scripts/bench/results_branch.py fetch --remote "$(git remote get-url origin)" -o nightly.jsonl
python3 scripts/bench/compare.py nightly.jsonl bench-mine.jsonl --gate --changes-only --counts-only
```

A Debug build, another compiler or another standard library shifts every count, so the comparison is only meaningful
between runs of the same preset.

## Writing a benchmark

```cpp
#include "bench/bench_harness.hpp"

TEST_CASE("table benchmark: sort", "[.benchmark][table]") {
    morph::bench::Case bench{"table", "sort one column"};
    bench.param("rows", 100000);
    auto const samples = morph::bench::repeat({.warmup = 2, .runs = 15}, [&] { sortOnce(); });
    bench.time("wall", samples);   // milliseconds per run, median and spread
}
```

and register the binary with `morph_add_benchmark(<target> [ARGS ...])`, which
is what puts it in the manifest the runner reads. A count is recorded with
`bench.count("allocations", perCall)`, a throughput with `bench.rate(...)`.

Four headers in `tests/bench` serve the benchmarks that count:

- `bench_alloc_counter.hpp` replaces the global `operator new`, so it is included from one translation unit of a
  binary whose job is to count. `startAllocCount()` and `stopAllocCount()` bracket a window and count the allocations
  of every thread of the process. A check inside a window must not use Catch's assertion macros, which allocate.
- `bench_instruction_counter.hpp` is the Linux `perf_event_open` retired-instruction counter. Where it cannot be opened
  `open` says why, and a benchmark leaves the instruction metrics out rather than record zero.
- `bench_instruction_meter.hpp` reads that counter or, under `run.py --valgrind`, Valgrind's count, and
  `recordInstructions` records one region's instructions per operation (see "Instruction counts").
- `bench_remote_rig.hpp` is a `RemoteServer` on a two-thread pool with one connection and one registered instance,
  driven one call at a time.

A count recorded from two threads' interleaving is not exact. Give it a `tolerance` sized to what two runs of the same
build differ by, and say so in the file's header; a count that a single thread or a pinned interleaving produces needs
none.

What a benchmark must measure, and what each existing one does, is in
[`testing_strategy.md`](testing_strategy.md); this file covers the format and
the tools.
