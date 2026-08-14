#!/usr/bin/env python3
"""
plot_cache.py — render the RI-DFA cache/ILP probes to a self-contained HTML report
in the SAME style as the ANMLZoo / AutomataZoo plots (tab bar + panels, matching
Chart.js styling, explicit legend chips above each chart).

Tabs:
  Synthetic cache cliff : ns/transition vs table size for the bare [ab]*a[ab]{k}
                          sweep, three table layouts, with L1D/L2 reference lines.
  Real-world (.*-wrapped): a few ANMLZoo/AutomataZoo signatures (each wrapped in
                          .*), row-major int32 vs symbol-major int16. Only the
                          plotted columns are read from real_sweep.csv.
  ILP gather             : multi-tile AVX-512 gather sweep (present on AVX-512).
  Path merging           : converging-path-merging gain per reach kernel
                          (drop-only vs drop+merge) + active-path decay, from
                          merge.csv (bench_cache/merge_probe.cpp).

Usage (from engine/):
  python3 bench_cache/plot_cache.py [sweep.csv] [out.html] [ilp.csv] [real_sweep.csv] [merge.csv]
"""

import csv
import json
import platform
import subprocess
import sys
from pathlib import Path


def _run(*cmd):
    try:
        return subprocess.run(list(cmd), capture_output=True, text=True,
                              timeout=3).stdout.strip()
    except Exception:
        return ''


def _int(s):
    try:
        return int(s)
    except (TypeError, ValueError):
        return None


def cache_sizes_kb():
    """Return (L1D_KB, L2_KB) for this host, or (None, None) if undetectable."""
    sysname = platform.system()
    l1 = l2 = None
    if sysname == 'Darwin':
        l1 = _int(_run('sysctl', '-n', 'hw.perflevel0.l1dcachesize')) \
            or _int(_run('sysctl', '-n', 'hw.l1dcachesize'))
        l2 = _int(_run('sysctl', '-n', 'hw.perflevel0.l2cachesize')) \
            or _int(_run('sysctl', '-n', 'hw.l2cachesize'))
        l1 = l1 // 1024 if l1 else None
        l2 = l2 // 1024 if l2 else None
    elif sysname == 'Linux':
        base = Path('/sys/devices/system/cpu/cpu0/cache')
        if base.is_dir():
            for idx in sorted(base.glob('index*')):
                try:
                    level = (idx / 'level').read_text().strip()
                    ctype = (idx / 'type').read_text().strip()
                    size = (idx / 'size').read_text().strip()       # e.g. "32K"
                except OSError:
                    continue
                kb = _int(size.rstrip('Kk')) if size[-1] in 'Kk' else \
                    (_int(size.rstrip('Mm')) * 1024 if size[-1] in 'Mm' else _int(size))
                if level == '1' and ctype == 'Data':
                    l1 = kb
                elif level == '2':
                    l2 = kb
    return l1, l2


def machine_info():
    sysname = platform.system()
    if sysname == 'Darwin':
        cpu = _run('sysctl', '-n', 'machdep.cpu.brand_string') or _run('sysctl', '-n', 'hw.model')
    elif sysname == 'Linux':
        cpu = ''
        try:
            for line in open('/proc/cpuinfo'):
                if 'model name' in line:
                    cpu = line.split(':', 1)[1].strip()
                    break
        except OSError:
            pass
    else:
        cpu = platform.processor()
    return f"{cpu or 'unknown CPU'}  ({sysname})"


def read_rows(path):
    if not path or not Path(path).exists():
        return []
    with open(path, newline='') as f:
        return list(csv.DictReader(f))


HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>RI-DFA cache + ILP probes</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.0/dist/chart.umd.min.js"></script>
<script src="https://cdn.jsdelivr.net/npm/chartjs-plugin-annotation@3.0.1/dist/chartjs-plugin-annotation.min.js"></script>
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
  .chart-wide{max-width:680px}
</style>
</head>
<body>

<h2>RI-DFA transition-table cache-friendliness + ILP gather</h2>
<p class="subtitle">
  Synthetic sweep is the bare <code>[ab]*a[ab]{k}</code> blow-up; real-world
  signatures are wrapped as <code>.*(R).*</code> &nbsp;·&nbsp;
  lower ns/transition = more cache-friendly
</p>
<p class="machine">&#x1F4BB; MACHINE_INFO_PLACEHOLDER &nbsp;|&nbsp; L1D = L1_PLACEHOLDER KB, L2 = L2_PLACEHOLDER KB</p>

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

