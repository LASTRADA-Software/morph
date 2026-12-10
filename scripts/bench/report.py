#!/usr/bin/env python3
"""Render the results of one benchmark run as one self-contained HTML page.

    report.py RESULTS.jsonl [MORE.jsonl ...] -o report.html [--title TEXT]

The page shows one run: every input must come from the same commit (a run may
span several files, such as the native suite and the WebAssembly legs). It
opens on an overview, one square per series grouped by suite and platform and
shaded by how far one run's numbers can be trusted, then the widest spreads
and, where a series was measured on more than one platform, each platform's
factor against native. Below that, one section per suite holds a row per
series with its value, spread and sample count. Comparing runs is compare.py's
job, and inputs from more than one commit are refused. The page makes no
network requests. See docs/spec/benchmarks.md.
"""

from __future__ import annotations

import argparse
import html
import json
import math
import statistics
import sys
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import benchlib  # noqa: E402

BAR_WIDTH = 180
TOP_ROWS = 12
# Where a timing's p10-p90 spread, as a share of its median, stops being tight and starts being wide.
TIGHT_SPREAD = 0.05
WIDE_SPREAD = 0.20
# Overview keys in display order: (css class, label).
KEYS = [
    ("exact", "counts and sizes, exact"),
    ("tight", "timings, spread under 5%"),
    ("loose", "timings, spread 5% to 20%"),
    ("wide", "timings, spread over 20%"),
    ("single", "timings, one sample"),
]
SHORT = {"exact": "exact", "tight": "tight", "loose": "loose", "wide": "wide", "single": "one sample"}

