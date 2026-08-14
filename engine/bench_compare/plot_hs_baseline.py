#!/usr/bin/env python3
"""
plot_hs_baseline.py — render the serial Hyperscan-class baseline vs parallel
RI-DFA crossover (out/hs_baseline.csv) to a self-contained HTML report, in the
same style as the other reports (tab bar + per-benchmark panels, matching
Chart.js line styling, explicit legend chips beneath each chart).

CSV columns: bench, threads, hs_full_ms, hs_first_ms, ridfa_e2e_ms,
             ridfa_vs_hs_full, accept_hs, accept_ridfa, correct.

The Hyperscan baseline is single-threaded by design (it cannot be exactly
chunk-parallelized for these patterns), so its timings render as flat
reference lines across the RI-DFA thread sweep.

Usage (from engine/):  python3 bench_compare/plot_hs_baseline.py [csv] [out.html]
"""

import csv
import json
import sys
from pathlib import Path

# Reuse the machine probe from bench_compare/plot_bench.py (same dir on sys.path
# when run as a script), so the machine line matches the other reports exactly.
from plot_bench import get_machine_info  # noqa: E402


# ── HTML template (CSS + layout cloned from plot_reach_simd_ab.py for an exact match) ─

HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>Hyperscan baseline vs parallel RI-DFA</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.0/dist/chart.umd.min.js"></script>
<style>
  body{font-family:Arial,sans-serif;margin:16px;background:#f5f5f5;color:#212121}
  h2{margin:0 0 4px}
  h3{margin:18px 0 8px;font-size:14px;color:#333}
  .subtitle{color:#555;margin:0 0 4px;font-size:13px}
  .machine{color:#777;margin:0 0 14px;font-size:11px;font-family:monospace}
  code{background:#eee;padding:1px 4px;border-radius:3px;font-size:12px}

  .tab-bar{display:flex;gap:0;margin-bottom:-1px;border-bottom:1px solid #ccc;flex-wrap:wrap}
  .tab-btn{padding:8px 22px;cursor:pointer;border:1px solid transparent;
           border-bottom:none;border-radius:4px 4px 0 0;background:#e8e8e8;
           font-size:13px;font-weight:500;color:#555;transition:background .15s}
  .tab-btn:hover{background:#f0f0f0}
  .tab-btn.active{background:white;border-color:#ccc;color:#000;font-weight:600}
  .tab-panel{display:none;border:1px solid #ccc;border-radius:0 4px 4px 4px;
             background:white;padding:14px}
  .tab-panel.active{display:block}

  .legend{display:flex;flex-wrap:wrap;gap:8px 18px;margin-bottom:12px;
          padding:8px 12px;background:#fafafa;border:1px solid #e0e0e0;
          border-radius:4px;font-size:12px}
  .leg-item{display:flex;align-items:center;gap:5px}
  .leg-line{display:inline-block;width:28px;height:3px;border-radius:2px}
  .leg-line.dashed{background:none !important;
    border-bottom:2px dashed currentColor;height:0;margin-top:3px}

  .chart-grid{display:grid;grid-template-columns:repeat(3,1fr);gap:12px}
  .chart-wrap{background:white;border:1px solid #e0e0e0;border-radius:4px;
              padding:8px;position:relative}
  .chart-wide{max-width:640px}
  .ok{color:#1b5e20} .bad{color:#b71c1c}
</style>
</head>
<body>

<h2>Serial Hyperscan-class baseline vs parallel RI-DFA</h2>
<p class="subtitle">
  Hyperscan (Vectorscan fork): 1 thread, block mode, unanchored <code>R</code> with DOTALL
  &nbsp;·&nbsp; RI-DFA: <code>.*(R).*</code> recognition, thread sweep, vector reach kernel
  &nbsp;·&nbsp; ratio = time HS full-sweep / time RI-DFA (&gt;1 = RI-DFA faster)
  &nbsp;·&nbsp; <span id="correct"></span>
</p>
<p class="machine">&#x1F4BB; MACHINE_INFO_PLACEHOLDER</p>

<div class="tab-bar" id="tab-bar"></div>
<div id="panels"></div>

<script>
const DATA = CHART_DATA_PLACEHOLDER;

const BASELINE = {label:'baseline', borderColor:'#9E9E9E', borderWidth:1,
                  borderDash:[4,4], pointRadius:0, fill:false};

function ds(label, color, data, dashed) {
  return {label, data, borderColor:color, backgroundColor:color, borderWidth:2,
          borderDash: dashed ? [6,3] : [], pointRadius:3, pointHoverRadius:5,
          fill:false, tension:0.1};
}

/* Flat reference line (the single-threaded Hyperscan timings, constant across
   the thread sweep) — dashed, no points. */
function refLine(label, color, value, n) {
  return {label, data: Array(n).fill(value), borderColor:color,
          backgroundColor:color, borderWidth:2, borderDash:[6,3],
          pointRadius:0, fill:false};
}

function lineChart(canvas, labels, datasets, title, yTitle) {
  new Chart(canvas, {
    type:'line',
    data:{labels, datasets},
    options:{
      animation:false, responsive:true,
      plugins:{ title:{display:true, text:title, font:{size:13, weight:'bold'}},
                legend:{display:false} },
      scales:{ x:{title:{display:true, text:'threads'}, ticks:{font:{size:11}}},
               y:{title:{display:true, text:yTitle}, ticks:{font:{size:11}}, beginAtZero:true} },
    },
  });
}

function addChart(grid, id, wide) {
  const wrap = document.createElement('div');
  wrap.className = 'chart-wrap' + (wide ? ' chart-wide' : '');
  const c = document.createElement('canvas');
  c.id = id;
  wrap.appendChild(c);
  grid.appendChild(wrap);
  return c;
}

function grid(parent) {
  const g = document.createElement('div');
  g.className = 'chart-grid';
  parent.appendChild(g);
  return g;
}

function h3(parent, text) {
  const h = document.createElement('h3');
  h.textContent = text;
  parent.appendChild(h);
}

/* Explicit legend chip row, placed above each chart section (matching the
   ANMLZoo / AutomataZoo reports). Items are [color, label] or [color, label, dashed]. */
function legend(parent, items) {
  const div = document.createElement('div');
  div.className = 'legend';
  div.innerHTML = items.map(function(it) {
    const color = it[0], label = it[1], dashed = it[2];
    if (!color) return '<span class="leg-item">' + label + '</span>';
    const style = dashed ? 'color:' + color : 'background:' + color;
    return '<span class="leg-item"><span class="leg-line' + (dashed ? ' dashed' : '') +
           '" style="' + style + '"></span> ' + label + '</span>';
  }).join('');
  parent.appendChild(div);
}

const bar    = document.getElementById('tab-bar');
const panels = document.getElementById('panels');

function addTab(id, label, active) {
  const btn = document.createElement('div');
  btn.className = 'tab-btn' + (active ? ' active' : '');
  btn.textContent = label;
  btn.onclick = () => {
    document.querySelectorAll('.tab-panel').forEach(p => p.classList.remove('active'));
    document.querySelectorAll('.tab-btn').forEach(b => b.classList.remove('active'));
    document.getElementById(id).classList.add('active');
    btn.classList.add('active');
  };
  bar.appendChild(btn);
  const panel = document.createElement('div');
  panel.id = id;
  panel.className = 'tab-panel' + (active ? ' active' : '');
  panels.appendChild(panel);
  return panel;
}

const allOk = DATA.every(b => b.ok);
const corr = document.getElementById('correct');
corr.className = allOk ? 'ok' : 'bad';
corr.textContent = allOk ? 'hyperscan ≡ RI-DFA accept/reject: all MATCH'
                         : 'hyperscan vs RI-DFA accept/reject: MISMATCH!';

/* ── Overview tab: crossover ratio, one chart per benchmark ── */
const ov = addTab('ov', 'Overview', true);
h3(ov, 'Crossover ratio (time HS full-sweep / time RI-DFA) — one chart per benchmark');
legend(ov, [['#1565C0','RI-DFA vs Hyperscan full-sweep (>1 = RI-DFA faster)'],
            ['#9E9E9E','baseline (ratio = 1: RI-DFA catches the serial baseline)']]);
const ovGrid = grid(ov);
DATA.forEach(function(b, i) {
  const datasets = [
    ds('RI-DFA vs HS', '#1565C0', b.ratio),
    {...BASELINE, data: b.threads.map(() => 1)},
  ];
  lineChart(addChart(ovGrid, 'ov-' + i), b.threads, datasets, b.name, 'HS / RI-DFA');
});

/* ── One tab per benchmark: absolute time + crossover, legend beneath each ── */
DATA.forEach(function(b, i) {
  const p = addTab('b' + i, b.name, false);

  const info = document.createElement('p');
  info.className = 'subtitle';
  info.innerHTML =
    (b.ok ? '<span class="ok">hyperscan ≡ RI-DFA MATCH</span>'
          : '<span class="bad">MISMATCH!</span>') +
    ' &nbsp;·&nbsp; accept = ' + (b.accept ? 'yes' : 'no') +
    ' &nbsp;·&nbsp; HS full-sweep ' + b.hs_full.toFixed(3) + ' ms' +
    ' &nbsp;·&nbsp; HS first-match ' + b.hs_first.toFixed(3) + ' ms';
  p.appendChild(info);

  /* absolute time: RI-DFA sweep (solid) vs the flat 1-thread HS references */
  h3(p, 'Absolute time [ms] — RI-DFA end-to-end (thread sweep) vs Hyperscan (1 thread, flat)');
  legend(p, [['#1565C0','RI-DFA end-to-end'],
             ['#E65100','Hyperscan full-sweep (1 thread)', true],
             ['#F9A825','Hyperscan first-match (1 thread)', true]]);
  const tg = grid(p);
  lineChart(addChart(tg, 'ms-' + i, true), b.threads, [
    ds('RI-DFA e2e', '#1565C0', b.ridfa_e2e),
    refLine('HS full-sweep',  '#E65100', b.hs_full,  b.threads.length),
    refLine('HS first-match', '#F9A825', b.hs_first, b.threads.length),
  ], b.name, 'time [ms]');

  /* crossover: HS full-sweep / RI-DFA */
  h3(p, 'Crossover ratio (time HS full-sweep / time RI-DFA)');
  legend(p, [['#1565C0','RI-DFA vs Hyperscan full-sweep'],
             ['#9E9E9E','baseline (ratio = 1)']]);
  const sg = grid(p);
  lineChart(addChart(sg, 'spd-' + i, true), b.threads, [
    ds('RI-DFA vs HS', '#1565C0', b.ratio),
    {...BASELINE, data: b.threads.map(() => 1)},
  ], b.name, 'HS / RI-DFA');
});
</script>

</body>
</html>
"""


def main():
    csv_path = sys.argv[1] if len(sys.argv) > 1 else 'out/hs_baseline.csv'
    out_path = sys.argv[2] if len(sys.argv) > 2 else 'out/hs_baseline.html'

    rows = list(csv.DictReader(open(csv_path, newline='')))
    if not rows:
        sys.exit(f"no data in {csv_path}")

    # Group rows by benchmark, preserving first-seen order; one chart series each.
    order, grouped = [], {}
    for r in rows:
        name = r.get("bench", "benchmark")
        if name not in grouped:
            order.append(name)
            grouped[name] = []
        grouped[name].append(r)

    def col(rs, c):
        return [float(r[c]) for r in rs]

    data = []
    for name in order:
        rs = grouped[name]
        data.append({
            "name":      name,
            "ok":        all(r["correct"] == "MATCH" for r in rs),
            "accept":    rs[0]["accept_hs"] in ("1", "yes", "true"),
            "threads":   [int(float(r["threads"])) for r in rs],
            # the HS side is single-threaded: one value per benchmark
            "hs_full":   float(rs[0]["hs_full_ms"]),
            "hs_first":  float(rs[0]["hs_first_ms"]),
            "ridfa_e2e": col(rs, "ridfa_e2e_ms"),
            "ratio":     col(rs, "ridfa_vs_hs_full"),
        })

    html = (HTML
            .replace('CHART_DATA_PLACEHOLDER', json.dumps(data, indent=1))
            .replace('MACHINE_INFO_PLACEHOLDER', get_machine_info()))

    Path(out_path).write_text(html, encoding='utf-8')
    print(f"→ {out_path}")


if __name__ == '__main__':
    main()