/* Vertical L1D / L2 reference lines for the table-size charts. */
function cacheLines() {
  const a = {};
  if (DATA.l1) a.l1 = {type:'line', scaleID:'x', value:DATA.l1, borderColor:'#e8a',
    borderWidth:1.5, borderDash:[5,4],
    label:{display:true, content:'L1D '+DATA.l1+'KB', position:'start', backgroundColor:'#e8a', font:{size:10}}};
  if (DATA.l2) a.l2 = {type:'line', scaleID:'x', value:DATA.l2, borderColor:'#c66',
    borderWidth:1.5, borderDash:[5,4],
    label:{display:true, content:'L2 '+DATA.l2+'KB', position:'start', backgroundColor:'#c66', font:{size:10}}};
  return a;
}

/* {x,y}-point line chart (parsing:false), styled to match the suite reports.
   yZero=false lets the y-axis auto-scale (to make a small gap visible). */
function xyChart(canvas, datasets, title, xTitle, yTitle, xType, ann, tip, yZero, yRange) {
  const y = {title:{display:true, text:yTitle}, ticks:{font:{size:11}}};
  if (yRange) { y.min = yRange[0]; y.max = yRange[1]; }   // explicit window (e.g. centered at 1)
  else        { y.beginAtZero = (yZero !== false); }
  new Chart(canvas, {
    type:'line',
    data:{datasets},
    options:{
      animation:false, responsive:true, parsing:false,
      plugins:{
        title:{display:true, text:title, font:{size:13, weight:'bold'}},
        legend:{display:false},
        annotation: ann ? {annotations: ann} : {},
        tooltip: tip ? {callbacks:{label: tip}} : {},
      },
      scales:{
        x:{type:xType, title:{display:true, text:xTitle}, ticks:{font:{size:11}}},
        y,
      },
    },
  });
}

/* Categorical bar chart — used for the real-world tab so each bar is clearly
   labelled with its benchmark name. `ann` can add a y=1 baseline line. */
function barDS(label, color, data) {
  return {label, data, backgroundColor:color, borderColor:color, borderWidth:1};
}
function barChart(canvas, labels, datasets, title, yTitle, ann, tip) {
  new Chart(canvas, {
    type:'bar',
    data:{labels, datasets},
    options:{
      animation:false, responsive:true,
      plugins:{
        title:{display:true, text:title, font:{size:13, weight:'bold'}},
        legend:{display:false},
        annotation: ann ? {annotations: ann} : {},
        tooltip: tip ? {callbacks:tip} : {},
      },
      scales:{
        x:{ticks:{font:{size:11}}},
        y:{title:{display:true, text:yTitle}, beginAtZero:true, ticks:{font:{size:11}}},
      },
    },
  });
}
const ONE_LINE = {one:{type:'line', scaleID:'y', value:1, borderColor:'#9E9E9E',
                       borderWidth:1, borderDash:[4,4]}};

