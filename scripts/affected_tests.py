#!/usr/bin/env python3
"""Find, build and run only the tests a change can break.

    python3 scripts/affected_tests.py --build DIR [--base REV] [--files PATH...]
        [--committed-only] [--build-first] [--run] [-j N] [--ctest-arg ARG]...

The selection is per test case, from what the build already records:

  * a changed test source selects the test cases defined in it;
  * a changed header selects every test case whose translation unit included
    it, directly or through other headers (`ninja -t deps`, the compiler's own
    include list from the last build);
  * a changed library source (`src/ui/table_views.cpp`, `src/ui/mount_2.cpp`)
    is treated as a change to the header it implements, found by name beside
    it or in its module's public tree (`include/morph/ui/table_views.hpp`,
    `include/morph/ui/mount.hpp`, never `include/morph/tui/backend.hpp` for
    `src/ui/backend.cpp`), and to each private header beside it that no
    source of the header's own name implements. A source with neither
    selects every test of every binary that links it;
  * a changed header also changes every library source that includes it, so
    the headers those sources implement are added, until nothing is added: a
    change to `table_views.cpp` reaches a test that includes only `mount.hpp`
    when the mount's source calls the table views;
  * any other file a test binary is built from (QML, a resource, a generated
    file) selects every test of those binaries.

Each test case's file comes from the binary's own listing
(`--list-tests --reporter xml`), and the ctest name of a case is its Catch2
name, so the selection is run with `ctest --tests-from-file`.

What a change is: every file that differs between the merge-base of --base
(default `origin/master`) and the working tree, untracked files included;
--committed-only stops at HEAD; --files replaces the diff with the given paths.

The default lists the selection. --build-first builds the binaries the selection
needs (and only those), never a target that a ctest case builds itself (a
link check that must fail). --run runs it, with QT_QPA_PLATFORM=offscreen unless
already set, so no Qt test opens a window.

The script exits 2, and runs nothing, when a selection cannot be trusted: a
build-system file changed (CMakeLists.txt, cmake/, CMakePresets.json,
vcpkg.json), so which binaries exist or what they link may differ. Configure
and run the whole suite then.

A changed file under include/, src/, tests/ or examples/ that no test binary in
this build reads is reported, not ignored: it is not built in this
configuration (a Qt file in a Qt-off build, a POSIX-only file on Windows), so
nothing here tests it, and a CI leg that builds it is the only check. A test
binary that was never built cannot be listed; it is reported, and
--build-first builds it when the change reaches it.

The selection follows includes, not calls. It misses a test that reaches the
changed code only through a header that does not name it (a callback or a
type-erased handle created elsewhere in the same binary), and a library source
whose header has another name. CI runs every test; this is the check before a
push, not instead of CI.

The build must use the Ninja generator and have been built once, so that the
deps log holds each object's headers.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

BUILD_SYSTEM_NAMES = {"CMakeLists.txt", "CMakePresets.json", "vcpkg.json"}
BUILD_SYSTEM_DIRS = ("cmake/",)
NO_TEST_SUFFIXES = (".md",)
NO_TEST_DIRS = ("docs/", ".github/", ".claude/")
SOURCE_DIRS = ("include/", "src/", "tests/", "examples/")
LIBRARY_DIRS = ("include/", "src/")
HEADER_SUFFIXES = (".hpp", ".h", ".hh", ".hxx", ".inl", ".ipp")
SOURCE_SUFFIXES = (".cpp", ".cc", ".cxx", ".c")
OBJECT_SUFFIXES = (".obj", ".o")


def norm(path: str | Path, base: Path | None = None) -> str:
    """One spelling for a path, comparable across ninja, ctest, Catch2 and git output."""
    p = Path(path)
    if not p.is_absolute() and base is not None:
        p = base / p
    text = os.path.normpath(str(p)).replace("\\", "/")
    return text.lower() if os.name == "nt" else text


def run(cmd: list[str], cwd: Path | None = None, check: bool = True) -> str:
    done = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if check and done.returncode != 0:
        raise SystemExit(f"error: {' '.join(cmd)} failed ({done.returncode}):\n{done.stderr.strip()}")
    return done.stdout


def parse_deps(text: str, build: Path) -> dict[str, set[str]]:
    """`ninja -t deps` output: each object, then the files it read, indented beneath it."""
    deps: dict[str, set[str]] = {}
    current: set[str] | None = None
    for line in text.splitlines():
        if not line.strip():
            current = None
        elif not line[0].isspace():
            current = deps.setdefault(norm(line.split(": #deps", 1)[0], build), set())
        elif current is not None:
            current.add(norm(line.strip(), build))
    return deps


def parse_query_inputs(text: str) -> list[str]:
    """The inputs listed by `ninja -t query` for a phony target: the files it stands for."""
    out: list[str] = []
    section = ""
    for line in text.splitlines():
        stripped = line.strip()
        if stripped in ("input: phony", "outputs:") or stripped.startswith("input:"):
            section = "input" if stripped.startswith("input") else "outputs"
        elif section == "input" and stripped and line.startswith("    "):
            out.append(stripped.lstrip("|").strip())
    return out


def parse_catch_listing(text: str) -> list[tuple[str, str]]:
    """(name, file) for each case in a Catch2 `--list-tests --reporter xml` listing."""
    start = text.find("<")
    if start < 0:
        return []
    try:
        root = ET.fromstring(text[start:])
    except ET.ParseError:
        return []
    cases = []
    for case in root.iter("TestCase"):
        name = case.findtext("Name") or ""
        file = case.findtext("SourceInfo/File") or ""
        if name:
            cases.append((name, file))
    return cases


def implemented_stems(rel: str) -> list[str]:
    """The header stems a library source implements: `table_views.cpp` implements `table_views`,
    and a source split over numbered files, `mount_2.cpp`, implements `mount`."""
    stem = Path(rel).stem
    split = re.sub(r"_\d+$", "", stem)
    return [stem] if split == stem else [stem, split]


@dataclass
class TestBinary:
    target: str
    path: str
    built: bool
    ctest_names: set[str] = field(default_factory=set)
    inputs: set[str] = field(default_factory=set)
    objects: dict[str, str] = field(default_factory=dict)  # source -> object
    cases: list[tuple[str, str]] = field(default_factory=list)  # (name, normalised file)


def ctest_listing(build: Path) -> list[dict]:
    text = run(["ctest", "--test-dir", str(build), "--show-only=json-v1"], check=False)
    try:
        return json.loads(text).get("tests", [])
    except json.JSONDecodeError:
        raise SystemExit("error: ctest gave no test listing; is --build a configured build directory?")


NOT_BUILT = re.compile(r"^(?P<target>.+)_NOT_BUILT(-[0-9a-f]+)?$")


def built_by_tests(tests: list[dict]) -> set[str]:
    """The targets a ctest case builds itself (`cmake --build DIR --target T`). Such a target is
    the subject of a build check, one that may be meant to fail to compile or link, so it is
    never built ahead of its case."""
    targets: set[str] = set()
    for test in tests:
        command = test.get("command") or []
        if not command or Path(command[0]).stem.lower() != "cmake" or "--build" not in command:
            continue
        taking = False
        for arg in command[1:]:
            if arg in ("--target", "-t"):
                taking = True
            elif arg.startswith("--target="):
                targets.add(arg.split("=", 1)[1])
                taking = False
            elif arg.startswith("-"):
                taking = False
            elif taking:
                targets.add(arg)
    return targets


def test_binaries(build: Path) -> dict[str, TestBinary]:
    """Every test binary ctest knows, built or not, by target name, less the targets a ctest case
    builds itself."""
    binaries: dict[str, TestBinary] = {}
    root = norm(build)
    tests = ctest_listing(build)
    for test in tests:
        name = test.get("name", "")
        command = test.get("command") or []
        unbuilt = NOT_BUILT.match(name)
        if unbuilt and not command:
            target = unbuilt.group("target")
            for output in parse_query_inputs(run(["ninja", "-C", str(build), "-t", "query", target], check=False)):
                binaries.setdefault(target, TestBinary(target=target, path=norm(output, build), built=False))
            continue
        if not command:
            continue
        exe = norm(command[0], build)
        stem = Path(command[0]).stem
        if exe.startswith(root + "/") and stem not in ("cmake", "ctest", "python", "python3", "bash", "sh"):
            binary = binaries.setdefault(stem, TestBinary(target=stem, path=exe, built=True))
            binary.ctest_names.add(name)
    # ctest lists a Catch2 binary that was never built only in some configurations,
    # so every test executable the build can link is taken from ninja as well.
    known = {b.path for b in binaries.values()}
    for path, target in test_executables(run(["ninja", "-C", str(build), "-t", "targets", "all"], check=False), build):
        if path not in known:
            # Not in ctest's listing, so its cases cannot be run by name: reported as unbuilt.
            binaries.setdefault(target, TestBinary(target=target, path=path, built=False))
    for target in built_by_tests(tests):
        binaries.pop(target, None)
    return binaries


def test_executables(targets_text: str, build: Path) -> list[tuple[str, str]]:
    """(normalised path, target) for each executable defined under tests/, from `ninja -t targets all`
    lines such as `tests/morph_core_tests.exe: CXX_EXECUTABLE_LINKER__morph_core_tests_Release`.
    Where it is defined is read from its objects (`tests/CMakeFiles/<target>.dir/...`), since a
    build that sets one runtime output directory puts every executable outside tests/."""
    lines = [line.replace("\\", "/").partition(": ") for line in targets_text.splitlines()]
    defined_in_tests = {path.split("/CMakeFiles/", 1)[1].split(".dir/", 1)[0]
                        for path, _, _ in lines if path.startswith("tests/") and "/CMakeFiles/" in path and ".dir/" in path}
    found = []
    for path, _, rule in lines:
        if "EXECUTABLE_LINKER__" not in rule:
            continue
        target = rule.split("EXECUTABLE_LINKER__", 1)[1].rsplit("_", 1)[0]
        if path.startswith("tests/") or target in defined_in_tests:
            found.append((norm(path, build), target))
    return found


def pair_objects(sources: list[str], objects: list[str]) -> dict[str, str]:
    """Each source's object, by the longest path tail they share (`.../x.cpp` and `.../x.cpp.obj`)."""
    by_name: dict[str, list[str]] = {}
    for source in sources:
        by_name.setdefault(source.rsplit("/", 1)[-1], []).append(source)
    paired: dict[str, str] = {}
    for obj in objects:
        base = obj
        for suffix in OBJECT_SUFFIXES:
            if base.endswith(suffix):
                base = base[: -len(suffix)]
        candidates = by_name.get(base.rsplit("/", 1)[-1], [])
        best, best_len = None, -1
        for source in candidates:
            s_parts, o_parts = source.split("/"), base.split("/")
            common = 0
            while common < min(len(s_parts), len(o_parts)) and s_parts[-1 - common] == o_parts[-1 - common]:
                common += 1
            if common > best_len:
                best, best_len = source, common
        if best is not None:
            paired.setdefault(best, obj)
    return paired


