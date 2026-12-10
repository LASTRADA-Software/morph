#!/usr/bin/env python3
"""Run the Qt for WebAssembly benchmark pages in a headless browser and collect their records.

    wasm_run.py BUILD_DIR -o results.jsonl [--page NAME ...] [--timeout SECONDS] [--build-type TYPE]

Each page is an executable of tests/qt_quick/wasm built by a Qt for WebAssembly tree. It writes one schema-1
JSON object per metric to the browser console (the harness's `MORPH_BENCH_OUT=-` sink), a line `done` when it has
finished and a line starting `failed:` when a guard of its own tripped. This script serves BUILD_DIR over HTTP,
opens each page in Chromium through Playwright, reads the console, stamps the records with the run's id, commit and
host, and writes them.

A page that prints no record, that reports `failed:`, or that does not reach `done` within the timeout makes the exit
status 1: a benchmark that measured nothing must not pass. Wall time never fails a run. See docs/spec/benchmarks.md
("WebAssembly").
"""

from __future__ import annotations

import argparse
import functools
import http.server
import json
import sys
import threading
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402
import run  # noqa: E402

DEFAULT_PAGES = ("wide_rows_baseline", "u8_scrolls")
PAGE_DIRECTORY = Path("tests") / "qt_quick" / "wasm"

# Software WebGL: a headless machine has no GPU, and Qt's WebAssembly platform composites through WebGL.
BROWSER_ARGS = ["--use-angle=swiftshader", "--enable-unsafe-swiftshader", "--ignore-gpu-blocklist"]


@dataclass
class PageOutput:
    """What one page printed: its records, the lines that report a failure, and whether it said `done`."""

    records: list[dict] = field(default_factory=list)
    failures: list[str] = field(default_factory=list)
    done: bool = False


def parse_console(lines: list[str]) -> PageOutput:
    """Sort a page's console lines into records, failures and the end marker.

    A record is a line holding a JSON object with `schema` 1 and a `suite`. Any other line, including one that
    starts with a brace but is not JSON, is the page's ordinary text and is ignored.
    """
    out = PageOutput()
    for line in lines:
        text = line.strip()
        if text.startswith("{"):
            try:
                value = json.loads(text)
            except json.JSONDecodeError:
                continue
            if isinstance(value, dict) and value.get("schema") == benchlib.SCHEMA and "suite" in value:
                out.records.append(value)
        elif text.startswith("failed:"):
            out.failures.append(text)
        elif text == "done":
            out.done = True
    return out


def stamped(records: list[dict], stamp: dict) -> list[dict]:
    """The records with the run's stamp written over whatever the page stamped itself."""
    return [{**record, **stamp} for record in records]


def verdict(page: str, output: PageOutput) -> str | None:
    """Why a page's run must fail the job, or None when it produced records and finished cleanly."""
    if output.failures:
        return f"{page}: {output.failures[0]}"
    if not output.records:
        return f"{page}: printed no benchmark record (a page that measures nothing is a failure)"
    if not output.done:
        return f"{page}: did not reach `done`"
    return None


class _QuietHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, ".wasm": "application/wasm",
                      ".js": "text/javascript"}

    def log_message(self, format, *args):  # noqa: A002
        pass


def serve(directory: Path) -> tuple[http.server.ThreadingHTTPServer, int]:
    handler = functools.partial(_QuietHandler, directory=str(directory))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, server.server_address[1]


def run_page(browser, url: str, timeout_s: float, echo: bool = False) -> PageOutput:
    """Open `url`, collect console lines until the page says `done` or `failed:`, or the timeout passes."""
    lines: list[str] = []
    finished = threading.Event()

    def on_console(message) -> None:
        lines.append(message.text)
        if echo:
            print(f"   | {message.text}", flush=True)
        text = message.text.strip()
        if text == "done" or text.startswith("failed:"):
            finished.set()

    page = browser.new_page(viewport={"width": 1280, "height": 800})
    page.on("console", on_console)
    page.on("pageerror", lambda error: lines.append(f"failed: page error: {error}"))
    page.goto(url)
    waited = 0.0
    while not finished.is_set() and waited < timeout_s:
        page.wait_for_timeout(250)
        waited += 0.25
    page.close()
    return parse_console(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build_dir", type=Path, help="a Qt for WebAssembly build tree")
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--page", action="append", help=f"a page to run (default: {', '.join(DEFAULT_PAGES)})")
    parser.add_argument("--timeout", type=float, default=600, help="per-page timeout in seconds")
    parser.add_argument("--build-type", default="", help="stamped on the records (the pages cannot know it)")
    parser.add_argument("--echo", action="store_true", help="print every console line of the pages")
    parser.add_argument("--append", action="store_true")
    args = parser.parse_args(argv)
    pages = args.page or list(DEFAULT_PAGES)

    missing = [p for p in pages if not (args.build_dir / PAGE_DIRECTORY / f"{p}.html").is_file()]
    if missing:
        print(f"wasm_run.py: no {PAGE_DIRECTORY}/<page>.html for {', '.join(missing)} in {args.build_dir}",
              file=sys.stderr)
        return 2
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("wasm_run.py: needs Playwright (`pip install playwright && playwright install chromium`)",
              file=sys.stderr)
        return 2

    stamp = benchlib.stamp_fields(benchlib.new_run_id(), run.checkout_commit(Path(__file__).resolve().parent),
                                  build_type=args.build_type)
    server, port = serve(args.build_dir)
    all_records: list[dict] = []
    problems: list[str] = []
    try:
        with sync_playwright() as playwright:
            browser = playwright.chromium.launch(args=BROWSER_ARGS)
            print(f"browser: chromium {browser.version}")
            for name in pages:
                url = f"http://127.0.0.1:{port}/{PAGE_DIRECTORY.as_posix()}/{name}.html"
                print(f"── {name}", flush=True)
                output = run_page(browser, url, args.timeout, args.echo)
                problem = verdict(name, output)
                print(f"   {len(output.records)} records" + (f"; FAILED: {problem}" if problem else "; ok"),
                      flush=True)
                if problem:
                    problems.append(problem)
                all_records.extend(stamped(output.records, stamp))
            browser.close()
    finally:
        server.shutdown()

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with open(args.output, "a" if args.append else "w", encoding="utf-8") as stream:
        for record in all_records:
            stream.write(json.dumps(record) + "\n")
    try:
        benchlib.load(args.output)
    except benchlib.BenchFormatError as error:
        print(f"wasm_run.py: a page wrote an invalid record: {error}", file=sys.stderr)
        return 1
    print(f"run {stamp['run']}: {len(all_records)} records -> {args.output}")
    for problem in problems:
        print(f"FAILED {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
