"""Reading, pairing and judging benchmark result files (schema 1).

The record format is specified in docs/spec/benchmarks.md. This module is the
one place that knows it: compare.py and report.py both judge a pair of records
through `judge`, so the table in a terminal and the page in a browser cannot
disagree about what regressed.
"""

from __future__ import annotations

import json
import math
import platform
import secrets
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterable

SCHEMA = 1

REQUIRED = ("schema", "suite", "case", "metric", "unit", "kind", "better", "value", "run", "commit", "timestamp")
KINDS = ("count", "size", "time", "rate")
STAT_FIELDS = ("n", "min", "p10", "median", "p90", "max", "mean", "stddev")

# A time or rate with no spread to compare (one sample on either side) cannot
# be told from noise by interval overlap. A change inside this band is called
# noise; a larger one is reported as unjudged ("one sample"), not as a
# direction nobody could defend.
SINGLE_SAMPLE_NOISE_BAND = 0.05

# The smallest change in a time or rate that is ever called a direction. Two
# runs of one binary on one machine move their medians by a few percent with
# p10..p90 intervals that do not overlap, because a dozen samples give tight
# intervals; below this effect size a disjoint interval is still noise.
MIN_TIME_EFFECT = 0.03


class BenchFormatError(ValueError):
    """A result file that does not follow schema 1."""


def new_run_id() -> str:
    """An identifier for one invocation of a runner: UTC second plus four random hex digits."""
    return datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + secrets.token_hex(2)


