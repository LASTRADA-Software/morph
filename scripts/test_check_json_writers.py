#!/usr/bin/env python3
"""Self-test for scripts/check_json_writers.py.

    python3 scripts/test_check_json_writers.py

A gate over a tree that is correct today reports green whether or not it still
detects anything, so each case builds a scratch tree that breaks one rule and
requires the check to fail for that reason, and one that keeps every rule and
requires it to pass. It also runs the check over this repository, as CI does.
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CHECKER = HERE / "check_json_writers.py"

failures = 0


def run_check(root: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(CHECKER), "--root", str(root)],
        capture_output=True,
        text=True,
        check=False,
    )


def tree(files: dict[str, str], allowed: dict[str, int]) -> Path:
    root = Path(tempfile.mkdtemp(prefix="json-writers-"))
    for path, text in files.items():
        target = root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")
    (root / "scripts").mkdir(exist_ok=True)
    (root / "scripts" / "json_writer_allowlist.json").write_text(json.dumps({"files": allowed}), encoding="utf-8")
    return root


def expect(name: str, files: dict[str, str], allowed: dict[str, int], passes: bool, reason: str = "") -> None:
    global failures
    result = run_check(tree(files, allowed))
    output = result.stdout + result.stderr
    if passes and result.returncode != 0:
        failures += 1
        print(f"error: {name}: expected to pass, failed:\n{output}", file=sys.stderr)
    elif not passes and (result.returncode == 0 or reason not in output):
        failures += 1
        print(f"error: {name}: expected to fail naming '{reason}', got {result.returncode}:\n{output}", file=sys.stderr)
    else:
        print(f"ok: {name}")


ESCAPED = "auto t = morph::json::write(v);\nauto u = glz::write<detail::EscapingWriteOpts{}>(v);\n"
DIRECT = "auto t = glz::write_json(v).value_or(\"\");\n"

expect("escaped writes only", {"src/a.cpp": ESCAPED}, {}, passes=True)
expect("a comment naming the call is not a call", {"src/a.cpp": "// glz::write_json(v) is not used here\n"}, {},
       passes=True)
expect("a schema write is not a value write", {"src/a.cpp": "auto s = glz::write_json_schema<T>();\n"}, {},
       passes=True)
expect("a listed file at its count", {"src/a.cpp": DIRECT}, {"src/a.cpp": 1}, passes=True)
expect("a new file with a direct write", {"src/b.cpp": DIRECT}, {}, passes=False, reason="src/b.cpp")
expect("a header with a direct write", {"include/morph/x.hpp": DIRECT}, {}, passes=False,
       reason="include/morph/x.hpp")
expect("options that do not escape", {"src/b.cpp": "auto t = glz::write<glz::opts{.prettify = true}>(v);\n"}, {},
       passes=False, reason="src/b.cpp")
expect("an exclude write without the escaping options",
       {"src/b.cpp": "glz::write_json_exclude<glz::opts{}>(v, keys, out);\n"}, {}, passes=False, reason="src/b.cpp")
expect("a listed file past its count", {"src/a.cpp": DIRECT * 2}, {"src/a.cpp": 1}, passes=False,
       reason="the allowlist holds 1")
expect("a listed file under its count", {"src/a.cpp": ESCAPED}, {"src/a.cpp": 1}, passes=False,
       reason="lower its entry")
expect("a listed file that is gone", {}, {"src/gone.cpp": 1}, passes=False, reason="src/gone.cpp")

repository = run_check(HERE.parent)
if repository.returncode != 0:
    failures += 1
    print(f"error: this repository fails the check:\n{repository.stdout}{repository.stderr}", file=sys.stderr)
else:
    print(f"ok: this repository: {repository.stdout.strip()}")

sys.exit(1 if failures else 0)
