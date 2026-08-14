#!/usr/bin/env python3
"""
viz/plot_bench.py — Interactive HTML visualisation of C++ and Java RI-DFA benchmarks.

Reads out/cpp_bench.txt and out/java_bench_abs.txt and generates
out/bench_plot.html with these tabs:

  Tab 1 — Absolute Time [ms]  : RI-DFA and DFA wall-clock times for C++ and Java
  Tab 2 — Speedup              : time_DFA / time_RI-DFA ratio for C++ and Java
  Tab 3 — Transitions          : DFA/RI-DFA and NFA/RI-DFA transition-count ratios
  Tab 4 — Automata             : RI-DFA vs DFA structural comparison table
                                 (state counts and per-chunk speculative starts)
  Tab 4 — C++ vs Java (RI-DFA) : present only when Java data is available

The timing tabs each have a 2 × 3 grid of line charts, one per text length;
the Automata tab is a single comparison table.

Usage (from engine/):
  python3 viz/plot_bench.py
  python3 viz/plot_bench.py [cpp_bench] [java_bench] [output_html]
"""

import os
import platform
import re
import subprocess
import sys
import json
from pathlib import Path

# ── Machine info ─────────────────────────────────────────────────────────────

def _run(*cmd):
    """Run a command and return stripped stdout, or '' on failure."""
    try:
        return subprocess.run(list(cmd), capture_output=True, text=True,
                              timeout=3).stdout.strip()
    except Exception:
        return ''


def get_machine_info():
    """Return a human-readable one-liner describing the current machine."""
    sys_name = platform.system()   # 'Darwin', 'Linux', 'Windows'

    # ── CPU model ─────────────────────────────────────────────────────────────
    cpu = ''
    if sys_name == 'Darwin':
        cpu = _run('sysctl', '-n', 'machdep.cpu.brand_string')
        if not cpu:                                 # Apple Silicon path
            cpu = _run('sysctl', '-n', 'hw.model')
    elif sys_name == 'Linux':
        try:
            for line in open('/proc/cpuinfo'):
                if 'model name' in line:
                    cpu = line.split(':', 1)[1].strip()
                    break
        except OSError:
            pass
    elif sys_name == 'Windows':
        cpu = _run('wmic', 'cpu', 'get', 'Name', '/value').replace('Name=', '').strip()
    if not cpu:
        cpu = platform.processor() or 'unknown CPU'

    # ── Core counts ───────────────────────────────────────────────────────────
    logical = os.cpu_count() or '?'
    physical = None
    if sys_name == 'Darwin':
        v = _run('sysctl', '-n', 'hw.physicalcpu')
        if v.isdigit(): physical = int(v)
    elif sys_name == 'Linux':
        v = _run('nproc', '--all')
        if v.isdigit(): physical = int(v)

    cores = f"{physical} cores / {logical} hw threads" if physical else f"{logical} hw threads"

    # ── RAM ───────────────────────────────────────────────────────────────────
    ram = ''
    if sys_name == 'Darwin':
        v = _run('sysctl', '-n', 'hw.memsize')
        if v.isdigit(): ram = f"{int(v) // (1024**3)} GB RAM"
    elif sys_name == 'Linux':
        try:
            for line in open('/proc/meminfo'):
                if line.startswith('MemTotal'):
                    kb = int(line.split()[1])
                    ram = f"{kb // (1024**2)} GB RAM"
                    break
        except OSError:
            pass

    # ── OS ────────────────────────────────────────────────────────────────────
    if sys_name == 'Darwin':
        ver = _run('sw_vers', '-productVersion')
        os_str = f"macOS {ver}" if ver else 'macOS'
    elif sys_name == 'Linux':
        os_str = f"Linux {platform.release()}"
    else:
        os_str = f"{sys_name} {platform.release()}"

    parts = [p for p in [cpu, cores, ram, os_str] if p]
    return ' · '.join(parts)


# ── Parser ────────────────────────────────────────────────────────────────────

