#!/usr/bin/env python3
"""Self-test for scripts/bench: the loader, the verdict rules, compare.py's gate, report.py and run.py.

    python3 scripts/bench/test_bench_tools.py

Each verdict rule is driven from both sides -- a change that must be caught and
one that must not -- so a rule that stopped judging anything fails here rather
than reporting every comparison as noise.
"""

from __future__ import annotations

import json
import os
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import benchlib  # noqa: E402
import compare  # noqa: E402
import pr_gate  # noqa: E402
import report  # noqa: E402
import results_branch  # noqa: E402
import run  # noqa: E402


def record(**overrides) -> dict:
    base = {
        "schema": 1, "suite": "table", "case": "sort", "metric": "wall", "unit": "ms",
        "kind": "time", "better": "lower", "value": 10.0,
        "n": 15, "min": 9.0, "p10": 9.5, "median": 10.0, "p90": 10.5, "max": 12.0, "mean": 10.1, "stddev": 0.4,
        "params": {"rows": 1000}, "run": "r1", "commit": "aaaaaaaaaaaa", "build_type": "Release",
        "compiler": "clang 22", "os": "linux", "host": "box", "timestamp": "2026-12-09T10:00:00Z",
    }
    base.update(overrides)
    return base


def count(value, **overrides) -> dict:
    fields = dict(metric="allocations", unit="count", kind="count", value=value, n=1)
    fields.update(overrides)
    r = record(**fields)
    for key in ("min", "p10", "median", "p90", "max", "mean", "stddev"):
        r.pop(key)
    return r


