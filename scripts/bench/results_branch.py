#!/usr/bin/env python3
"""Read and extend the branch that keeps the nightly benchmark results.

    results_branch.py fetch   --remote URL --branch NAME -o BASELINE.jsonl
    results_branch.py publish --remote URL --branch NAME --result RUN.jsonl --name STAMP [--keep N]

The branch holds one file per run, results/<name>.jsonl, and a report over the
newest runs at report/index.html. `fetch` copies the newest result out (the
baseline a pull request is compared against) and `publish` adds one.
`publish` creates the branch as an orphan when the remote has none, never
forces, and, when another run pushed first, starts again from the branch's new
tip: a rebase of a regenerated report would conflict on every attempt, whereas
rebuilding the commit on the new tip cannot. See docs/spec/benchmarks.md.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Callable

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402
import report  # noqa: E402

RESULTS_DIR = "results"
REPORT_PATH = "report/index.html"
BOT_NAME = "github-actions[bot]"
BOT_EMAIL = "41898282+github-actions[bot]@users.noreply.github.com"
REJECTION_MARKERS = ("rejected", "non-fast-forward", "fetch first")


class BranchError(RuntimeError):
    """A git operation failed for a reason a retry would not cure."""


def git(cwd: Path, *args: str, check: bool = True) -> subprocess.CompletedProcess:
    env = {**os.environ, "GIT_TERMINAL_PROMPT": "0"}
    result = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True, env=env, check=False, timeout=300)
    if check and result.returncode != 0:
        # The remote URL may carry a token: the arguments are not echoed, only git's own message.
        raise BranchError(f"git {args[0]} failed ({result.returncode}): {result.stderr.strip()}")
    return result


def branch_exists(work: Path, remote: str, branch: str) -> bool:
    """True when the remote has the branch; a failure to ask is an error, not "no"."""
    result = git(work, "ls-remote", "--exit-code", "--heads", remote, f"refs/heads/{branch}", check=False)
    if result.returncode == 0:
        return True
    if result.returncode == 2:
        return False
    raise BranchError(f"git ls-remote failed ({result.returncode}): {result.stderr.strip()}")


def checkout_tip(work: Path, remote: str, branch: str) -> bool:
    """Make `work` a checkout of the branch's tip, or of a fresh orphan branch; True when the branch existed."""
    git(work, "init", "-q")
    exists = branch_exists(work, remote, branch)
    if exists:
        git(work, "fetch", "-q", "--depth", "1", remote, f"+refs/heads/{branch}:refs/remotes/origin/{branch}")
        git(work, "checkout", "-q", "-B", branch, f"refs/remotes/origin/{branch}")
    else:
        git(work, "checkout", "-q", "--orphan", branch)
    return exists


def result_names(work: Path) -> list[str]:
    """The result files on the checked-out branch, oldest first (names start with a UTC stamp)."""
    directory = work / RESULTS_DIR
    return sorted(p.name for p in directory.glob("*.jsonl")) if directory.is_dir() else []


def fetch_latest(remote: str, branch: str, output: Path) -> str | None:
    """Copy the newest result on the branch to `output`; its name, or None when the branch has no result."""
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        git(work, "init", "-q")
        if not branch_exists(work, remote, branch):
            return None
        git(work, "fetch", "-q", "--depth", "1", remote, f"refs/heads/{branch}")
        listing = git(work, "ls-tree", "--name-only", "FETCH_HEAD", f"{RESULTS_DIR}/").stdout.split()
        names = sorted(Path(p).name for p in listing if p.endswith(".jsonl"))
        if not names:
            return None
        text = git(work, "show", f"FETCH_HEAD:{RESULTS_DIR}/{names[-1]}").stdout
        output.write_text(text, encoding="utf-8")
        return names[-1]


def write_report(work: Path, keep: int, title: str) -> None:
    records: list[dict] = []
    for name in result_names(work)[-keep:]:
        records += benchlib.load(work / RESULTS_DIR / name)
    target = work / REPORT_PATH
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(report.render(records, title), encoding="utf-8")


def publish(
    remote: str,
    branch: str,
    result: Path,
    name: str,
    keep: int = 60,
    attempts: int = 5,
    identity: tuple[str, str] = (BOT_NAME, BOT_EMAIL),
    on_before_push: Callable[[], None] | None = None,
) -> int:
    """Add `result` as results/<name>.jsonl and refresh the report over the newest `keep` runs.

    Returns how many attempts it took. `on_before_push` runs between building the commit and pushing it; a test
    uses it to interleave a competing writer.
    """
    benchlib.load(result)  # a file the reader would refuse is not published
    text = result.read_text(encoding="utf-8")
    for attempt in range(1, attempts + 1):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            checkout_tip(work, remote, branch)
            (work / RESULTS_DIR).mkdir(exist_ok=True)
            (work / RESULTS_DIR / f"{name}.jsonl").write_text(text, encoding="utf-8")
            write_report(work, keep, f"morph benchmarks: newest {keep} runs on {branch}")
            git(work, "add", "--all")
            git(work, "-c", f"user.name={identity[0]}", "-c", f"user.email={identity[1]}",
                "commit", "-q", "-m", f"bench: results for {name}")
            if on_before_push:
                on_before_push()
            pushed = git(work, "push", "-q", remote, f"HEAD:refs/heads/{branch}", check=False)
            if pushed.returncode == 0:
                return attempt
            if not any(marker in pushed.stderr for marker in REJECTION_MARKERS):
                raise BranchError(f"git push failed ({pushed.returncode}): {pushed.stderr.strip()}")
            print(f"results_branch.py: push rejected (attempt {attempt}/{attempts}); retrying on the new tip",
                  file=sys.stderr)
    raise BranchError(f"the push was rejected {attempts} times in a row")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    fetch = sub.add_parser("fetch", help="copy the newest result out of the branch")
    publish_cmd = sub.add_parser("publish", help="add a result to the branch")
    for p in (fetch, publish_cmd):
        p.add_argument("--remote", required=True, help="URL or path of the repository")
        p.add_argument("--branch", default="bench-results")
    fetch.add_argument("-o", "--output", type=Path, required=True)
    publish_cmd.add_argument("--result", type=Path, required=True)
    publish_cmd.add_argument("--name", required=True, help="<UTC stamp>-<short sha>; sorts oldest first")
    publish_cmd.add_argument("--keep", type=int, default=60, help="runs the report covers")
    args = parser.parse_args(argv)
    # git runs in a scratch directory, where a relative path to a local repository means something else.
    if Path(args.remote).exists():
        args.remote = str(Path(args.remote).resolve())
    try:
        if args.command == "fetch":
            name = fetch_latest(args.remote, args.branch, args.output)
            print(f"baseline: {name}" if name else "baseline: none")
            return 0
        attempts = publish(args.remote, args.branch, args.result, args.name, args.keep)
        print(f"published results/{args.name}.jsonl to {args.branch} ({attempts} attempt(s))")
        return 0
    except (BranchError, OSError, benchlib.BenchFormatError, subprocess.SubprocessError) as error:
        print(f"results_branch.py: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
