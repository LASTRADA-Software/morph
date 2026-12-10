#!/usr/bin/env python3
"""Write size records for the build outputs whose bytes the project cares about.

    sizes.py -o sizes.jsonl [--native-build DIR] [--wasm-build DIR ...] [--build-type TYPE]

--native-build DIR  the native static library (`libmorph.a`, or `morph.lib` on Windows) in a native build tree
--wasm-build DIR    every `.wasm` module a WebAssembly build tree produced, one record each

Each record is kind `size`, unit `bytes`, lower is better, with a relative tolerance: a change inside it is
not a regression. See docs/spec/benchmarks.md ("Sizes").
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402
import run  # noqa: E402

SUITE = "size"

# A size moves with every source change, by a few bytes for a bug fix and by hundreds of kilobytes for a dependency
# that was not there before (a stream library, a locale table). Two percent leaves the first alone and catches the
# second: a 5 MB module grows by 100 kB when something like iostream is linked in.
TOLERANCE = 0.02

OS_NAMES = {"darwin": "macos", "win32": "windows"}

NATIVE_LIBRARY_NAMES = ("libmorph.a", "morph.lib")


def find_native_library(build_dir: Path) -> Path | None:
    """The static library of a native build tree, or None."""
    for name in NATIVE_LIBRARY_NAMES:
        candidate = build_dir / name
        if candidate.is_file():
            return candidate
    return None


def find_wasm_modules(build_dir: Path) -> list[Path]:
    """Every `.wasm` module a WebAssembly build tree produced, outside CMake's own scratch directories."""
    return sorted(p for p in build_dir.rglob("*.wasm") if "CMakeFiles" not in p.parts and p.is_file())


def size_record(case: str, size_bytes: int, stamp: dict, params: dict | None = None, os_name: str = "linux") -> dict:
    """One `size` record: bytes, lower is better, within TOLERANCE not a regression."""
    return benchlib.make_record(SUITE, case, "bytes", "bytes", "size", float(size_bytes), stamp, params=params,
                                tolerance=TOLERANCE, os_name=os_name)


def records_for(native_builds: list[Path], wasm_builds: list[Path], stamp: dict) -> list[dict]:
    """The records of every named build tree. A tree that holds nothing to measure is an error, not an empty answer."""
    records = []
    for build in native_builds:
        library = find_native_library(build)
        if library is None:
            raise FileNotFoundError(f"no {' or '.join(NATIVE_LIBRARY_NAMES)} in {build}: build the `morph` target")
        records.append(size_record(f"{library.name} (static library)", library.stat().st_size, stamp,
                                   params={"platform": "native"}, os_name=OS_NAMES.get(sys.platform, sys.platform)))
    for build in wasm_builds:
        modules = find_wasm_modules(build)
        if not modules:
            raise FileNotFoundError(f"no .wasm module under {build}: build a WebAssembly target first")
        for module in modules:
            records.append(size_record(module.name, module.stat().st_size, stamp, params={"platform": "wasm"},
                                       os_name="wasm"))
    return records


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--native-build", type=Path, action="append", default=[])
    parser.add_argument("--wasm-build", type=Path, action="append", default=[])
    parser.add_argument("--build-type", default="")
    parser.add_argument("--append", action="store_true")
    args = parser.parse_args(argv)
    if not args.native_build and not args.wasm_build:
        parser.error("name at least one --native-build or --wasm-build")

    stamp = benchlib.stamp_fields(benchlib.new_run_id(), run.checkout_commit(Path(__file__).resolve().parent),
                                  build_type=args.build_type)
    try:
        records = records_for(args.native_build, args.wasm_build, stamp)
    except OSError as error:
        print(f"sizes.py: {error}", file=sys.stderr)
        return 1
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with open(args.output, "a" if args.append else "w", encoding="utf-8") as stream:
        for record in records:
            stream.write(json.dumps(record) + "\n")
            print(f"{record['case']}: {int(record['value']):,} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
