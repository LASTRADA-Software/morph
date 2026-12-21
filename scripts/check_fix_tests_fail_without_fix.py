#!/usr/bin/env python3
"""Check that each fix commit's tests fail without the fix.

    python3 scripts/check_fix_tests_fail_without_fix.py --base REV --head REV
        [--repo DIR] [--tree DIR] [--preset NAME] [--cmake-arg ARG]...
        [--wrap "PREFIX"] [--parallel N] [--timeout SECONDS]

A commit between merge-base(BASE, HEAD) and HEAD is a *fix commit* when its
subject starts with `fix` (`fix:`, `fix(area):`, `Fix ...`; not `fixup!`) and it
changes include/morph/ or src/. For each one, the Catch2 cases it added or
changed under tests/ are found from its diff, and run against a tree that holds
HEAD's tests/ and build files with include/morph/ and src/ put back to the
merge-base. A test that passes there does not detect the defect its commit
fixes, whatever it asserts.

Verdict per fix commit:
  * no TEST_CASE added or changed under tests/   -> fails the check
  * at least one case fails on the reverted tree -> ok
  * a case's file does not compile there         -> ok, reported as weaker
    evidence: it shows the test needs the change's API, not that it detects
    the defect
  * every case that ran passed                   -> fails the check
  * no case could be built in this configuration -> warning only; nothing was
    measured either way

The cases are not run on HEAD here: every other test leg does that, and a case
that fails on HEAD fails those legs.

One build serves the whole pull request: the reverted tree is configured once
and only the test binaries that hold the changed cases are built. The build
must use the Ninja generator, because a binary that fails to build is narrowed
down to the object files that fail by building those objects by name.

By default the reverted tree is a new worktree at --tree (a temporary directory
if not given; an existing path is refused) and is removed afterwards. --in-place
reverts the repository's own checkout instead and resets it with
`git reset --hard`, so it is refused unless the checkout is clean and the run is
in GitHub Actions or passes --i-know-this-resets.

--wrap prefixes every cmake and test-binary command (e.g. `docker exec ci-image`),
for a build that runs inside a container; git and this script run outside it, so
the tree must sit at the same path on both sides.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

LIBRARY_PATHS = ("include/morph", "src")
TEST_ROOT = "tests/"
TEST_SOURCE_SUFFIXES = (".cpp", ".cc", ".cxx", ".hpp", ".h")
AGENTS_POINTER = "AGENTS.md, \"Designing the tests for a library change\", \"Fails without the fix\""

# `fix`, then a separator: `fix:`, `fix(ui):`, `fix!:`, `Fix the ...`. `fixup!` and
# `fixes` are other words.
FIX_SUBJECT = re.compile(r"^fix(?:[(:!]|\s|$)", re.IGNORECASE)

# Every Catch2 macro that registers a test case. The first string literal after
# the opening parenthesis is the name, for the _METHOD forms too (their first
# argument is the fixture, an identifier).
CASE_MACRO = re.compile(
    r"\b(TEST_CASE|TEST_CASE_METHOD|METHOD_AS_TEST_CASE|SCENARIO|SCENARIO_METHOD|"
    r"TEMPLATE_TEST_CASE|TEMPLATE_TEST_CASE_SIG|TEMPLATE_TEST_CASE_METHOD|TEMPLATE_TEST_CASE_METHOD_SIG|"
    r"TEMPLATE_PRODUCT_TEST_CASE|TEMPLATE_PRODUCT_TEST_CASE_SIG|TEMPLATE_PRODUCT_TEST_CASE_METHOD|"
    r"TEMPLATE_PRODUCT_TEST_CASE_METHOD_SIG|TEMPLATE_LIST_TEST_CASE|TEMPLATE_LIST_TEST_CASE_METHOD)\s*\("
)
STRING_RUN = re.compile(r'\s*((?:"(?:[^"\\\n]|\\.)*"\s*)+)')
STRING_PIECE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
HUNK = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@", re.MULTILINE)


@dataclass
class Case:
    """One Catch2 test case a fix commit added or changed."""

    file: str
    line: int
    end_line: int
    name: str
    templated: bool
    outcome: str = "not run"
    detail: str = ""


@dataclass
class FixCommit:
    sha: str
    subject: str
    test_files: list[str] = field(default_factory=list)
    cases: list[Case] = field(default_factory=list)


class CheckError(Exception):
    """A failure of the check's own machinery, as opposed to a verdict."""