def fill(build: Path, binaries: dict[str, TestBinary]) -> dict[str, set[str]]:
    deps = parse_deps(run(["ninja", "-C", str(build), "-t", "deps"], check=False), build)
    for binary in binaries.values():
        relative = os.path.relpath(binary.path, norm(build))
        lines = run(["ninja", "-C", str(build), "-t", "inputs", relative], check=False).splitlines()
        items = [norm(line.strip(), build) for line in lines if line.strip() and line.strip() != "."]
        binary.inputs = set(items)
        objects = [i for i in items if i.endswith(OBJECT_SUFFIXES)]
        sources = [i for i in items if i.endswith(SOURCE_SUFFIXES)]
        binary.objects = pair_objects(sources, objects)
        for obj in objects:
            binary.inputs |= deps.get(obj, set())
        if binary.built:
            listing = run([binary.path, "--list-tests", "--reporter", "xml"], check=False)
            binary.cases = [(name, norm(file)) for name, file in parse_catch_listing(listing)
                            if name in binary.ctest_names]
    return deps


def changed_files(repo: Path, base: str, committed_only: bool) -> list[str]:
    merge_base = run(["git", "merge-base", base, "HEAD"], cwd=repo).strip()
    names = run(["git", "diff", "--name-only", merge_base, *(["HEAD"] if committed_only else [])], cwd=repo)
    files = set(names.split())
    if not committed_only:
        files |= set(run(["git", "ls-files", "--others", "--exclude-standard"], cwd=repo).split())
    return sorted(files)