def _parse_table(lines, start_idx):
    """
    Parse a [threads][text_length] table starting at the column-header line.
    Returns (threads, lengths, matrix) where matrix[thread][length] = float.
    """
    col_line = lines[start_idx].strip()
    lengths  = col_line.split()           # e.g. ['410K', '819K', '2M', …]

    threads, matrix = [], {}
    for line in lines[start_idx + 1:]:
        stripped = line.strip()
        if not stripped:
            break
        parts = stripped.split()
        if not parts or not parts[0].lstrip('-').isdigit():
            break
        t = int(parts[0])
        vals = parts[1:]
        if len(vals) != len(lengths):
            break
        threads.append(t)
        matrix[t] = {lengths[k]: float(vals[k]) for k in range(len(lengths))}

    return threads, lengths, matrix


def parse_bench_file(path):
    """
    Parse a benchmark output file.
    Returns a dict with keys 'speedup', 'ridfa_ms', 'dfa_ms',
    each as (threads, lengths, matrix), taken from the 'increasing threads' sweep.
    Returns None if the file is missing or unparseable.
    """
    p = Path(path)
    if not p.exists():
        return None
    lines = p.read_text().splitlines()

    # Find the 'increasing threads' sweep and its end
    sweep_start = None
    for i, line in enumerate(lines):
        if 'increasing threads' in line:
            sweep_start = i
            break
    if sweep_start is None:
        return None

    sweep_end = len(lines)
    for i in range(sweep_start + 5, len(lines)):
        if re.search(r'recognizion using \d+ threads\b', lines[i]):
            sweep_end = i
            break
    sweep = lines[sweep_start:sweep_end]

    def find_table(keyword):
        # Timing tables suffix with [text length]; transition tables with [lengths].
        pat = re.compile(re.escape(keyword) +
                         r'.*\[n\. of threads\]\[(?:text length|lengths)\]', re.IGNORECASE)
        for i, line in enumerate(sweep):
            if pat.search(line):
                # Next non-blank line is the column header
                for j in range(i + 1, len(sweep)):
                    if sweep[j].strip():
                        return _parse_table(sweep, j)
        return None

    return {
        'speedup':        find_table('time speedup of RI-DFA vs DFA (time DFA / time RI-DFA)'),
        'ridfa_ms':       find_table('absolute time RI-DFA [ms]'),
        'dfa_ms':         find_table('absolute time DFA [ms]'),
        'trans_dfa':      find_table('transition ratio of RI-DFA vs DFA'),
        'trans_nfa':      find_table('transition ratio of RI-DFA vs NFA'),
        # Vector RI-DFA tables (present only when a run was done with --engines
        # simd on an AVX-512 build). The distinct '-SIMD' headers do not collide
        # with the scalar 'RI-DFA [ms]' / 'RI-DFA vs DFA' keywords above.
        'ridfa_simd_ms':  find_table('absolute time RI-DFA-SIMD [ms]'),
        'speedup_simd':   find_table('time speedup of RI-DFA-SIMD vs DFA (time DFA / time RI-DFA-SIMD)'),
    }


def parse_automata_stats(text):
    """
    Extract the one-line automata summary the C++ benchmark prints once per run:

      automata: |Q_N|=2  |DFA_powerset|=3  |DFA_min|=2  RI-DFA |P|=4  |I^Bmin|=2

    Returns a dict of ints (nfa, dfa_powerset, dfa_min, ridfa, ibmin) or None.
    """
    if not text:
        return None
    m = re.search(
        r'automata:\s*\|Q_N\|=(\d+)\s+\|DFA_powerset\|=(\d+)\s+'
        r'\|DFA_min\|=(\d+)\s+RI-DFA\s*\|P\|=(\d+)\s+\|I\^Bmin\|=(\d+)',
        text)
    if not m:
        return None
    return {
        'nfa':          int(m.group(1)),
        'dfa_powerset': int(m.group(2)),
        'dfa_min':      int(m.group(3)),
        'ridfa':        int(m.group(4)),
        'ibmin':        int(m.group(5)),
    }


# ── Chart data preparation ────────────────────────────────────────────────────

def _table_lengths(*sources):
    """
    Pull the ordered text-length labels (e.g. ['410K', …] or ['62K', …, '1M'])
    straight from whichever parsed table has data — benchmarks vary in how
    many lengths they sweep and what they're called (run_bigdata's fixed
    410K-13M set vs. a custom benchmark's corpus-file-derived lengths).
    """
    for src in sources:
        if not src:
            continue
        for key in ('speedup', 'ridfa_ms', 'dfa_ms'):
            table = src.get(key)
            if table and table[1]:
                return table[1]
    return []