def run(cmd, cwd=None, check=True, timeout=None, capture=True):
    result = subprocess.run(
        cmd,
        cwd=cwd,
        text=True,
        encoding="utf-8",
        errors="replace",
        stdout=subprocess.PIPE if capture else None,
        stderr=subprocess.STDOUT if capture else None,
        timeout=timeout,
    )
    if check and result.returncode != 0:
        raise CheckError(f"command failed ({result.returncode}): {shlex.join(cmd)}\n{result.stdout or ''}")
    return result


def git(repo, *args, check=True):
    return run(["git", "-C", str(repo), *args], check=check).stdout


# ── Finding the fix commits and their cases ─────────────────────────────────


def is_digit_separator(text: str, i: int) -> bool:
    """`'` between two alphanumerics is a digit separator (1'000), not a character literal."""
    return 0 < i < len(text) - 1 and text[i - 1].isalnum() and text[i + 1].isalnum()


def blank_comments(text: str) -> str:
    """Replace comments with spaces, keeping string literals and every newline, so
    line numbers survive and a commented-out TEST_CASE is not counted."""
    out = []
    i, n = 0, len(text)
    while i < n:
        ch = text[i]
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "*":
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append("".join(c if c == "\n" else " " for c in text[i:end]))
            i = end
        elif ch == '"' or (ch == "'" and not is_digit_separator(text, i)):
            j = i + 1
            while j < n and text[j] != ch and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(text[i : j + 1])
            i = j + 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def unescape(literal: str) -> str:
    simple = {"n": "\n", "t": "\t", "\\": "\\", '"': '"', "'": "'", "?": "?"}
    return re.sub(r"\\(.)", lambda m: simple.get(m.group(1), m.group(1)), literal)


def cases_in(text: str, file: str) -> list[Case]:
    """Every test case declared in a source, in order, with the line it starts on."""
    cleaned = blank_comments(text)
    found = []
    for match in CASE_MACRO.finditer(cleaned):
        literal = STRING_RUN.search(cleaned, match.end())
        if literal is None:
            continue
        # The name must come before the first comma or closing parenthesis that
        # follows the macro, except for the _METHOD forms, whose fixture comes first.
        between = cleaned[match.end() : literal.start(1)]
        macro = match.group(1)
        if "METHOD" not in macro and between.strip():
            continue
        name = "".join(unescape(piece) for piece in STRING_PIECE.findall(literal.group(1)))
        line = cleaned.count("\n", 0, match.start()) + 1
        end_line = cleaned.count("\n", 0, body_end(cleaned, match.end() - 1)) + 1
        if macro.startswith("SCENARIO"):
            name = "Scenario: " + name
        found.append(
            Case(file=file, line=line, end_line=end_line, name=name, templated=macro.startswith("TEMPLATE"))
        )
    return found


def body_end(text: str, open_paren: int) -> int:
    """The offset of the brace that closes a case's body: past the macro's
    argument list, through the braces that follow it. String and character
    literals are skipped, so a brace inside one does not count."""
    i, n, depth = open_paren, len(text), 0
    closer = None
    while i < n:
        ch = text[i]
        if ch == '"' or (ch == "'" and not is_digit_separator(text, i)):
            j = i + 1
            while j < n and text[j] != ch and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            i = j + 1
            continue
        if closer is None:
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    closer = "}"
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return i
        elif ch == ";" and depth == 0:
            return i  # a declaration, such as METHOD_AS_TEST_CASE, has no body
        i += 1
    return n


def changed_lines(repo, sha: str, path: str) -> set[int]:
    """Lines of `path` as it stands after `sha` that the commit added or edited.
    A pure deletion marks the line it follows."""
    diff = git(repo, "diff", "-U0", "--no-color", "--no-ext-diff", f"{sha}^", sha, "--", path)
    lines: set[int] = set()
    for match in HUNK.finditer(diff):
        start = int(match.group(1))
        count = 1 if match.group(2) is None else int(match.group(2))
        if count == 0:
            lines.add(max(start, 1))
        else:
            lines.update(range(start, start + count))
    return lines