def write_jsonl(directory: Path, name: str, records: list[dict]) -> Path:
    path = directory / name
    path.write_text("".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")
    return path


class LoadTest(unittest.TestCase):
    def test_reads_valid_lines_and_skips_blank_ones(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "r.jsonl"
            path.write_text(json.dumps(record()) + "\n\n" + json.dumps(count(8)) + "\n", encoding="utf-8")
            self.assertEqual(len(benchlib.load(path)), 2)

    def test_refuses_unknown_schema_missing_fields_and_bad_values(self):
        cases = {
            "schema 2": record(schema=2),
            "missing": {k: v for k, v in record().items() if k != "unit"},
            "kind": record(kind="speed"),
            "better": record(better="faster"),
            "value": record(value="12"),
            "nan": record(value=float("nan")),
        }
        for label, bad in cases.items():
            with self.subTest(label), tempfile.TemporaryDirectory() as tmp:
                path = Path(tmp) / "r.jsonl"
                path.write_text(json.dumps(bad) + "\n", encoding="utf-8")
                with self.assertRaises(benchlib.BenchFormatError) as caught:
                    benchlib.load(path)
                self.assertIn(":1:", str(caught.exception))

    def test_params_are_part_of_the_identity(self):
        a, b = record(params={"threads": 1}), record(params={"threads": 8})
        self.assertNotEqual(benchlib.identity(a), benchlib.identity(b))

    def test_runs_are_ordered_by_timestamp_and_keep_the_last_repeat(self):
        records = [
            record(run="late", timestamp="2026-12-09T12:00:00Z", commit="bbbb"),
            record(run="early", timestamp="2026-12-09T08:00:00Z", value=1.0),
            record(run="early", timestamp="2026-12-09T08:00:01Z", value=2.0),
        ]
        runs = benchlib.runs_of(records)
        self.assertEqual([r.run_id for r in runs], ["early", "late"])
        self.assertEqual(next(iter(runs[0].series.values()))["value"], 2.0)


class JudgeTest(unittest.TestCase):
    def test_counts_are_exact(self):
        self.assertEqual(benchlib.judge(count(8), count(8)).status, "same")
        worse = benchlib.judge(count(8), count(9))
        self.assertEqual((worse.status, worse.gates), ("regression", True))
        better = benchlib.judge(count(9), count(8))
        self.assertEqual((better.status, better.gates), ("improvement", False))

    def test_a_count_tolerance_is_a_band(self):
        old, inside, outside = count(1000, tolerance=0.1), count(1090, tolerance=0.1), count(1110, tolerance=0.1)
        self.assertEqual(benchlib.judge(old, inside).status, "within")
        self.assertEqual(benchlib.judge(old, outside).status, "regression")

    def test_higher_is_better_flips_the_direction(self):
        old, new = count(500, better="higher"), count(400, better="higher")
        self.assertEqual(benchlib.judge(old, new).status, "regression")

    def test_times_overlapping_spreads_are_noise_and_never_gate(self):
        old = record()
        overlapping = record(value=10.4, median=10.4, p10=10.0, p90=11.0)
        self.assertEqual(benchlib.judge(old, overlapping).status, "noise")
        slower = benchlib.judge(old, record(value=20.0, median=20.0, p10=19.0, p90=21.0))
        self.assertEqual((slower.status, slower.gates), ("slower", False))
        self.assertAlmostEqual(slower.ratio, 2.0)
        tight = record(value=10.2, median=10.2, p10=10.15, p90=10.25)
        narrow_old = record(value=10.0, median=10.0, p10=9.95, p90=10.05)
        self.assertEqual(benchlib.judge(narrow_old, tight).status, "noise")  # disjoint, but 2%
        faster = benchlib.judge(old, record(value=5.0, median=5.0, p10=4.8, p90=5.2))
        self.assertEqual(faster.status, "faster")

    def test_rates_prefer_higher(self):
        old = record(kind="rate", better="higher", unit="ops/s", value=100.0, p10=95.0, p90=105.0)
        new = record(kind="rate", better="higher", unit="ops/s", value=50.0, p10=45.0, p90=55.0)
        self.assertEqual(benchlib.judge(old, new).status, "slower")

    def test_single_sample_times_use_the_noise_band(self):
        old, near, far = count(100, kind="time", unit="ms"), count(103, kind="time", unit="ms"), count(130, kind="time", unit="ms")
        self.assertEqual(benchlib.judge(old, near).status, "noise")
        self.assertEqual(benchlib.judge(old, far).status, "single")

    def test_one_sided_series_are_added_or_removed(self):
        self.assertEqual(benchlib.judge(None, count(1)).status, "added")
        self.assertEqual(benchlib.judge(count(1), None).status, "removed")


class FormatTest(unittest.TestCase):
    def test_compact_uses_si_prefixes_and_counts_stay_exact(self):
        self.assertEqual(benchlib.format_value(15_885_394, "ops/s", compact=True), "15.9 Mops/s")
        self.assertEqual(benchlib.format_value(250_000, "ops/s", compact=True), "250 kops/s")
        self.assertEqual(benchlib.format_value(9_999, "ops/s", compact=True), "9,999 ops/s")
        self.assertEqual(benchlib.format_value(15_885_394, "count"), "15,885,394")
        self.assertEqual(benchlib.format_value(8.06, "count"), "8.06")
        self.assertEqual(benchlib.format_value(0.00547, "ms"), "0.00547 ms")


class CompareTest(unittest.TestCase):
    def test_gate_fails_on_a_count_regression_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            old = write_jsonl(d, "old.jsonl", [count(8), record()])
            slower_time = write_jsonl(d, "t.jsonl", [count(8, run="r2"), record(run="r2", value=30.0, median=30.0, p10=29.0, p90=31.0)])
            more_allocs = write_jsonl(d, "a.jsonl", [count(9, run="r2"), record(run="r2")])
            self.assertEqual(compare.main([str(old), str(slower_time), "--gate", "-o", str(d / "o.md")]), 0)
            self.assertEqual(compare.main([str(old), str(more_allocs), "--gate", "-o", str(d / "o.md")]), 1)
            self.assertEqual(compare.main([str(old), str(more_allocs), "-o", str(d / "o.md")]), 0)
            text = (d / "o.md").read_text(encoding="utf-8")
            self.assertIn("regression", text)
            self.assertIn("+12.5%", text)

    def test_markdown_escapes_pipes_and_lists_added_series(self):
        text, _ = compare.compare([record()], [record(), record(case="a | b", run="r2")])
        self.assertIn("a \\| b", text)
        self.assertIn("added", text)

    def test_counts_only_drops_time_rows_but_keeps_counts(self):
        slower = record(run="r2", value=30.0, median=30.0, p10=29.0, p90=31.0, case="slow one")
        text, _ = compare.compare([count(8), record(case="slow one")], [count(9, run="r2"), slower], counts_only=True)
        self.assertIn("allocations", text)
        self.assertNotIn("slow one", text)
        self.assertIn("1 slower", text)
        shown, _ = compare.compare([count(8), record(case="slow one")], [count(9, run="r2"), slower])
        self.assertIn("slow one", shown)

    def test_unreadable_input_exits_2(self):
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "bad.jsonl"
            bad.write_text("{not json\n", encoding="utf-8")
            self.assertEqual(compare.main([str(bad), str(bad)]), 2)


class ReportTest(unittest.TestCase):
    def runs(self, n: int) -> list[dict]:
        out = []
        for i in range(n):
            ts = f"2026-12-0{i + 1}T10:00:00Z"
            out += [
                record(run=f"r{i}", commit=f"{i}" * 12, timestamp=ts, value=10.0 + i, median=10.0 + i, p10=9.5 + i, p90=10.5 + i),
                count(8 + (i == n - 1), run=f"r{i}", commit=f"{i}" * 12, timestamp=ts, gate={"max": 9.0}),
            ]
        return out

    def test_one_run_has_no_verdicts(self):
        page = report.render(self.runs(1), "t")
        self.assertIn('<svg', page)
        self.assertNotIn('class="chip', page)
        self.assertNotIn("trend ·", page)

    def test_two_runs_show_verdicts_and_count_regressions(self):
        page = report.render(self.runs(2), "t")
        self.assertIn('chip bad', page)  # 8 -> 9 allocations
        self.assertIn("count regressions", page)
        self.assertNotIn("trend ·", page)

    def test_three_runs_add_a_trend(self):
        page = report.render(self.runs(3), "t")
        self.assertIn("trend · 3 runs", page)
        self.assertIn("spark-line", page)

    def test_hostile_text_is_escaped(self):
        page = report.render([record(case="<script>alert(1)</script>")], "t")
        body = page.split('<script type="application/json"')[0]
        self.assertNotIn("<script>alert", body)
        tips = page.split('id="tips">')[1].split("</script>")[0]
        json.loads(tips)  # the tip JSON is whole: no `</script>` closed it early

    def test_empty_input_renders(self):
        self.assertIn("No benchmark records", report.render([], "t"))


class RunTest(unittest.TestCase):
    def fake_benchmark(self, directory: Path, name: str, body: str) -> Path:
        path = directory / name
        path.write_text(f"#!{sys.executable}\n" + textwrap.dedent(body), encoding="utf-8")
        path.chmod(path.stat().st_mode | stat.S_IXUSR)
        return path

    def test_runs_the_manifest_and_stamps_every_record(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp)
            (build / "tests" / "bench").mkdir(parents=True)
            writes = self.fake_benchmark(build, "writes", """
                import json, os, sys
                rec = {"schema": 1, "suite": "s", "case": sys.argv[1], "metric": "m", "unit": "count",
                       "kind": "count", "better": "lower", "value": 1, "n": 1,
                       "run": os.environ["MORPH_BENCH_RUN"], "commit": os.environ["MORPH_BENCH_COMMIT"],
                       "host": os.environ["MORPH_BENCH_HOST"], "timestamp": "2026-12-09T10:00:00Z"}
                open(os.environ["MORPH_BENCH_OUT"], "a").write(json.dumps(rec) + "\\n")
            """)
            skips = self.fake_benchmark(build, "skips", "import sys; sys.exit(77)\n")
            fails = self.fake_benchmark(build, "fails", "import sys; sys.exit(3)\n")
            manifest = {"benchmarks": [
                {"name": "a_writes", "path": str(writes), "args": ["[.benchmark]"]},
                {"name": "b_skips", "path": str(skips), "args": []},
                {"name": "c_fails", "path": str(fails), "args": []},
            ]}
            (build / run.MANIFEST).write_text(json.dumps(manifest), encoding="utf-8")
            out = build / "out.jsonl"
            env = dict(os.environ, MORPH_BENCH_COMMIT="cafe", MORPH_BENCH_HOST="h")
            quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            ok = subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "-o", str(out), "--filter", "a_|b_"], env=env, check=False, **quiet)
            self.assertEqual(ok.returncode, 0)
            records = benchlib.load(out)
            self.assertEqual(len(records), 1)
            self.assertEqual((records[0]["case"], records[0]["commit"], records[0]["host"]), ("[.benchmark]", "cafe", "h"))
            bad = subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "-o", str(out)], env=env, check=False, **quiet)
            self.assertEqual(bad.returncode, 1)

    def test_a_missing_manifest_says_how_to_get_one(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run([sys.executable, str(HERE / "run.py"), tmp], capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 2)
            self.assertIn("MORPH_BUILD_BENCHMARKS", result.stderr)


class PrGateTest(unittest.TestCase):
    def run_gate(self, d: Path, baseline: Path, new: Path) -> tuple[int, str, str]:
        summary = d / "summary.md"
        out = subprocess.run(
            [sys.executable, str(HERE / "pr_gate.py"), "--baseline", str(baseline), "--new", str(new),
             "--summary", str(summary)],
            capture_output=True, text=True, check=False)
        return out.returncode, out.stdout, summary.read_text(encoding="utf-8") if summary.exists() else ""

    def test_a_count_regression_fails_and_names_the_series(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            base = write_jsonl(d, "base.jsonl", [count(8, case="the hot path"), record()])
            new = write_jsonl(d, "new.jsonl", [count(9, case="the hot path", run="r2"), record(run="r2")])
            status, stdout, summary = self.run_gate(d, base, new)
            self.assertEqual(status, 1)
            self.assertIn("the hot path", summary)
            self.assertIn("regression", summary)
            self.assertIn("::error", stdout)

    def test_no_change_and_a_slower_time_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            base = write_jsonl(d, "base.jsonl", [count(8), record()])
            slower = record(run="r2", value=30.0, median=30.0, p10=29.0, p90=31.0)
            new = write_jsonl(d, "new.jsonl", [count(8, run="r2"), slower])
            status, stdout, summary = self.run_gate(d, base, new)
            self.assertEqual(status, 0)
            self.assertNotIn("::error", stdout)
            self.assertIn("1 slower", summary)

    def test_a_missing_or_empty_baseline_passes_loudly(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            new = write_jsonl(d, "new.jsonl", [count(9)])
            empty = d / "empty.jsonl"
            empty.write_text("", encoding="utf-8")
            for baseline in (d / "absent.jsonl", empty):
                status, stdout, summary = self.run_gate(d, baseline, new)
                self.assertEqual(status, 0)
                self.assertIn("::warning", stdout)
                self.assertIn("No baseline", summary)

    def test_an_unreadable_baseline_is_an_error_not_a_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            bad = d / "bad.jsonl"
            bad.write_text("{not json\n", encoding="utf-8")
            new = write_jsonl(d, "new.jsonl", [count(9)])
            self.assertEqual(self.run_gate(d, bad, new)[0], 2)


class ResultsBranchTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = Path(self.tmp.name)
        self.bare = self.d / "remote.git"
        subprocess.run(["git", "init", "-q", "--bare", str(self.bare)], check=True)

    def run_file(self, name: str, **overrides) -> Path:
        return write_jsonl(self.d, name, [count(8, **overrides), record(**overrides)])

    def files(self) -> list[str]:
        out = subprocess.run(["git", "-C", str(self.bare), "ls-tree", "-r", "--name-only", "bench-results"],
                             capture_output=True, text=True, check=True)
        return out.stdout.split()

    def commits(self) -> list[str]:
        out = subprocess.run(["git", "-C", str(self.bare), "log", "--format=%an|%s", "bench-results"],
                             capture_output=True, text=True, check=True)
        return out.stdout.splitlines()

    def test_fetch_from_a_remote_without_the_branch_finds_nothing(self):
        out = self.d / "base.jsonl"
        self.assertIsNone(results_branch.fetch_latest(str(self.bare), "bench-results", out))
        self.assertFalse(out.exists())

    def test_an_unreachable_remote_is_an_error_not_an_absent_branch(self):
        with self.assertRaises(results_branch.BranchError):
            results_branch.fetch_latest(str(self.d / "nowhere.git"), "bench-results", self.d / "base.jsonl")

    def test_publish_creates_an_orphan_branch_then_appends_and_fetch_returns_the_newest(self):
        first = self.run_file("a.jsonl", run="r1", timestamp="2026-12-09T03:00:00Z")
        second = self.run_file("b.jsonl", run="r2", timestamp="2026-12-10T03:00:00Z")
        self.assertEqual(results_branch.publish(str(self.bare), "bench-results", first, "20261209T030000Z-aaa"), 1)
        self.assertEqual(self.files(), ["report/index.html", "results/20261209T030000Z-aaa.jsonl"])
        self.assertEqual(results_branch.publish(str(self.bare), "bench-results", second, "20261210T030000Z-bbb"), 1)
        self.assertEqual(self.files(), ["report/index.html", "results/20261209T030000Z-aaa.jsonl",
                                        "results/20261210T030000Z-bbb.jsonl"])
        log = self.commits()
        self.assertEqual(len(log), 2)
        self.assertTrue(all(line.startswith("github-actions[bot]|") for line in log))
        root = subprocess.run(["git", "-C", str(self.bare), "rev-list", "--max-parents=0", "bench-results"],
                              capture_output=True, text=True, check=True).stdout.split()
        self.assertEqual(len(root), 1)
        out = self.d / "base.jsonl"
        self.assertEqual(results_branch.fetch_latest(str(self.bare), "bench-results", out), "20261210T030000Z-bbb.jsonl")
        self.assertEqual(out.read_text(encoding="utf-8"), second.read_text(encoding="utf-8"))

    def test_the_report_covers_only_the_newest_runs(self):
        for day in (1, 2, 3):
            path = self.run_file(f"r{day}.jsonl", run=f"run{day}", commit=f"{day}" * 12,
                                 timestamp=f"2026-12-0{day}T03:00:00Z")
            results_branch.publish(str(self.bare), "bench-results", path, f"2026120{day}T030000Z-c{day}", keep=2)
        html = subprocess.run(["git", "-C", str(self.bare), "show", "bench-results:report/index.html"],
                              capture_output=True, text=True, check=True).stdout
        self.assertIn("222222222222"[:7], html)
        self.assertIn("333333333333"[:7], html)
        self.assertNotIn("1111111", html)

    def test_a_push_that_loses_a_race_is_rebuilt_on_the_new_tip(self):
        results_branch.publish(str(self.bare), "bench-results", self.run_file("a.jsonl", run="r1"), "20261209T030000Z-aaa")
        mine = self.run_file("m.jsonl", run="r3", timestamp="2026-12-11T03:00:00Z")
        rival = self.run_file("c.jsonl", run="r2", timestamp="2026-12-10T03:00:00Z")
        raced = []

        def rival_pushes_first():
            if not raced:
                raced.append(True)
                results_branch.publish(str(self.bare), "bench-results", rival, "20261210T030000Z-bbb")

        attempts = results_branch.publish(str(self.bare), "bench-results", mine, "20261211T030000Z-ccc",
                                          on_before_push=rival_pushes_first)
        self.assertEqual(attempts, 2)
        self.assertEqual(self.files(), ["report/index.html", "results/20261209T030000Z-aaa.jsonl",
                                        "results/20261210T030000Z-bbb.jsonl", "results/20261211T030000Z-ccc.jsonl"])
        self.assertEqual(len(self.commits()), 3)

    def test_two_runs_racing_to_create_the_branch_both_land(self):
        mine = self.run_file("m.jsonl", run="r2", timestamp="2026-12-10T03:00:00Z")
        rival = self.run_file("c.jsonl", run="r1", timestamp="2026-12-09T03:00:00Z")
        raced = []

        def rival_creates_it():
            if not raced:
                raced.append(True)
                results_branch.publish(str(self.bare), "bench-results", rival, "20261209T030000Z-aaa")

        attempts = results_branch.publish(str(self.bare), "bench-results", mine, "20261210T030000Z-bbb",
                                          on_before_push=rival_creates_it)
        self.assertEqual(attempts, 2)
        self.assertEqual(len(self.files()), 3)

    def test_a_push_that_keeps_losing_gives_up(self):
        path = self.run_file("a.jsonl", run="r0")
        counter = []

        def always_beaten():
            counter.append(1)
            results_branch.publish(str(self.bare), "bench-results", self.run_file(f"x{len(counter)}.jsonl", run=f"x{len(counter)}"),
                                   f"2026120{len(counter)}T030000Z-x")

        with self.assertRaises(results_branch.BranchError):
            results_branch.publish(str(self.bare), "bench-results", path, "20261220T030000Z-zzz", attempts=2,
                                   on_before_push=lambda: always_beaten() if len(counter) < 2 else None)

    def test_a_file_the_reader_would_refuse_is_not_published(self):
        bad = self.d / "bad.jsonl"
        bad.write_text("{not json\n", encoding="utf-8")
        with self.assertRaises(benchlib.BenchFormatError):
            results_branch.publish(str(self.bare), "bench-results", bad, "20261209T030000Z-aaa")
        out = subprocess.run(["git", "-C", str(self.bare), "branch", "--list"], capture_output=True, text=True, check=True)
        self.assertEqual(out.stdout.strip(), "")


if __name__ == "__main__":
    unittest.main(verbosity=1)
