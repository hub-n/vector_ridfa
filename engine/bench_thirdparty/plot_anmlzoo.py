#!/usr/bin/env python3
"""
bench_thirdparty/plot_anmlzoo.py — combined HTML report for a benchmark suite.

Takes several benchmark output files (as produced by `bin/bench` in custom
mode) and renders them into a single HTML file:

  Tab "Overview"      : one speedup chart per benchmark (all text lengths)
  Tab per benchmark   : speedup, absolute time, and transition-ratio grids,
                        plus the regex and automata sizes for that run

Used by both the ANMLZoo and AutomataZoo make targets.

Usage (from engine/):
  python3 bench_thirdparty/plot_anmlzoo.py <out.html> [--title <suite>] \
      <name>=<bench.txt> [...]

--title sets the suite name shown in the report (default "ANMLZoo"); pass
"AutomataZoo" for that suite.

The benchmark name may contain '=' (e.g. "Snort page= URL"); the path after
the LAST '=' is used as the file.
"""

import json
import math
import re
import sys
from pathlib import Path

# Reuse the single-benchmark parser and machine probe from bench_compare/.
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'bench_compare'))
from plot_bench import _parse_table, get_machine_info, parse_bench_file  # noqa: E402


# ── Parsing extras (transition-ratio table, regex, automata line) ─────────────

def parse_trans_ratio(path):
    """
    Parse the 'transition ratio of RI-DFA vs DFA' [n. of threads][lengths]
    table. Returns (threads, lengths, matrix) or None.
    """
    lines = Path(path).read_text().splitlines()
    pat = re.compile(
        r'transition ratio of RI-DFA vs DFA.*\[n\. of threads\]\[lengths\]',
        re.IGNORECASE)
    for i, line in enumerate(lines):
        if pat.search(line):
            for j in range(i + 1, len(lines)):
                if lines[j].strip():
                    return _parse_table(lines, j)
    return None


def parse_verdict(path):
    """
    Parse the per-text verdict block:
        <bench> verdict (ACCEPT = ...) [text length]
                  62K    125K   ...
               REJECT  ACCEPT  ...
    Returns {length_label: 'ACCEPT'|'REJECT'} or None.
    """
    lines = Path(path).read_text().splitlines()
    for i, line in enumerate(lines):
        if 'verdict' in line and '[text length]' in line:
            rows = [l for l in lines[i + 1:i + 4] if l.strip()]
            if len(rows) >= 2:
                return dict(zip(rows[0].split(), rows[1].split()))
    return None


def parse_header(path):
    """Extract regex and the 'automata:' sizes line from a benchmark output."""
    regex, automata = '?', ''
    for line in Path(path).read_text().splitlines():
        s = line.strip()
        if s.startswith('regex') and ('->' in s or ':' in s):
            regex = s.rsplit('->', 1)[1].strip() if '->' in s \
                    else s.split(':', 1)[1].strip()
        elif s.startswith('automata:'):
            automata = s[len('automata:'):].strip()
    return regex, automata


def series(table, length):
    """(threads, values) for one text length, sorted by thread count."""
    if table is None:
        return [], []
    threads, _, matrix = table
    xs, ys = [], []
    for t in sorted(threads):
        if length in matrix.get(t, {}):
            xs.append(t)
            ys.append(matrix[t][length])
    return xs, ys


def ratio_table(num, den):
    """
    Build a synthetic (threads, lengths, matrix) table of num/den from two parsed
    tables sharing the same axes (e.g. scalar-time / vector-time). Cells where the
    denominator is missing or zero are dropped. Returns None if either is missing.
    """
    if not num or not den:
        return None
    threads, lengths, nmat = num
    _, _, dmat = den
    out = {}
    for t in threads:
        row = {}
        for ln in lengths:
            a = nmat.get(t, {}).get(ln)
            b = dmat.get(t, {}).get(ln)
            if a is not None and b:
                row[ln] = a / b
        out[t] = row
    return (threads, lengths, out)


