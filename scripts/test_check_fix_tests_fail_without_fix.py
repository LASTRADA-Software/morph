#!/usr/bin/env python3
"""Self-test for scripts/check_fix_tests_fail_without_fix.py.

    python3 scripts/test_check_fix_tests_fail_without_fix.py
        [--cmake-arg ARG]... [--wrap "PREFIX"] [--scratch DIR]

The check's job is to say no, and a check that says no to nothing reports the
same green as one that works. So each verdict is driven from a scratch git
repository holding a one-header "library" and a Catch2 test binary, with a pull
request built for each case, and the real check run against it end to end:
configure, build, run. The cases that must fail are the point -- a fix with no
test, and a fix whose test passes without it -- and each must fail for its own
stated reason, not for any non-zero exit.

Needs git, CMake, Ninja, a C++20 compiler and Catch2 3 that find_package can
find (--cmake-arg -DCMAKE_PREFIX_PATH=... when it is not on the default path).
--wrap is passed through to the check, and --scratch must then be a directory
the wrapped commands see at the same path.
"""

from __future__ import annotations

import argparse
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CHECKER = HERE / "check_fix_tests_fail_without_fix.py"

ROOT_CMAKE = """\
cmake_minimum_required(VERSION 3.21)
project(fix_check_scratch LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 20)
find_package(Catch2 3 REQUIRED)
add_subdirectory(tests)
"""

TESTS_CMAKE = """\
add_executable(scratch_tests {sources})
target_include_directories(scratch_tests PRIVATE ${{PROJECT_SOURCE_DIR}}/include)
target_link_libraries(scratch_tests PRIVATE Catch2::Catch2WithMain)
"""

# The defect: value() is meant to return 2.
BUGGY = "#pragma once\ninline int value() { return 1; }\n"
FIXED = "#pragma once\ninline int value() { return 2; }\n"

TEST_VALUE = """\
#include <catch2/catch_test_macros.hpp>
#include <morph/value.hpp>

TEST_CASE("value is positive") { REQUIRE(value() > 0); }
"""


def remove_tree(path: Path) -> None:
    """rmtree that also removes git's read-only object files on Windows."""

    def retry(function, target, _):
        os.chmod(target, stat.S_IWRITE)
        function(target)

    if path.exists():
        shutil.rmtree(path, onexc=retry)


class Scratch:
    def __init__(self, root: Path):
        self.root = root

    def git(self, *args: str) -> str:
        return subprocess.run(
            ["git", "-C", str(self.root), *args], check=True, text=True, capture_output=True
        ).stdout

    def write(self, path: str, text: str) -> None:
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8", newline="\n")

    def commit(self, subject: str, files: dict[str, str]) -> None:
        for path, text in files.items():
            self.write(path, text)
        self.git("add", "-A")
        self.git("commit", "-q", "-m", subject)

    def branch(self, name: str) -> None:
        self.git("checkout", "-q", "-B", name, "main")


def build_scratch(root: Path) -> Scratch:
    root.mkdir(parents=True)
    scratch = Scratch(root)
    scratch.git("init", "-q", "-b", "main")
    scratch.git("config", "user.email", "self-test@example.invalid")
    scratch.git("config", "user.name", "self-test")
    scratch.git("config", "core.autocrlf", "false")
    scratch.commit(
        "initial",
        {
            ".gitignore": "build/\n",
            "CMakeLists.txt": ROOT_CMAKE,
            "tests/CMakeLists.txt": TESTS_CMAKE.format(sources="test_value.cpp"),
            "include/morph/value.hpp": BUGGY,
            "src/README": "the scratch library has no compiled part\n",
            "tests/test_value.cpp": TEST_VALUE,
        },
    )
    return scratch


def appended(case: str) -> str:
    return TEST_VALUE + "\n" + case + "\n"


