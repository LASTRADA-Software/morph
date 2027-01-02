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
import sizes  # noqa: E402
import wasm_run  # noqa: E402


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
    def test_one_run_shows_values_spread_and_trust(self):
        page = report.render([record(n=5, median=10.0, p10=9.0, p90=13.0),
                              record(case="tight", n=5, median=10.0, p10=9.9, p90=10.1), count(8)], "t")
        self.assertIn("<svg", page)
        self.assertIn('data-status="wide"', page)  # (13 - 9) / 10 = 40% of the median
        self.assertIn('data-status="tight"', page)  # 2%
        self.assertIn('data-status="exact"', page)
        self.assertIn("40.0%", page)

    def test_the_report_never_compares(self):
        page = report.render([record(), count(8)], "t").split("<script")[0]
        for word in ("regression", "baseline run", "verdict", 'class="chip'):
            self.assertNotIn(word, page)

    def test_two_commits_are_refused(self):
        with self.assertRaises(ValueError):
            report.render([record(), record(run="r2", commit="b" * 12)], "t")
        with tempfile.TemporaryDirectory() as tmp:
            one, two = Path(tmp) / "a.jsonl", Path(tmp) / "b.jsonl"
            one.write_text(json.dumps(record()) + "\n", encoding="utf-8")
            two.write_text(json.dumps(record(run="r2", commit="b" * 12)) + "\n", encoding="utf-8")
            self.assertEqual(report.main([str(one), str(two), "-o", str(Path(tmp) / "r.html")]), 2)

    def test_parts_of_one_run_share_a_page(self):
        native = record(case="sort", n=5, value=1.0, median=1.0, min=0.8, p10=0.9, p90=1.1, max=1.2, params={"rows": 1000})
        wasm = record(case="sort", run="r-wasm", n=5, value=3.0, median=3.0, min=2.8, p10=2.9, p90=3.1, max=3.2,
                      params={"rows": 1000, "platform": "wasm"})
        page = report.render([native, wasm], "t")
        self.assertIn("Against native", page)
        self.assertIn("3.0×", page)

    def test_a_case_measured_at_several_sizes_gets_a_scaling_card(self):
        sizes = [record(value=v, median=v, p10=v, p90=v, params={"rows": n}) for n, v in ((1000, 1.0), (10000, 10.0), (100000, 100.0))]
        page = report.render(sizes, "t")
        self.assertIn('class="sblock"', page)
        self.assertIn("n^1.00", page)
        self.assertIn("linear", page)
        two_sizes = report.render(sizes[:2], "t")
        self.assertNotIn('class="sblock"', two_sizes)  # two points are a line, not a scaling

    def test_a_cost_per_item_that_grows_is_marked_poor(self):
        sizes = [record(metric="time per connection", value=v, median=v, p10=v, p90=v, params={"connections": n})
                 for n, v in ((10, 1.0), (100, 10.0), (1000, 100.0))]
        page = report.render(sizes, "t")
        self.assertIn("expected flat", page)
        self.assertIn("v-bad-text", page)
        per_run = [dict(r, metric="sources read per run") for r in sizes]
        self.assertNotIn("expected flat", report.render(per_run, "t"))  # one run reads every source

    def test_instructions_per_task_that_grow_with_threads_are_marked(self):
        sizes = [count(v, metric="instructions per task", unit="instructions", params={"threads": n})
                 for n, v in ((1, 1000.0), (2, 1400.0), (4, 2100.0), (8, 3300.0))]
        page = report.render(sizes, "t")
        self.assertIn("Cost by threads", page)
        self.assertIn("expected flat", page)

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

    def test_a_run_that_wrote_nothing_fails_unless_everything_was_skipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp)
            (build / run.MANIFEST.parent).mkdir(parents=True)
            quiet_one = self.fake_benchmark(build, "quiet", "pass\n")
            skipped_one = self.fake_benchmark(build, "skipped", "import sys; sys.exit(77)\n")
            env = dict(os.environ, MORPH_BENCH_COMMIT="c", MORPH_BENCH_HOST="h")
            quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env, check=False)
            out = build / "out.jsonl"

            def manifest(*entries):
                (build / run.MANIFEST).write_text(json.dumps({"benchmarks": [
                    {"name": name, "path": str(path), "args": []} for name, path in entries]}), encoding="utf-8")
            manifest(("quiet", quiet_one))
            self.assertEqual(subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "-o", str(out)], **quiet).returncode, 1)
            manifest(("skipped", skipped_one))
            self.assertEqual(subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "-o", str(out)], **quiet).returncode, 0)

    def test_a_missing_manifest_says_how_to_get_one(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run([sys.executable, str(HERE / "run.py"), tmp], capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 2)
            self.assertIn("MORPH_BUILD_BENCHMARKS", result.stderr)

    def valgrind_rig(self, tmp: str):
        """A build directory with one benchmark that registered valgrind arguments, one that did not, and a stand-in
        `valgrind` that drops its own options and runs the command that follows."""
        build = Path(tmp) / "build"
        (build / run.MANIFEST.parent).mkdir(parents=True)
        counted = self.fake_benchmark(build, "counted", """
            import json, os, sys
            rec = {"schema": 1, "suite": "s", "case": " ".join(sys.argv[1:]), "metric": "instructions per op",
                   "unit": "instructions", "kind": "count", "better": "lower", "value": 1, "n": 1,
                   "params": {"counter": "callgrind", "only": os.environ.get("MORPH_BENCH_INSTRUCTIONS_ONLY", ""),
                              "pattern": os.environ.get("MORPH_BENCH_CALLGRIND_OUT", "").endswith("cg.%p.out")},
                   "run": os.environ["MORPH_BENCH_RUN"], "commit": "c", "host": "h", "timestamp": "2026-12-09T10:00:00Z"}
            open(os.environ["MORPH_BENCH_OUT"], "a").write(json.dumps(rec) + "\\n")
        """)
        plain = self.fake_benchmark(build, "plain", "import sys; sys.exit(3)\n")
        manifest = {"benchmarks": [
            {"name": "a_counted", "path": str(counted), "args": ["[.benchmark]"], "valgrind_args": ["[instructions]"]},
            {"name": "b_plain", "path": str(plain), "args": []},
        ]}
        (build / run.MANIFEST).write_text(json.dumps(manifest), encoding="utf-8")
        bin_dir = Path(tmp) / "bin"
        bin_dir.mkdir()
        self.fake_benchmark(bin_dir, "valgrind", """
            import os, sys
            rest = [a for a in sys.argv[1:] if not a.startswith("--")]
            os.execv(rest[0], rest)
        """)
        return build, bin_dir

    def test_valgrind_runs_only_the_benchmarks_that_registered_arguments(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, bin_dir = self.valgrind_rig(tmp)
            out = build / "out.jsonl"
            env = dict(os.environ, PATH=f"{bin_dir}{os.pathsep}{os.environ['PATH']}")
            quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env, check=False)
            result = subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "--valgrind", "-o", str(out)], **quiet)
            self.assertEqual(result.returncode, 0)
            (record_,) = benchlib.load(out)
            self.assertEqual(record_["case"], "[instructions]")
            self.assertEqual(record_["params"]["only"], "1")
            self.assertTrue(record_["params"]["pattern"])
            listed = subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "--valgrind", "--list"],
                                    capture_output=True, text=True, env=env, check=False)
            self.assertEqual(listed.stdout.split(), ["a_counted", "[instructions]"])

    def test_valgrind_without_the_tool_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, _ = self.valgrind_rig(tmp)
            env = dict(os.environ, PATH=str(Path(tmp) / "empty"))
            result = subprocess.run([sys.executable, str(HERE / "run.py"), str(build), "--valgrind"],
                                    capture_output=True, text=True, env=env, check=False)
            self.assertEqual(result.returncode, 2)
            self.assertIn("valgrind", result.stderr)

    def test_the_valgrind_command_names_the_output_pattern(self):
        command = run.valgrind_command({"path": "/b/x", "valgrind_args": ["[instructions]"]}, "/t/cg.%p.out")
        self.assertEqual(command[0], "valgrind")
        self.assertIn("--tool=callgrind", command)
        self.assertIn("--instr-atstart=no", command)
        self.assertIn("--callgrind-out-file=/t/cg.%p.out", command)
        self.assertEqual(command[-2:], ["/b/x", "[instructions]"])