def classify_unread(rel: str) -> str:
    name = rel.rsplit("/", 1)[-1]
    if name in BUILD_SYSTEM_NAMES or rel.startswith(BUILD_SYSTEM_DIRS):
        return "build-system"
    if rel.endswith(NO_TEST_SUFFIXES) or rel.startswith(NO_TEST_DIRS):
        return "no-test"
    if rel.startswith(SOURCE_DIRS):
        return "unbuilt"
    return "other"


def script_tests(repo: Path, rel: str) -> list[str]:
    """A changed `scripts/x.py` or `x.sh` is checked by `scripts/test_x.*` when one exists."""
    if not rel.startswith("scripts/"):
        return []
    return sorted(str(p.relative_to(repo)).replace("\\", "/")
                  for p in (repo / "scripts").glob(f"test_{Path(rel).stem}.*"))


@dataclass
class Selection:
    cases: dict[str, set[str]] = field(default_factory=dict)  # target -> ctest names
    whole: dict[str, list[str]] = field(default_factory=dict)  # target -> why every test of it runs
    reasons: dict[str, list[str]] = field(default_factory=dict)  # changed file -> what it selected
    unbuilt_binaries: set[str] = field(default_factory=set)


def headers_named(headers: set[str], root: str, source: str) -> set[str]:
    """The headers a library source implements by name: the header of its stem beside it, or in the
    public tree's mirror of its directory (`src/ui/x.cpp`, `include/morph/ui/x.hpp`); failing both,
    the header of its stem anywhere in its module's public tree (`src/forms/form_session.cpp`,
    `include/morph/forms/engine/form_session.hpp`). A header of that stem in another module, or a
    dependency's, is another type that happens to share the name."""
    stems = implemented_stems(source)
    directory = source.rsplit("/", 1)[0]
    sub = directory[len(root + "/src"):].lstrip("/")
    mirror = f"{root}/include/morph/{sub}".rstrip("/")
    named = {h for h in headers if h.endswith(HEADER_SUFFIXES) and Path(h).stem in stems}
    near = {h for h in named if h.rsplit("/", 1)[0] in (directory, mirror)}
    if near or not sub:
        return near
    module = f"{root}/include/morph/{sub.split('/', 1)[0]}/"
    return {h for h in named if h.startswith(module)}


