#!/usr/bin/env python3
"""Build the WebAssembly table benchmark with one set of flags, run it, and write records tagged with them.

    wasm_flags.py VARIANT [VARIANT ...] [--build-root DIR] [-o results.jsonl] [--no-run | --run-only] [--list]

Each variant is a build tree of `morph_bench_table` under Emscripten (run it from a shell that sourced emsdk_env.sh).
The time records of the run carry the param `flags=<variant>`, and a size record of suite `size` holds the byte
size of the variant's `.wasm` module, with the same param, so `compare.py --drop-param platform` pairs two variants
as old against new. docs/spec/benchmarks.md ("WebAssembly build flags") says what each variant is for.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402
import run  # noqa: E402
import sizes  # noqa: E402

REPO = Path(__file__).resolve().parents[2]

# What the demo workflow builds with: MinSizeRel (-Os), JavaScript exceptions, no link-time optimization. The client
# also links with -sASYNCIFY, which `+asyncify` adds. Every other variant changes one thing from a named one.
MIN_SIZE = ["-DCMAKE_BUILD_TYPE=MinSizeRel"]
RELEASE = ["-DCMAKE_BUILD_TYPE=Release"]
ASYNCIFY = ["-DCMAKE_EXE_LINKER_FLAGS=-sASYNCIFY"]
WASM_EH = ["-DMORPH_WASM_EXCEPTIONS=wasm"]
LTO = ["-DCMAKE_CXX_FLAGS=-flto", "-DCMAKE_EXE_LINKER_FLAGS=-flto"]
VARIANTS: dict[str, list[str]] = {
    "demo": MIN_SIZE,
    "demo+asyncify": [*MIN_SIZE, *ASYNCIFY],
    "demo+wasm-exceptions": [*MIN_SIZE, *WASM_EH],
    "O2": [*RELEASE, "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG"],
    "O3": RELEASE,
    "demo+lto": [*MIN_SIZE, *LTO],
}
TARGET = "morph_bench_table"


def tree_of(root: Path, variant: str) -> Path:
    return root / variant.replace("+", "-")


def build(tree: Path, variant: str, jobs: int) -> None:
    """Configures and builds the variant's tree; an unchanged tree is a no-op for both."""
    configure = ["emcmake", "cmake", "-S", str(REPO), "-B", str(tree), "-G", "Ninja", "-DMORPH_BUILD_TESTS=ON",
                 "-DMORPH_BUILD_BENCHMARKS=ON", "-DMORPH_BUILD_EXAMPLES=OFF", *VARIANTS[variant]]
    subprocess.run(configure, check=True)
    subprocess.run(["cmake", "--build", str(tree), "--target", TARGET, "-j", str(jobs)], check=True)


def measure(tree: Path, variant: str, output: Path) -> list[dict]:
    """Runs the benchmark in the tree; returns its records with the flags param, and the module's size."""
    raw = output.with_suffix(".raw.jsonl")
    subprocess.run([sys.executable, str(Path(__file__).with_name("run.py")), str(tree), "--filter", TARGET, "-o",
                    str(raw)], check=True)
    records = [json.loads(line) for line in raw.read_text(encoding="utf-8").splitlines() if line.strip()]
    for record in records:
        record.setdefault("params", {})["flags"] = variant
    stamp = benchlib.stamp_fields(benchlib.new_run_id(), run.checkout_commit(REPO))
    modules = [m for m in sizes.find_wasm_modules(tree) if m.name == f"{TARGET}.wasm"]
    if not modules:
        raise FileNotFoundError(f"no {TARGET}.wasm in {tree}")
    records.append(sizes.size_record(modules[0].name, modules[0].stat().st_size, stamp,
                                     params={"platform": "wasm", "flags": variant}, os_name="wasm"))
    raw.unlink()
    return records


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("variants", nargs="*", help=f"one or more of: {', '.join(VARIANTS)}")
    parser.add_argument("--build-root", type=Path, default=REPO / "build" / "wasm-flags")
    parser.add_argument("-o", "--output", type=Path, default=REPO / "build" / "wasm-flags" / "flags.jsonl")
    parser.add_argument("-j", "--jobs", type=int, default=5)
    parser.add_argument("--no-run", action="store_true", help="configure and build only")
    parser.add_argument("--run-only", action="store_true", help="run the trees as built, without building")
    parser.add_argument("--append", action="store_true", help="append to the output file")
    parser.add_argument("--list", action="store_true", help="print the variants and exit")
    args = parser.parse_args(argv)
    if args.list:
        for name, options in VARIANTS.items():
            print(f"{name}: {' '.join(options)}")
        return 0
    unknown = [v for v in args.variants if v not in VARIANTS]
    if unknown or not args.variants:
        parser.error(f"name variants from: {', '.join(VARIANTS)}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    records: list[dict] = []
    for variant in args.variants:
        tree = tree_of(args.build_root, variant)
        if not args.run_only:
            build(tree, variant, args.jobs)
        if not args.no_run:
            records += measure(tree, variant, args.output)
    if records:
        with open(args.output, "a" if args.append else "w", encoding="utf-8") as stream:
            for record in records:
                stream.write(json.dumps(record) + "\n")
        print(f"wasm_flags.py: {len(records)} records in {args.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