CSS = """
:root{color-scheme:light dark;
--bg:light-dark(#ffffff,#0a0d18);--ink:light-dark(#0b0f1a,#e8ebf5);--muted:light-dark(#4a5068,#a3a9c2);
--faint:light-dark(#6f7590,#7d84a0);--zone:light-dark(#eef2ff,#11172e);--rule:light-dark(#dde3f5,#222a48);
--strip:light-dark(#1240e0,#1a33a8);--strip-ink:#ffffff;--strip-muted:light-dark(#d4ddff,#b9c6ff);
--cobalt:light-dark(#1240e0,#6d8bff);--cobalt-soft:light-dark(#c3d0fb,#2b3a78);
--neutral:light-dark(#b9bfd2,#3c4466);--info-bg:light-dark(#e6ecfe,#1a2550);
--loose:light-dark(#e8b04a,#b8862c);--wide:light-dark(#cf4f24,#ff7a4d);--wide-ink:light-dark(#b23f17,#ff8a61);--loose-ink:light-dark(#8a5a00,#e8b04a);--plat2:light-dark(#c2410c,#fb923c);--good:light-dark(#0a7d1d,#4cd36a);--warn:light-dark(#b25a00,#f0a050);--bad:light-dark(#c42b2c,#ff6b6b)}
:root[data-theme=light]{color-scheme:light}
:root[data-theme=dark]{color-scheme:dark}
*{box-sizing:border-box;min-width:0}
html,body{margin:0}
body{background:var(--bg);color:var(--ink);font:15px/1.5 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;overflow-x:clip}
.wrap{max-width:1240px;margin:0 auto;padding-left:max(4vw,16px,env(safe-area-inset-left,0px));padding-right:max(4vw,16px,env(safe-area-inset-right,0px))}
.strip{background:var(--strip);color:var(--strip-ink);margin-top:calc(-1*env(safe-area-inset-top,0px));padding-top:calc(env(safe-area-inset-top,0px) + 28px);padding-bottom:26px}
.strip .wrap{display:grid;grid-template-columns:minmax(0,1fr) auto;gap:20px 40px;align-items:end}
h1{font-size:clamp(28px,4vw,40px);line-height:1.05;letter-spacing:-.02em;font-weight:700;margin:0 0 10px}
.lede{font-size:17px;margin:0;max-width:62ch;color:var(--strip-ink)}
.lede .src{display:block;color:var(--strip-muted);font-size:14px;margin-top:6px}
.figs{display:flex;gap:28px;flex-wrap:wrap}
.fig-n{font-size:30px;font-weight:700;letter-spacing:-.02em;line-height:1;font-variant-numeric:tabular-nums}
.fig-k{font-size:13px;color:var(--strip-muted);margin-top:4px}
section.band{padding-block:28px 8px}
h2{font-size:21px;line-height:1.2;letter-spacing:-.01em;margin:0 0 4px;font-weight:650}
.note{color:var(--muted);margin:0 0 16px;font-size:14px;max-width:80ch}
.keys{display:flex;flex-wrap:wrap;gap:8px;margin:0 0 18px}
.key{display:inline-flex;align-items:center;gap:8px;font:inherit;font-size:14px;color:var(--ink);background:var(--bg);border:1px solid var(--rule);border-radius:8px;padding:7px 12px;cursor:pointer;min-height:40px}
.key:hover{border-color:var(--faint)}
.key[aria-pressed=true]{border-color:var(--ink);box-shadow:inset 0 0 0 1px var(--ink)}
.key b{font-size:18px;font-variant-numeric:tabular-nums}
.sw{width:12px;height:12px;border-radius:3px;display:inline-block;flex:none}
.map{display:grid;grid-template-columns:max-content minmax(0,1fr);gap:10px 18px;align-items:start}
.map .lab{font-weight:600;font-size:14px;white-space:nowrap;padding-top:1px}
.map .lab span{color:var(--faint);font-weight:400;margin-left:6px;font-variant-numeric:tabular-nums}
.cells{display:flex;flex-wrap:wrap;gap:3px}
.cell{width:13px;height:13px;border-radius:3px;display:block}
.cell:hover,.cell:focus-visible{outline:2px solid var(--ink);outline-offset:1px}
.s-exact{background:var(--cobalt)}.s-tight{background:var(--cobalt-soft)}.s-loose{background:var(--loose)}.s-wide{background:var(--wide)}.s-single{background:var(--neutral)}
.s-loose-text{color:var(--loose-ink)}.s-wide-text{color:var(--wide-ink);font-weight:600}
.cell.dim{opacity:.18}
.pair{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,520px),1fr));gap:12px 48px}
.bars{display:grid;grid-template-columns:minmax(0,1.3fr) minmax(0,1fr) max-content;gap:7px 12px;align-items:center;font-size:14px}
.bars .nm{overflow-wrap:anywhere;line-height:1.3;color:var(--ink);text-decoration:none}
.bars .nm:hover{text-decoration:underline}
.bars .nm small{display:block;color:var(--faint);font-size:13px}
.bars .val{text-align:right;font-variant-numeric:tabular-nums;white-space:nowrap;font-weight:600}
.track{position:relative;height:14px;border-left:1px solid var(--faint)}
.bar{position:absolute;top:2px;height:10px;border-radius:2px}
.bar.plat{background:var(--cobalt)}
.sgrid{display:grid;gap:34px}
.sblock .shead{display:flex;flex-wrap:wrap;gap:4px 16px;align-items:baseline}
.sblock h3{margin:0;font-size:18px;font-weight:650;letter-spacing:-.01em}
.sfig{position:relative;min-height:300px;margin:4px 0 10px}
.sfig svg{position:absolute;inset:0;display:block}
.schip b{font-size:14px;color:var(--faint)}
svg .grid{stroke:var(--rule);stroke-width:1}
svg .guide{stroke:var(--muted);stroke-width:1.25;stroke-dasharray:5 4}
.sfig svg .axis-label{font-size:12px}
svg .guide-label{fill:var(--muted);font-size:12px;paint-order:stroke;stroke:var(--bg);stroke-width:4px}
svg .sl{fill:none;stroke-width:1.75;stroke-linejoin:round;stroke-linecap:round;opacity:.85}
svg .sl.other{stroke-dasharray:6 3}
svg .sl.v-good{stroke:var(--good)}svg .sl.v-warn{stroke:var(--warn)}svg .sl.v-bad{stroke:var(--bad)}
svg .se{stroke:var(--bg);stroke-width:1.5}svg .se.v-good{fill:var(--good)}svg .se.v-warn{fill:var(--warn)}svg .se.v-bad{fill:var(--bad)}
.sblock.picking svg [data-line]{opacity:.12}
.sblock.picking svg [data-line].on{opacity:1;stroke-width:3.5}
.sblock.picking tr[data-line].on td{background:var(--zone)}
.sw.v-good{background:var(--good)}.sw.v-warn{background:var(--warn)}.sw.v-bad{background:var(--bad)}.sw.v-none{background:var(--neutral)}
.v-good-text{color:var(--good)}.v-warn-text{color:var(--warn)}.v-bad-text{color:var(--bad);font-weight:600}.v-none-text{color:var(--faint)}
table.srank td small{display:block;color:var(--faint);font-size:13px}
table.srank a{color:var(--ink);text-decoration:none}
table.srank a:hover{text-decoration:underline}
table.srank tr[data-line]{cursor:default}
.empty-line{color:var(--muted);font-size:14px;margin:4px 0 0}
details.more{margin-top:12px;font-size:14px}
details.more summary{cursor:pointer;color:var(--cobalt)}
details.more .bars{margin-top:10px}
.scroll{overflow-x:auto}
table{border-collapse:collapse;width:100%;font-size:14px}
th,td{padding:7px 10px;text-align:left;vertical-align:middle;border-bottom:1px solid var(--rule)}
thead th{font-size:13px;font-weight:600;color:var(--muted);background:var(--zone);white-space:nowrap}
.num{text-align:right;white-space:nowrap;font-variant-numeric:tabular-nums}
table.runs td,table.runs th{padding:6px 12px}
.mono{font-family:ui-monospace,"SF Mono",Menlo,Consolas,monospace;font-size:13px}
.controls{position:sticky;top:env(safe-area-inset-top,0px);z-index:5;background:var(--bg);display:flex;gap:10px;flex-wrap:wrap;align-items:center;padding:12px 0;border-bottom:1px solid var(--rule);margin-bottom:6px}
.controls input[type=search],.controls select{font:inherit;font-size:16px;color:var(--ink);background:var(--bg);border:1px solid var(--faint);border-radius:8px;padding:7px 10px;min-height:40px}
.controls input[type=search]{flex:1 1 240px;max-width:420px}
.controls label{display:inline-flex;gap:6px;align-items:center;color:var(--muted);cursor:pointer}
.controls .count{margin-left:auto;color:var(--faint);font-size:13px}
.controls .clear{font:inherit;font-size:14px;background:none;border:0;color:var(--cobalt);cursor:pointer;padding:6px}
details.suite{border-top:2px solid var(--ink);margin-top:18px}
details.suite>summary{list-style:none;cursor:pointer;display:grid;grid-template-columns:minmax(0,auto) minmax(80px,220px) minmax(0,1fr);gap:6px 18px;align-items:center;padding:12px 0}
details.suite>summary::-webkit-details-marker{display:none}
details.suite>summary h3{margin:0;font-size:18px;font-weight:650;letter-spacing:-.01em;white-space:nowrap}
details.suite>summary h3::before{content:"▸";display:inline-block;width:1.1em;color:var(--faint);transition:transform .12s}
details.suite[open]>summary h3::before{transform:rotate(90deg)}
.stack{display:flex;height:10px;border-radius:2px;overflow:hidden;gap:1px;background:var(--rule)}
.stack span{display:block;height:100%}
.tally{color:var(--muted);font-size:14px}
tbody.case th{background:none;font-weight:650;font-size:14px;color:var(--ink);padding-top:14px;border-bottom:0}
tbody.case th small{color:var(--faint);font-weight:400;margin-left:8px}
td.metric .unit{color:var(--faint)}
td.params{color:var(--muted);font-size:13px}
td.n{color:var(--faint)}
tr.flash td{animation:flash 1.6s ease-out}
@keyframes flash{from{background:var(--info-bg)}to{background:transparent}}
svg .whisker{stroke:var(--faint);stroke-width:1}
svg .iqr-new{fill:var(--cobalt)}
svg .tick{stroke:var(--bg);stroke-width:2}
svg .axis-label{fill:var(--faint);font-size:10px}
svg .dot-new{fill:var(--cobalt);stroke:var(--bg);stroke-width:2}
svg .axis{stroke:var(--rule);stroke-width:1}
svg .gate{stroke:var(--wide);stroke-width:1.5}
svg .gate-far{fill:var(--wide)}
svg .hit{fill:transparent}
.tip{position:fixed;pointer-events:none;z-index:20;min-width:180px;max-width:340px;background:var(--bg);color:var(--ink);border:1px solid var(--faint);border-radius:8px;padding:10px 12px;font-size:13px;box-shadow:0 4px 14px rgba(0,0,0,.12);opacity:0}
.tip.on{opacity:1}
.tip .t{font-weight:650;margin-bottom:6px}
.tip table{width:auto;font-size:13px}
.tip td{padding:1px 10px 1px 0;border:0}
.tip td.k{color:var(--muted)}
.empty{padding:40px 0;color:var(--muted)}
footer{margin:36px 0 48px;padding-top:14px;border-top:1px solid var(--rule);color:var(--faint);font-size:13px;max-width:90ch}
.hidden{display:none!important}
@media(max-width:760px){.strip .wrap{grid-template-columns:minmax(0,1fr)}.opt{display:none}details.suite>summary{grid-template-columns:minmax(0,1fr) minmax(60px,140px)}details.suite>summary .tally{grid-column:1/-1}}
@media(max-width:600px){.map{grid-template-columns:minmax(0,1fr);gap:4px}.map .cells{margin-bottom:8px}.bars{grid-template-columns:minmax(0,1fr) 64px max-content;gap:7px 8px}th,td{padding:6px 5px}}
@media(prefers-reduced-motion:reduce){tr.flash td{animation:none}}
@media(forced-colors:active){.cell{border:1px solid CanvasText}}
"""