function addChart(parent, id, wide) {
  const wrap = document.createElement('div');
  wrap.className = 'chart-wrap' + (wide ? ' chart-wide' : '');
  const c = document.createElement('canvas');
  c.id = id;
  wrap.appendChild(c);
  parent.appendChild(wrap);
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

/* Explicit legend chip row, placed above each chart (matching the suite reports).
   Items are [color, label] or [color, label, dashed]. */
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

const KB_X = 'transition-table size (KB, int32 layout = |P|×256×4)';

/* ── Tab 1: synthetic cache cliff ── */
if (DATA.synth && DATA.synth.row.length) {
  const s = DATA.synth, p = addTab('syn', 'Synthetic cache cliff', true);
  const tip = c => c.dataset.label + ': ' + c.parsed.y.toFixed(3) +
                   ' ns  (k=' + c.raw.k + ', |P|=' + c.raw.P + ')';

  h3(p, 'ns / transition vs table size — row-major int32 vs symbol-major int16 (full 256)');
  legend(p, [['#B71C1C','row-major int32'], ['#7B1FA2','symbol-major int16 (full 256)']]);
  xyChart(addChart(grid(p), 'syn-ns', true), [
    ds('row-major int32', '#B71C1C', s.row),
    ds('symbol-major int16 (full 256)', '#7B1FA2', s.full),
  ], 'layout + width win', KB_X, 'ns / transition', 'logarithmic', cacheLines(), tip);

  h3(p, 'Alphabet-compression speedup vs table size — symbol-major int16 full 256 ÷ compressed');
  legend(p, [['#00897B','symbol int16 full 256 ÷ compressed (alphabet-compression speedup)'],
             ['#9E9E9E','baseline (×1, no win)']]);
  // Center the y-axis on ×1 so the subtle deviation from the baseline is visible.
  const shrDev = Math.max(0.02, ...s.shr.map(d => Math.abs(d.y - 1)));
  xyChart(addChart(grid(p), 'syn-ns-shrink', true), [
    ds('full 256 ÷ compressed', '#00897B', s.shr),
    {...BASELINE, data: s.shr.map(d => ({x:d.x, y:1}))},
  ], 'alphabet-compression speedup (full ÷ compressed) — y-axis centered on ×1',
     KB_X, 'speedup (×, >1 = compressed faster)', 'logarithmic', cacheLines(),
     null, true, [1 - shrDev * 1.15, 1 + shrDev * 1.15]);

  h3(p, 'Speedup vs table size — total layout win (row-major int32 → symbol int16 compressed)');
  legend(p, [['#1565C0','row-major int32 → symbol int16 compressed (total: layout + width + alphabet)'],
             ['#9E9E9E','baseline (×1, no win)']]);
  xyChart(addChart(grid(p), 'syn-spd', true), [
    ds('row int32 → symbol compressed (total)', '#1565C0', s.spd),
    {...BASELINE, data: s.spd.map(d => ({x:d.x, y:1}))},
  ], 'speedup (×, higher = faster lookup)', KB_X, 'speedup (×)', 'logarithmic', cacheLines());
}

/* ── Tab 2: real-world (.*-wrapped) — bar charts, one bar group per benchmark so
   it is unambiguous which value belongs to which signature ── */
if (DATA.real && DATA.real.row.length) {
  const r = DATA.real, p = addTab('real', 'Real-world (.* wrapped)', !(DATA.synth && DATA.synth.row.length));
  const names = r.row.map(d => d.bench);
  // |P| / table-KB footer for the tooltips (indexed by bar position).
  const meta = c => '|P|=' + r.row[c[0].dataIndex].P + ',  ' +
                    r.row[c[0].dataIndex].x + ' KB (int32 table)';

  h3(p, 'Layout speedup per benchmark — time row-major int32 ÷ time symbol-major int16');
  legend(p, [['#00897B','speedup row int32 → symbol int16'], ['#9E9E9E','baseline (×1)', true]]);
  barChart(addChart(grid(p), 'real-spd', true), names,
    [barDS('row int32 ÷ symbol int16', '#00897B', r.lay.map(d => d.y))],
    'speedup row int32 → symbol int16  (>1 = symbol faster)', 'speedup (×)',
    ONE_LINE, {label: c => 'speedup: ' + c.parsed.y.toFixed(2) + '×', footer: meta});

  h3(p, 'Per-layout speed per benchmark — ns / transition (lower = faster)');
  legend(p, [['#B71C1C','row-major int32'], ['#1565C0','symbol-major int16 (engine)']]);
  barChart(addChart(grid(p), 'real-ns', true), names, [
    barDS('row-major int32', '#B71C1C', r.row.map(d => d.y)),
    barDS('symbol-major int16', '#1565C0', r.sym.map(d => d.y)),
  ], 'ns / transition by layout', 'ns / transition', null,
     {label: c => c.dataset.label + ': ' + c.parsed.y.toFixed(3) + ' ns', footer: meta});
}

/* ── Tab 3: ILP gather sweep ── */
if (DATA.ilp) {
  const il = DATA.ilp, p = addTab('ilp', 'ILP gather', false);
  const gX = 'G — tiles interleaved (16 paths each)';

  h3(p, 'ns per transition vs G' + (il.ok ? '  (λ all MATCH)' : '  (λ FAIL)'));
  legend(p, [['#00897B','ns / lane-transition'], ['#e9a23b','ns / gather'],
             ['#c66','scalar baseline', true]]);
  const scal = {type:'line', scaleID:'y', value:il.scalar_ns, borderColor:'#c66',
    borderWidth:1.5, borderDash:[5,4],
    label:{display:true, content:'scalar '+il.scalar_ns.toFixed(2)+' ns/lane', position:'end',
           backgroundColor:'#c66', font:{size:10}}};
  new Chart(addChart(grid(p), 'ilp-ns', true), {type:'line',
    data:{datasets:[
      ds('ns / lane-transition', '#00897B', il.ns),
      {...ds('ns / gather', '#e9a23b', il.gth), yAxisID:'y2'},
    ]},
    options:{animation:false, responsive:true, parsing:false,
      plugins:{title:{display:true,text:'gather latency / throughput',font:{size:13,weight:'bold'}},
               legend:{display:false}, annotation:{annotations:{scal}}},
      scales:{x:{type:'linear',title:{display:true,text:gX},ticks:{font:{size:11}}},
              y:{title:{display:true,text:'ns / lane-transition'},beginAtZero:true},
              y2:{position:'right',title:{display:true,text:'ns / gather'},grid:{drawOnChartArea:false},beginAtZero:true}}}});

  h3(p, 'Speedup vs G — vs scalar (total) and vs G=1 (ILP latency-hiding only)');
  legend(p, [['#1565C0','vs scalar (total)'], ['#7B1FA2','vs G=1 (ILP only)'],
             ['#9E9E9E','baseline (×1)']]);
  xyChart(addChart(grid(p), 'ilp-spd', true), [
    ds('vs scalar (total)', '#1565C0', il.vss),
    ds('vs G=1 (ILP only)', '#7B1FA2', il.vg1),
    {...BASELINE, data: il.vss.map(d => ({x:d.x, y:1}))},
  ], 'gather speedup', gX, 'speedup (×)', 'linear', null);
} else {
  const p = addTab('ilp', 'ILP gather', false);
  const note = document.createElement('p');
  note.className = 'subtitle';
  note.innerHTML = 'No ILP data — the multi-tile gather sweep needs an AVX-512 build. ' +
                   'Run <code>make run-probes</code> on the x86 box.';
  p.appendChild(note);
}

/* ── Tab 4: path merging — the isolated gain of merging converging paths at the
   compaction boundaries, per reach kernel (drop-only vs drop+merge, same loop
   structure), plus the active-path decay that produces it ── */
if (DATA.merge && DATA.merge.rows.length) {
  const m = DATA.merge, p = addTab('mrg', 'Path merging', false);
  const names = m.rows.map(d => d.bench);
  const hasVec = m.rows.some(d => d.vec_mergex > 0);
  const meta = c => { const r = m.rows[c[0].dataIndex];
    return '|P|=' + r.P + ',  |I^Bmin|=' + r.V; };

  h3(p, 'Merging speedup per kernel — time drop-only ÷ time drop+merge (same phased loop)');
  legend(p, [['#1565C0','scalar'], ...(hasVec ? [['#7B1FA2','vector']] : []),
             ['#9E9E9E','baseline (×1, no gain)', true]]);
  barChart(addChart(grid(p), 'mrg-spd', true), names, [
    barDS('scalar drop ÷ merge', '#1565C0', m.rows.map(d => d.sc_mergex)),
    ...(hasVec ? [barDS('vector drop ÷ merge', '#7B1FA2', m.rows.map(d => d.vec_mergex))] : []),
  ], 'isolated merging gain  (>1 = merging faster)', 'speedup (×)',
     ONE_LINE, {label: c => c.dataset.label + ': ' + c.parsed.y.toFixed(2) + '×', footer: meta});

  h3(p, 'Why: mean active paths per character — dead-dropping alone vs with merging');
  legend(p, [['#B71C1C','drop-only (paths stay alive and converge)'],
             ['#00897B','drop + merge']]);
  barChart(addChart(grid(p), 'mrg-paths', true), names, [
    barDS('drop-only', '#B71C1C', m.rows.map(d => d.paths_drop)),
    barDS('drop + merge', '#00897B', m.rows.map(d => d.paths_merge)),
  ], 'mean active paths / char  (|I^Bmin| at chunk start; lower = less reach work)',
     'active paths / char', null,
     {label: c => c.dataset.label + ': ' + c.parsed.y.toFixed(2) + ' paths/char', footer: meta});

  h3(p, 'Absolute reach time per variant — whole capped input as one chunk');
  legend(p, [['#B71C1C','scalar seq (per-seed full chunk)'], ['#e9a23b','scalar drop-only'],
             ['#1565C0','scalar drop+merge (production)'],
             ...(hasVec ? [['#ce93d8','vector drop-only'], ['#7B1FA2','vector drop+merge (production)']] : [])]);
  barChart(addChart(grid(p), 'mrg-ms', true), names, [
    barDS('scalar seq', '#B71C1C', m.rows.map(d => d.sc_seq_ms)),
    barDS('scalar drop-only', '#e9a23b', m.rows.map(d => d.sc_drop_ms)),
    barDS('scalar drop+merge', '#1565C0', m.rows.map(d => d.sc_merge_ms)),
    ...(hasVec ? [barDS('vector drop-only', '#ce93d8', m.rows.map(d => d.vec_drop_ms)),
                  barDS('vector drop+merge', '#7B1FA2', m.rows.map(d => d.vec_merge_ms))] : []),
  ], 'reach time by kernel variant' + (m.ok ? '  (λ all MATCH)' : '  (λ FAIL)'), 'ms', null,
     {label: c => c.dataset.label + ': ' + c.parsed.y.toFixed(3) + ' ms', footer: meta});
}
</script>

</body>
</html>
"""


def main():
    sweep_path = sys.argv[1] if len(sys.argv) > 1 else 'bench_cache/sweep.csv'
    out_path   = sys.argv[2] if len(sys.argv) > 2 else 'bench_cache/probes.html'
    ilp_path   = sys.argv[3] if len(sys.argv) > 3 else None
    real_path  = sys.argv[4] if len(sys.argv) > 4 else None
    merge_path = sys.argv[5] if len(sys.argv) > 5 else 'bench_cache/merge.csv'

    synth_rows = read_rows(sweep_path)
    if not synth_rows and not read_rows(real_path):
        sys.exit(f"no data in {sweep_path}")

    def pts(rows, xcol, ycol, **extra):
        out = []
        for r in rows:
            d = {"x": float(r[xcol]), "y": float(r[ycol])}
            for k, c in extra.items():
                d[k] = r[c]
            out.append(d)
        return out

    synth = {
        "row":  pts(synth_rows, "kb32", "row_ns",  k="k", P="P"),
        "full": pts(synth_rows, "kb32", "full_ns", k="k", P="P"),
        "comp": pts(synth_rows, "kb32", "comp_ns", k="k", P="P"),
        "spd":  pts(synth_rows, "kb32", "speedup"),
        "shr":  pts(synth_rows, "kb32", "shrink"),
    }

    real_rows = read_rows(real_path)
    real = {
        "row": pts(real_rows, "kb32", "row_ns", bench="bench", P="P"),
        "sym": pts(real_rows, "kb32", "sym_ns", bench="bench", P="P"),
        "lay": pts(real_rows, "kb32", "layx",   bench="bench", P="P"),
    }

    ilp_rows = read_rows(ilp_path)
    ilp = None
    if ilp_rows:
        ilp = {
            "ns":  pts(ilp_rows, "G", "ns_lane"),
            "gth": pts(ilp_rows, "G", "ns_gather"),
            "vss": pts(ilp_rows, "G", "vs_scalar"),
            "vg1": pts(ilp_rows, "G", "vs_g1"),
            "scalar_ns": float(ilp_rows[0]["scalar_ns"]),
            "ok": all(r["lambda"] == "MATCH" for r in ilp_rows),
        }

    merge_rows = read_rows(merge_path)
    merge = None
    if merge_rows:
        num = ("paths_drop", "paths_merge", "sc_seq_ms", "sc_drop_ms", "sc_merge_ms",
               "vec_drop_ms", "vec_merge_ms", "sc_mergex", "vec_mergex")
        merge = {
            "rows": [{"bench": r["bench"], "P": r["P"], "V": r["V"],
                      **{k: float(r[k]) for k in num}} for r in merge_rows],
            "ok": all(r["lambda"] == "MATCH" for r in merge_rows),
        }

    l1, l2 = cache_sizes_kb()
    data = {"l1": l1, "l2": l2, "synth": synth, "real": real, "ilp": ilp,
            "merge": merge}

    html = (HTML
            .replace('CHART_DATA_PLACEHOLDER', json.dumps(data, indent=1))
            .replace('MACHINE_INFO_PLACEHOLDER', machine_info())
            .replace('L1_PLACEHOLDER', str(l1 or '?'))
            .replace('L2_PLACEHOLDER', str(l2 or '?')))

    Path(out_path).write_text(html, encoding='utf-8')
    print(f"→ {out_path}")


if __name__ == '__main__':
    main()