def implemented_headers(source: str, read: set[str], headers: set[str], root: str,
                        library: dict[str, set[str]]) -> set[str]:
    """The headers through which a library source's code is reached: the header it implements by
    name, and every private header beside it that it reads and that no source of the header's own
    name implements (src/ui/interpreter_detail.hpp declares functions defined in sources of other
    names). A private header with a source of its own name is implemented there; another source
    that reads it only uses it."""
    directory = source.rsplit("/", 1)[0]
    owned = {(s.rsplit("/", 1)[0], stem) for s in library for stem in implemented_stems(s)}
    beside = {h for h in read if h.startswith(root + "/src/") and h.endswith(HEADER_SUFFIXES)
              and h.rsplit("/", 1)[0] == directory
              and (directory, Path(h).stem) not in owned}
    return headers_named(headers, root, source) | beside


def library_closure(seed: set[str], library: dict[str, set[str]], headers: set[str], root: str) -> set[str]:
    """The headers whose behaviour a change to `seed` can alter.

    A library source that includes a watched header can behave differently, so
    the header it implements is watched too, until nothing is added. A test
    reaches library code through some header that declares it, so a test whose
    translation unit includes none of these cannot call the changed code.
    """
    watched = set(seed)
    grew = True
    while grew:
        grew = False
        for source, read in library.items():
            if read & watched:
                added = implemented_headers(source, read, headers, root, library) - watched
                if added:
                    watched |= added
                    grew = True
    return watched


def case_reads(binary: TestBinary, deps: dict[str, set[str]], file: str) -> set[str]:
    """What a test case's code can see: its translation unit's includes, or, for a case
    defined in a header, the includes of every translation unit of the binary that reads that header."""
    obj = binary.objects.get(file)
    if obj is not None:
        return deps.get(obj, set())
    reads: set[str] = set()
    for o in binary.objects.values():
        d = deps.get(o, set())
        if file in d:
            reads |= d
    return reads


