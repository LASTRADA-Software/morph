#!/usr/bin/env python3
"""Render benchmark result files as one self-contained HTML page.

    report.py RESULTS.jsonl [MORE.jsonl ...] -o report.html [--title TEXT]

Every run found in the inputs is shown, oldest first by timestamp. With one
run the page shows each series' value and spread; with two the first is the
baseline and each row adds the change and its verdict; with three or more each
row adds a trend across the runs. The page makes no network requests. See
docs/spec/benchmarks.md.
"""

from __future__ import annotations

import argparse
import html
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402

BAR_WIDTH = 236
SPARK_WIDTH = 120
SPARK_HEIGHT = 30

STATUS_CLASS = {
    "regression": "bad",
    "slower": "warn",
    "improvement": "good",
    "faster": "good",
    "noise": "neutral",
    "single": "neutral",
    "within": "neutral",
    "same": "neutral",
    "added": "info",
    "removed": "info",
}
STATUS_ICON = {"bad": "▲", "warn": "▲", "good": "▼", "neutral": "≈", "info": "•"}

CSS = """
.viz-root {
  color-scheme: light;
  --surface-0: #f6f6f4; --surface-1: #ffffff; --surface-2: #f0f0ee;
  --rule: #e4e4e0; --rule-strong: #cfcfca;
  --text-primary: #191919; --text-secondary: #5f5f5c; --text-tertiary: #8a8a86;
  --series-1: #257de0; --series-1-soft: #cce3fd; --baseline: #9a9a95; --baseline-soft: #e2e2de;
  --good: #0a7d1d; --good-bg: #e3f4e5; --warn: #a85200; --warn-bg: #fdeedd;
  --bad: #c42b2c; --bad-bg: #fbe4e4; --neutral: #5f5f5c; --neutral-bg: #efefec;
  --info: #1b64be; --info-bg: #e3eefb; --gate: #c42b2c;
}
@media (prefers-color-scheme: dark) {
  :root:where(:not([data-theme="light"])) .viz-root {
    color-scheme: dark;
    --surface-0: #121212; --surface-1: #191919; --surface-2: #222222;
    --rule: #2c2c2c; --rule-strong: #3a3a3a;
    --text-primary: #efefef; --text-secondary: #a8a8a8; --text-tertiary: #7c7c7c;
    --series-1: #338ced; --series-1-soft: #1d3b5e; --baseline: #7c7c7c; --baseline-soft: #333333;
    --good: #3ccf55; --good-bg: #16301a; --warn: #f0a050; --warn-bg: #3a2814;
    --bad: #f06b6c; --bad-bg: #3d1a1a; --neutral: #a8a8a8; --neutral-bg: #2a2a2a;
    --info: #6aabf1; --info-bg: #182a40; --gate: #f06b6c;
  }
}
:root[data-theme="dark"] .viz-root {
  color-scheme: dark;
  --surface-0: #121212; --surface-1: #191919; --surface-2: #222222;
  --rule: #2c2c2c; --rule-strong: #3a3a3a;
  --text-primary: #efefef; --text-secondary: #a8a8a8; --text-tertiary: #7c7c7c;
  --series-1: #338ced; --series-1-soft: #1d3b5e; --baseline: #7c7c7c; --baseline-soft: #333333;
  --good: #3ccf55; --good-bg: #16301a; --warn: #f0a050; --warn-bg: #3a2814;
  --bad: #f06b6c; --bad-bg: #3d1a1a; --neutral: #a8a8a8; --neutral-bg: #2a2a2a;
  --info: #6aabf1; --info-bg: #182a40; --gate: #f06b6c;
}
* { box-sizing: border-box; }
html, body { margin: 0; }
body.viz-root {
  background: var(--surface-0); color: var(--text-primary);
  font: 14px/1.45 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  font-variant-numeric: tabular-nums;
}
main { max-width: 1400px; margin: 0 auto; padding: 32px 24px 64px; }
header.top { display: flex; gap: 16px; align-items: flex-start; justify-content: space-between; flex-wrap: wrap; }
h1 { font-size: 22px; font-weight: 650; margin: 0 0 4px; letter-spacing: -0.01em; }
h2 { font-size: 16px; font-weight: 650; margin: 0; }
.sub { color: var(--text-secondary); margin: 0; }
.mono { font-family: ui-monospace, "SF Mono", Menlo, Consolas, monospace; font-size: 12.5px; }
button.theme {
  border: 1px solid var(--rule-strong); background: var(--surface-1); color: var(--text-secondary);
  border-radius: 8px; padding: 6px 10px; font: inherit; cursor: pointer;
}
.runs { margin: 20px 0 0; display: grid; gap: 8px; grid-template-columns: repeat(auto-fill, minmax(260px, 1fr)); }
.run-card {
  background: var(--surface-1); border: 1px solid var(--rule); border-radius: 10px; padding: 10px 12px;
  display: grid; grid-template-columns: auto 1fr; gap: 2px 10px; align-items: baseline;
}
.run-card .swatch { width: 10px; height: 10px; border-radius: 3px; display: inline-block; margin-right: 6px; }
.run-card .role { color: var(--text-tertiary); font-size: 12px; text-transform: uppercase; letter-spacing: .04em; grid-column: 1 / -1; }
.run-card dt { color: var(--text-tertiary); font-size: 12px; }
.run-card dd { margin: 0; font-size: 12.5px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.tiles { display: grid; gap: 10px; grid-template-columns: repeat(auto-fill, minmax(150px, 1fr)); margin: 20px 0 8px; }
.tile { background: var(--surface-1); border: 1px solid var(--rule); border-radius: 10px; padding: 12px 14px; }
.tile .k { color: var(--text-secondary); font-size: 12px; }
.tile .v { font-size: 26px; font-weight: 650; letter-spacing: -0.02em; margin-top: 2px; }
.tile .v .icon { font-size: 14px; margin-right: 4px; vertical-align: 3px; }
.tile.bad .v { color: var(--bad); } .tile.warn .v { color: var(--warn); } .tile.good .v { color: var(--good); }
.controls {
  position: sticky; top: 0; z-index: 5; display: flex; gap: 10px; align-items: center; flex-wrap: wrap;
  padding: 12px 0; margin: 12px 0 4px; background: var(--surface-0); border-bottom: 1px solid var(--rule);
}
.controls input[type=search], .controls select {
  font: inherit; color: var(--text-primary); background: var(--surface-1);
  border: 1px solid var(--rule-strong); border-radius: 8px; padding: 6px 10px;
}
.controls input[type=search] { min-width: 260px; flex: 1 1 260px; max-width: 420px; }
.controls label { color: var(--text-secondary); display: inline-flex; gap: 6px; align-items: center; cursor: pointer; }
.controls .count { margin-left: auto; color: var(--text-tertiary); font-size: 12.5px; }
.legend { display: flex; gap: 16px; flex-wrap: wrap; color: var(--text-secondary); font-size: 12.5px; margin: 10px 0 0; align-items: center; }
.legend svg { vertical-align: middle; margin-right: 6px; }
section.suite { margin-top: 26px; background: var(--surface-1); border: 1px solid var(--rule); border-radius: 12px; overflow: hidden; }
section.suite > header { display: flex; gap: 12px; align-items: baseline; padding: 14px 16px; border-bottom: 1px solid var(--rule); }
section.suite > header .meta { color: var(--text-tertiary); font-size: 12.5px; }
.table-wrap { overflow-x: auto; }
table { width: 100%; border-collapse: collapse; table-layout: fixed; min-width: 1060px; }
th, td { padding: 8px 12px; text-align: left; vertical-align: middle; border-bottom: 1px solid var(--rule); }
tr:last-child td { border-bottom: 0; }
th { font-size: 12px; font-weight: 600; color: var(--text-secondary); background: var(--surface-2); white-space: nowrap; }
th.num, td.num { text-align: right; white-space: nowrap; }
td.case { overflow-wrap: anywhere; }
col.c-metric { width: 170px; } col.c-val { width: 118px; } col.c-change { width: 72px; }
col.c-verdict { width: 122px; } col.c-spread { width: 262px; } col.c-trend { width: 144px; } col.c-n { width: 48px; }
.tip table { table-layout: auto; min-width: 0; }
td.case .name { font-weight: 550; }
td.case .params { color: var(--text-tertiary); font-size: 12px; }
td.metric { color: var(--text-secondary); overflow-wrap: anywhere; }
td.metric .unit { color: var(--text-tertiary); }
td.n { color: var(--text-tertiary); }
tbody tr:hover td { background: var(--surface-2); }
.chip {
  display: inline-flex; gap: 5px; align-items: center; border-radius: 999px; padding: 2px 9px;
  font-size: 12px; font-weight: 600; white-space: nowrap;
}
.chip.bad { color: var(--bad); background: var(--bad-bg); }
.chip.warn { color: var(--warn); background: var(--warn-bg); }
.chip.good { color: var(--good); background: var(--good-bg); }
.chip.neutral { color: var(--neutral); background: var(--neutral-bg); }
.chip.info { color: var(--info); background: var(--info-bg); }
.delta.bad { color: var(--bad); } .delta.warn { color: var(--warn); } .delta.good { color: var(--good); }
.delta.neutral, .delta.info { color: var(--text-tertiary); }
svg .whisker { stroke: var(--rule-strong); stroke-width: 1; }
svg .iqr-new { fill: var(--series-1); }
svg .iqr-old { fill: var(--baseline); }
svg .tick { stroke: var(--surface-1); stroke-width: 2; }
svg .axis-label { fill: var(--text-tertiary); font-size: 10px; }
svg .dot-new { fill: var(--series-1); stroke: var(--surface-1); stroke-width: 2; }
svg .dot-old { fill: var(--baseline); stroke: var(--surface-1); stroke-width: 2; }
svg .axis { stroke: var(--rule); stroke-width: 1; }
svg .gate { stroke: var(--gate); stroke-width: 1.5; }
svg .gate-far { fill: var(--gate); }
svg .spark-band { fill: var(--series-1-soft); }
svg .spark-line { fill: none; stroke: var(--series-1); stroke-width: 2; stroke-linejoin: round; stroke-linecap: round; }
svg .spark-end { fill: var(--series-1); stroke: var(--surface-1); stroke-width: 2; }
svg .hit { fill: transparent; cursor: default; }
.tip {
  position: fixed; pointer-events: none; z-index: 20; min-width: 180px; max-width: 320px;
  background: var(--surface-1); color: var(--text-primary); border: 1px solid var(--rule-strong);
  border-radius: 10px; padding: 10px 12px; font-size: 12.5px; box-shadow: 0 6px 24px rgba(0,0,0,.14);
  opacity: 0; transition: opacity .08s;
}
.tip.on { opacity: 1; }
.tip .t { font-weight: 650; margin-bottom: 6px; }
.tip table { width: auto; }
.tip td { padding: 1px 10px 1px 0; border: 0; background: none !important; }
.tip td.k { color: var(--text-secondary); }
.tip .run-h { color: var(--text-tertiary); font-size: 11.5px; text-transform: uppercase; letter-spacing: .04em; padding-top: 4px; }
.empty { padding: 40px; text-align: center; color: var(--text-tertiary); }
footer { margin-top: 28px; color: var(--text-tertiary); font-size: 12.5px; }
.hidden { display: none !important; }
@media (forced-colors: active) { .chip { border: 1px solid CanvasText; } }
"""

