#!/usr/bin/env python3
"""Run every benchmark a build registered and collect one result file.

    run.py BUILD_DIR [-o results.jsonl] [--filter REGEX] [--timeout SECONDS] [--list] [--valgrind]

Reads BUILD_DIR/tests/bench/bench_manifest.json (written by
morph_add_benchmark), runs each binary with the arguments it was registered
with, and stamps every record with one run id, the checkout's commit and the
host. A binary that exits non-zero is reported and the run continues; the exit
status is 1 if any binary failed or the run wrote no record at all, and 0 otherwise (exit 77, "nothing could be
measured here", counts as skipped). With --valgrind only the benchmarks that registered valgrind arguments run, each under
callgrind with instrumentation off outside the regions the binary brackets, and the records are retired-instruction
counts alone. See docs/spec/benchmarks.md.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402

SKIP_EXIT = 77
MANIFEST = Path("tests") / "bench" / "bench_manifest.json"


def read_manifest(build_dir: Path) -> list[dict]:
    path = build_dir / MANIFEST
    if not path.is_file():
        raise FileNotFoundError(
            f"{path} not found: configure with -DMORPH_BUILD_BENCHMARKS=ON (or `cmake --preset bench`) and build"
        )
    entries = json.loads(path.read_text(encoding="utf-8"))["benchmarks"]
    return sorted(entries, key=lambda e: e["name"])


def command_for(entry: dict) -> list[str]:
    """The command line of a manifest entry. A WebAssembly benchmark is a `.js` file that Node runs."""
    path = entry["path"]
    prefix = ["node"] if path.endswith(".js") else []
    return [*prefix, path, *entry.get("args", [])]


def valgrind_command(entry: dict, out_pattern: str) -> list[str]:
    """The command that runs a manifest entry's instruction cases under callgrind.

    Instrumentation starts off, so only the regions the binary brackets with client requests are counted, and
    `out_pattern` is where callgrind writes one file per dump, which the binary reads back."""
    return [
        "valgrind", "--tool=callgrind", "--instr-atstart=no", "--quiet", f"--callgrind-out-file={out_pattern}",
        entry["path"], *entry["valgrind_args"],
    ]


def checkout_commit(start: Path) -> str:
    try:
        out = subprocess.run(
            ["git", "rev-parse", "HEAD"], cwd=start, capture_output=True, text=True, check=True, timeout=30
        )
        commit = out.stdout.strip()
        dirty = subprocess.run(["git", "status", "--porcelain", "--untracked-files=no"], cwd=start,
                               capture_output=True, text=True, timeout=30).stdout.strip()
        return commit + ("-dirty" if dirty else "")
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("-o", "--output", type=Path, help="result file (default: BUILD_DIR/bench-<run>.jsonl)")
    parser.add_argument("--filter", default="", help="run only benchmarks whose name matches this regex")
    parser.add_argument("--timeout", type=float, default=1800, help="per-binary timeout in seconds")
    parser.add_argument("--append", action="store_true", help="append to the output file instead of replacing it")
    parser.add_argument("--list", action="store_true", help="print the manifest and exit")
    parser.add_argument("--valgrind", action="store_true",
                        help="run the benchmarks that registered valgrind arguments under callgrind, for "
                             "instruction counts that do not depend on the machine")
    args = parser.parse_args(argv)

    try:
        entries = read_manifest(args.build_dir)
    except (OSError, ValueError, KeyError) as error:
        print(f"run.py: {error}", file=sys.stderr)
        return 2
    pattern = re.compile(args.filter)
    entries = [e for e in entries if pattern.search(e["name"])]
    if args.valgrind:
        entries = [e for e in entries if e.get("valgrind_args")]
        if not args.list and shutil.which("valgrind") is None:
            print("run.py: --valgrind needs valgrind on PATH", file=sys.stderr)
            return 2
    if args.list:
        for entry in entries:
            print(entry["name"], *(entry["valgrind_args"] if args.valgrind else entry.get("args", [])))
        return 0
    if not entries:
        print("run.py: no benchmark matches", file=sys.stderr)
        return 2

    run_id = benchlib.new_run_id()
    output = args.output or args.build_dir / f"bench-{run_id}.jsonl"
    output.parent.mkdir(parents=True, exist_ok=True)
    if not args.append:
        output.write_text("", encoding="utf-8")
    env = dict(os.environ)
    env.update(
        MORPH_BENCH_OUT=str(output.resolve()),
        MORPH_BENCH_RUN=run_id,
        MORPH_BENCH_COMMIT=env.get("MORPH_BENCH_COMMIT") or checkout_commit(Path(__file__).resolve().parent),
        MORPH_BENCH_HOST=env.get("MORPH_BENCH_HOST") or platform.node() or "unknown",
    )

    callgrind_dir = tempfile.mkdtemp(prefix="bench-callgrind-") if args.valgrind else None
    failed, skipped = [], []
    for entry in entries:
        if callgrind_dir is not None:
            out_pattern = os.path.join(callgrind_dir, "cg.%p.out")
            env["MORPH_BENCH_CALLGRIND_OUT"] = out_pattern
            env["MORPH_BENCH_INSTRUCTIONS_ONLY"] = "1"
            command = valgrind_command(entry, out_pattern)
        else:
            command = command_for(entry)
        print(f"── {entry['name']}", flush=True)
        began = time.monotonic()
        try:
            result = subprocess.run(command, env=env, timeout=args.timeout, check=False)
            code = result.returncode
        except subprocess.TimeoutExpired:
            code = None
        except OSError as error:
            print(f"run.py: cannot start {entry['path']}: {error}", file=sys.stderr)
            code = -1
        took = time.monotonic() - began
        if code == 0:
            print(f"   ok in {took:.1f} s", flush=True)
        elif code == SKIP_EXIT:
            skipped.append(entry["name"])
            print(f"   skipped (exit {SKIP_EXIT}) in {took:.1f} s", flush=True)
        else:
            failed.append(entry["name"])
            why = f"timed out after {args.timeout:.0f} s" if code is None else f"exit {code}"
            print(f"   FAILED ({why})", flush=True)

    if callgrind_dir is not None:
        shutil.rmtree(callgrind_dir, ignore_errors=True)
    try:
        records = [r for r in benchlib.load(output) if r["run"] == run_id]
    except benchlib.BenchFormatError as error:
        print(f"run.py: the run wrote an invalid record: {error}", file=sys.stderr)
        return 1
    print(f"\nrun {run_id}: {len(records)} records from {len(entries)} benchmarks -> {output}")
    if skipped:
        print(f"skipped: {', '.join(skipped)}")
    if failed:
        print(f"FAILED: {', '.join(failed)}")
        return 1
    if not records and len(skipped) < len(entries):
        print("run.py: every benchmark exited 0 and none wrote a record", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
