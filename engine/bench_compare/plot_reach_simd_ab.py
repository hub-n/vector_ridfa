#!/usr/bin/env python3
"""
plot_reach_simd_ab.py — render the RI-DFA reach-phase scalar-vs-SIMD A/B
(out/reach_simd_ab.csv) to a self-contained HTML report, in the same style as the
ANMLZoo / AutomataZoo reports (tab bar + per-benchmark panels, matching Chart.js
line styling, explicit legend chips beneath each chart).

CSV columns: bench, threads, e2e_scalar_ms, e2e_simd_ms, e2e_speedup,
             reach_scalar_ms, reach_simd_ms, reach_speedup, correct.

Usage (from engine/):  python3 bench_compare/plot_reach_simd_ab.py [csv] [out.html]
"""

import csv
import json
import sys
from pathlib import Path

# Reuse the machine probe from bench_compare/plot_bench.py (same dir on sys.path
# when run as a script), so the machine line matches the other reports exactly.
from plot_bench import get_machine_info  # noqa: E402


# ── HTML template (CSS + layout cloned from plot_anmlzoo.py for an exact match) ─

HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>RI-DFA reach phase — SIMD vs scalar A/B</title>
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

<h2>RI-DFA reach phase — scalar vs AVX-512 SIMD A/B</h2>
<p class="subtitle">
  Reach-only isolates the gather kernel from thread-spawn/join overhead
  &nbsp;·&nbsp; every regex wrapped as <code>.*(R).*</code>
  &nbsp;·&nbsp; speedup = time scalar / time SIMD &nbsp;·&nbsp; threads swept per chart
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
corr.textContent = allOk ? 'scalar ≡ SIMD: all MATCH' : 'scalar vs SIMD: MISMATCH!';

/* ── Overview tab: reach-only & e2e speedup, one chart per benchmark ── */
const ov = addTab('ov', 'Overview', true);
h3(ov, 'Speedup (time scalar / time SIMD) — one chart per benchmark');
legend(ov, [['#00897B','reach-only speedup (kernel; gather vs scalar)'],
            ['#1565C0','end-to-end speedup (full pipeline)', true],
            ['#9E9E9E','baseline (ratio = 1)']]);
const ovGrid = grid(ov);
DATA.forEach(function(b, i) {
  const datasets = [
    ds('reach-only', '#00897B', b.reach_spd),
    ds('end-to-end', '#1565C0', b.e2e_spd, true),
    {...BASELINE, data: b.threads.map(() => 1)},
  ];
  lineChart(addChart(ovGrid, 'ov-' + i), b.threads, datasets, b.name, 'scalar / SIMD');
});

/* ── One tab per benchmark: absolute time + speedup, legend beneath each ── */
DATA.forEach(function(b, i) {
  const p = addTab('b' + i, b.name, false);

  const info = document.createElement('p');
  info.className = 'subtitle';
  info.innerHTML = (b.ok ? '<span class="ok">scalar ≡ SIMD MATCH</span>'
                         : '<span class="bad">MISMATCH!</span>');
  p.appendChild(info);

  /* absolute time: end-to-end (solid) and reach-only (dashed), scalar vs SIMD */
  h3(p, 'Absolute time [ms] — end-to-end (full pipeline) and reach-only (kernel)');
  legend(p, [['#1565C0','e2e scalar'], ['#7B1FA2','e2e SIMD'],
             ['#1565C0','reach scalar', true], ['#7B1FA2','reach SIMD', true]]);
  const tg = grid(p);
  lineChart(addChart(tg, 'ms-' + i, true), b.threads, [
    ds('e2e scalar',   '#1565C0', b.e2e_scalar),
    ds('e2e SIMD',     '#7B1FA2', b.e2e_simd),
    ds('reach scalar', '#1565C0', b.reach_scalar, true),
    ds('reach SIMD',   '#7B1FA2', b.reach_simd, true),
  ], b.name, 'time [ms]');

  /* speedup: scalar / SIMD for end-to-end and reach-only */
  h3(p, 'Speedup (time scalar / time SIMD) — end-to-end and reach-only');
  legend(p, [['#1565C0','end-to-end speedup'], ['#00897B','reach-only speedup'],
             ['#9E9E9E','baseline (ratio = 1)']]);
  const sg = grid(p);
  lineChart(addChart(sg, 'spd-' + i, true), b.threads, [
    ds('end-to-end', '#1565C0', b.e2e_spd),
    ds('reach-only', '#00897B', b.reach_spd),
    {...BASELINE, data: b.threads.map(() => 1)},
  ], b.name, 'scalar / SIMD');
});
</script>

</body>
</html>
"""


def main():
    csv_path = sys.argv[1] if len(sys.argv) > 1 else 'out/reach_simd_ab.csv'
    out_path = sys.argv[2] if len(sys.argv) > 2 else 'out/reach_simd_ab.html'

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
            "name":         name,
            "ok":           all(r["correct"] == "MATCH" for r in rs),
            "threads":      [int(float(r["threads"])) for r in rs],
            "e2e_scalar":   col(rs, "e2e_scalar_ms"),
            "e2e_simd":     col(rs, "e2e_simd_ms"),
            "reach_scalar": col(rs, "reach_scalar_ms"),
            "reach_simd":   col(rs, "reach_simd_ms"),
            "e2e_spd":      col(rs, "e2e_speedup"),
            "reach_spd":    col(rs, "reach_speedup"),
        })

    html = (HTML
            .replace('CHART_DATA_PLACEHOLDER', json.dumps(data, indent=1))
            .replace('MACHINE_INFO_PLACEHOLDER', get_machine_info()))

    Path(out_path).write_text(html, encoding='utf-8')
    print(f"→ {out_path}")


if __name__ == '__main__':
    main()