SCRIPT = """
{
  const tip = document.querySelector('.tip');
  const tips = JSON.parse(document.getElementById('tips').textContent);
  const place = (e) => {
    const pad = 14, w = tip.offsetWidth, h = tip.offsetHeight;
    let x = e.clientX + pad, y = e.clientY + pad;
    if (x + w > innerWidth - 8) x = e.clientX - w - pad;
    if (y + h > innerHeight - 8) y = e.clientY - h - pad;
    tip.style.left = Math.max(4, x) + 'px'; tip.style.top = Math.max(4, y) + 'px';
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
  const clear = document.querySelector('.controls .clear');
  const counter = document.querySelector('.controls .count');
  const keys = [...document.querySelectorAll('.key[data-status]')];
  const cells = [...document.querySelectorAll('.cell[data-status]')];
  const rows = [...document.querySelectorAll('tr[data-row]')];
  const sections = [...document.querySelectorAll('details.suite')];
  let status = '';
  const apply = () => {
    const words = search.value.toLowerCase().split(/\\s+/).filter(Boolean);
    const filtering = words.length > 0 || suite.value !== '' || status !== '';
    let shown = 0;
    for (const row of rows) {
      const ok = (!suite.value || row.dataset.suite === suite.value)
              && (!status || row.dataset.status === status)
              && words.every((w) => row.dataset.text.includes(w));
      row.classList.toggle('hidden', !ok);
      shown += ok;
    }
    for (const body of document.querySelectorAll('tbody.case')) {
      body.classList.toggle('hidden', !body.querySelector('tr[data-row]:not(.hidden)'));
    }
    for (const section of sections) {
      const any = section.querySelector('tr[data-row]:not(.hidden)');
      section.classList.toggle('hidden', !any);
      section.open = filtering ? !!any : section.dataset.open === '1';
    }
    for (const cell of cells) cell.classList.toggle('dim', status !== '' && cell.dataset.status !== status);
    for (const key of keys) key.setAttribute('aria-pressed', String(key.dataset.status === status));
    clear.hidden = !filtering;
    counter.textContent = shown + ' of ' + rows.length + ' series';
  };
  for (const el of [search, suite]) el.addEventListener('input', apply);
  for (const key of keys) key.addEventListener('click', () => { status = status === key.dataset.status ? '' : key.dataset.status; apply(); });
  clear.addEventListener('click', () => { search.value = ''; suite.value = ''; status = ''; apply(); });
  document.addEventListener('click', (e) => {
    const link = e.target.closest('a.cell, a.jump');
    if (!link) return;
    const row = document.getElementById(link.getAttribute('href').slice(1));
    if (!row) return;
    e.preventDefault();
    if (row.classList.contains('hidden')) clear.click();
    row.closest('details').open = true;
    row.scrollIntoView({block: 'center', behavior: matchMedia('(prefers-reduced-motion: reduce)').matches ? 'auto' : 'smooth'});
    row.classList.remove('flash'); void row.offsetWidth; row.classList.add('flash');
  });
  const scalingData = JSON.parse((document.getElementById('scaling') || {textContent: '[]'}).textContent);
  const NS = 'http://www.w3.org/2000/svg';
  const fmtX = (v) => v >= 1000 ? (v / 1000).toFixed(v >= 10000 ? 0 : 1).replace(/[.]0$/, '') + 'k' : String(+v.toPrecision(3));
  const ticks = (lo, hi) => {
    const out = [];
    for (let p = Math.floor(Math.log10(lo)); p <= Math.ceil(Math.log10(hi)); p++) {
      for (const m of [1, 2, 5]) {
        const v = m * 10 ** p;
        if (v >= lo * 0.999 && v <= hi * 1.001) out.push(v);
      }
    }
    return out;
  };
  const drawScaling = (fig) => {
    const group = scalingData[+fig.dataset.group];
    const W = fig.clientWidth;
    if (!W || !group) return;
    const H = W < 560 ? 300 : 440;
    const m = {l: 52, r: W < 560 ? 64 : 92, t: 14, b: 40};
    const speed = group.kind === 'speedup';
    let xMax = 1, yMin = 1, yMax = 1;
    for (const ln of group.lines) for (const [x, y] of ln.points) {
      xMax = Math.max(xMax, x); yMin = Math.min(yMin, y); yMax = Math.max(yMax, y);
    }
    yMax = Math.max(yMax, xMax) * 1.15;
    yMin = Math.min(yMin, speed ? 0.5 : 1) / 1.25;
    const lx = (v) => m.l + (W - m.l - m.r) * Math.log(v) / Math.log(xMax);
    const ly = (v) => m.t + (H - m.t - m.b) * (1 - (Math.log(v) - Math.log(yMin)) / (Math.log(yMax) - Math.log(yMin)));
    const parts = [];
    for (const v of ticks(yMin, yMax)) {
      parts.push(`<line class="grid" x1="${m.l}" x2="${W - m.r}" y1="${ly(v)}" y2="${ly(v)}"/>`,
                 `<text class="axis-label" x="${m.l - 6}" y="${ly(v) + 3}" text-anchor="end">×${fmtX(v)}</text>`);
    }
    for (const v of ticks(1, xMax)) {
      parts.push(`<text class="axis-label" x="${lx(v)}" y="${H - m.b + 16}" text-anchor="middle">×${fmtX(v)}</text>`);
    }
    parts.push(`<text class="axis-label" x="${W - m.r}" y="${H - 4}" text-anchor="end">${group.name}, relative to the smallest</text>`);
    const guides = speed ? [[1, 'perfect speed-up'], [0, 'no gain']] : [[0, 'flat'], [1, 'linear'], [2, 'quadratic']];
    for (const [k, label] of guides) {
      // The guide runs from ×1 until it leaves the plot.
      const xEnd = Math.min(xMax, k > 0 ? yMax ** (1 / k) : xMax);
      parts.push(`<line class="guide" x1="${lx(1)}" y1="${ly(1)}" x2="${lx(xEnd)}" y2="${ly(xEnd ** k)}"/>`);
      const tx = lx(xEnd) + 4, ty = ly(xEnd ** k);
      parts.push(`<text class="guide-label" x="${tx}" y="${Math.max(m.t + 8, ty + 4)}">${label}</text>`);
    }
    for (const ln of group.lines) {
      const d = ln.points.map(([x, y]) => `${lx(x).toFixed(1)},${ly(y).toFixed(1)}`).join(' ');
      parts.push(`<polyline class="sl v-${ln.verdict}${ln.platform === 'native' ? '' : ' other'}" data-line="${ln.id}" points="${d}"/>`);
      const [x, y] = ln.points[ln.points.length - 1];
      parts.push(`<circle class="se v-${ln.verdict}" data-line="${ln.id}" cx="${lx(x)}" cy="${ly(y)}" r="3"/>`);
    }
    const svg = document.createElementNS(NS, 'svg');
    svg.setAttribute('width', W); svg.setAttribute('height', H);
    svg.setAttribute('viewBox', `0 0 ${W} ${H}`);
    svg.innerHTML = parts.join('');
    fig.replaceChildren(svg);
    fig.style.height = H + 'px';
  };
  const describe = (group, ln) => {
    const vals = ln.values.map(([x, v]) => `<tr><td class=k>${fmtX(x)}</td><td>${(+v.toPrecision(4)).toLocaleString('en')} ${ln.unit === 'count' ? '' : ln.unit}</td></tr>`).join('');
    const esc = (t) => String(t).replace(/[&<>"']/g, (c) => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'}[c]));
    return `<div class="t">${esc(ln.case)}</div><div>${esc(ln.metric)}${ln.rest ? ' (' + esc(ln.rest) + ')' : ''}, ${esc(ln.platform)}</div>`
         + `<div><b>${esc(ln.growth)}</b> ${esc(ln.fit)} ${esc(ln.text)}</div><table>${vals}</table>`;
  };
  const highlight = (block, id) => {
    block.classList.toggle('picking', id !== null);
    for (const el of block.querySelectorAll('[data-line]')) el.classList.toggle('on', el.dataset.line === id);
  };
  for (const fig of document.querySelectorAll('.sfig')) {
    new ResizeObserver(() => drawScaling(fig)).observe(fig);
    const block = fig.closest('.sblock');
    const group = scalingData[+fig.dataset.group];
    block.addEventListener('pointerover', (e) => {
      const el = e.target.closest('[data-line]');
      if (!el) return;
      highlight(block, el.dataset.line);
      if (el.closest('.sfig')) {
        const ln = group.lines.find((l) => String(l.id) === el.dataset.line);
        if (ln) { tip.innerHTML = describe(group, ln); tip.classList.add('on'); place(e); }
      }
    });
    block.addEventListener('pointerleave', () => { highlight(block, null); tip.classList.remove('on'); });
    block.addEventListener('pointerout', (e) => {
      if (e.target.closest('.sfig [data-line]') && !e.relatedTarget?.closest?.('.sfig [data-line]')) tip.classList.remove('on');
    });
  }
  const schips = [...document.querySelectorAll('.schip')];
  const scards = [...document.querySelectorAll('.sblock')];
  const pick = (name) => {
    for (const chip of schips) chip.setAttribute('aria-pressed', String(chip.dataset.suite === name));
    for (const card of scards) card.classList.toggle('hidden', card.dataset.suite !== name);
  };
  for (const chip of schips) chip.addEventListener('click', () => pick(chip.dataset.suite));
  const grid = document.querySelector('.sgrid');
  if (grid) pick(grid.dataset.first);
  apply();
}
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


def range_bar(record: dict, tips: Tips, title: str) -> str:
    """Min–max whisker, p10–p90 bar and median mark, on an axis zoomed to the row's own range."""
    records = [record]
    unit = record["unit"]
    gate = record.get("gate", {})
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
    plot_h = 18
    height = plot_h + 12

    def x(v: float) -> float:
        return round(4 + (width - 8) * (float(v) - low) / (high - low), 2)

    parts = [f'<line class="axis" x1="4" x2="{width - 4}" y1="{plot_h}" y2="{plot_h}"/>',
             f'<text class="axis-label" x="4" y="{height - 1}">{esc(fmt(low, unit))}</text>',
             f'<text class="axis-label" x="{width - 4}" y="{height - 1}" text-anchor="end">{esc(fmt(high, unit))}</text>']
    cy = 8
    if record.get("n", 1) > 1 and "p10" in record:
        parts.append(f'<line class="whisker" x1="{x(record["min"])}" x2="{x(record["max"])}" y1="{cy}" y2="{cy}"/>')
        left, right = x(record["p10"]), x(record["p90"])
        bar_w = max(right - left, 4.0)
        left = min(left, right - bar_w / 2) if right - left < 4.0 else left
        parts.append(f'<rect class="iqr-new" x="{left:.2f}" y="{cy - 4}" width="{bar_w:.2f}" height="8" rx="4"/>')
        mx = x(record["median"])
        parts.append(f'<line class="tick" x1="{mx}" x2="{mx}" y1="{cy - 4}" y2="{cy + 4}"/>')
    else:
        parts.append(f'<circle class="dot-new" cx="{x(record["value"])}" cy="{cy}" r="4.5"/>')
    for bound in near_gates.values():
        gx = x(bound)
        parts.append(f'<line class="gate" x1="{gx}" x2="{gx}" y1="0" y2="{plot_h}"/>')
    for bound in far_gates.values():
        tip_x = width - 1 if bound > high else 1
        base_x = width - 6 if bound > high else 6
        mid = plot_h / 2
        parts.append(f'<polygon class="gate-far" points="{tip_x},{mid} {base_x},{mid - 4} {base_x},{mid + 4}"/>')

    body = [f'<div class="t">{esc(title)}</div><table>']
    body.append(stats_rows(record))
    for kind, bound in gate.items():
        body.append(f"<tr><td class=k>gate ({esc(kind)})</td><td>{esc(fmt(bound, unit))}</td></tr>")
    body.append("</table>")
    tip = tips.add("".join(body))
    return (
        f'<svg width="{width}" height="{height}" viewBox="0 0 {width} {height}" role="img" '
        f'aria-label="{esc(title)} spread" data-tip="{tip}">{"".join(parts)}'
        f'<rect class="hit" x="0" y="0" width="{width}" height="{height}"/></svg>'
    )