# name -> (commits on the pull request, expected exit status, text the output must hold)
CASES = {
    "a fix with no test fails the check": (
        [("fix(value): return two", {"include/morph/value.hpp": FIXED})],
        1,
        ["adds or changes no TEST_CASE", "=> fail"],
    ),
    "a fix whose new test passes without it fails the check": (
        [(
            "fix(value): return two",
            {
                "include/morph/value.hpp": FIXED,
                # The name carries the characters a Catch2 test spec gives a
                # meaning to; were they not escaped, the case would not be found and
                # the verdict would be "not checked", which exits 0.
                "tests/test_value.cpp": appended(
                    'TEST_CASE("value, once [fixed], stays *positive*") { REQUIRE(value() > 0); }'
                ),
            },
        )],
        1,
        ["PASSES without the fix", "=> fail", "every test it adds or changes passes without the fix"],
    ),
    "a fix whose new test fails without it passes the check": (
        [(
            "fix(value): return two",
            {
                "include/morph/value.hpp": FIXED,
                "tests/test_value.cpp": appended(
                    'TEST_CASE("value, once [fixed], is *two*") { REQUIRE(value() == 2); }'
                ),
            },
        )],
        0,
        ["FAILS without the fix", "=> ok: a test fails without the fix"],
    ),
    "a templated case and a scenario are found and run": (
        [(
            "Fix value() to return two",
            {
                "include/morph/value.hpp": FIXED,
                "tests/test_value.cpp": "#include <catch2/catch_template_test_macros.hpp>\n" + appended(
                    "TEMPLATE_TEST_CASE(\"value converts to two\", \"\", int, long) {\n"
                    "    REQUIRE(static_cast<TestType>(value()) == TestType{2});\n}\n"
                    "SCENARIO(\"value is asked for\") { REQUIRE(value() == 2); }"
                ),
            },
        )],
        0,
        ['FAILS without the fix: tests/test_value.cpp:7 "value converts to two"',
         'FAILS without the fix: tests/test_value.cpp:10 "Scenario: value is asked for"'],
    ),
    "a fix changing an existing case is checked on that case": (
        [(
            "fix: value returns two",
            {
                "include/morph/value.hpp": FIXED,
                "tests/test_value.cpp": TEST_VALUE.replace("value() > 0", "value() == 2"),
            },
        )],
        0,
        ['FAILS without the fix: tests/test_value.cpp:4 "value is positive"'],
    ),
    "a test that needs the fix's new API is weaker evidence": (
        [(
            "fix(value): add twice()",
            {
                "include/morph/value.hpp": BUGGY + "inline int twice() { return 2 * value(); }\n",
                "tests/test_twice.cpp": (
                    "#include <catch2/catch_test_macros.hpp>\n#include <morph/value.hpp>\n\n"
                    'TEST_CASE("twice doubles") { REQUIRE(twice() == 2 * value()); }\n'
                ),
                "tests/CMakeLists.txt": TESTS_CMAKE.format(sources="test_value.cpp test_twice.cpp"),
            },
        )],
        0,
        ["does not compile without the change (weaker evidence)", "=> ok-weak"],
    ),
    "a commented-out case is not a test": (
        [(
            "fix(value): return two",
            {
                "include/morph/value.hpp": FIXED,
                "tests/test_value.cpp": appended('// TEST_CASE("value is two") { REQUIRE(value() == 2); }'),
            },
        )],
        1,
        ["adds or changes no TEST_CASE"],
    ),
    "a commit that is not a fix is not checked": (
        [
            ("feat(value): return two", {"include/morph/value.hpp": FIXED}),
            ("fixup! feat(value): return two", {"include/morph/value.hpp": FIXED + "// tidy\n"}),
            ("fix(tests): tidy a test", {"tests/test_value.cpp": TEST_VALUE + "// tidy\n"}),
        ],
        0,
        ["nothing to check"],
    ),
    "one vacuous fix among good ones fails the pull request": (
        [
            (
                "fix(value): return two",
                {
                    "include/morph/value.hpp": FIXED,
                    "tests/test_value.cpp": appended('TEST_CASE("value is two") { REQUIRE(value() == 2); }'),
                },
            ),
            (
                "fix(value): keep it inline",
                {
                    "include/morph/value.hpp": FIXED + "// still inline\n",
                    "tests/test_value.cpp": appended('TEST_CASE("value is two") { REQUIRE(value() == 2); }')
                    + 'TEST_CASE("value is not negative") { REQUIRE(value() >= 0); }\n',
                },
            ),
        ],
        1,
        ["2 fix commit(s) checked, 1 without a test that fails without the fix"],
    ),
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cmake-arg", action="append", default=[])
    parser.add_argument("--wrap", default="")
    parser.add_argument("--scratch", help="a directory for the scratch repository (default: a temporary one)")
    args = parser.parse_args()

    parent = Path(args.scratch).resolve() if args.scratch else Path(tempfile.mkdtemp(prefix="fix-check-test-"))
    root = parent / "repo"
    remove_tree(root)
    scratch = build_scratch(root)
    failures = 0
    runs = 0
    try:
        for index, (description, (commits, status, needles)) in enumerate(CASES.items()):
            branch = f"case-{index}"
            scratch.branch(branch)
            for subject, files in commits:
                scratch.commit(subject, files)
            pristine = scratch.git("rev-parse", "HEAD:include/morph/value.hpp")
            # CI reverts in its own checkout (--in-place), a local run in a separate
            # worktree; every case runs the first way, the two that decide a verdict
            # from a test run run both.
            modes = ["in place", "in a worktree"] if index in (1, 2) else ["in place"]
            for mode in modes:
                runs += 1
                command = [
                    sys.executable, str(CHECKER), "--repo", str(root), "--base", "main", "--head", branch,
                    "--parallel", "2",
                ]
                if mode == "in place":
                    # The scratch repository is this test's own, so its reset loses nothing.
                    command += ["--in-place", "--i-know-this-resets"]
                else:
                    scratch.git("checkout", "-q", "main")
                    command += ["--tree", str(parent / "tree")]
                command += [f"--cmake-arg={arg}" for arg in args.cmake_arg]
                if args.wrap:
                    command += ["--wrap", args.wrap]
                result = subprocess.run(command, text=True, capture_output=True)
                output = result.stdout + result.stderr
                missing = [needle for needle in needles if needle not in output]
                # An in-place run must hand the checkout back as it found it.
                left = scratch.git("status", "--porcelain", "--untracked-files=no").strip()
                if mode == "in place" and scratch.git("hash-object", "include/morph/value.hpp").strip() != pristine.strip():
                    left += " include/morph/value.hpp differs from HEAD"
                if result.returncode != status or missing or left:
                    failures += 1
                    print(f"FAIL: {description} ({mode})")
                    print(f"  exit {result.returncode}, expected {status}; missing: {missing}; left behind: {left!r}")
                    print("  " + output.replace("\n", "\n  "))
                else:
                    print(f"ok: {description} ({mode})")
            scratch.git("checkout", "-q", "main")

        # The refusals. Each is run against a checkout holding something a reset or
        # a forced worktree removal would destroy, and passes only when the check
        # exits 2 for the stated reason and that thing is still there.
        real_fix = "case-2"
        outside_ci = {k: v for k, v in os.environ.items() if k != "GITHUB_ACTIONS"}
        occupied = parent / "occupied"
        remove_tree(occupied)
        occupied.mkdir(parents=True)
        (occupied / "keep.txt").write_text("not the check's\n", encoding="utf-8")
        refusals = [
            ("--in-place is refused outside GitHub Actions without --i-know-this-resets",
             ["--in-place"], "runs in GitHub Actions only", outside_ci),
            ("--in-place is refused on a checkout with an uncommitted change",
             ["--in-place", "--i-know-this-resets"], "needs a clean checkout", None),
            ("--tree is refused when the path already exists",
             ["--tree", str(occupied)], "already exists", None),
        ]
        for description, extra, needle, env in refusals:
            runs += 1
            scratch.git("checkout", "-q", real_fix)
            edit = "// uncommitted work\n"
            scratch.write("include/morph/value.hpp", FIXED + edit)
            command = [sys.executable, str(CHECKER), "--repo", str(root), "--base", "main", "--head", real_fix, *extra]
            result = subprocess.run(command, text=True, capture_output=True, env=env)
            output = result.stdout + result.stderr
            kept = (root / "include/morph/value.hpp").read_text(encoding="utf-8") == FIXED + edit
            kept = kept and (occupied / "keep.txt").is_file()
            if result.returncode != 2 or needle not in output or not kept:
                failures += 1
                print(f"FAIL: {description}")
                print(f"  exit {result.returncode}, expected 2; {needle!r} in output: {needle in output}; kept: {kept}")
                print("  " + output.replace("\n", "\n  "))
            else:
                print(f"ok: {description}")
            scratch.git("checkout", "-q", "--", "include/morph/value.hpp")
            scratch.git("checkout", "-q", "main")
    finally:
        if not args.scratch:
            remove_tree(parent)
    print(f"{runs - failures} of {runs} runs behaved as expected")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