def speedup_summary(speedup_table):
    """
    Summarise speedup across text lengths for the overview tab.
    Per thread count: geometric mean (the right average for ratios) plus the
    min–max range over all text lengths measured at that thread count.
    Returns {'x': threads, 'mean': [...], 'min': [...], 'max': [...]}.
    """
    threads, _, matrix = speedup_table
    xs, mean, lo, hi = [], [], [], []
    for t in sorted(threads):
        vals = [v for v in matrix.get(t, {}).values() if v > 0]
        if not vals:
            continue
        xs.append(t)
        mean.append(round(math.exp(sum(map(math.log, vals)) / len(vals)), 4))
        lo.append(min(vals))
        hi.append(max(vals))
    return {'x': xs, 'mean': mean, 'min': lo, 'max': hi}


def load_benchmark(name, path):
    """Parse one benchmark file into a JSON-serialisable dict, or None."""
    tables = parse_bench_file(path)
    if tables is None or tables['speedup'] is None:
        print(f"WARN: {path} not found or unparseable — skipped", file=sys.stderr)
        return None

    lengths = tables['speedup'][1]
    regex, automata = parse_header(path)
    trans = parse_trans_ratio(path)
    verdict = parse_verdict(path)

    def per_length(table):
        return {ln: dict(zip(('x', 'y'), series(table, ln))) for ln in lengths}

    # Vector RI-DFA series, present only for AVX-512 --engines simd runs.
    simd_ms      = tables.get('ridfa_simd_ms')
    simd_speedup = tables.get('speedup_simd')
    has_simd     = simd_ms is not None and simd_speedup is not None

    return {
        'name':          name,
        'regex':         regex,
        'automata':      automata,
        'verdict':       verdict,
        'lengths':       lengths,
        'speedup':       per_length(tables['speedup']),
        'overview':      speedup_summary(tables['speedup']),
        'ridfa_ms':      per_length(tables['ridfa_ms']),
        'dfa_ms':        per_length(tables['dfa_ms']),
        'trans':         per_length(trans) if trans else None,
        'has_simd':      has_simd,
        'ridfa_simd_ms': per_length(simd_ms) if has_simd else None,
        'speedup_simd':  per_length(simd_speedup) if has_simd else None,
        'overview_simd': speedup_summary(simd_speedup) if has_simd else None,
        # scalar RI-DFA time / vector RI-DFA time (>1 ⇒ vector faster).
        'overview_simd_vs_scalar':
            speedup_summary(ratio_table(tables['ridfa_ms'], simd_ms))
            if has_simd else None,
    }


# ── HTML template ─────────────────────────────────────────────────────────────

HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>SUITE_PLACEHOLDER RI-DFA Benchmarks</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.0/dist/chart.umd.min.js"></script>
<style>
  body{font-family:Arial,sans-serif;margin:16px;background:#f5f5f5;color:#212121}
  h2{margin:0 0 4px}
  h3{margin:18px 0 8px;font-size:14px;color:#333}
  .subtitle{color:#555;margin:0 0 4px;font-size:13px}
  .machine{color:#777;margin:0 0 14px;font-size:11px;font-family:monospace}
  code{background:#eee;padding:1px 4px;border-radius:3px;font-size:12px}
  .autline{margin:2px 0 10px;display:flex;flex-wrap:wrap;gap:6px}
  .aut-item{font-family:monospace;font-size:12px;color:#555;background:#f0f0f0;
            border:1px solid #e0e0e0;border-radius:3px;padding:1px 7px}
  .aut-item b{color:#1565C0}
  .aut-item.verdict-acc{color:#1b5e20;background:#e8f5e9;border-color:#c8e6c9}
  .aut-item.verdict-rej{color:#b71c1c;background:#ffebee;border-color:#ffcdd2}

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

  .chart-grid{display:grid;grid-template-columns:repeat(3,1fr);gap:12px}
  .chart-wrap{background:white;border:1px solid #e0e0e0;border-radius:4px;
              padding:8px;position:relative}
</style>
</head>
<body>

<h2>SUITE_PLACEHOLDER - RI-DFA vs DFA Parallel Recognition Benchmarks</h2>
<p class="subtitle">All implemented SUITE_PLACEHOLDER patterns, one run each &nbsp;·&nbsp;
   speedup = time DFA / time RI-DFA &nbsp;·&nbsp; threads swept per chart</p>
<p class="machine">&#x1F4BB; MACHINE_INFO_PLACEHOLDER</p>

<div class="tab-bar" id="tab-bar"></div>
<div id="panels"></div>

<script>
const DATA = CHART_DATA_PLACEHOLDER;

const BASELINE = {label:'baseline', borderColor:'#9E9E9E', borderWidth:1,
                  borderDash:[4,4], pointRadius:0, fill:false};

/* Swatch-less legend item: each chart's title (62K, 125K, …) is its input
   text length. Appended to every per-length grid legend. */
const LEN_NOTE = [null, 'chart title (62K, 125K, …) is input text length scanned'];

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
               y:{title:{display:true, text:yTitle}, ticks:{font:{size:11}}} },
    },
  });
}

function addChart(grid, id) {
  const wrap = document.createElement('div');
  wrap.className = 'chart-wrap';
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

function legend(parent, items) {
  const div = document.createElement('div');
  div.className = 'legend';
  div.innerHTML = items.map(([color, label]) =>
    '<span class="leg-item">' +
    (color ? '<span class="leg-line" style="background:' + color + '"></span> ' : '') +
    label + '</span>').join('');
  parent.appendChild(div);
}

/* yAt: align a sparse series onto a merged x-axis */
function yAt(s, x) { const i = s.x.indexOf(x); return i >= 0 ? s.y[i] : null; }

/* ── Tabs ── */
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

/* ── Overview tab: one speedup chart per benchmark — geometric mean across
   text lengths (single line), with a light min–max band for the spread ── */
const ov = addTab('ov', 'Overview', true);

/* One overview section = a heading + legend + a grid of per-benchmark charts,
   each showing the geometric-mean speedup across text lengths with a min–max
   band. `key` selects which precomputed summary to plot; `requireSimd` limits
   the section to benchmarks that have a vector RI-DFA measurement. */
function overviewSection(title, key, lineColor, bandColor, yTitle, requireSimd) {
  const benches = DATA.benchmarks.filter(b => (!requireSimd || b.has_simd) && b[key]);
  if (!benches.length) return;
  h3(ov, title);
  legend(ov, [[lineColor,'geometric-mean speedup (over all text lengths)'],
              [bandColor,'min–max range across text lengths'],
              ['#9E9E9E','baseline (ratio = 1)']]);
  const g = grid(ov);
  benches.forEach(function(b) {
    const o = b[key];
    const band = {borderColor:'rgba(0,0,0,0)', backgroundColor:bandColor,
                  pointRadius:0, pointHoverRadius:0, borderWidth:0, tension:0.1};
    const datasets = [
      {...band, label:'max', data:o.max, fill:false},
      {...band, label:'min', data:o.min, fill:'-1'},   // shade between min and max
      ds('geomean speedup', lineColor, o.mean),
      {...BASELINE, data:o.x.map(() => 1)},
    ];
    lineChart(addChart(g, 'ov-' + key + '-' + DATA.benchmarks.indexOf(b)),
              o.x, datasets, b.name, yTitle);
  });
}

overviewSection('Speedup — time scalar DFA ∕ time scalar RI-DFA',
                'overview', '#1565C0', 'rgba(21,101,192,0.18)', 'DFA / RI-DFA', false);
overviewSection('Speedup — time scalar DFA ∕ time vector RI-DFA (AVX-512)',
                'overview_simd', '#7B1FA2', 'rgba(123,31,162,0.18)', 'DFA / RI-DFA', true);
overviewSection('Speedup — time scalar RI-DFA ∕ time vector RI-DFA  (SIMD gain; >1 ⇒ vector faster)',
                'overview_simd_vs_scalar', '#00897B', 'rgba(0,137,123,0.18)',
                'scalar / vector RI-DFA', true);

/* ── One tab per benchmark ── */
DATA.benchmarks.forEach(function(b, bi) {
  const p = addTab('b' + bi, b.name, false);

  const info = document.createElement('p');
  info.className = 'subtitle';
  info.innerHTML = 'Regex: <code></code>';
  info.querySelector('code').textContent = b.regex;
  p.appendChild(info);
  if (b.automata) {
    const aut = document.createElement('div');
    aut.className = 'autline';
    // The 'automata:' line is whitespace-separated "<label>=<value>" fields
    // (e.g. "|Q_N|=144  |DFA_powerset|=375  …"); render each as its own chip so
    // it is clear which number is which. |I^Bmin| is the RI-DFA initial-state
    // set, so it is folded into the preceding RI-DFA chip rather than standing
    // alone.
    const groups = [];
    b.automata.trim().split(/\s{2,}/).forEach(function(field) {
      if (/^\|I\^Bmin\|/.test(field) && groups.length) {
        groups[groups.length - 1].push(field);
      } else {
        groups.push([field]);
      }
    });
    groups.forEach(function(fields) {
      const item = document.createElement('span');
      item.className = 'aut-item';
      fields.forEach(function(field, k) {
        if (k) item.appendChild(document.createTextNode(', '));
        const eq = field.indexOf('=');
        if (eq >= 0) {
          item.appendChild(document.createTextNode(field.slice(0, eq).trim() + ' = '));
          const val = document.createElement('b');
          val.textContent = field.slice(eq + 1).trim();
          item.appendChild(val);
        } else {
          item.appendChild(document.createTextNode(field));
        }
      });
      aut.appendChild(item);
    });
    p.appendChild(aut);
  }

  /* per-text accept/reject verdict (search mode → ACCEPT = pattern present) */
  if (b.verdict) {
    const vd = document.createElement('div');
    vd.className = 'autline';
    const lab = document.createElement('span');
    lab.className = 'aut-item';
    lab.textContent = 'verdict (ACCEPT = pattern occurs in text):';
    vd.appendChild(lab);
    b.lengths.forEach(function(ln) {
      const v = b.verdict[ln];
      if (!v) return;
      const item = document.createElement('span');
      item.className = 'aut-item verdict-' + (v === 'ACCEPT' ? 'acc' : 'rej');
      item.textContent = ln + ': ' + v;
      vd.appendChild(item);
    });
    p.appendChild(vd);
  }

  /* Speedup section 1 — scalar DFA / scalar RI-DFA (one line per length). */
  h3(p, 'Speedup — time scalar DFA / time scalar RI-DFA  (higher = RI-DFA faster)');
  legend(p, [['#1565C0','scalar DFA ∕ scalar RI-DFA'],
             ['#9E9E9E','baseline (ratio = 1)'], LEN_NOTE]);
  const sg = grid(p);
  b.lengths.forEach(function(ln) {
    const s = b.speedup[ln];
    const datasets = [ds('DFA / scalar RI-DFA', '#1565C0', s.y),
                      {...BASELINE, data: s.x.map(() => 1)}];
    lineChart(addChart(sg, 'spd-' + bi + '-' + ln), s.x, datasets, ln, 'DFA / RI-DFA');
  });

  /* Speedup section 2 — scalar RI-DFA / vector RI-DFA, i.e. the SIMD gain
     (scalar time ∕ vector time, so >1 ⇒ vector faster). Only when measured. */
  if (b.has_simd) {
    h3(p, 'Speedup — time scalar RI-DFA / time vector RI-DFA  (SIMD gain; >1 = vector faster)');
    legend(p, [['#00897B','scalar RI-DFA ∕ vector RI-DFA (AVX-512)'],
               ['#9E9E9E','baseline (ratio = 1)'], LEN_NOTE]);
    const vg = grid(p);
    b.lengths.forEach(function(ln) {
      const sc = b.ridfa_ms[ln], vc = b.ridfa_simd_ms[ln];
      const allX = [...new Set([...sc.x, ...vc.x])].sort((a,c)=>a-c);
      const scMap = {}; sc.x.forEach((x, i) => scMap[x] = sc.y[i]);
      const vcMap = {}; vc.x.forEach((x, i) => vcMap[x] = vc.y[i]);
      const ratio = allX.map(x => (scMap[x] != null && vcMap[x]) ? scMap[x] / vcMap[x] : null);
      const datasets = [ds('scalar / vector RI-DFA', '#00897B', ratio),
                        {...BASELINE, data: allX.map(() => 1)}];
      lineChart(addChart(vg, 'spdv-' + bi + '-' + ln), allX, datasets, ln, 'scalar / vector RI-DFA');
    });
  }

  /* absolute time grid */
  h3(p, 'Absolute time [ms]');
  legend(p, [['#1565C0','RI-DFA (scalar)'],
             ...(b.has_simd ? [['#7B1FA2','RI-DFA (vector, AVX-512)']] : []),
             ['#B71C1C','DFA'], LEN_NOTE]);
  const ag = grid(p);
  b.lengths.forEach(function(ln) {
    const ri = b.ridfa_ms[ln], df = b.dfa_ms[ln];
    const sv = b.has_simd ? b.ridfa_simd_ms[ln] : {x:[], y:[]};
    const allX = [...new Set([...ri.x, ...df.x, ...sv.x])].sort((a,c)=>a-c);
    const datasets = [];
    if (ri.x.length) datasets.push(ds('RI-DFA', '#1565C0', allX.map(x => yAt(ri,x))));
    if (sv.x.length) datasets.push(ds('RI-DFA SIMD', '#7B1FA2', allX.map(x => yAt(sv,x)), true));
    if (df.x.length) datasets.push(ds('DFA',    '#B71C1C', allX.map(x => yAt(df,x))));
    lineChart(addChart(ag, 'abs-' + bi + '-' + ln), allX, datasets, ln, 'time [ms]');
  });

  /* transition ratio grid */
  if (b.trans) {
    h3(p, 'Transition ratio (n. transitions DFA / n. transitions RI-DFA)');
    legend(p, [['#2E7D32','transition ratio'], ['#9E9E9E','baseline (ratio = 1)'], LEN_NOTE]);
    const tg = grid(p);
    b.lengths.forEach(function(ln) {
      const s = b.trans[ln];
      if (!s.x.length) return;
      const datasets = [ds('trans ratio', '#2E7D32', s.y),
                        {...BASELINE, data: s.x.map(() => 1)}];
      lineChart(addChart(tg, 'trn-' + bi + '-' + ln), s.x, datasets, ln, 'DFA / RI-DFA');
    });
  }
});
</script>

</body>
</html>
"""


# ── Main ──────────────────────────────────────────────────────────────────────

def main():
    if len(sys.argv) < 3:
        print(__doc__, file=sys.stderr)
        sys.exit(1)

    out_path = sys.argv[1]
    args = sys.argv[2:]

    suite = 'ANMLZoo'
    if '--title' in args:
        i = args.index('--title')
        if i + 1 >= len(args):
            print("Error: --title needs a value", file=sys.stderr)
            sys.exit(1)
        suite = args[i + 1]
        del args[i:i + 2]

    benchmarks = []
    for arg in args:
        if '=' not in arg:
            print(f"WARN: argument '{arg}' is not <name>=<file> — skipped",
                  file=sys.stderr)
            continue
        name, path = arg.rsplit('=', 1)
        b = load_benchmark(name, path)
        if b:
            benchmarks.append(b)

    if not benchmarks:
        print("Error: no parseable benchmark data — run the benchmarks first.",
              file=sys.stderr)
        sys.exit(1)

    html = (HTML
            .replace('CHART_DATA_PLACEHOLDER',
                     json.dumps({'benchmarks': benchmarks}, indent=1))
            .replace('MACHINE_INFO_PLACEHOLDER', get_machine_info())
            .replace('SUITE_PLACEHOLDER', suite))

    Path(out_path).write_text(html, encoding='utf-8')
    print(f"→ {out_path}")


if __name__ == '__main__':
    main()