class DropParamTest(unittest.TestCase):
    def test_series_that_differ_only_in_a_dropped_param_pair_up(self):
        native = record(params={"rows": 1000}, median=10.0, value=10.0, p10=9.9, p90=10.1)
        wasm = record(params={"rows": 1000, "platform": "wasm"}, median=25.0, value=25.0, p10=24.0, p90=26.0)
        apart, _ = compare.compare([native], [wasm])
        self.assertIn("added", apart)
        together, gating = compare.compare(benchlib.without_params([native], ["platform"]),
                                           benchlib.without_params([wasm], ["platform"]))
        self.assertIn("slower", together)
        self.assertIn("+150.0%", together)
        self.assertEqual(gating, 0)

    def test_the_command_line_flag_pairs_the_series(self):
        native = record(params={"rows": 1000})
        wasm = record(params={"rows": 1000, "platform": "wasm"}, run="r2")
        with tempfile.TemporaryDirectory() as tmp:
            a = write_jsonl(Path(tmp), "a.jsonl", [native])
            b = write_jsonl(Path(tmp), "b.jsonl", [wasm])
            apart = subprocess.run([sys.executable, str(HERE / "compare.py"), str(a), str(b)], capture_output=True, text=True, check=False)
            paired = subprocess.run([sys.executable, str(HERE / "compare.py"), str(a), str(b), "--drop-param", "platform"],
                                    capture_output=True, text=True, check=False)
        self.assertIn("2 series", apart.stdout)
        self.assertIn("1 series", paired.stdout)

    def test_dropping_the_last_param_leaves_a_record_with_none(self):
        (only,) = benchlib.without_params([record(params={"platform": "wasm"})], ["platform"])
        self.assertNotIn("params", only)