SCRIPT = """
(() => {
  const root = document.documentElement;
  const button = document.querySelector('button.theme');
  const dark = () => root.dataset.theme ? root.dataset.theme === 'dark'
                                        : matchMedia('(prefers-color-scheme: dark)').matches;
  const paint = () => { button.textContent = dark() ? '☀ Light' : '☾ Dark'; };
  button.addEventListener('click', () => { root.dataset.theme = dark() ? 'light' : 'dark'; paint(); });
  paint();

  const tip = document.querySelector('.tip');
  const tips = JSON.parse(document.getElementById('tips').textContent);
  const place = (e) => {
    const pad = 14, w = tip.offsetWidth, h = tip.offsetHeight;
    let x = e.clientX + pad, y = e.clientY + pad;
    if (x + w > innerWidth - 8) x = e.clientX - w - pad;
    if (y + h > innerHeight - 8) y = e.clientY - h - pad;
    tip.style.left = x + 'px'; tip.style.top = y + 'px';
  };
  document.addEventListener('pointerover', (e) => {
    const el = e.target.closest('[data-tip]');
    if (!el) return;
    tip.innerHTML = tips[el.dataset.tip];
    tip.classList.add('on'); place(e);
  });
  document.addEventListener('pointermove', (e) => { if (tip.classList.contains('on')) place(e); });
  document.addEventListener('pointerout', (e) => {
    const el = e.target.closest('[data-tip]');
    if (el && !el.contains(e.relatedTarget)) tip.classList.remove('on');
  });

  const search = document.getElementById('q');
  const suite = document.getElementById('suite');
  const changed = document.getElementById('changed');
  const counter = document.querySelector('.controls .count');
  const rows = [...document.querySelectorAll('tr[data-row]')];
  const apply = () => {
    const words = search.value.toLowerCase().split(/\\s+/).filter(Boolean);
    let shown = 0;
    for (const row of rows) {
      const ok = (!suite.value || row.dataset.suite === suite.value)
              && (!changed || !changed.checked || row.dataset.changed === '1')
              && words.every((w) => row.dataset.text.includes(w));
      row.classList.toggle('hidden', !ok);
      shown += ok;
    }
    for (const section of document.querySelectorAll('section.suite')) {
      section.classList.toggle('hidden', !section.querySelector('tr[data-row]:not(.hidden)'));
    }
    counter.textContent = shown + ' of ' + rows.length + ' series';
  };
  for (const el of [search, suite, changed]) if (el) el.addEventListener('input', apply);
  apply();
})();
"""