def stamp_fields(run_id: str, commit: str, host: str | None = None, build_type: str | None = None) -> dict:
    """The fields a runner writes over what a binary stamped itself: the ones only the runner knows.

    `build_type` is left out when None, so a record keeps the one the binary was compiled with.
    """
    fields = {
        "run": run_id,
        "commit": commit,
        "host": host or platform.node() or "unknown",
        "timestamp": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    if build_type:
        fields["build_type"] = build_type
    return fields


def make_record(suite: str, case: str, metric: str, unit: str, kind: str, value: float, stamp: dict,
                params: dict | None = None, tolerance: float | None = None, os_name: str = "linux",
                compiler: str = "") -> dict:
    """A one-sample schema-1 record, for a figure a script measures itself (a file size, say).

    Everything a reader requires is present, so the record validates on its own; `stamp` is the dict
    `stamp_fields` returns.
    """
    record = {
        "schema": SCHEMA, "suite": suite, "case": case, "metric": metric, "unit": unit, "kind": kind,
        "better": "lower", "value": value, "n": 1,
    }
    if params:
        record["params"] = params
    if tolerance is not None:
        record["tolerance"] = tolerance
    record.update({"build_type": "unknown", "compiler": compiler, "os": os_name})
    record.update(stamp)
    return record


def _check(record: dict, where: str) -> dict:
    if not isinstance(record, dict):
        raise BenchFormatError(f"{where}: not a JSON object")
    if record.get("schema") != SCHEMA:
        raise BenchFormatError(f"{where}: schema {record.get('schema')!r}, this tool reads schema {SCHEMA}")
    missing = [name for name in REQUIRED if name not in record]
    if missing:
        raise BenchFormatError(f"{where}: missing {', '.join(missing)}")
    if record["kind"] not in KINDS:
        raise BenchFormatError(f"{where}: kind {record['kind']!r} is not one of {', '.join(KINDS)}")
    if record["better"] not in ("lower", "higher"):
        raise BenchFormatError(f"{where}: better {record['better']!r} is not 'lower' or 'higher'")
    value = record["value"]
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise BenchFormatError(f"{where}: value {value!r} is not a finite number")
    params = record.get("params", {})
    if not isinstance(params, dict):
        raise BenchFormatError(f"{where}: params is not an object")
    return record


def load(path: str | Path) -> list[dict]:
    """Every record in a JSON Lines file, validated. Blank lines are skipped."""
    records = []
    with open(path, encoding="utf-8") as stream:
        for number, line in enumerate(stream, start=1):
            line = line.strip()
            if not line:
                continue
            where = f"{path}:{number}"
            try:
                record = json.loads(line)
            except json.JSONDecodeError as error:
                raise BenchFormatError(f"{where}: {error.msg}") from None
            records.append(_check(record, where))
    return records


def without_params(records: Iterable[dict], names: Iterable[str]) -> list[dict]:
    """Copies of `records` with the named params removed, so series that differ only in them pair up."""
    dropped = set(names)
    out = []
    for record in records:
        params = {k: v for k, v in record.get("params", {}).items() if k not in dropped}
        copy = {k: v for k, v in record.items() if k != "params"}
        if params:
            copy["params"] = params
        out.append(copy)
    return out


def params_label(params: dict) -> str:
    return ", ".join(f"{key}={params[key]}" for key in sorted(params))


def identity(record: dict) -> tuple[str, str, str, str]:
    """What makes two records the same series: one per scenario, metric and shape."""
    return (record["suite"], record["case"], record["metric"], params_label(record.get("params", {})))


@dataclass
class Run:
    """All records of one invocation of the runner, keyed by series identity."""

    run_id: str
    commit: str
    timestamp: str
    meta: dict = field(default_factory=dict)
    series: dict = field(default_factory=dict)

    @property
    def label(self) -> str:
        return self.commit[:9] if self.commit else self.run_id


def runs_of(records: Iterable[dict]) -> list[Run]:
    """Group records by run, oldest first. A repeated identity keeps the last line."""
    runs: dict[str, Run] = {}
    for record in records:
        run = runs.get(record["run"])
        if run is None:
            run = runs[record["run"]] = Run(record["run"], record["commit"], record["timestamp"])
            run.meta = {key: record.get(key, "") for key in ("build_type", "compiler", "os", "host")}
        run.timestamp = min(run.timestamp, record["timestamp"])
        run.series[identity(record)] = record
    ordered = sorted(runs.values(), key=lambda r: (r.timestamp, r.run_id))
    # Two runs of one commit need the run id to be told apart.
    commits = [r.commit for r in ordered]
    for run in ordered:
        if commits.count(run.commit) > 1:
            run.meta["ambiguous_commit"] = True
    return ordered


def latest(records: Iterable[dict]) -> dict:
    """One record per identity: the newest by timestamp. Used when a file is one side of a comparison."""
    newest: dict = {}
    for record in records:
        key = identity(record)
        if key not in newest or record["timestamp"] >= newest[key]["timestamp"]:
            newest[key] = record
    return newest


@dataclass
class Verdict:
    status: str  # same, within, regression, improvement, noise, single, slower, faster, added, removed
    ratio: float | None  # new / old headline, when both exist and old is non-zero
    gates: bool  # True when this verdict fails `compare.py --gate`

    @property
    def label(self) -> str:
        return {
            "same": "same",
            "within": "within band",
            "regression": "regression",
            "improvement": "improvement",
            "noise": "noise",
            "single": "one sample",
            "slower": "slower",
            "faster": "faster",
            "added": "added",
            "removed": "removed",
        }[self.status]


def _spread(record: dict) -> tuple[float, float] | None:
    if record.get("n", 1) > 1 and "p10" in record and "p90" in record:
        return float(record["p10"]), float(record["p90"])
    return None


def judge(old: dict | None, new: dict | None) -> Verdict:
    """How `new` compares with `old`, by the rule for the record's kind (docs/spec/benchmarks.md)."""
    if old is None and new is None:
        raise ValueError("judge needs at least one record")
    if old is None:
        return Verdict("added", None, False)
    if new is None:
        return Verdict("removed", None, False)

    before, after = float(old["value"]), float(new["value"])
    ratio = after / before if before != 0 else None
    lower_is_better = new["better"] == "lower"
    worse = after > before if lower_is_better else after < before

    if new["kind"] in ("count", "size"):
        if after == before:
            return Verdict("same", ratio, False)
        tolerance = float(new.get("tolerance", 0.0))
        change = abs(after - before) / abs(before) if before != 0 else math.inf
        if change <= tolerance:
            return Verdict("within", ratio, False)
        return Verdict("regression" if worse else "improvement", ratio, worse)

    # time and rate: never gate.
    old_spread, new_spread = _spread(old), _spread(new)
    if old_spread and new_spread and ratio is not None and abs(ratio - 1.0) < MIN_TIME_EFFECT:
        return Verdict("noise", ratio, False)
    if old_spread and new_spread:
        overlaps = old_spread[0] <= new_spread[1] and new_spread[0] <= old_spread[1]
        if overlaps:
            return Verdict("noise", ratio, False)
    else:
        if after == before:
            return Verdict("same", ratio, False)
        if ratio is not None and abs(ratio - 1.0) <= SINGLE_SAMPLE_NOISE_BAND:
            return Verdict("noise", ratio, False)
        return Verdict("single", ratio, False)
    if after == before:
        return Verdict("same", ratio, False)
    return Verdict("slower" if worse else "faster", ratio, False)


def format_value(value: float, unit: str, compact: bool = False) -> str:
    """A number at a precision a reader can compare at a glance: integers whole, others to 3 significant digits.

    With `compact`, magnitudes from 10,000 up are written with an SI prefix (15.9 M); a count keeps every
    digit because a change of one is what it exists to show.
    """
    if value is None:
        return ""
    if compact and abs(value) >= 1e4:
        for scale, prefix in ((1e9, "G"), (1e6, "M"), (1e3, "k")):
            if abs(value) >= scale:
                scaled = value / scale
                digits = 0 if abs(scaled) >= 100 else 1 if abs(scaled) >= 10 else 2
                text = f"{scaled:.{digits}f} {prefix}"
                return text + (unit if unit not in ("count", "") else "").rstrip()
    if float(value).is_integer() and abs(value) < 1e15:
        text = f"{int(value):,}"
    else:
        magnitude = abs(value)
        if magnitude >= 1000:
            text = f"{value:,.0f}"
        elif magnitude >= 100:
            text = f"{value:.1f}"
        elif magnitude >= 10:
            text = f"{value:.2f}"
        elif magnitude >= 1:
            text = f"{value:.2f}"
        elif magnitude == 0:
            text = "0"
        else:
            text = f"{value:.3g}"
    return text if unit in ("count", "") else f"{text} {unit}"


def format_ratio(ratio: float | None) -> str:
    if ratio is None:
        return ""
    change = (ratio - 1.0) * 100.0
    if abs(change) < 0.05:
        return "±0%"
    return f"{change:+.1f}%"