def touched_cases(repo, sha: str, path: str) -> list[Case]:
    """The cases a commit added or changed in one test file: those with a changed
    line between their macro and the brace that closes their body. A change to a
    helper outside every case body counts for no case."""
    text = git(repo, "show", f"{sha}:{path}")
    lines = changed_lines(repo, sha, path)
    return [case for case in cases_in(text, path) if any(case.line <= line <= case.end_line for line in lines)]


def fix_commits(repo, merge_base: str, head: str) -> list[FixCommit]:
    log = git(repo, "rev-list", "--reverse", "--no-merges", "--format=%H%x09%s", f"{merge_base}..{head}")
    commits = []
    for entry in log.splitlines():
        if entry.startswith("commit ") or "\t" not in entry:
            continue
        sha, subject = entry.split("\t", 1)
        if not FIX_SUBJECT.match(subject):
            continue
        # Files as they stand after the commit; a deleted test file holds no case to run.
        status = git(repo, "diff-tree", "--no-commit-id", "-r", "--name-status", "--no-renames", f"{sha}^", sha)
        paths = [line.split("\t", 1) for line in status.splitlines() if "\t" in line]
        if not any(p.startswith(lib + "/") for _, p in paths for lib in LIBRARY_PATHS):
            continue
        commit = FixCommit(sha=sha, subject=subject)
        for kind, path in paths:
            if kind != "D" and path.startswith(TEST_ROOT) and path.endswith(TEST_SOURCE_SUFFIXES):
                commit.test_files.append(path)
                commit.cases.extend(touched_cases(repo, sha, path))
        commits.append(commit)
    return commits


# ── The reverted tree ────────────────────────────────────────────────────────


def make_reverted_tree(repo, merge_base: str, head: str, tree: Path, with_base_cmake: bool, in_place: bool) -> None:
    """Make `tree` hold the head with the library put back to the merge-base. Out of
    place, `tree` is a worktree this run created (main refuses one that already
    exists), so removing it on a retry removes nothing of anyone else's."""
    if in_place:
        git(repo, "reset", "-q", "--hard", "HEAD")
    else:
        if tree.exists():
            run(["git", "-C", str(repo), "worktree", "remove", "--force", str(tree)], check=False)
            shutil.rmtree(tree, ignore_errors=True)
        git(repo, "worktree", "add", "--detach", str(tree), head)
    restored = list(LIBRARY_PATHS)
    if with_base_cmake:
        restored += ["CMakeLists.txt", "cmake"]
    for path in restored:
        # Removed first, so a file the pull request added does not survive the revert.
        git(tree, "rm", "-r", "-q", "--ignore-unmatch", "--", path)
        if (tree / path).is_dir():
            shutil.rmtree(tree / path)
        if git(tree, "ls-tree", "--name-only", merge_base, "--", path).strip():
            git(tree, "checkout", merge_base, "--", path)


def configure(tree: Path, args) -> tuple[Path | None, str]:
    # The reverted library is expected to fail a configure-time guard the pull request adds;
    # tests/CMakeLists.txt turns such a guard into a warning under this flag, and the test cases decide.
    lenient = "-DMORPH_CONFIGURE_CHECKS_FATAL=OFF"
    if args.preset:
        cmd = ["cmake", "--preset", args.preset, lenient, *args.cmake_arg]
        build = tree / "build" / args.preset
    else:
        build = tree / "build" / "fix-check"
        cmd = ["cmake", "-S", str(tree), "-B", str(build), "-G", "Ninja", lenient, *args.cmake_arg]
    result = run(args.wrap + cmd, cwd=tree, check=False)
    if result.returncode != 0:
        return None, result.stdout
    return build, result.stdout