@dataclass
class Series:
    """One series of the run and how far its number can be trusted."""

    key: tuple
    record: dict
    css: str
    spread: float | None  # p10-p90 width over the median, for a timing with samples
    row_id: str

    @property
    def platform(self) -> str:
        return str(self.record.get("params", {}).get("platform", ""))


def relative_spread(record: dict) -> float | None:
    if record.get("n", 1) <= 1 or "p10" not in record or "p90" not in record:
        return None
    centre = abs(float(record.get("median", record["value"])))
    if centre == 0:
        return None
    return (float(record["p90"]) - float(record["p10"])) / centre


def collect(runs: list[benchlib.Run]) -> list[Series]:
    records: dict = {}
    for run in runs:
        records.update(run.series)
    out = []
    for number, key in enumerate(sorted(records)):
        record = records[key]
        spread = relative_spread(record) if record["kind"] in ("time", "rate") else None
        if record["kind"] in ("count", "size"):
            css = "exact"
        elif spread is None:
            css = "single"
        else:
            css = "tight" if spread < TIGHT_SPREAD else "loose" if spread <= WIDE_SPREAD else "wide"
        out.append(Series(key, record, css, spread, f"r{number}"))
    return out


def label_of(series: Series) -> str:
    _, case, metric, params = series.key
    return f"{case} · {metric}" + (f" ({params})" if params else "")


