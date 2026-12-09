#!/usr/bin/env python3
"""Compare two benchmark result files and print the difference as Markdown.

    compare.py OLD.jsonl NEW.jsonl [--gate] [--changes-only] [--counts-only] [--drop-param NAME ...]

Series are paired by (suite, case, metric, params). Counts and sizes are
compared exactly (within a record's `tolerance`, if it has one); times and rates
by the ratio of medians, called noise when the p10..p90 intervals overlap. With
--gate the exit status is 1 when a count or size regressed, so a CI job can
fail on it; times never gate. --drop-param removes a param from both sides before
pairing: `--drop-param platform` sets a native run against a WebAssembly run of the same cases. See docs/spec/benchmarks.md.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402

VERDICT_MARK = {
    "regression": "🔴 regression",
    "improvement": "🟢 improvement",
    "slower": "🟠 slower",
    "faster": "🟢 faster",
    "noise": "⚪ noise",
    "single": "⚪ one sample",
    "within": "⚪ within band",
    "same": "same",
    "added": "➕ added",
    "removed": "➖ removed",
}


def _cell(text: str) -> str:
    return text.replace("|", "\\|")


def compare(
    old_records: list[dict], new_records: list[dict], changes_only: bool = False, counts_only: bool = False
) -> tuple[str, int]:
    """The Markdown report and the number of gating regressions.

    `counts_only` leaves the rows of times and rates out of the tables (they are still tallied): between two
    machines they move with the machine, and a table of them buries the counts a gate reads.
    """
    old, new = benchlib.latest(old_records), benchlib.latest(new_records)
    keys = sorted(set(old) | set(new))
    rows_by_suite: dict[str, list[str]] = {}
    tally: dict[str, int] = {}
    gating = 0
    for key in keys:
        before, after = old.get(key), new.get(key)
        verdict = benchlib.judge(before, after)
        tally[verdict.status] = tally.get(verdict.status, 0) + 1
        gating += verdict.gates
        if changes_only and verdict.status in ("same", "noise", "within", "single"):
            continue
        record = after or before
        if counts_only and record["kind"] in ("time", "rate"):
            continue
        suite, case, metric, params = key
        name = case if not params else f"{case} ({params})"
        unit = record["unit"]
        rows_by_suite.setdefault(suite, []).append(
            "| {} | {} | {} | {} | {} | {} |".format(
                _cell(name),
                _cell(metric),
                benchlib.format_value(before["value"], unit) if before else "",
                benchlib.format_value(after["value"], unit) if after else "",
                benchlib.format_ratio(verdict.ratio),
                VERDICT_MARK[verdict.status],
            )
        )

    def side(records: list[dict]) -> str:
        runs = benchlib.runs_of(records)
        if not runs:
            return "(empty)"
        run = runs[-1]
        return f"`{run.label}` {run.meta.get('compiler', '')} {run.meta.get('build_type', '')}".strip()

    lines = ["## Benchmark comparison", "", f"old: {side(old_records)}  ", f"new: {side(new_records)}", ""]
    order = ("regression", "slower", "improvement", "faster", "noise", "single", "within", "same", "added", "removed")
    summary = ", ".join(f"{tally[s]} {benchlib.Verdict(s, None, False).label}" for s in order if tally.get(s))
    lines += [f"**{len(keys)} series:** {summary or 'none'}", ""]
    if gating:
        lines += [f"**{gating} count regression(s)** — these fail `--gate`.", ""]
    for suite in sorted(rows_by_suite):
        lines += [
            f"### {suite}",
            "",
            "| case | metric | old | new | change | verdict |",
            "|---|---|---:|---:|---:|---|",
            *rows_by_suite[suite],
            "",
        ]
    if changes_only and not rows_by_suite:
        lines += ["No series changed beyond noise.", ""]
    return "\n".join(lines), gating


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("old", type=Path)
    parser.add_argument("new", type=Path)
    parser.add_argument("--gate", action="store_true", help="exit 1 when a count or size regressed")
    parser.add_argument("--changes-only", action="store_true", help="omit series judged same, noise or within band")
    parser.add_argument("--counts-only", action="store_true", help="omit the rows of times and rates")
    parser.add_argument("--drop-param", action="append", default=[], metavar="NAME",
                        help="ignore this param when pairing series (repeatable)")
    parser.add_argument("-o", "--output", type=Path, help="write the Markdown here instead of stdout")
    args = parser.parse_args(argv)
    try:
        old, new = benchlib.load(args.old), benchlib.load(args.new)
        if args.drop_param:
            old, new = benchlib.without_params(old, args.drop_param), benchlib.without_params(new, args.drop_param)
        text, gating = compare(old, new, args.changes_only, args.counts_only)
    except (OSError, benchlib.BenchFormatError) as error:
        print(f"compare.py: {error}", file=sys.stderr)
        return 2
    if args.output:
        args.output.write_text(text + "\n", encoding="utf-8")
    else:
        print(text)
    return 1 if args.gate and gating else 0


if __name__ == "__main__":
    sys.exit(main())