def object_map(build: Path) -> dict[str, list[tuple[str, str]]]:
    """Source path -> [(target, object path relative to the build directory)]."""
    database = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    mapping: dict[str, list[tuple[str, str]]] = {}
    for entry in database:
        output = entry.get("output")
        if output is None:
            found = re.search(r"(?:\s-o\s*|\s[/-]Fo)(\S+)", entry.get("command", ""))
            if not found:
                continue
            output = found.group(1)
        target = re.search(r"CMakeFiles[/\\]([^/\\]+)\.dir[/\\]", output)
        if not target:
            continue
        source = os.path.normcase(os.path.realpath(os.path.join(entry["directory"], entry["file"])))
        mapping.setdefault(source, []).append((target.group(1), output))
    return mapping


def binary_path(build: Path, target: str, obj: str) -> Path | None:
    names = {target, target + ".exe"}
    guess = build / Path(obj).parent.parent.parent
    for candidate in (guess, build):
        for name in names:
            if (candidate / name).is_file():
                return candidate / name
    for root, _, files in os.walk(build):
        for name in names & set(files):
            return Path(root) / name
    return None


def catch_spec(name: str, templated: bool) -> str:
    """A Catch2 test spec that matches exactly this name. Every character the
    spec parser gives a meaning is escaped; a templated case's registered names
    are `<name> - <type>`, so it takes a trailing wildcard instead."""
    escaped = re.sub(r'([\\,\[\]"~*])', r"\\\1", name)
    return escaped + (" - *" if templated else "")


def run_cases(cases: list[Case], binary: Path, args) -> None:
    for case in cases:
        spec = catch_spec(case.name, case.templated)
        listed = run(args.wrap + [str(binary), "--list-tests", "--verbosity", "quiet", spec], check=False)
        names = [line.strip() for line in (listed.stdout or "").splitlines() if line.strip()]
        expected = [n for n in names if n == case.name or (case.templated and n.startswith(case.name + " - "))]
        if not expected:
            # Not a verdict either way: a spec that matched nothing would make the
            # run below exit non-zero and score as a detection.
            case.outcome = "not found"
            case.detail = f"the spec matched {names or 'nothing'} in {binary.name}"
            continue
        try:
            result = run(args.wrap + [str(binary), spec], check=False, timeout=args.timeout)
        except subprocess.TimeoutExpired:
            case.outcome = "fails"
            case.detail = f"timed out after {args.timeout}s"
            continue
        if result.returncode == 0:
            case.outcome = "passes"
        else:
            case.outcome = "fails"
            tail = [l for l in (result.stdout or "").splitlines() if l.strip()][-6:]
            case.detail = "\n".join(tail)


def build_and_run(commits: list[FixCommit], tree: Path, build: Path, args) -> None:
    objects = object_map(build)
    by_target: dict[str, dict[str, str]] = {}  # target -> {source -> object}
    file_targets: dict[str, list[tuple[str, str, str]]] = {}  # case file -> [(target, object, source)]
    for commit in commits:
        for case in commit.cases:
            if case.file in file_targets:
                continue
            sources = [case.file]
            if not case.file.endswith((".cpp", ".cc", ".cxx")):
                # A case in a header runs in whichever test sources include it.
                stem = Path(case.file).name
                sources = [
                    str(p.relative_to(tree)).replace("\\", "/")
                    for p in (tree / TEST_ROOT).rglob("*")
                    if p.suffix in (".cpp", ".cc", ".cxx")
                    and stem in p.read_text(encoding="utf-8", errors="replace")
                ]
            hits = []
            for source in sources:
                key = os.path.normcase(os.path.realpath(tree / source))
                hits.extend((t, o, source) for t, o in objects.get(key, []))
            file_targets[case.file] = hits
            for t, o, source in hits:
                by_target.setdefault(t, {})[source] = o

    built: dict[str, Path | None] = {}
    broken_sources: dict[str, set[str]] = {}
    for target, sources in sorted(by_target.items()):
        print(f"--- building {target}", flush=True)
        result = run(
            args.wrap + ["cmake", "--build", str(build), "--target", target, "--parallel", str(args.parallel)],
            check=False,
        )
        if result.returncode == 0:
            built[target] = binary_path(build, target, next(iter(sources.values())))
            if built[target] is None:
                raise CheckError(f"{target} built, but no executable of that name is under {build}")
            continue
        print(result.stdout[-4000:])
        built[target] = None
        broken = set()
        for source, obj in sources.items():
            one = run(args.wrap + ["cmake", "--build", str(build), "--target", obj], check=False)
            if one.returncode != 0:
                broken.add(source)
        broken_sources[target] = broken

    for commit in commits:
        for case in commit.cases:
            targets = file_targets.get(case.file, [])
            if not targets:
                case.outcome = "not built"
                case.detail = "no test binary compiles this file in this configuration"
                continue
            # A case in a shared header runs in every binary that includes it, and
            # fails the revert if it fails in any of them.
            runnable = list(dict.fromkeys(built[t] for t, _, _ in targets if built.get(t)))
            outcomes = []
            for binary in runnable:
                run_cases([case], binary, args)
                outcomes.append((case.outcome, case.detail))
                if case.outcome == "fails":
                    break
            if runnable:
                for wanted in ("fails", "passes", "not found"):
                    found = [o for o in outcomes if o[0] == wanted]
                    if found:
                        case.outcome, case.detail = found[0]
                        break
                continue
            if any(source in broken_sources.get(t, set()) for t, _, source in targets):
                case.outcome = "does not compile"
            else:
                blockers = sorted({s for t, _, _ in targets for s in broken_sources.get(t, set())})
                case.outcome = "blocked"
                case.detail = (
                    "its binary does not build without the change because of "
                    + (", ".join(blockers) if blockers else "a link error")
                )