def cell_tip(series: Series, tips: Tips) -> int:
    record = series.record
    rows = [f'<div class="t">{esc(series.key[1])}</div><table>',
            f"<tr><td class=k>suite</td><td>{esc(series.key[0])}</td></tr>",
            f"<tr><td class=k>metric</td><td>{esc(series.key[2])}</td></tr>"]
    if series.key[3]:
        rows.append(f"<tr><td class=k>params</td><td>{esc(series.key[3])}</td></tr>")
    rows.append(f"<tr><td class=k>value</td><td>{esc(fmt(record['value'], record['unit'], record['kind']))}</td></tr>")
    if series.spread is not None:
        rows.append(f"<tr><td class=k>p10–p90</td><td>{series.spread * 100:.1f}% of the median</td></tr>")
    rows.append("</table>")
    return tips.add("".join(rows))


def overview(all_series: list[Series], tips: Tips) -> str:
    groups: dict[str, list[Series]] = {}
    for series in all_series:
        name = series.key[0] + (f" ({series.platform})" if series.platform else "")
        groups.setdefault(name, []).append(series)
    counts = {css: sum(s.css == css for s in all_series) for css, _ in KEYS}
    buttons = "".join(
        f'<button type="button" class="key" data-status="{css}" aria-pressed="false">'
        f'<span class="sw s-{css}"></span><b>{counts[css]}</b> {esc(label)}</button>'
        for css, label in KEYS if counts[css]
    )
    rows = []
    for name in sorted(groups):
        cells = "".join(
            f'<a class="cell s-{s.css}" href="#{s.row_id}" data-status="{s.css}" data-tip="{cell_tip(s, tips)}" '
            f'aria-label="{esc(label_of(s))}"></a>'
            for s in groups[name]
        )
        rows.append(f'<div class="lab">{esc(name)}<span>{len(groups[name])}</span></div><div class="cells">{cells}</div>')
    note = ("One square per series, grouped by suite and platform. Counts and sizes are exact; a timing is shaded by "
            "the width of its p10–p90 spread as a share of its median, which is how far one run of it can be trusted. "
            "Pick a key to light up its squares and filter the tables; pick a square to jump to its row.")
    return (f'<section class="band"><div class="wrap"><h2>Every series at a glance</h2><p class="note">{note}</p>'
            f'<div class="keys">{buttons}</div><div class="map">{"".join(rows)}</div></div></section>')


SPEEDUP_PARAMS = ("threads", "concurrency")
RANK_SHOWN = 8  # ranking rows shown before the rest fold away, worst first


def compact_number(value: float) -> str:
    for scale, suffix in ((1e9, "G"), (1e6, "M"), (1e3, "k")):
        if abs(value) >= scale:
            text = f"{value / scale:.1f}".rstrip("0").rstrip(".")
            return text + suffix
    if value == 0 or abs(value) >= 100:
        return f"{value:.0f}"
    return f"{value:.3g}"


def exponent(points: list[tuple[float, float]]) -> float | None:
    """The least-squares slope of log(value) over log(x): 1 grows in proportion, 0 stays flat."""
    usable = [(math.log(x), math.log(y)) for x, y in points if x > 0 and y > 0]
    if len(usable) < 2:
        return None
    mx = sum(a for a, _ in usable) / len(usable)
    my = sum(b for _, b in usable) / len(usable)
    den = sum((a - mx) ** 2 for a, _ in usable)
    return sum((a - mx) * (b - my) for a, b in usable) / den if den else None


def scaling_families(all_series: list[Series]) -> dict:
    """Series that differ only in one numeric parameter, keyed by everything else, one line per platform."""
    families: dict = {}
    for s in all_series:
        params = s.record.get("params", {})
        for name, value in params.items():
            if isinstance(value, bool) or not isinstance(value, (int, float)) or value <= 0:
                continue
            rest = benchlib.params_label({k: v for k, v in params.items() if k not in (name, "platform")})
            key = (s.key[0], s.key[1], s.key[2], name, rest, s.platform or "native")
            families.setdefault(key, []).append((float(value), s))
    return {key: sorted(pts, key=lambda t: t[0]) for key, pts in families.items()
            if len({x for x, _ in pts}) >= 3}


def per_item(metric: str, name: str) -> bool:
    """A cost per one unit of the size itself (wall per row, by rows) should stay flat as the size grows.

    A cost per something else (sources read per run, by sources) is a total for one operation, so it may grow.
    """
    words = metric.lower().replace("_", " ").split()
    unit = name.lower().rstrip("s")
    return any(word == "per" and index + 1 < len(words) and words[index + 1].rstrip("s") == unit
               for index, word in enumerate(words))