def esc(text) -> str:
    return html.escape(str(text), quote=True)


def fmt(value, unit: str, kind: str = "time") -> str:
    return benchlib.format_value(value, unit, compact=kind in ("time", "rate"))


class Tips:
    """Tooltip bodies, stored once as JSON and referenced by index from the marks."""

    def __init__(self) -> None:
        self.items: list[str] = []

    def add(self, body: str) -> int:
        self.items.append(body)
        return len(self.items) - 1

    def json(self) -> str:
        # `</` would close the <script> element that carries the JSON.
        return json.dumps(self.items).replace("</", "<\\/")


def stats_rows(record: dict) -> str:
    unit = record["unit"]
    if record.get("n", 1) <= 1 or "median" not in record:
        return f"<tr><td class=k>value</td><td>{esc(fmt(record['value'], unit))}</td></tr>"
    cells = [("median", record["median"]), ("p10 – p90", None), ("min – max", None), ("mean", record.get("mean"))]
    rows = []
    for key, value in cells:
        if key == "p10 – p90":
            text = f"{fmt(record['p10'], unit)} – {fmt(record['p90'], unit)}"
        elif key == "min – max":
            text = f"{fmt(record['min'], unit)} – {fmt(record['max'], unit)}"
        elif value is None:
            continue
        else:
            text = fmt(value, unit)
        rows.append(f"<tr><td class=k>{key}</td><td>{esc(text)}</td></tr>")
    if "stddev" in record:
        rows.append(f"<tr><td class=k>stddev</td><td>{esc(fmt(record['stddev'], unit))}</td></tr>")
    rows.append(f"<tr><td class=k>samples</td><td>{record['n']}</td></tr>")
    return "".join(rows)


