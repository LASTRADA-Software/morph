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
| Report | `scripts/bench/report.py` | one or more result files, one self-contained HTML page |

The scripts are Python 3.10+ standard library only, so a CI runner and a
developer machine need nothing installed to use them.

## Building and running

```sh
cmake --preset bench                       # clang, Release, MORPH_BUILD_BENCHMARKS=ON
cmake --build --preset bench
python3 scripts/bench/run.py build/bench -o bench-$(git rev-parse --short HEAD).jsonl
python3 scripts/bench/compare.py old.jsonl new.jsonl
python3 scripts/bench/report.py old.jsonl new.jsonl -o report.html
```

`MORPH_BUILD_BENCHMARKS` builds `tests/bench` and needs `MORPH_BUILD_TESTS`
(the benchmarks link Catch2 and the test fixtures). `MORPH_BUILD_LOAD_TESTS`
still builds it too, together with the soak tests. The `bench` preset is
Release because a Debug figure measures the debug build: inlining, iterator
checks and assertions move a wall time by an order of magnitude and an
instruction count by a factor of eight, and none of that ships.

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
0 otherwise; without `--gate` it always exits 0 after printing.

A series present on one side only is listed as added or removed, never
silently dropped.

## The report

`report.py FILE...` writes one HTML file with no external requests (styles,
script and charts inline), readable offline and attachable to a CI run.

- **One file**: a summary of the run, then one section per suite with a row
  per series — the headline value, the `p10..p90` spread drawn as a range bar
  on a shared axis per metric, and the sample count.
- **Two runs** (the first is the baseline): each row adds the delta and the
  verdict `compare.py` would give, and the header counts regressions,
  improvements and noise.
- **Three or more runs**, ordered by `timestamp`: each row adds a trend
  sparkline of the headline value across runs.

Runs are labelled by short commit and, where two runs share a commit, by
`run`.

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

What a benchmark must measure, and what each existing one does, is in
[`testing_strategy.md`](testing_strategy.md); this file covers the format and
the tools.