class RunCommandTest(unittest.TestCase):
    def test_a_native_benchmark_runs_directly(self):
        self.assertEqual(run.command_for({"path": "/b/morph_bench", "args": ["[.benchmark]"]}),
                         ["/b/morph_bench", "[.benchmark]"])

    def test_a_webassembly_benchmark_runs_under_node(self):
        self.assertEqual(run.command_for({"path": "/b/morph_bench_table.js", "args": ["[.benchmark]"]}),
                         ["node", "/b/morph_bench_table.js", "[.benchmark]"])


class MakeRecordTest(unittest.TestCase):
    def test_a_made_record_passes_the_loader_and_keeps_its_tolerance(self):
        stamp = benchlib.stamp_fields("run-1", "abc", host="h")
        made = benchlib.make_record("size", "x.wasm", "bytes", "bytes", "size", 12.0, stamp,
                                    params={"platform": "wasm"}, tolerance=0.02)
        with tempfile.TemporaryDirectory() as tmp:
            path = write_jsonl(Path(tmp), "r.jsonl", [made])
            (loaded,) = benchlib.load(path)
        self.assertEqual((loaded["run"], loaded["commit"], loaded["host"], loaded["tolerance"]), ("run-1", "abc", "h", 0.02))
        self.assertEqual(loaded["params"], {"platform": "wasm"})

    def test_a_build_type_is_stamped_only_when_given(self):
        self.assertNotIn("build_type", benchlib.stamp_fields("r", "c"))
        self.assertEqual(benchlib.stamp_fields("r", "c", build_type="MinSizeRel")["build_type"], "MinSizeRel")