def range_bar(old: dict | None, new: dict | None, tips: Tips, title: str, old_label: str, new_label: str) -> str:
    """Min–max whisker, p10–p90 bar and median mark for each side, on an axis zoomed to the row's own range."""
    records = [r for r in (old, new) if r]
    unit = (new or old)["unit"]
    gate = (new or old).get("gate", {})
    values = [float(v) for r in records for v in (r.get("min", r["value"]), r.get("max", r["value"]), r["value"])]
    data_low, data_high = min(values), max(values)
    reach = max(data_high - data_low, abs(data_high) * 0.05, 1e-12)
    # A gate within reach of the data is drawn on the axis; one far beyond it
    # would squash every mark into one edge, so it becomes an edge marker.
    near_gates = {k: float(v) for k, v in gate.items() if data_low - reach <= float(v) <= data_high + reach}
    far_gates = {k: float(v) for k, v in gate.items() if k not in near_gates}
    values += list(near_gates.values())
    low, high = min(values), max(values)
    span = high - low
    if span == 0:
        span = abs(high) * 0.1 or 1.0
        low, high = low - span, high + span
    else:
        low, high = low - span * 0.12, high + span * 0.12
    if min(values) >= 0 and low < 0:
        low = 0.0
    width = BAR_WIDTH
    lanes = [(old, "old", old_label), (new, "new", new_label)] if old and new else [(records[0], "new", new_label)]
    plot_h = 14 * len(lanes) + 4
    height = plot_h + 12

    def x(v: float) -> float:
        return round(4 + (width - 8) * (float(v) - low) / (high - low), 2)

    parts = [f'<line class="axis" x1="4" x2="{width - 4}" y1="{plot_h}" y2="{plot_h}"/>',
             f'<text class="axis-label" x="4" y="{height - 1}">{esc(fmt(low, unit))}</text>',
             f'<text class="axis-label" x="{width - 4}" y="{height - 1}" text-anchor="end">{esc(fmt(high, unit))}</text>']
    for index, (record, side, _) in enumerate(lanes):
        cy = 8 + index * 14
        if record.get("n", 1) > 1 and "p10" in record:
            parts.append(f'<line class="whisker" x1="{x(record["min"])}" x2="{x(record["max"])}" y1="{cy}" y2="{cy}"/>')
            left, right = x(record["p10"]), x(record["p90"])
            bar_w = max(right - left, 4.0)
            left = min(left, right - bar_w / 2) if right - left < 4.0 else left
            parts.append(f'<rect class="iqr-{side}" x="{left:.2f}" y="{cy - 4}" width="{bar_w:.2f}" height="8" rx="4"/>')
            mx = x(record["median"])
            parts.append(f'<line class="tick" x1="{mx}" x2="{mx}" y1="{cy - 4}" y2="{cy + 4}"/>')
        else:
            parts.append(f'<circle class="dot-{side}" cx="{x(record["value"])}" cy="{cy}" r="4.5"/>')
    for bound in near_gates.values():
        gx = x(bound)
        parts.append(f'<line class="gate" x1="{gx}" x2="{gx}" y1="0" y2="{plot_h}"/>')
    for bound in far_gates.values():
        tip_x = width - 1 if bound > high else 1
        base_x = width - 6 if bound > high else 6
        mid = plot_h / 2
        parts.append(f'<polygon class="gate-far" points="{tip_x},{mid} {base_x},{mid - 4} {base_x},{mid + 4}"/>')

    body = [f'<div class="t">{esc(title)}</div><table>']
    for record, _, label in lanes:
        if len(lanes) > 1:
            body.append(f'<tr><td class="run-h" colspan=2>{esc(label)}</td></tr>')
        body.append(stats_rows(record))
    for kind, bound in gate.items():
        body.append(f"<tr><td class=k>gate ({esc(kind)})</td><td>{esc(fmt(bound, (new or old)['unit']))}</td></tr>")
    body.append("</table>")
    tip = tips.add("".join(body))
    return (
        f'<svg width="{width}" height="{height}" viewBox="0 0 {width} {height}" role="img" '
        f'aria-label="{esc(title)} spread" data-tip="{tip}">{"".join(parts)}'
        f'<rect class="hit" x="0" y="0" width="{width}" height="{height}"/></svg>'
    )


