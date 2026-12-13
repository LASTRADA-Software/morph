#!/usr/bin/env python3
"""Keep the library's JSON writes on the one escaping writer.

    python3 scripts/check_json_writers.py [--root DIR] [--allowlist FILE]

glaze's default write options leave ASCII control bytes raw inside a string,
which is not JSON and which glaze's own reader refuses; a value holding one
(a vertical tab pasted from a word processor) is written and then cannot be
read back. `morph::json::write` (include/morph/util/json_write.hpp) escapes
them, and every glaze write in include/morph and src is meant to go through it
or through another writer that sets `escape_control_characters`.

This check counts, per file under include/morph and src, the glaze write calls
that do neither: `glz::write_json(`, `glz::write_json_exclude<...>(` and
`glz::write<opts>(` whose options are not an `EscapingWriteOpts`. The files
that held such calls when the check was introduced are listed with their count
in scripts/json_writer_allowlist.json. The check fails when

  * a file not in the list has one: a new writer must use `morph::json::write`;
  * a listed file has more than its count;
  * a listed file has fewer than its count, or none, or no longer exists: the
    list must shrink with the code, so a call that moved to the helper cannot
    be replaced unnoticed by a new unescaped one.

Counts, not line numbers, so an edit elsewhere in a file does not disturb it.
Comment lines are not counted.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOTS = ("include/morph", "src")
SUFFIXES = (".hpp", ".h", ".cpp", ".cc", ".ipp")
HELPER = "include/morph/util/json_write.hpp"

# A direct glaze write: write_json / write_json_exclude with or without
# template arguments, or write<...>( with options.
DIRECT = re.compile(r"\bglz::(?:write_json(?:_exclude)?\b|write\s*<)")
# Options that escape control bytes: the helper's, or a local EscapingWriteOpts.
ESCAPING = re.compile(r"\bglz::write(?:_json_exclude)?\s*<\s*[\w:]*EscapingWriteOpts\s*\{\s*\}")
COMMENT = re.compile(r"^\s*(//|/\*|\*)")


def count_direct(text: str) -> int:
    total = 0
    for line in text.splitlines():
        if COMMENT.match(line):
            continue
        total += len(DIRECT.findall(line)) - len(ESCAPING.findall(line))
    return total


def scan(root: Path) -> dict[str, int]:
    found: dict[str, int] = {}
    for top in ROOTS:
        base = root / top
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix not in SUFFIXES:
                continue
            relative = path.relative_to(root).as_posix()
            if relative == HELPER:
                continue
            count = count_direct(path.read_text(encoding="utf-8", errors="replace"))
            if count > 0:
                found[relative] = count
    return found


def check(found: dict[str, int], allowed: dict[str, int]) -> list[str]:
    problems: list[str] = []
    for path, count in sorted(found.items()):
        limit = allowed.get(path)
        if limit is None:
            problems.append(
                f"{path}: {count} glaze write(s) without escape_control_characters; "
                "write through morph::json::write (include/morph/util/json_write.hpp)"
            )
        elif count > limit:
            problems.append(
                f"{path}: {count} glaze writes without escape_control_characters, the allowlist holds {limit}; "
                "write the new one through morph::json::write"
            )
    for path, limit in sorted(allowed.items()):
        count = found.get(path, 0)
        if count < limit:
            problems.append(
                f"{path}: {count} glaze writes without escape_control_characters, the allowlist holds {limit}; "
                f"lower its entry in scripts/json_writer_allowlist.json to {count}"
                + (" (remove it)" if count == 0 else "")
            )
    return problems


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--allowlist", type=Path, default=None)
    args = parser.parse_args(argv)
    allowlist = args.allowlist or args.root / "scripts" / "json_writer_allowlist.json"
    allowed = json.loads(allowlist.read_text(encoding="utf-8"))["files"]
    found = scan(args.root)
    problems = check(found, allowed)
    for problem in problems:
        print(f"error: {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"ok: {sum(found.values())} unescaped glaze writes in {len(found)} files, all on the allowlist")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