def scaling_line(key: tuple, pts: list) -> dict:
    suite, case, metric, name, rest, platform = key
    record = pts[0][1].record
    values = [float(s.record["value"]) for _, s in pts]
    x0, v0 = pts[0][0], values[0]
    speedup = record["kind"] == "rate" and record["better"] == "higher" and name in SPEEDUP_PARAMS
    line = {"case": case, "metric": metric, "rest": rest, "platform": platform, "unit": record["unit"],
            "sizes": f"{compact_number(pts[0][0])} to {compact_number(pts[-1][0])}",
            "values": [[x, v] for (x, _), v in zip(pts, values)], "row": pts[-1][1].row_id,
            "drawn": v0 > 0 and min(values) > 0 and len(set(values)) > 1}
    if v0 <= 0 or min(values) <= 0:
        line.update(verdict="none", text="zero at some size" if len(set(values)) > 1 else "zero at every size",
                    growth="", fit="")
        return line
    # A rate that is not a speed-up is drawn as its inverse, a time per operation, so lower is better throughout.
    if record["kind"] == "rate" and not speedup:
        values = [1 / v for v in values]
        v0 = values[0]
    line["points"] = [[x / x0, v / v0] for (x, _), v in zip(pts, values)]
    growth = values[-1] / v0
    span = pts[-1][0] / x0
    if speedup:
        share = growth / span
        line.update(verdict="good" if share >= 0.7 else "warn" if share >= 0.35 else "bad",
                    text=f"{share * 100:.0f}% of linear", growth=f"×{growth:.3g} at ×{span:g}", fit="")
        return line
    b = exponent([(x, v) for (x, _), v in zip(pts, values)]) or 0.0
    # More threads share a fixed job, so a cost by threads (instructions per task, say) should not grow at all.
    expected = 0.0 if per_item(metric, name) or name in SPEEDUP_PARAMS else 1.0
    excess = b - expected
    # n log n over a hundredfold range fits a slope of about 1.1 to 1.25, so a sort stays good.
    shape = ("flat" if abs(b) < 0.1 else "falls" if b < 0 else "sublinear" if b < 0.9
             else "linear" if b <= 1.1 else "about n log n" if b <= 1.25 else "superlinear")
    line.update(verdict="good" if excess <= 0.25 else "warn" if excess <= 0.5 else "bad",
                text=shape + (", expected flat" if expected == 0 and excess > 0.1 else ""),
                growth=f"×{compact_number(growth)} at ×{span:g}", fit=f"n^{b:.2f}", excess=round(excess, 3))
    return line


def scaling(all_series: list[Series], tips: Tips) -> str:
    families = scaling_families(all_series)
    if not families:
        return ""
    groups: dict[tuple, list[dict]] = {}
    for key in sorted(families):
        line = scaling_line(key, families[key])
        record = families[key][0][1].record
        speedup = record["kind"] == "rate" and record["better"] == "higher" and key[3] in SPEEDUP_PARAMS
        groups.setdefault((key[0], key[3], "speedup" if speedup else "cost"), []).append(line)
    by_suite: dict[str, int] = {}
    for suite, _, _ in groups:
        by_suite[suite] = by_suite.get(suite, 0) + 1
    biggest = max(by_suite, key=lambda suite: sum(len(v) for k, v in groups.items() if k[0] == suite))
    chips = "".join(
        f'<button type="button" class="key schip" data-suite="{esc(suite)}" aria-pressed="{str(suite == biggest).lower()}">'
        f'{esc(suite)} <b>{sum(len(v) for k, v in groups.items() if k[0] == suite)}</b></button>'
        for suite in sorted(by_suite))
    order = {"bad": 0, "warn": 1, "good": 2, "none": 3}
    blocks, data = [], []
    for index, ((suite, name, kind), lines) in enumerate(sorted(groups.items())):
        lines.sort(key=lambda ln: (order[ln["verdict"]], -ln.get("excess", 0), ln["case"]))
        for number, ln in enumerate(lines):
            ln["id"] = number
        counts = {v: sum(ln["verdict"] == v for ln in lines) for v in ("good", "warn", "bad")}
        if kind == "speedup":
            title = f"Throughput by {name}"
            note = ("Each line is a throughput divided by its throughput at the fewest " + name + ". The diagonal is a "
                    "perfect speed-up, the flat line no gain at all. Good is at least 70% of linear, poor under 35%.")
        else:
            title = f"Cost by {name}"
            note = ("Each line is a cost divided by its cost at the smallest size, against the size divided by the "
                    "smallest size, on log scales; rates are drawn as time per operation. Compare the slopes with the "
                    "guides: flat, linear, quadratic. Good is a total that grows no faster than n log n, and a cost per "
                    "item or by threads that stays flat; borderline is up to half a power steeper, poor is steeper still.")
        tally = ", ".join(f"{counts[v]} {label}" for v, label in (("bad", "poor"), ("warn", "borderline"), ("good", "good"))
                          if counts[v])
        def rank_row(ln: dict) -> str:
            return (
            f'<tr data-line="{ln["id"]}"><td><span class="sw v-{ln["verdict"]}"></span></td>'
            f'<td><a class="jump" href="#{ln["row"]}">{esc(ln["case"])}</a><small>{esc(ln["metric"])}'
            f'{esc(" (" + ln["rest"] + ")") if ln["rest"] else ""}</small></td>'
            f'<td>{esc(ln["platform"])}</td><td class="num">{esc(ln["sizes"])}</td>'
            f'<td class="num">{esc(ln["growth"])}</td><td class="num">{esc(ln["fit"])}</td>'
            f'<td class="v-{ln["verdict"]}-text">{esc(ln["text"])}</td></tr>')

        rows = "".join(rank_row(ln) for ln in lines[:RANK_SHOWN])
        head = (f'<tr><th></th><th>case</th><th>platform</th><th class="num">{esc(name)}</th>'
                f'<th class="num">growth</th><th class="num">fit</th><th>reading</th></tr>')
        blocks.append(
            f'<div class="sblock" data-suite="{esc(suite)}"><div class="shead"><h3>{esc(suite)}: {esc(title)}</h3>'
            f'<span class="tally">{len(lines)} lines: {esc(tally)}</span></div><p class="note">{esc(note)}</p>'
            f'<div class="sfig" data-group="{index}"></div>'
            f'<div class="scroll"><table class="srank"><thead>{head}</thead><tbody>{rows}</tbody></table></div>'
            + (f'<details class="more"><summary>The other {len(lines) - RANK_SHOWN} lines</summary><div class="scroll">'
               f'<table class="srank"><thead>{head}</thead><tbody>{"".join(rank_row(ln) for ln in lines[RANK_SHOWN:])}'
               f'</tbody></table></div></details>' if len(lines) > RANK_SHOWN else "")
            + '</div>')
        data.append({"kind": kind, "name": name, "lines": [
            {k: ln[k] for k in ("id", "case", "metric", "rest", "platform", "verdict", "text", "growth", "fit")}
            | {"points": ln.get("points", []), "values": ln["values"], "unit": ln["unit"]}
            for ln in lines if ln["drawn"]]})
    payload = json.dumps(data).replace("</", "<\\/")
    note = ("Every case measured at three or more sizes: threads, rows, connections, screens, observers. One chart per "
            "category and parameter puts all its cases on the same scale, so a steep line stands out next to the guides. "
            "Hover a line or a row to pick it out.")
    return (f'<section class="band"><div class="wrap"><h2>Scaling</h2><p class="note">{note}</p>'
            f'<div class="keys">{chips}</div><div class="sgrid" data-first="{esc(biggest)}">{"".join(blocks)}</div>'
            f'</div></section><script type="application/json" id="scaling">{payload}</script>')