def sparkline(points: list[tuple[str, dict | None]], tips: Tips, title: str) -> str:
    """The headline across runs, with the p10–p90 band where a run has one."""
    present = [(label, r) for label, r in points if r]
    if len(present) < 2:
        return ""
    lows = [float(r.get("p10", r["value"])) for _, r in present]
    highs = [float(r.get("p90", r["value"])) for _, r in present]
    low, high = min(lows), max(highs)
    span = high - low or abs(high) or 1.0
    low, high = low - span * 0.1, high + span * 0.1
    w, h = SPARK_WIDTH, SPARK_HEIGHT
    step = (w - 8) / (len(points) - 1)

    def y(v: float) -> float:
        return round(h - 4 - (h - 8) * (float(v) - low) / (high - low), 2)

    coords = [(round(4 + i * step, 2), r) for i, (_, r) in enumerate(points) if r]
    band_top = " ".join(f"{cx},{y(r.get('p90', r['value']))}" for cx, r in coords)
    band_bottom = " ".join(f"{cx},{y(r.get('p10', r['value']))}" for cx, r in reversed(coords))
    line = " ".join(f"{cx},{y(r['value'])}" for cx, r in coords)
    end_x, end_r = coords[-1]
    unit = present[-1][1]["unit"]
    body = [f'<div class="t">{esc(title)}</div><table>']
    for label, record in points:
        value = fmt(record["value"], unit) if record else "—"
        body.append(f"<tr><td class=k>{esc(label)}</td><td>{esc(value)}</td></tr>")
    body.append("</table>")
    tip = tips.add("".join(body))
    return (
        f'<svg width="{w}" height="{h}" viewBox="0 0 {w} {h}" role="img" aria-label="{esc(title)} trend" data-tip="{tip}">'
        f'<polygon class="spark-band" points="{band_top} {band_bottom}"/>'
        f'<polyline class="spark-line" points="{line}"/>'
        f'<circle class="spark-end" cx="{end_x}" cy="{y(end_r["value"])}" r="3.5"/>'
        f'<rect class="hit" x="0" y="0" width="{w}" height="{h}"/></svg>'
    )