class SizesTest(unittest.TestCase):
    def stamp(self):
        return benchlib.stamp_fields("run-1", "abc", host="h", build_type="Release")

    def test_a_wasm_tree_gives_one_record_per_module_and_ignores_cmake_scratch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tests" / "qt_quick" / "wasm").mkdir(parents=True)
            (root / "CMakeFiles" / "CMakeScratch").mkdir(parents=True)
            (root / "tests" / "qt_quick" / "wasm" / "u8_scrolls.wasm").write_bytes(b"x" * 1234)
            (root / "CMakeFiles" / "CMakeScratch" / "try.wasm").write_bytes(b"y")
            records = sizes.records_for([], [root], self.stamp())
        self.assertEqual([(r["case"], r["value"]) for r in records], [("u8_scrolls.wasm", 1234.0)])
        (record,) = records
        self.assertEqual((record["kind"], record["unit"], record["better"], record["params"]),
                         ("size", "bytes", "lower", {"platform": "wasm"}))
        self.assertEqual(record["tolerance"], sizes.TOLERANCE)

    def test_the_native_library_is_found_and_measured(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "libmorph.a").write_bytes(b"z" * 99)
            (record,) = sizes.records_for([root], [], self.stamp())
        self.assertEqual((record["value"], record["params"]), (99.0, {"platform": "native"}))

    def test_a_tree_with_nothing_to_measure_is_an_error_and_not_an_empty_answer(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(FileNotFoundError):
                sizes.records_for([Path(tmp)], [], self.stamp())
            with self.assertRaises(FileNotFoundError):
                sizes.records_for([], [Path(tmp)], self.stamp())

    def test_the_tolerance_separates_a_rebuild_from_a_new_dependency(self):
        def at(value):
            return sizes.size_record("m.wasm", value, self.stamp())
        self.assertEqual(benchlib.judge(at(1_000_000), at(1_010_000)).status, "within")
        regression = benchlib.judge(at(1_000_000), at(1_050_000))
        self.assertEqual(regression.status, "regression")
        self.assertTrue(regression.gates)
        self.assertEqual(benchlib.judge(at(1_000_000), at(900_000)).status, "improvement")

    def test_the_command_line_writes_the_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a.wasm").write_bytes(b"1" * 7)
            out = root / "sizes.jsonl"
            result = subprocess.run([sys.executable, str(HERE / "sizes.py"), "-o", str(out), "--wasm-build", str(root)],
                                    capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual([r["value"] for r in benchlib.load(out)], [7.0])
            missing = subprocess.run([sys.executable, str(HERE / "sizes.py"), "-o", str(out), "--native-build", str(root)],
                                     capture_output=True, text=True, check=False)
            self.assertEqual(missing.returncode, 1)


class WasmConsoleTest(unittest.TestCase):
    LINE = json.dumps({"schema": 1, "suite": "qt-quick-wasm", "case": "c", "metric": "mount", "value": 3.0})

    def test_records_are_taken_from_json_lines_and_other_text_is_ignored(self):
        out = wasm_run.parse_console(["mounted rows=2000 ms=12", self.LINE, "frame ms=16", "{not json", "done"])
        self.assertEqual(len(out.records), 1)
        self.assertEqual(out.records[0]["metric"], "mount")
        self.assertTrue(out.done)
        self.assertEqual(out.failures, [])

    def test_json_that_is_not_a_schema_1_record_is_not_a_record(self):
        other = ['{"schema": 2, "suite": "x"}', '{"hello": 1}', "[1, 2]", '{"schema": 1}']
        self.assertEqual(wasm_run.parse_console(other).records, [])

    def test_a_failed_line_is_reported_and_done_is_matched_whole(self):
        out = wasm_run.parse_console(["failed: no flick", "not done yet", "done soon"])
        self.assertEqual(out.failures, ["failed: no flick"])
        self.assertFalse(out.done)

    def test_the_run_stamp_overwrites_what_the_page_wrote(self):
        page = json.loads(self.LINE) | {"run": "adhoc", "commit": "unknown", "host": "?"}
        (stamped,) = wasm_run.stamped([page], benchlib.stamp_fields("r9", "c9", host="ci"))
        self.assertEqual((stamped["run"], stamped["commit"], stamped["host"]), ("r9", "c9", "ci"))
        self.assertEqual(stamped["metric"], "mount")

    def test_a_page_that_printed_nothing_fails(self):
        self.assertIn("no benchmark record", wasm_run.verdict("p", wasm_run.parse_console(["done"])))
        self.assertIn("no benchmark record", wasm_run.verdict("p", wasm_run.parse_console([])))

    def test_a_page_that_never_finished_or_that_failed_fails(self):
        self.assertIn("done", wasm_run.verdict("p", wasm_run.parse_console([self.LINE])))
        self.assertIn("failed: x", wasm_run.verdict("p", wasm_run.parse_console([self.LINE, "failed: x", "done"])))

    def test_a_page_with_records_that_finished_passes(self):
        self.assertIsNone(wasm_run.verdict("p", wasm_run.parse_console([self.LINE, "done"])))

    def test_a_missing_page_is_refused_before_a_browser_starts(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run([sys.executable, str(HERE / "wasm_run.py"), tmp, "-o", str(Path(tmp) / "o.jsonl")],
                                    capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 2)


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


class CiBenchTest(unittest.TestCase):
    """scripts/ci_bench.sh over a stub tree: a `cmake` and a `run.py` that log how they were called."""

    def run_script(self, d: Path, *args: str, failing_leg: str = "") -> tuple[int, list[str]]:
        (d / "scripts" / "bench").mkdir(parents=True)
        (d / "scripts" / "bench" / "run.py").write_text(
            "import os, sys\n"
            "if '--list' in sys.argv:\n"
            "    print('bench_a [.benchmark]')\n"
            "    print('bench_b')\n"
            "    sys.exit(0)\n"
            "leg = 'valgrind' if '--valgrind' in sys.argv else 'plain'\n"
            "open('calls', 'a').write(leg + '\\n')\n"
            "sys.exit(leg == os.environ['FAILING_LEG'])\n", encoding="utf-8")
        cmake = d / "bin" / "cmake"
        cmake.parent.mkdir()
        cmake.write_text(
            '#!/bin/sh\n'
            'stale=""; [ -e build/bench/CMakeCache.txt ] && stale=" stale"\n'
            'echo "cmake $*$stale" >> calls\n', encoding="utf-8")
        cmake.chmod(0o755)
        cache = d / "build" / "bench" / "CMakeCache.txt"
        cache.parent.mkdir(parents=True)
        cache.write_text("", encoding="utf-8")
        env = {**os.environ, "PATH": f"{cmake.parent}:{os.environ['PATH']}", "CLANG_VERSION": "22", "IN_IMAGE": "",
               "FAILING_LEG": failing_leg}
        out = subprocess.run(["bash", str(HERE.parent / "ci_bench.sh"), *args], cwd=d, env=env,
                             capture_output=True, text=True, check=False)
        calls = d / "calls"
        return out.returncode, calls.read_text(encoding="utf-8").splitlines() if calls.exists() else []

    def test_build_starts_from_an_empty_directory_and_builds_the_manifests_targets(self):
        with tempfile.TemporaryDirectory() as tmp:
            status, calls = self.run_script(Path(tmp), "build")
            self.assertEqual(status, 0)
            self.assertEqual(len(calls), 2)
            self.assertIn("--preset bench", calls[0])
            self.assertNotIn("stale", calls[0])
            self.assertTrue(calls[1].endswith("--target bench_a bench_b"), calls[1])

    def test_a_failed_leg_fails_the_run_and_does_not_stop_the_other(self):
        for failing, expected in (("", 0), ("plain", 1), ("valgrind", 1)):
            with self.subTest(failing=failing), tempfile.TemporaryDirectory() as tmp:
                status, calls = self.run_script(Path(tmp), "run", "out.jsonl", failing_leg=failing)
                self.assertEqual(status, expected)
                self.assertEqual(calls, ["plain", "valgrind"])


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

    def test_the_report_shows_only_the_newest_run(self):
        for day in (1, 2, 3):
            path = self.run_file(f"r{day}.jsonl", run=f"run{day}", commit=f"{day}" * 12,
                                 timestamp=f"2026-12-0{day}T03:00:00Z")
            results_branch.publish(str(self.bare), "bench-results", path, f"2026120{day}T030000Z-c{day}")
        html = subprocess.run(["git", "-C", str(self.bare), "show", "bench-results:report/index.html"],
                              capture_output=True, text=True, check=True).stdout
        self.assertIn("333333333333", html)
        self.assertNotIn("2222222", html)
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

    def test_wasm_runs_are_kept_apart_from_the_native_ones(self):
        wasm = results_branch.PLATFORMS["wasm"]
        native = self.run_file("n.jsonl", run="r1", commit="a" * 12)
        table = self.run_file("t.jsonl", run="r2", commit="b" * 12, params={"platform": "wasm"})
        sizes_part = write_jsonl(self.d, "s.jsonl", [count(5, suite="size", run="r3", commit="b" * 12)])
        results_branch.publish(str(self.bare), "bench-results", native, "20261209T030000Z-aaa")
        # Newer than the native run, so a reader that mixed the two would return it as the native baseline.
        results_branch.publish(str(self.bare), "bench-results", [table, sizes_part], "20261210T030000Z-bbb",
                               platform=wasm)
        self.assertEqual(self.files(), ["report/index.html", "report/wasm.html", "results/20261209T030000Z-aaa.jsonl",
                                        "wasm/20261210T030000Z-bbb.jsonl"])
        out = self.d / "base.jsonl"
        self.assertEqual(results_branch.fetch_latest(str(self.bare), "bench-results", out), "20261209T030000Z-aaa.jsonl")
        self.assertEqual(out.read_text(encoding="utf-8"), native.read_text(encoding="utf-8"))
        self.assertEqual(results_branch.fetch_latest(str(self.bare), "bench-results", out, wasm),
                         "20261210T030000Z-bbb.jsonl")
        self.assertEqual(len(benchlib.load(out)), 3)
        show = ["git", "-C", str(self.bare), "show"]
        index = subprocess.run([*show, "bench-results:report/index.html"], capture_output=True, text=True, check=True)
        self.assertIn("a" * 12, index.stdout)
        self.assertNotIn("b" * 12, index.stdout)

    def test_a_branch_with_native_runs_alone_has_no_wasm_result(self):
        results_branch.publish(str(self.bare), "bench-results", self.run_file("n.jsonl"), "20261209T030000Z-aaa")
        out = self.d / "base.jsonl"
        self.assertIsNone(results_branch.fetch_latest(str(self.bare), "bench-results", out,
                                                      results_branch.PLATFORMS["wasm"]))
        self.assertFalse(out.exists())

    def test_parts_without_a_final_newline_stay_separate_records(self):
        first = self.run_file("a.jsonl")
        first.write_text(first.read_text(encoding="utf-8").rstrip("\n"), encoding="utf-8")
        self.assertEqual(len(results_branch.read_run([first, self.run_file("b.jsonl")]).splitlines()), 4)

    def test_parts_of_two_commits_are_not_published(self):
        parts = [self.run_file("a.jsonl", commit="a" * 12), self.run_file("b.jsonl", commit="b" * 12)]
        with self.assertRaises(benchlib.BenchFormatError):
            results_branch.publish(str(self.bare), "bench-results", parts, "20261209T030000Z-aaa")

    def test_a_file_the_reader_would_refuse_is_not_published(self):
        bad = self.d / "bad.jsonl"
        bad.write_text("{not json\n", encoding="utf-8")
        with self.assertRaises(benchlib.BenchFormatError):
            results_branch.publish(str(self.bare), "bench-results", bad, "20261209T030000Z-aaa")
        out = subprocess.run(["git", "-C", str(self.bare), "branch", "--list"], capture_output=True, text=True, check=True)
        self.assertEqual(out.stdout.strip(), "")


if __name__ == "__main__":
    unittest.main(verbosity=1)
