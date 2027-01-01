#!/usr/bin/env python3
"""Read and extend the branch that keeps the benchmark results of master.

    results_branch.py fetch   --remote URL --branch NAME [--platform wasm] -o BASELINE.jsonl
    results_branch.py publish --remote URL --branch NAME [--platform wasm] --result RUN.jsonl... --name STAMP

The branch holds one file per run and the report of the newest run, for each
platform on its own: results/<name>.jsonl and report/index.html for the native
run, wasm/<name>.jsonl and report/wasm.html for the WebAssembly one. They are
apart because two platforms publish at different times and for different commits,
and the newest native run is what a native run is compared with. `fetch` copies
a platform's newest result out, to compare a local run with, and `publish` adds
one; several --result files are the parts of one run and become one file.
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
from typing import Callable, NamedTuple, Sequence

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402
import report  # noqa: E402



class Platform(NamedTuple):
    """Where the branch keeps one platform's runs."""

    results: str
    report: str
    title: str


PLATFORMS = {
    "native": Platform("results", "report/index.html", "morph benchmarks"),
    "wasm": Platform("wasm", "report/wasm.html", "morph WebAssembly benchmarks"),
}
NATIVE = PLATFORMS["native"]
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


def result_names(work: Path, platform: Platform = NATIVE) -> list[str]:
    """The platform's result files on the checked-out branch, oldest first (names start with a UTC stamp)."""
    directory = work / platform.results
    return sorted(p.name for p in directory.glob("*.jsonl")) if directory.is_dir() else []


def fetch_latest(remote: str, branch: str, output: Path, platform: Platform = NATIVE) -> str | None:
    """Copy the platform's newest result to `output`; its name, or None when the branch has none."""
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        git(work, "init", "-q")
        if not branch_exists(work, remote, branch):
            return None
        git(work, "fetch", "-q", "--depth", "1", remote, f"refs/heads/{branch}")
        listing = git(work, "ls-tree", "--name-only", "FETCH_HEAD", f"{platform.results}/").stdout.split()
        names = sorted(Path(p).name for p in listing if p.endswith(".jsonl"))
        if not names:
            return None
        text = git(work, "show", f"FETCH_HEAD:{platform.results}/{names[-1]}").stdout
        output.write_text(text, encoding="utf-8")
        return names[-1]


def write_report(work: Path, branch: str, platform: Platform) -> None:
    records = benchlib.load(work / platform.results / result_names(work, platform)[-1])
    target = work / platform.report
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(report.render(records, f"{platform.title}: newest run on {branch}"), encoding="utf-8")


def read_run(results: Sequence[Path]) -> str:
    """The parts of one run as the text of one result file.

    A part the reader would refuse, or parts of several commits, raise BenchFormatError: a report shows one commit,
    so a file of two could be published and never be rendered."""
    texts = []
    commits = set()
    for path in results:
        commits.update(record["commit"] for record in benchlib.load(path))
        text = path.read_text(encoding="utf-8")
        texts.append(text if text.endswith("\n") or not text else text + "\n")
    if len(commits) > 1:
        raise benchlib.BenchFormatError(f"the result files hold {len(commits)} commits: {', '.join(sorted(commits))}")
    return "".join(texts)


def publish(
    remote: str,
    branch: str,
    results: Path | Sequence[Path],
    name: str,
    attempts: int = 5,
    identity: tuple[str, str] = (BOT_NAME, BOT_EMAIL),
    on_before_push: Callable[[], None] | None = None,
    platform: Platform = NATIVE,
) -> int:
    """Add the run in `results` as the platform's <name>.jsonl and refresh the platform's report of its newest run.

    Returns how many attempts it took. `on_before_push` runs between building the commit and pushing it; a test
    uses it to interleave a competing writer.
    """
    text = read_run([results] if isinstance(results, Path) else results)
    for attempt in range(1, attempts + 1):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            checkout_tip(work, remote, branch)
            (work / platform.results).mkdir(exist_ok=True)
            (work / platform.results / f"{name}.jsonl").write_text(text, encoding="utf-8")
            write_report(work, branch, platform)
            git(work, "add", "--all")
            git(work, "-c", f"user.name={identity[0]}", "-c", f"user.email={identity[1]}",
                "commit", "-q", "-m", f"bench: {platform.results} for {name}")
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
        p.add_argument("--platform", choices=sorted(PLATFORMS), default="native")
    fetch.add_argument("-o", "--output", type=Path, required=True)
    publish_cmd.add_argument("--result", type=Path, required=True, nargs="+",
                             help="the run's result files; several are the parts of one run")
    publish_cmd.add_argument("--name", required=True, help="<UTC stamp>-<short sha>; sorts oldest first")
    args = parser.parse_args(argv)
    # git runs in a scratch directory, where a relative path to a local repository means something else.
    if Path(args.remote).exists():
        args.remote = str(Path(args.remote).resolve())
    platform = PLATFORMS[args.platform]
    try:
        if args.command == "fetch":
            name = fetch_latest(args.remote, args.branch, args.output, platform)
            print(f"baseline: {name}" if name else "baseline: none")
            return 0
        attempts = publish(args.remote, args.branch, args.result, args.name, platform=platform)
        print(f"published {platform.results}/{args.name}.jsonl to {args.branch} ({attempts} attempt(s))")
        return 0
    except (BranchError, OSError, benchlib.BenchFormatError, subprocess.SubprocessError) as error:
        print(f"results_branch.py: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