def run_card(run: benchlib.Run, role: str, swatch: str) -> str:
    meta = run.meta
    rows = [
        ("commit", f'<span class="mono">{esc(run.commit[:12])}</span>'),
        ("when", esc(run.timestamp.replace("T", " ").replace("Z", " UTC"))),
        ("build", esc(f"{meta.get('compiler', '')} · {meta.get('build_type', '')}".strip(" ·"))),
        ("host", esc(f"{meta.get('host', '')} · {meta.get('os', '')}".strip(" ·"))),
    ]
    if meta.get("ambiguous_commit"):
        rows.append(("run", f'<span class="mono">{esc(run.run_id)}</span>'))
    cells = "".join(f"<dt>{k}</dt><dd>{v}</dd>" for k, v in rows)
    swatch_html = f'<span class="swatch" style="background:var({swatch})"></span>' if swatch else ""
    return f'<dl class="run-card"><span class="role">{swatch_html}{esc(role)}</span>{cells}</dl>'


def tile(label: str, value: int, css: str = "", icon: str = "") -> str:
    icon_html = f'<span class="icon">{icon}</span>' if icon and value else ""
    return f'<div class="tile {css if value else ""}"><div class="k">{esc(label)}</div><div class="v">{icon_html}{value}</div></div>'


def legend(compare: bool) -> str:
    def swatch(cls: str, side: str) -> str:
        return (
            f'<svg width="54" height="12" aria-hidden="true"><line class="whisker" x1="1" x2="53" y1="6" y2="6"/>'
            f'<rect class="{cls}" x="14" y="2" width="26" height="8" rx="4"/></svg>{side}'
        )

    items = [swatch("iqr-new", "p10–p90, whisker min–max" if not compare else "current run")]
    if compare:
        items.insert(0, swatch("iqr-old", "baseline"))
    items.append('<svg width="14" height="12" aria-hidden="true"><line class="gate" x1="7" x2="7" y1="0" y2="12"/></svg>gate the binary enforces (an arrow when it lies far off the axis)')
    items.append("<span>Each row's axis spans that row's own range; hover a mark for the numbers.</span>")
    return '<div class="legend">' + "".join(f"<span>{i}</span>" for i in items) + "</div>"