def widest_spreads(all_series: list[Series]) -> str:
    timed = sorted((s for s in all_series if s.spread is not None), key=lambda s: -s.spread)
    if not timed:
        return ""
    # A log scale: one spread can be a hundred times the next, and a linear bar would flatten the rest.
    reach = math.log1p(timed[0].spread) or 1.0
    rows = []
    for s in timed[:TOP_ROWS]:
        rows.append(
            f'<a class="nm jump" href="#{s.row_id}">{esc(s.key[1])}<small>{esc(s.key[0])}: {esc(s.key[2])}'
            f'{esc(" (" + s.key[3] + ")") if s.key[3] else ""}</small></a>'
            f'<div class="track"><span class="bar s-{s.css}" style="left:0;width:{max(math.log1p(s.spread) / reach * 100, 0.8):.1f}%"></span></div>'
            f'<div class="val">{s.spread * 100:.0f}%</div>'
        )
    median = statistics.median(s.spread for s in timed) * 100
    note = (f"The p10–p90 spread of each timing as a share of its median, on a log scale: half of the {len(timed)} timings with samples "
            f"spread less than {median:.1f}%. A wide spread is the machine as much as the code; repeat the run before "
            "reading anything into such a timing.")
    return f'<div><h2>Widest spreads</h2><p class="note">{note}</p><div class="bars">{"".join(rows)}</div></div>'


def platform_factors(all_series: list[Series]) -> str:
    def without_platform(s: Series) -> str:
        return benchlib.params_label({k: v for k, v in s.record.get("params", {}).items() if k != "platform"})

    native = {(s.key[0], s.key[1], s.key[2], without_platform(s)): s for s in all_series if not s.platform}
    pairs = []
    for s in all_series:
        if not s.platform or s.record["kind"] not in ("time", "rate"):
            continue
        params = without_platform(s)
        base = native.get((s.key[0], s.key[1], s.key[2], params))
        if not base or not base.record["value"] or not s.record["value"]:
            continue
        mine, theirs = float(s.record["value"]), float(base.record["value"])
        factor = mine / theirs if s.record["better"] == "lower" else theirs / mine
        pairs.append((factor, s, params))
    if not pairs:
        return ""
    pairs.sort(key=lambda p: -p[0])
    by_platform: dict[str, list[float]] = {}
    for factor, s, _ in pairs:
        by_platform.setdefault(s.platform, []).append(factor)
    summary = "; ".join(f"{name} takes a median {statistics.median(f):.1f}× native time over {len(f)} timings"
                        for name, f in sorted(by_platform.items()))
    reach = math.log(max(p[0] for p in pairs))

    def row(item) -> str:
        factor, s, params = item
        share = max(math.log(factor), 0) / reach * 100 if reach > 0 else 0
        return (f'<a class="nm jump" href="#{s.row_id}">{esc(s.key[1])}<small>{esc(s.platform)}: {esc(s.key[2])}'
                f'{esc(" (" + params + ")") if params else ""}</small></a>'
                f'<div class="track"><span class="bar plat" style="left:0;width:{max(share, 0.8):.1f}%"></span></div>'
                f'<div class="val">{factor:.1f}×</div>')

    top = "".join(row(p) for p in pairs[:TOP_ROWS])
    rest = ""
    if len(pairs) > TOP_ROWS:
        rest = (f'<details class="more"><summary>All {len(pairs)} matched timings</summary>'
                f'<div class="bars">{"".join(row(p) for p in pairs[TOP_ROWS:])}</div></details>')
    note = (f"{summary}. Each bar is the platform's time over native time for the same case, on a log scale. "
            "The legs may have run on different machines, so read the factors as orders of magnitude.")
    return f'<div><h2>Against native</h2><p class="note">{note}</p><div class="bars">{top}</div>{rest}</div>'


def runs_table(runs: list[benchlib.Run]) -> str:
    def row(run: benchlib.Run) -> str:
        meta = run.meta
        build = f"{meta.get('compiler', '')} {meta.get('build_type', '')}".strip()
        host = f"{meta.get('host', '')} ({meta.get('os', '')})" if meta.get("os") else meta.get("host", "")
        return (f'<tr><td class="mono">{esc(run.run_id)}</td><td class="num">{esc(run.timestamp.replace("T", " ").replace("Z", ""))}</td>'
                f'<td>{esc(build)}</td><td>{esc(host)}</td><td class="num">{len(run.series)}</td></tr>')

    head = ('<thead><tr><th>part</th><th class="num">started (UTC)</th><th>build</th><th>host</th>'
            '<th class="num">series</th></tr></thead>')
    table = f'<div class="scroll"><table class="runs">{head}<tbody>{"".join(row(r) for r in runs)}</tbody></table></div>'
    hosts = {r.meta.get("host") for r in runs}
    note = f"Commit {runs[0].commit[:12]}." + (
        f" Its parts ran on {len(hosts)} hosts, so timings from different parts also differ by machine."
        if len(hosts) > 1 else "")
    return f'<section class="band"><div class="wrap"><h2>The run</h2><p class="note">{esc(note)}</p>{table}</div></section>'