def select(repo: Path, binaries: dict[str, TestBinary], deps: dict[str, set[str]], files: list[str],
           unread: dict[str, list[str]]) -> Selection:
    sel = Selection()
    root = norm(repo)
    headers = {h for hs in deps.values() for h in hs}
    # Every library source a test binary compiles, with the files it read.
    library = {src: deps.get(obj, set()) for b in binaries.values() for src, obj in b.objects.items()
               if src.startswith(root + "/src/")}
    for rel in files:
        path = norm(rel, repo)
        # A binary that was never built has no recorded includes, so whether it reads a library
        # file is unknown: it counts as a reader, to be built and measured, never as one that cannot.
        readers = [b for b in binaries.values()
                   if path in b.inputs or (not b.built and rel.startswith(LIBRARY_DIRS))]
        if not readers:
            unread.setdefault(classify_unread(rel), []).append(rel)
            continue
        defined_here = rel.endswith(SOURCE_SUFFIXES) and any(path == f for b in readers for _, f in b.cases)
        seed: set[str] = set()
        if rel.endswith(HEADER_SUFFIXES):
            seed = {path}
        elif rel.endswith(SOURCE_SUFFIXES) and not defined_here:
            seed = implemented_headers(path, library.get(path, set()), headers, root, library)
        watched = library_closure(seed, library, headers, root) if seed else set()
        picked = 0
        for binary in readers:
            if not binary.built:
                sel.unbuilt_binaries.add(binary.target)
                continue
            if not (defined_here or watched):
                sel.whole.setdefault(binary.target, []).append(rel)
                picked += len(binary.ctest_names)
                continue
            for name, file in binary.cases:
                if file == path or case_reads(binary, deps, file) & watched:
                    sel.cases.setdefault(binary.target, set()).add(name)
                    picked += 1
        if defined_here:
            how = "its own cases"
        elif watched:
            names = sorted(Path(h).name for h in watched)
            how = "includers of " + ", ".join(names[:4]) + (f" and {len(names) - 4} more headers" if len(names) > 4 else "")
        else:
            how = "every test of the binaries that link it"
        sel.reasons[rel] = [f"{picked} case(s): {how}"]
    return sel


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", required=True, type=Path, help="a configured, once-built Ninja build directory")
    parser.add_argument("--base", default="origin/master", help="the revision the change is measured from")
    parser.add_argument("--files", nargs="+", help="treat exactly these repository paths as changed")
    parser.add_argument("--committed-only", action="store_true", help="ignore uncommitted and untracked files")
    parser.add_argument("--build-first", action="store_true", help="build the test binaries the selection needs")
    parser.add_argument("--run", action="store_true", help="run the selection through ctest")
    parser.add_argument("--list", type=Path, help="write the selected ctest names to this file, one per line")
    parser.add_argument("-j", "--jobs", type=int, default=4, help="parallel build and test jobs (default 4)")
    parser.add_argument("--ctest-arg", action="append", default=[], help="an extra argument for ctest")
    args = parser.parse_args(argv)

    repo = Path(run(["git", "rev-parse", "--show-toplevel"]).strip())
    build = args.build.resolve()
    if not (build / "build.ninja").exists():
        raise SystemExit(f"error: {build} has no build.ninja; the script needs a Ninja build")

    files = sorted(set(args.files)) if args.files else changed_files(repo, args.base, args.committed_only)
    if not files:
        print("No changed files.")
        return 0

    unread: dict[str, list[str]] = {}
    binaries = test_binaries(build)
    deps = fill(build, binaries)
    sel = select(repo, binaries, deps, files, unread)

    if unread.get("build-system"):
        print("Build-system files changed: " + ", ".join(unread["build-system"]))
        print("Re-configure and run the whole suite; a selection cannot be trusted.")
        return 2

    if args.build_first and (sel.cases or sel.whole or sel.unbuilt_binaries):
        targets = sorted(set(sel.cases) | set(sel.whole) | sel.unbuilt_binaries)
        print("Building: " + ", ".join(targets))
        subprocess.run(["cmake", "--build", str(build), "--target", *targets, "-j", str(args.jobs)], check=True)
        unread = {}
        binaries = test_binaries(build)
        deps = fill(build, binaries)
        sel = select(repo, binaries, deps, files, unread)

    total = sum(len(b.ctest_names) for b in binaries.values())
    names = sorted({n for target, ns in sel.cases.items() for n in ns}
                   | {n for target in sel.whole for n in binaries[target].ctest_names})
    print(f"{len(files)} changed file(s); {len(names)} of {total} tests selected.")
    for rel, notes in sorted(sel.reasons.items()):
        print(f"  {rel}: {'; '.join(notes)}")
    for rel in unread.get("unbuilt", []):
        print(f"  {rel}: not built in this configuration, so not tested here")
    for rel in unread.get("other", []):
        print(f"  {rel}: " + (", ".join(script_tests(repo, rel)) or "no test reads it"))
    for target in sorted(sel.unbuilt_binaries):
        print(f"  {target}: reads a changed file but is not built; --build-first builds it")

    if args.list:
        args.list.write_text("\n".join(names) + ("\n" if names else ""), encoding="utf-8")
    if not args.run or not names:
        if args.run:
            print("Nothing to run.")
        return 0
    env = dict(os.environ)
    env.setdefault("QT_QPA_PLATFORM", "offscreen")
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False, encoding="utf-8") as listing:
        listing.write("\n".join(names) + "\n")
    try:
        cmd = ["ctest", "--test-dir", str(build), "--tests-from-file", listing.name, "-j", str(args.jobs),
               "--output-on-failure", *args.ctest_arg]
        return subprocess.run(cmd, env=env).returncode
    finally:
        os.unlink(listing.name)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