def render(records: list[dict], title: str) -> str:
    runs = benchlib.runs_of(records)
    tips = Tips()
    compare = len(runs) >= 2
    trend = len(runs) >= 3
    baseline, current = (runs[0], runs[-1]) if runs else (None, None)

    keys = sorted({key for run in runs for key in run.series})
    suites: dict[str, list[tuple]] = {}
    tally: dict[str, int] = {}
    for key in keys:
        suites.setdefault(key[0], []).append(key)

    sections = []
    for suite in sorted(suites):
        rows = []
        for key in suites[suite]:
            _, case, metric, params = key
            new = current.series.get(key)
            old = baseline.series.get(key) if compare else None
            record = new or old
            unit = record["unit"]
            kind = record["kind"]
            label = f"{case} · {metric}" + (f" ({params})" if params else "")
            cells = [
                f'<td class="case"><div class="name">{esc(case)}</div>'
                + (f'<div class="params">{esc(params)}</div>' if params else "")
                + "</td>",
                f'<td class="metric">{esc(metric)} <span class="unit">{esc(unit)}</span></td>',
            ]
            changed = "0"
            if compare:
                verdict = benchlib.judge(old, new)
                tally[verdict.status] = tally.get(verdict.status, 0) + 1
                css = STATUS_CLASS[verdict.status]
                changed = "0" if css == "neutral" else "1"
                cells.append(f'<td class="num">{esc(fmt(old["value"], unit, kind)) if old else "—"}</td>')
                cells.append(f'<td class="num"><b>{esc(fmt(new["value"], unit, kind)) if new else "—"}</b></td>')
                cells.append(f'<td class="num delta {css}">{esc(benchlib.format_ratio(verdict.ratio))}</td>')
                cells.append(
                    f'<td><span class="chip {css}"><span aria-hidden="true">{STATUS_ICON[css]}</span>'
                    f"{esc(verdict.label)}</span></td>"
                )
            else:
                cells.append(f'<td class="num"><b>{esc(fmt(record["value"], unit, kind))}</b></td>')
            cells.append(f"<td>{range_bar(old, new, tips, label, baseline.label, current.label)}</td>")
            if trend:
                points = [(run.label, run.series.get(key)) for run in runs]
                cells.append(f"<td>{sparkline(points, tips, label)}</td>")
            cells.append(f'<td class="num n">{esc(record.get("n", 1))}</td>')
            text = esc(f"{suite} {case} {metric} {params}".lower())
            rows.append(f'<tr data-row data-suite="{esc(suite)}" data-changed="{changed}" data-text="{text}">{"".join(cells)}</tr>')

        head = ['<th>case</th>', '<th>metric</th>']
        if compare:
            head += [f'<th class="num">{esc(baseline.label)}</th>', f'<th class="num">{esc(current.label)}</th>',
                     '<th class="num">change</th>', '<th>verdict</th>']
        else:
            head.append('<th class="num">value</th>')
        head.append("<th>spread</th>")
        if trend:
            head.append(f"<th>trend · {len(runs)} runs</th>")
        head.append('<th class="num">n</th>')
        cols = ['<col>', '<col class="c-metric">']
        cols += ['<col class="c-val">'] * (2 if compare else 1)
        if compare:
            cols += ['<col class="c-change">', '<col class="c-verdict">']
        cols.append('<col class="c-spread">')
        if trend:
            cols.append('<col class="c-trend">')
        cols.append('<col class="c-n">')
        sections.append(
            f'<section class="suite" id="suite-{esc(suite)}"><header><h2>{esc(suite)}</h2>'
            f'<span class="meta">{len(rows)} series</span></header>'
            f'<div class="table-wrap"><table><colgroup>{"".join(cols)}</colgroup><thead><tr>{"".join(head)}</tr></thead>'
            f'<tbody>{"".join(rows)}</tbody></table></div></section>'
        )

    if runs:
        cards = [run_card(baseline, "baseline" if compare else "run", "--baseline" if compare else "--series-1")]
        if compare:
            cards += [run_card(run, "intermediate", "") for run in runs[1:-1]][:4]
            cards.append(run_card(current, "current", "--series-1"))
        run_html = '<div class="runs">' + "".join(cards) + "</div>"
    else:
        run_html = ""

    tiles = [tile("series", len(keys)), tile("suites", len(suites))]
    if compare:
        gating = tally.get("regression", 0)
        tiles += [
            tile("count regressions", gating, "bad", "▲"),
            tile("slower", tally.get("slower", 0), "warn", "▲"),
            tile("faster / fewer", tally.get("faster", 0) + tally.get("improvement", 0), "good", "▼"),
            tile("noise / same", sum(tally.get(s, 0) for s in ("noise", "same", "within", "single"))),
        ]
        if tally.get("added", 0) or tally.get("removed", 0):
            tiles.append(tile("added / removed", tally.get("added", 0) + tally.get("removed", 0)))
    else:
        tiles.append(tile("runs", len(runs)))

    options = "".join(f'<option value="{esc(s)}">{esc(s)}</option>' for s in sorted(suites))
    changed_box = '<label><input type="checkbox" id="changed"> changed only</label>' if compare else ""
    if compare:
        subtitle = f"{esc(baseline.label)} → {esc(current.label)}" + (f" · {len(runs)} runs" if trend else "")
    elif runs:
        subtitle = esc(current.label)
    else:
        subtitle = "no records"
    generated = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    body = "".join(sections) if sections else '<div class="empty">No benchmark records in the input.</div>'
    return f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{esc(title)}</title>