def suite_section(suite: str, members: list[Series], tips: Tips, first: bool) -> str:
    counts = {css: sum(s.css == css for s in members) for css, _ in KEYS}
    stack = "".join(f'<span class="s-{css}" style="flex:{counts[css]}"></span>' for css, _ in KEYS if counts[css])
    tally = ", ".join(f"{counts[css]} {SHORT[css]}" for css, _ in KEYS if counts[css])
    head = ('<th>metric</th><th>params</th><th class="num">value</th><th class="num">spread</th>'
            '<th class="opt">p10–p90 and min–max</th><th class="num opt">n</th>')
    bodies: list[str] = []
    case_rows: dict[str, list[str]] = {}
    for s in members:
        _, case, metric, params = s.key
        record = s.record
        unit, kind = record["unit"], record["kind"]
        spread = f"{s.spread * 100:.1f}%" if s.spread is not None else ""
        cells = (f'<td class="metric">{esc(metric)} <span class="unit">{esc(unit)}</span></td>'
                 f'<td class="params">{esc(params)}</td>'
                 f'<td class="num"><b>{esc(fmt(record["value"], unit, kind))}</b></td>'
                 f'<td class="num spread s-{s.css}-text">{spread}</td>'
                 f'<td class="opt">{range_bar(record, tips, label_of(s))}</td>'
                 f'<td class="num n opt">{esc(record.get("n", 1))}</td>')
        text = esc(f"{suite} {case} {metric} {params}".lower())
        case_rows.setdefault(case, []).append(
            f'<tr id="{s.row_id}" data-row data-suite="{esc(suite)}" data-status="{s.css}" data-text="{text}">{cells}</tr>')
    for case, rows in case_rows.items():
        bodies.append(f'<tbody class="case"><tr><th colspan="6">{esc(case)}</th></tr>{"".join(rows)}</tbody>')
    return (f'<details class="suite" id="suite-{esc(suite)}" data-open="{int(first)}"{" open" if first else ""}>'
            f'<summary><h3>{esc(suite)}</h3><div class="stack" aria-hidden="true">{stack}</div>'
            f'<span class="tally">{len(members)} series: {esc(tally)}</span></summary>'
            f'<div class="scroll"><table><thead><tr>{head}</tr></thead>{"".join(bodies)}</table></div></details>')


def render(records: list[dict], title: str) -> str:
    """The page for one run. Raises ValueError when the records come from more than one commit."""
    runs = benchlib.runs_of(records)
    commits = sorted({run.commit for run in runs})
    if len(commits) > 1:
        raise ValueError(f"the inputs hold {len(commits)} commits ({', '.join(c[:9] for c in commits)}); "
                         "a report shows one run, and compare.py compares runs")
    tips = Tips()
    all_series = collect(runs)
    suites: dict[str, list[Series]] = {}
    for s in all_series:
        suites.setdefault(s.key[0], []).append(s)

    if runs:
        n = {css: sum(s.css == css for s in all_series) for css, _ in KEYS}
        timed = len(all_series) - n["exact"]
        lead = (f"{len(all_series)} series from one run: {n['exact']} exact counts and sizes, {timed} timings, "
                f"{n['wide']} of them spread over 20% of their median.")
        src = (f"Commit {commits[0][:12]}" + (f", in {len(runs)} parts listed at the foot of the page." if len(runs) > 1
                                               else f", {runs[0].meta.get('compiler', '')} {runs[0].meta.get('build_type', '')}."))
    else:
        lead, src = "No benchmark records in the input.", ""
    platforms = {s.platform or "native" for s in all_series}
    figures = [(len(all_series), "series"), (len(suites), "suites")]
    if len(platforms) > 1:
        figures.append((len(platforms), "platforms"))
    figs = "".join(f'<div><div class="fig-n">{v}</div><div class="fig-k">{esc(k)}</div></div>' for v, k in figures)
    strip = (f'<header class="strip"><div class="wrap"><div><h1>{esc(title)}</h1><p class="lede">{esc(lead)}'
             f'<span class="src">{esc(src)}</span></p></div><div class="figs">{figs}</div></div></header>')

    if not runs:
        middle = '<div class="wrap"><div class="empty">No benchmark records in the input.</div></div>'
    else:
        side = [part for part in (widest_spreads(all_series), platform_factors(all_series)) if part]
        pair = f'<section class="band"><div class="wrap pair">{"".join(side)}</div></section>' if side else ""
        sections = [suite_section(suite, suites[suite], tips, index == 0) for index, suite in enumerate(sorted(suites))]
        options = "".join(f'<option value="{esc(s)}">{esc(s)}</option>' for s in sorted(suites))
        details = (f'<section class="band"><div class="wrap"><h2>Every series by suite</h2>'
                   f'<p class="note">Hover a range bar for the full statistics.</p>'
                   f'<div class="controls"><input type="search" id="q" placeholder="Filter by case, metric or parameter" '
                   f'aria-label="Filter"><select id="suite" aria-label="Suite"><option value="">All suites</option>'
                   f'{options}</select><button type="button" class="clear" hidden>Clear filters</button>'
                   f'<span class="count"></span></div>{"".join(sections)}</div></section>')
        middle = overview(all_series, tips) + scaling(all_series, tips) + pair + details + runs_table(runs)

    generated = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")
    return f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<meta name="claude:viewport-fit-sides" content="cover">
<title>{esc(title)}</title>
<style>{CSS}</style>
</head>
<body>
{strip}
<main>
{middle}
<div class="wrap"><footer>Generated {generated} by scripts/bench/report.py. This page shows one run; compare two with
scripts/bench/compare.py. Counts and sizes are exact and are what pull requests are gated on; times and rates depend on
the machine and never gate.</footer></div>
</main>
<div class="tip" role="tooltip"></div>
<script type="application/json" id="tips">{tips.json()}</script>
<script>{SCRIPT}</script>
</body>
</html>
"""


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("inputs", nargs="+", type=Path, help="result files of one run (JSON Lines, schema 1)")
    parser.add_argument("-o", "--output", type=Path, default=Path("bench-report.html"))
    parser.add_argument("--title", default="morph benchmarks")
    args = parser.parse_args(argv)
    records: list[dict] = []
    try:
        for path in args.inputs:
            records += benchlib.load(path)
        page = render(records, args.title)
    except (OSError, ValueError) as error:  # BenchFormatError is a ValueError
        print(f"report.py: {error}", file=sys.stderr)
        return 2
    args.output.write_text(page, encoding="utf-8")
    print(f"report.py: wrote {args.output} ({len(records)} records)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