def _series(table, length):
    """Return (threads, values) lists for one text length from a table, sorted by thread."""
    if table is None:
        return [], []
    threads, _, matrix = table
    xs, ys = [], []
    for t in sorted(threads):
        if length in matrix.get(t, {}):
            xs.append(t)
            ys.append(matrix[t][length])
    return xs, ys


def build_chart_data(cpp, java):
    """
    Build JSON-serialisable chart data for both tabs.
    Returns a dict consumed directly by the embedded JavaScript.
    """
    lengths = _table_lengths(cpp, java)

    # has_java drives both the legend and dataset rendering in the browser
    has_java = java is not None
    out = {'lengths': lengths, 'has_java': has_java, 'abs': {}, 'speedup': {}}

    for label, src, table_key in [
        ('cpp_ridfa',  cpp,  'ridfa_ms'),
        ('cpp_dfa',    cpp,  'dfa_ms'),
        ('java_ridfa', java, 'ridfa_ms'),
        ('java_dfa',   java, 'dfa_ms'),
    ]:
        table = src.get(table_key) if src else None
        per_length = {}
        for length in lengths:
            xs, ys = _series(table, length)
            per_length[length] = {'x': xs, 'y': ys}
        out['abs'][label] = per_length

    for label, src in [('cpp', cpp), ('java', java)]:
        table = src.get('speedup') if src else None
        per_length = {}
        for length in lengths:
            xs, ys = _series(table, length)
            per_length[length] = {'x': xs, 'y': ys}
        out['speedup'][label] = per_length

    # Tab 3: Java RI-DFA time / C++ RI-DFA time per (thread, length) cell.
    # Ratio > 1 means C++ is faster; only populated when both sources exist.
    out['cpp_vs_java'] = {}
    for length in lengths:
        cpp_s  = out['abs']['cpp_ridfa'][length]
        java_s = out['abs']['java_ridfa'][length]
        xs, ys = [], []
        java_map = {t: v for t, v in zip(java_s['x'], java_s['y'])}
        for t, cv in zip(cpp_s['x'], cpp_s['y']):
            if t in java_map and cv and cv > 0:
                xs.append(t)
                ys.append(java_map[t] / cv)
        out['cpp_vs_java'][length] = {'x': xs, 'y': ys}

    # Transition-count ratios (DFA/RI-DFA and NFA/RI-DFA). These are exact counts,
    # identical between C++ and Java, so read them from whichever source has them.
    tsrc      = cpp or java or {}
    trans_dfa = tsrc.get('trans_dfa')
    trans_nfa = tsrc.get('trans_nfa')
    out['has_trans'] = trans_dfa is not None
    out['trans'] = {}
    for length in lengths:
        dx, dy = _series(trans_dfa, length)
        nx, ny = _series(trans_nfa, length)
        out['trans'][length] = {'dfa': {'x': dx, 'y': dy},
                                'nfa': {'x': nx, 'y': ny}}

    return out


# ── HTML template ─────────────────────────────────────────────────────────────

HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>RI-DFA Benchmark</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.0/dist/chart.umd.min.js"></script>
<style>
  body{font-family:Arial,sans-serif;margin:16px;background:#f5f5f5;color:#212121}
  h2{margin:0 0 4px}
  .subtitle{color:#555;margin:0 0 4px;font-size:13px}
  .machine{color:#777;margin:0 0 14px;font-size:11px;font-family:monospace}
  code{background:#eee;padding:1px 4px;border-radius:3px;font-size:12px}

  /* ── tabs ── */
  .tab-bar{display:flex;gap:0;margin-bottom:-1px;border-bottom:1px solid #ccc}
  .tab-btn{padding:8px 22px;cursor:pointer;border:1px solid transparent;
           border-bottom:none;border-radius:4px 4px 0 0;background:#e8e8e8;
           font-size:13px;font-weight:500;color:#555;transition:background .15s}
  .tab-btn:hover{background:#f0f0f0}
  .tab-btn.active{background:white;border-color:#ccc;color:#000;font-weight:600}
  .tab-panel{display:none;border:1px solid #ccc;border-radius:0 4px 4px 4px;
             background:white;padding:14px}
  .tab-panel.active{display:block}

  /* ── shared legend ── */
  .legend{display:flex;flex-wrap:wrap;gap:8px 18px;margin-bottom:12px;
          padding:8px 12px;background:#fafafa;border:1px solid #e0e0e0;
          border-radius:4px;font-size:12px}
  .leg-item{display:flex;align-items:center;gap:5px}
  .leg-line{display:inline-block;width:28px;height:3px;border-radius:2px}
  .leg-line.dashed{background:none !important;
    border-bottom:2px dashed currentColor;height:0;margin-top:3px}

  /* ── chart grid ── */
  .chart-grid{display:grid;grid-template-columns:repeat(3,1fr);gap:12px}
  .chart-wrap{background:white;border:1px solid #e0e0e0;border-radius:4px;
              padding:8px;position:relative}

  /* ── automata comparison table ── */
  .aut-note{font-size:13px;color:#444;max-width:780px;line-height:1.55;margin:2px 0 16px}
  .aut-table{border-collapse:collapse;font-size:13px;min-width:580px}
  .aut-table th,.aut-table td{border:1px solid #ddd;padding:7px 14px;text-align:left}
  .aut-table thead th{background:#eceff1;font-weight:600}
  .aut-table td:not(:first-child){text-align:right;font-variant-numeric:tabular-nums}
  .aut-table tbody tr:nth-child(even){background:#fafafa}
  .aut-table .shared{text-align:center;color:#555;font-style:italic}
  .aut-table .muted{color:#999;font-weight:400;font-size:11px}
  .aut-table .aut-highlight td{background:#e8f5e9;font-weight:600}
</style>
</head>
<body>

<h2>RI-DFA vs DFA - Parallel Recognition Benchmark</h2>
<p class="subtitle">
  Regex: <code>REGEX_PLACEHOLDER</code> &nbsp;·&nbsp; text: <em>TEXT_DESC_PLACEHOLDER</em>
  &nbsp;·&nbsp; threads: 2 … 66, step 8
</p>
<p class="machine">&#x1F4BB; MACHINE_INFO_PLACEHOLDER</p>

<div class="tab-bar">
  <div class="tab-btn active" onclick="showTab('abs',this)">Absolute Time [ms]</div>
  <div class="tab-btn"        onclick="showTab('spd',this)">Speedup  (DFA / RI-DFA)</div>
  TRANS_TAB_BTN
  AUTOMATA_TAB_BTN
  COMPARE_TAB_BTN
</div>

<!-- ── Tab 1: Absolute Time ── -->
<div id="abs" class="tab-panel active">
  <div class="legend">
    <span class="leg-item">
      <span class="leg-line" style="background:#1565C0"></span> C++ RI-DFA
    </span>
    <span class="leg-item">
      <span class="leg-line" style="background:#B71C1C"></span> C++ DFA
    </span>
    ABS_JAVA_LEGEND
  </div>
  <div class="chart-grid" id="abs-grid"></div>
</div>

<!-- ── Tab 2: Speedup ── -->
<div id="spd" class="tab-panel">
  <div class="legend">
    <span class="leg-item">
      <span class="leg-line" style="background:#1565C0"></span> C++ speedup
    </span>
    SPD_JAVA_LEGEND
    <span class="leg-item" style="color:#888">
      <span class="leg-line" style="background:#9E9E9E"></span> baseline (ratio&thinsp;=&thinsp;1)
    </span>
  </div>
  <div class="chart-grid" id="spd-grid"></div>
</div>

TRANS_TAB_PANEL

AUTOMATA_TAB_PANEL

COMPARE_TAB_PANEL

<script>
const DATA = CHART_DATA_PLACEHOLDER;

const LENGTHS = DATA.lengths;

/* Chart.js dataset defaults */
function ds(label, color, dashed, data) {
  return {
    label, data,
    borderColor: color, backgroundColor: color,
    borderWidth: 2,
    borderDash: dashed ? [6, 3] : [],
    pointRadius: 3, pointHoverRadius: 5,
    fill: false, tension: 0.1,
  };
}

function makeCanvas(id) {
  const wrap = document.createElement('div');
  wrap.className = 'chart-wrap';
  const c = document.createElement('canvas');
  c.id = id;
  wrap.appendChild(c);
  return {wrap, canvas: c};
}

/* ── Build absolute-time charts ─────────────────────────────────────────── */
const absGrid = document.getElementById('abs-grid');

LENGTHS.forEach(function(len) {
  const get = function(key) {
    const s = DATA.abs[key][len];
    return {x: s.x, y: s.y};
  };

  // Merge x-axes (thread counts) across all series
  const allX = [...new Set([
    ...get('cpp_ridfa').x, ...get('cpp_dfa').x,
    ...get('java_ridfa').x, ...get('java_dfa').x,
  ])].sort((a,b) => a-b);

  function yAt(series, x) {
    const i = series.x.indexOf(x);
    return i >= 0 ? series.y[i] : null;
  }

  const datasets = [];
  const cri = get('cpp_ridfa'),  cdfa = get('cpp_dfa');
  const jri = get('java_ridfa'), jdfa = get('java_dfa');
  if (cri.x.length)  datasets.push(ds('C++ RI-DFA',  '#1565C0', false, allX.map(x => yAt(cri, x))));
  if (cdfa.x.length) datasets.push(ds('C++ DFA',     '#B71C1C', false, allX.map(x => yAt(cdfa, x))));
  if (DATA.has_java && jri.x.length)  datasets.push(ds('Java RI-DFA', '#42A5F5', true,  allX.map(x => yAt(jri, x))));
  if (DATA.has_java && jdfa.x.length) datasets.push(ds('Java DFA',    '#EF5350', true,  allX.map(x => yAt(jdfa, x))));

  const {wrap, canvas} = makeCanvas('abs-' + len);
  absGrid.appendChild(wrap);

  new Chart(canvas, {
    type: 'line',
    data: { labels: allX, datasets },
    options: {
      animation: false, responsive: true,
      plugins: {
        title: { display: true, text: len, font: {size:13, weight:'bold'} },
        legend: { display: false },
      },
      scales: {
        x: { title: { display: true, text: 'threads' }, ticks: {font:{size:11}} },
        y: { title: { display: true, text: 'time [ms]' }, beginAtZero: true,
             ticks: {font:{size:11}} },
      },
    },
  });
});

/* ── Build speedup charts ────────────────────────────────────────────────── */
const spdGrid = document.getElementById('spd-grid');

LENGTHS.forEach(function(len) {
  const cpp  = DATA.speedup.cpp[len];
  const java = DATA.speedup.java[len];

  const allX = [...new Set([
    ...cpp.x, ...(DATA.has_java ? java.x : []),
  ])].sort((a,b) => a-b);

  function yAt(series, x) {
    const i = series.x.indexOf(x);
    return i >= 0 ? series.y[i] : null;
  }

  const datasets = [];
  if (cpp.x.length)
    datasets.push(ds('C++',  '#1565C0', false, allX.map(x => yAt(cpp, x))));
  if (DATA.has_java && java.x.length)
    datasets.push(ds('Java', '#E65100', true,  allX.map(x => yAt(java, x))));

  // Reference line y=1 (ratio=1 means no speedup)
  if (allX.length) {
    datasets.push({
      label: 'baseline',
      data: allX.map(() => 1),
      borderColor: '#9E9E9E', borderWidth: 1,
      borderDash: [4, 4], pointRadius: 0, fill: false,
    });
  }

  const {wrap, canvas} = makeCanvas('spd-' + len);
  spdGrid.appendChild(wrap);

  new Chart(canvas, {
    type: 'line',
    data: { labels: allX, datasets },
    options: {
      animation: false, responsive: true,
      plugins: {
        title: { display: true, text: len, font: {size:13, weight:'bold'} },
        legend: { display: false },
      },
      scales: {
        x: { title: { display: true, text: 'threads' }, ticks: {font:{size:11}} },
        y: { title: { display: true, text: 'DFA / RI-DFA' }, ticks: {font:{size:11}} },
      },
    },
  });
});

/* ── Build transition-ratio charts ───────────────────────────────────────── */
if (DATA.has_trans) {
  const trnGrid = document.getElementById('trn-grid');

  LENGTHS.forEach(function(len) {
    const d = DATA.trans[len].dfa;
    const n = DATA.trans[len].nfa;

    const allX = [...new Set([...d.x, ...n.x])].sort((a,b) => a-b);

    function yAt(series, x) {
      const i = series.x.indexOf(x);
      return i >= 0 ? series.y[i] : null;
    }

    const datasets = [];
    if (d.x.length) datasets.push(ds('DFA / RI-DFA', '#2E7D32', false, allX.map(x => yAt(d, x))));
    if (n.x.length) datasets.push(ds('NFA / RI-DFA', '#9C6ADE', true,  allX.map(x => yAt(n, x))));
    if (allX.length)
      datasets.push({ label: 'baseline', data: allX.map(() => 1),
                      borderColor: '#9E9E9E', borderWidth: 1,
                      borderDash: [4, 4], pointRadius: 0, fill: false });

    const {wrap, canvas} = makeCanvas('trn-' + len);
    trnGrid.appendChild(wrap);

    new Chart(canvas, {
      type: 'line',
      data: { labels: allX, datasets },
      options: {
        animation: false, responsive: true,
        plugins: {
          title: { display: true, text: len, font: {size:13, weight:'bold'} },
          legend: { display: false },
        },
        scales: {
          x: { title: { display: true, text: 'threads' }, ticks: {font:{size:11}} },
          y: { title: { display: true, text: 'transitions ratio' }, beginAtZero: true,
               ticks: {font:{size:11}} },
        },
      },
    });
  });
}

/* ── Build C++ vs Java RI-DFA comparison charts ──────────────────────────── */
if (DATA.has_java) {
  const cmpGrid = document.getElementById('cmp-grid');

  LENGTHS.forEach(function(len) {
    const ratio = DATA.cpp_vs_java[len];
    const allX  = [...ratio.x].sort((a,b) => a-b);

    function yAt(series, x) {
      const i = series.x.indexOf(x);
      return i >= 0 ? series.y[i] : null;
    }

    const datasets = [];
    if (ratio.x.length)
      datasets.push(ds('Java / C++ RI-DFA time', '#7B1FA2', false,
                       allX.map(x => yAt(ratio, x))));
    if (allX.length)
      datasets.push({ label: 'baseline', data: allX.map(() => 1),
                      borderColor: '#9E9E9E', borderWidth: 1,
                      borderDash: [4, 4], pointRadius: 0, fill: false });

    const {wrap, canvas} = makeCanvas('cmp-' + len);
    cmpGrid.appendChild(wrap);

    new Chart(canvas, {
      type: 'line',
      data: { labels: allX, datasets },
      options: {
        animation: false, responsive: true,
        plugins: {
          title: { display: true, text: len, font: {size:13, weight:'bold'} },
          legend: { display: false },
        },
        scales: {
          x: { title: { display: true, text: 'threads' }, ticks: {font:{size:11}} },
          y: { title: { display: true, text: 'Java time ∕ C++ time' },
               ticks: {font:{size:11}} },
        },
      },
    });
  });
}

/* ── Tab switching ───────────────────────────────────────────────────────── */
function showTab(id, btn) {
  document.querySelectorAll('.tab-panel').forEach(p => p.classList.remove('active'));
  document.querySelectorAll('.tab-btn').forEach(b => b.classList.remove('active'));
  document.getElementById(id).classList.add('active');
  btn.classList.add('active');
}
</script>

</body>
</html>
"""


TRANS_PANEL = """
<!-- ── Transition-ratio charts ── -->
<div id="trn" class="tab-panel">
  <div class="legend">
    <span class="leg-item">
      <span class="leg-line" style="background:#2E7D32"></span> DFA ∕ RI-DFA transitions
    </span>
    <span class="leg-item">
      <span class="leg-line dashed" style="color:#9C6ADE"></span> NFA ∕ RI-DFA transitions
    </span>
    <span class="leg-item" style="color:#888">
      <span class="leg-line" style="background:#9E9E9E"></span> baseline (ratio&thinsp;=&thinsp;1)
    </span>
  </div>
  <p class="subtitle" style="margin:0 0 10px">
    Total δ-transitions fired across all chunk automata, summed over the speculative
    runs — ratio&nbsp;&gt;&nbsp;1 means RI-DFA executes fewer transitions than the
    DFA (or NFA) for the same recognition.
  </p>
  <div class="chart-grid" id="trn-grid"></div>
</div>
"""


AUTOMATA_PANEL_TEMPLATE = """
<!-- ── Tab 3: Automata structural comparison ── -->
<div id="aut" class="tab-panel">
  <p class="aut-note">
    Structural comparison of the two recognition automata built from the same NFA
    (|Q<sub>N</sub>|&thinsp;=&thinsp;{nfa}). In parallel recognition the text is
    split into <em>n</em> chunks: chunk&nbsp;1 starts from the single real initial
    state, while chunks&nbsp;2…n must <em>speculate</em> over every possible entry
    state and discard the wrong runs afterwards. The RI-DFA's reduced initial-state
    interface |I<sup>B</sup><sub>min</sub>| is what shrinks that per-chunk
    speculation — fewer speculative runs per chunk than the DFA's full state set.
  </p>
  <table class="aut-table">
    <thead>
      <tr><th>Metric</th><th>DFA (minimized)</th><th>RI-DFA</th></tr>
    </thead>
    <tbody>
      <tr><td>Source NFA states &nbsp;|Q<sub>N</sub>|</td>
          <td colspan="2" class="shared">{nfa} (shared)</td></tr>
      <tr><td>Powerset states (before minimization)</td>
          <td>{dfa_powerset}</td><td class="muted">— n/a</td></tr>
      <tr><td>Automaton states</td>
          <td>{dfa_min}</td>
          <td>{ridfa}&nbsp;<span class="muted">(|P|)</span></td></tr>
      <tr><td>Initial states — chunk&nbsp;1 (CA<sub>1</sub>, real start)</td>
          <td>1</td><td>1</td></tr>
      <tr><td>Initial states — chunks&nbsp;2…n (speculation, CA<sub>k</sub>)</td>
          <td>{dfa_min}&nbsp;<span class="muted">(all states)</span></td>
          <td>{ibmin}&nbsp;<span class="muted">(|I<sup>B</sup><sub>min</sub>|)</span></td></tr>
      <tr class="aut-highlight">
          <td>Speculative starts per chunk — DFA ∕ RI-DFA ratio
              <span class="muted">(&gt;1 ⇒ RI-DFA speculates less)</span></td>
          <td colspan="2">×{red}</td></tr>
    </tbody>
  </table>
</div>
"""


# ── Main ──────────────────────────────────────────────────────────────────────

def main():
    cpp_path  = sys.argv[1] if len(sys.argv) > 1 else 'out/cpp_bench.txt'
    java_path = sys.argv[2] if len(sys.argv) > 2 else 'out/java_bench_abs.txt'
    out_path  = sys.argv[3] if len(sys.argv) > 3 else 'out/bench_plot.html'

    # Empty string means "no Java" (used by run-bench-custom)
    if java_path == '':
        java_path = None

    cpp  = parse_bench_file(cpp_path)
    java = parse_bench_file(java_path) if java_path else None

    if cpp  is None: print(f"WARN: {cpp_path} not found or unparseable", file=sys.stderr)
    if java is None and java_path: print(f"WARN: {java_path} not found or unparseable", file=sys.stderr)

    if cpp is None and java is None:
        print("Error: no benchmark data — run 'make run-bench' first.", file=sys.stderr)
        sys.exit(1)

    # Extract regex from the output header — two header styles in use:
    #   default/bigdata benchmarks:  "  regex:   ((hfj)z)*"
    #   custom positional benchmarks: "regex file: <path>  ->  <regex>"
    #                              or "regex (literal): <regex>"
    def extract_regex(text):
        if not text: return None
        for line in text.splitlines():
            s = line.strip()
            if not s.startswith('regex'):
                continue
            if '->' in s:
                return s.rsplit('->', 1)[1].strip()
            if ':' in s:
                return s.split(':', 1)[1].strip()
        return None

    cpp_text  = Path(cpp_path).read_text() if cpp else None
    java_text = Path(java_path).read_text() if (java and java_path) else None
    regex = (extract_regex(cpp_text) or
             extract_regex(java_text) or
             '?')

    chart_data = build_chart_data(cpp, java)
    lengths    = chart_data['lengths']

    # Describe the benchmark text — two styles in use:
    #   default/bigdata benchmarks: a single piece repeated to several lengths
    #   custom positional benchmarks: a list of corpus files, one per length
    def describe_text(text):
        if not text: return None
        m = re.search(r"text:\s+'([^']+)'\s+repeated to (\d+) lengths", text)
        if m:
            return f"'{m.group(1)}' repeated to {m.group(2)} lengths"
        files = re.findall(r'^text file: (\S+)', text, re.MULTILINE)
        if files:
            noun = 'file' if len(files) == 1 else 'files'
            length_list = ', '.join(lengths) if lengths else '?'
            return f"{len(files)} corpus {noun} ({length_list})"
        return None

    text_desc = (describe_text(cpp_text) or
                 describe_text(java_text) or
                 '?')

    machine_info = get_machine_info()

    # Java legend items are conditional on whether Java data is present
    abs_java_legend = (
        '<span class="leg-item">'
        '<span class="leg-line dashed" style="color:#42A5F5"></span> Java RI-DFA'
        '</span>'
        '<span class="leg-item">'
        '<span class="leg-line dashed" style="color:#EF5350"></span> Java DFA'
        '</span>'
    ) if chart_data.get('has_java') else ''

    spd_java_legend = (
        '<span class="leg-item">'
        '<span class="leg-line dashed" style="color:#E65100"></span> Java speedup'
        '</span>'
    ) if chart_data.get('has_java') else ''

    # Transition-ratio tab — shown whenever the benchmark emitted the transition
    # tables (i.e. it was not run with --no-trans). Works for both make targets.
    if chart_data.get('has_trans'):
        trans_tab_btn   = '<div class="tab-btn" onclick="showTab(\'trn\',this)">Transitions</div>'
        trans_tab_panel = TRANS_PANEL
    else:
        trans_tab_btn   = ''
        trans_tab_panel = ''

    # Automata comparison tab — shown whenever the C++ (or Java) output carried
    # the one-line automata summary. Independent of whether Java data is present.
    stats = parse_automata_stats(cpp_text) or parse_automata_stats(java_text)
    if stats:
        red = stats['dfa_min'] / stats['ibmin'] if stats['ibmin'] else 0.0
        automata_tab_btn   = '<div class="tab-btn" onclick="showTab(\'aut\',this)">Automata</div>'
        automata_tab_panel = AUTOMATA_PANEL_TEMPLATE.format(
            nfa=stats['nfa'], dfa_powerset=stats['dfa_powerset'],
            dfa_min=stats['dfa_min'], ridfa=stats['ridfa'],
            ibmin=stats['ibmin'], red=f"{red:.1f}")
    else:
        automata_tab_btn   = ''
        automata_tab_panel = ''

    if chart_data.get('has_java'):
        compare_tab_btn   = '<div class="tab-btn" onclick="showTab(\'cmp\',this)">C++ vs Java (RI-DFA)</div>'
        compare_tab_panel = (
            '\n<!-- ── Tab 3: C++ vs Java RI-DFA speedup ── -->\n'
            '<div id="cmp" class="tab-panel">\n'
            '  <div class="legend">\n'
            '    <span class="leg-item">'
            '<span class="leg-line" style="background:#7B1FA2"></span>'
            ' Java&thinsp;/&thinsp;C++ RI-DFA time ratio'
            '</span>\n'
            '    <span class="leg-item" style="color:#888">'
            '<span class="leg-line" style="background:#9E9E9E"></span>'
            ' baseline (ratio&thinsp;=&thinsp;1, C++ and Java equally fast)'
            '</span>\n'
            '  </div>\n'
            '  <div class="chart-grid" id="cmp-grid"></div>\n'
            '</div>'
        )
    else:
        compare_tab_btn   = ''
        compare_tab_panel = ''

    html = (HTML
            .replace('CHART_DATA_PLACEHOLDER',   json.dumps(chart_data, indent=2))
            .replace('MACHINE_INFO_PLACEHOLDER',  machine_info)
            .replace('REGEX_PLACEHOLDER',         regex)
            .replace('TEXT_DESC_PLACEHOLDER',     text_desc)
            .replace('ABS_JAVA_LEGEND',           abs_java_legend)
            .replace('SPD_JAVA_LEGEND',           spd_java_legend)
            .replace('TRANS_TAB_BTN',             trans_tab_btn)
            .replace('TRANS_TAB_PANEL',           trans_tab_panel)
            .replace('AUTOMATA_TAB_BTN',          automata_tab_btn)
            .replace('AUTOMATA_TAB_PANEL',        automata_tab_panel)
            .replace('COMPARE_TAB_BTN',           compare_tab_btn)
            .replace('COMPARE_TAB_PANEL',         compare_tab_panel))

    Path(out_path).write_text(html, encoding='utf-8')
    print(f"→ {out_path}")


if __name__ == '__main__':
    main()