<style>{CSS}</style>
</head>
<body class="viz-root">
<main>
<header class="top">
  <div><h1>{esc(title)}</h1><p class="sub">{subtitle}</p></div>
  <button class="theme" type="button">☾ Dark</button>
</header>
{run_html}
<div class="tiles">{"".join(tiles)}</div>
<div class="controls">
  <input type="search" id="q" placeholder="Filter by case, metric or parameter" aria-label="Filter">
  <select id="suite" aria-label="Suite"><option value="">All suites</option>{options}</select>
  {changed_box}
  <span class="count"></span>
</div>
{legend(compare)}
{body}
<footer>Generated {generated} by scripts/bench/report.py. Times and rates are never gated: a verdict on them is
noise when the two p10–p90 intervals overlap. Counts and sizes are compared exactly, within a record's tolerance.</footer>
</main>
<div class="tip" role="tooltip"></div>
<script type="application/json" id="tips">{tips.json()}</script>
<script>{SCRIPT}</script>
</body>
</html>
"""


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("inputs", nargs="+", type=Path, help="result files (JSON Lines, schema 1)")
    parser.add_argument("-o", "--output", type=Path, default=Path("bench-report.html"))
    parser.add_argument("--title", default="morph benchmarks")
    args = parser.parse_args(argv)
    records: list[dict] = []
    try:
        for path in args.inputs:
            records += benchlib.load(path)
    except (OSError, benchlib.BenchFormatError) as error:
        print(f"report.py: {error}", file=sys.stderr)
        return 2
    args.output.write_text(render(records, args.title), encoding="utf-8")
    print(f"report.py: wrote {args.output} ({len(benchlib.runs_of(records))} runs, {len(records)} records)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