# ── Verdict ──────────────────────────────────────────────────────────────────

LABELS = {
    "fails": "FAILS without the fix",
    "does not compile": "does not compile without the change (weaker evidence)",
    "passes": "PASSES without the fix",
    "not built": "not checked",
    "blocked": "not checked",
    "not found": "not checked",
    "not run": "not checked",
}


def judge(commit: FixCommit) -> tuple[str, str]:
    outcomes = {case.outcome for case in commit.cases}
    if not commit.cases:
        where = ", ".join(commit.test_files) if commit.test_files else "no file under tests/"
        return "fail", (
            f"changes the library but adds or changes no TEST_CASE (test files touched: {where}). "
            f"A fix carries a test that fails without it; see {AGENTS_POINTER}."
        )
    if "fails" in outcomes:
        return "ok", "a test fails without the fix"
    if "does not compile" in outcomes:
        return "ok-weak", (
            "its tests only fail to compile without the change: that shows they use the change's API, "
            "not that they detect the defect"
        )
    if "passes" in outcomes:
        return "fail", (
            "every test it adds or changes passes without the fix, so none of them detects the defect it fixes. "
            f"See {AGENTS_POINTER}."
        )
    return "unverified", "none of its tests could be run in this configuration"


def report(commits: list[FixCommit], github: bool) -> int:
    failures = 0
    for commit in commits:
        verdict, why = judge(commit)
        print(f"\n{commit.sha[:10]} {commit.subject}")
        for case in commit.cases:
            print(f"  {LABELS[case.outcome]}: {case.file}:{case.line} \"{case.name}\"")
            if case.detail:
                for line in case.detail.splitlines():
                    print(f"      {line}")
        print(f"  => {verdict}: {why}")
        if verdict == "fail":
            failures += 1
            if github:
                print(f"::error title=fix without a failing test::{commit.sha[:10]} {commit.subject}: {why}")
        elif verdict in ("ok-weak", "unverified") and github:
            print(f"::warning title=weak evidence for a fix::{commit.sha[:10]} {commit.subject}: {why}")
    checked = len(commits)
    print(f"\n{checked} fix commit(s) checked, {failures} without a test that fails without the fix")
    return 1 if failures else 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", required=True, help="the branch the pull request targets (a revision)")
    parser.add_argument("--head", required=True, help="the pull request's head (a revision)")
    parser.add_argument("--repo", default=".", help="the repository (default: the current directory)")
    parser.add_argument("--tree", help="where to put the reverted tree (default: a temporary directory)")
    parser.add_argument(
        "--in-place",
        action="store_true",
        help="revert the library in the repository's own checkout and `git reset --hard` it afterwards; for CI, "
        "where a compile cache is keyed on the checkout's paths. Refused unless the checkout is at the head with "
        "`git status --porcelain` empty, and the run is in GitHub Actions or passes --i-know-this-resets",
    )
    parser.add_argument(
        "--i-know-this-resets",
        action="store_true",
        help="allow --in-place outside GitHub Actions, on a checkout whose reset loses nothing",
    )
    parser.add_argument("--preset", help="configure the reverted tree with this CMake preset")
    parser.add_argument("--cmake-arg", action="append", default=[], help="an extra configure argument")
    parser.add_argument("--wrap", default="", help="a command prefix for every cmake and test run")
    parser.add_argument("--parallel", type=int, default=os.cpu_count() or 2)
    parser.add_argument("--timeout", type=int, default=300, help="seconds per test case")
    parser.add_argument("--keep-tree", action="store_true", help="leave the reverted tree in place")
    parser.add_argument("--plan", action="store_true", help="list the fix commits and their cases, build nothing")
    parser.add_argument("--github", action="store_true", help="emit GitHub Actions annotations")
    args = parser.parse_args(argv)
    args.wrap = shlex.split(args.wrap)
    repo = Path(args.repo).resolve()

    merge_base = git(repo, "merge-base", args.base, args.head).strip()
    head = git(repo, "rev-parse", args.head).strip()
    print(f"merge-base {merge_base[:10]}, head {head[:10]}")
    commits = fix_commits(repo, merge_base, head)
    for commit in commits:
        names = ", ".join(f'"{c.name}"' for c in commit.cases) or "none"
        print(f"fix commit {commit.sha[:10]} {commit.subject}: cases {names}")
    runnable = [c for c in commits if c.cases]
    if args.plan:
        print(f"build needed: {'yes' if runnable else 'no'}")
        return 0
    if not commits:
        print("no fix commit changes include/morph/ or src/; nothing to check")
        return 0

    # --in-place deletes include/morph and src and ends with `git reset --hard`; run on
    # a developer's own checkout it would destroy their uncommitted work. So it is
    # refused anywhere but a disposable checkout, which the caller has to vouch for.
    if args.in_place:
        if os.environ.get("GITHUB_ACTIONS") != "true" and not args.i_know_this_resets:
            raise CheckError(
                "--in-place resets the checkout it runs in; it runs in GitHub Actions only, unless "
                "--i-know-this-resets is given. Locally, leave it out: the check then uses a worktree of its own"
            )
        if git(repo, "rev-parse", "HEAD").strip() != head:
            raise CheckError(f"--in-place needs the checkout at the head, {head[:10]}")
        if git(repo, "status", "--porcelain").strip():
            raise CheckError("--in-place needs a clean checkout (`git status --porcelain` empty); it resets it when done")
        tree = repo
    else:
        tree = Path(args.tree).resolve() if args.tree else Path(tempfile.mkdtemp(prefix="fix-check-")) / "tree"
        # The tree is force-removed when done; one that already exists may be
        # another checkout's worktree or anything else, and is not this run's to remove.
        if tree.exists():
            raise CheckError(f"--tree {tree} already exists; give a path that does not, and the check creates it")
    try:
        if runnable:
            build = None
            for with_base_cmake in (False, True):
                make_reverted_tree(repo, merge_base, head, tree, with_base_cmake, args.in_place)
                build, log = configure(tree, args)
                if build is not None:
                    break
                print(log[-4000:])
                if not with_base_cmake:
                    print(
                        "the reverted tree does not configure with the head's CMakeLists.txt and cmake/; "
                        "retrying with the merge-base's, which describe the library files the revert restored"
                    )
            if build is None:
                raise CheckError("the reverted tree does not configure; see the log above")
            build_and_run(runnable, tree, build, args)
        return report(commits, args.github)
    finally:
        if args.in_place:
            git(repo, "reset", "-q", "--hard", "HEAD")
        else:
            if not args.keep_tree and tree.exists():
                run(["git", "-C", str(repo), "worktree", "remove", "--force", str(tree)], check=False)
                shutil.rmtree(tree, ignore_errors=True)
            run(["git", "-C", str(repo), "worktree", "prune"], check=False)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except CheckError as error:
        print(f"error: {error}", file=sys.stderr)
        sys.exit(2)
