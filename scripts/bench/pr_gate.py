#!/usr/bin/env python3
"""Gate a pull request's benchmark run on counts against a baseline.

    pr_gate.py --new RUN.jsonl --baseline BASE.jsonl [--summary FILE]

Writes the Markdown comparison to --summary (default $GITHUB_STEP_SUMMARY, else
stdout) and exits 1 when a count or size regressed. A baseline file that does
not exist is not a regression, but it is announced as a warning annotation and
in the summary, and the exit status is 0. Wall times are tallied but their rows are left out of the
summary (they are in the HTML report), and they never gate.
See docs/spec/benchmarks.md.
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402
import compare  # noqa: E402

NO_BASELINE = (
    "## Benchmark comparison\n\n"
    "**No baseline: nothing was gated.** The `bench-results` branch has no nightly result yet, so this run has "
    "nothing to be compared with. This is not a regression, and it is not a pass either: no count was checked.\n"
)


def gate(baseline: Path, new: Path) -> tuple[str, int, bool]:
    """The Markdown, the number of count regressions, and whether a baseline was found."""
    if not baseline.is_file() or baseline.stat().st_size == 0:
        return NO_BASELINE, 0, False
    text, gating = compare.compare(benchlib.load(baseline), benchlib.load(new), changes_only=True, counts_only=True)
    return text, gating, True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--new", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--summary", type=Path, default=os.environ.get("GITHUB_STEP_SUMMARY") or None)
    args = parser.parse_args(argv)
    try:
        text, gating, found = gate(args.baseline, args.new)
    except (OSError, benchlib.BenchFormatError) as error:
        print(f"pr_gate.py: {error}", file=sys.stderr)
        return 2
    print(text)
    if args.summary:
        with args.summary.open("a", encoding="utf-8") as out:
            out.write(text + "\n")
    if not found:
        print("::warning title=no benchmark baseline::the bench-results branch has no nightly result; "
              "no count was gated on this run")
    if gating:
        print(f"::error title=benchmark count regression::{gating} count series got worse; "
              "the table above names them")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
