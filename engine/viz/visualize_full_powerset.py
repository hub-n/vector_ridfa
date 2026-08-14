#!/usr/bin/env python3
"""
visualize_full_powerset.py — Standalone visualisation of the full-table
powerset DFA / RI-DFA construction.

The binary is only asked for the Thompson NFA (its --construction mode);
the full 2^|Q| relation table, the pruning passes and the incremental
RI-DFA construction are all recomputed here in Python, which is feasible
because the construction demos are limited to |Q| <= 15.

A segmented tab bar (same style as parallel.html) switches between two panes.
Each pane includes the NFA and ρ sections and diverges from section 3 onwards:

  DFA view (6 sections)          RI-DFA view (5 sections)
  ──────────────────────         ──────────────────────────
  1. Thompson NFA                1. Thompson NFA
  2. ρ relation table            2. ρ relation table
  3. Full P table                3. Full P table
  4. P – unreachable from q̂₀    4. P – unreachable from any {q} removed
     removed                     5. RI-DFA graph (all states final)
  5. P – non-productive removed
  6. DFA graph

Usage:
  python3 visualize_full_powerset.py [regex [output.html]]
"""

import os, re, subprocess, sys, tempfile
from html import escape

SCRIPT_DIR    = os.path.dirname(os.path.abspath(__file__))
# Binary lives in engine/bin/, scripts live in engine/viz/
BINARY        = os.path.join(SCRIPT_DIR, '..', 'bin', 'thompson_nfa')
DEFAULT_REGEX = 'a*b'
DEFAULT_OUT   = os.path.join(SCRIPT_DIR, 'full_powerset.html')

try:
    from graphviz import Digraph as GVDigraph
    HAS_GV = True
except ImportError:
    HAS_GV = False

# ─────────────────────────────────────────────────────────────────────────────
# Run the binary and return the log text
# ─────────────────────────────────────────────────────────────────────────────

def run_binary(regex: str) -> str:
    if not os.path.isfile(BINARY):
        sys.exit(f'Binary not found: {BINARY}\nRun `make` first.')
    with tempfile.NamedTemporaryFile(mode='w', suffix='.ini', delete=False) as f:
        log_path = f.name.replace('.ini', '.log')
        f.write(
            f'regex     = {regex}\n'
            f'text      = \n'
            f'mode      = construction\n'
            f'verbose   = true\n'
            f'output    = {log_path}\n'
            f'visualize = false\n'
        )
        cfg = f.name
    try:
        subprocess.run([BINARY, '--construction', '--verbose', '--output', log_path, cfg],
                       capture_output=True, text=True)
        with open(log_path, encoding='utf-8') as f:
            return f.read()
    finally:
        for p in (cfg, log_path):
            try: os.unlink(p)
            except OSError: pass

# ─────────────────────────────────────────────────────────────────────────────
# Log parser
# ─────────────────────────────────────────────────────────────────────────────

def parse_log(log: str) -> dict:
    d: dict = {
        'regex': '', 'n': 0,
        'nfa_start': None, 'nfa_accept': None,
        'nfa_edges': [],        # (from_int, label_str, to_int)
        'sigma': [],            # list of str chars (non-epsilon)
        'q0_dfa': None,         # start bitmask int
        'rho': {},              # {(S_mask_int, c_str): T_mask_int}
        'reachable':  set(),    # int masks  (DFA – reachable from q̂₀)
        'productive': set(),    # int masks  (DFA – can reach accept)
    }
    for raw in log.splitlines():
        s = raw.strip()
        m = re.match(r'regex\s*=\s*(.*)', s);           m and d.update(regex=m.group(1).strip())
        m = re.match(r'nfa-states\s*=\s*(\d+)', s);     m and d.update(n=int(m.group(1)))
        m = re.match(r'nfa-start\s*=\s*(\d+)', s);      m and d.update(nfa_start=int(m.group(1)))
        m = re.match(r'nfa-accept\s*=\s*(\d+)', s);     m and d.update(nfa_accept=int(m.group(1)))
        m = re.match(r'nfa-edge:\s*(\d+)\s+(\S+)\s+(\d+)', s)
        if m: d['nfa_edges'].append((int(m.group(1)), m.group(2), int(m.group(3))))

    if not d['nfa_edges']:
        sys.exit('No NFA section in log — did the --construction run fail?')
    return d

# ─────────────────────────────────────────────────────────────────────────────
# Full powerset table — computed here (the engine only builds the automata
# incrementally; the pedagogical full 2^|Q| table exists only in this script)
# ─────────────────────────────────────────────────────────────────────────────

FULL_LIMIT = 15

def compute_full_powerset(d: dict) -> None:
    """
    Fills d['sigma'], d['rho'], d['q0_dfa'], d['reachable'], d['productive']
    and d['useful'] from the parsed NFA: Σ, the full ρ table over every
    non-empty subset, q̂₀ = ε-closure({q₀}), the subsets reachable from q̂₀,
    and the subsets from which an accepting subset is reachable.

    A wildcard ('dot') edge fires on every byte; instead of 256 identical
    columns, one extra '·' column stands for "any byte not in Σ".
    """
    n = d['n']
    if n > FULL_LIMIT:
        sys.exit(
            f'NFA has {n} states = 2^{n} subsets; the full P table is only '
            f'rendered for |Q| ≤ {FULL_LIMIT}. Use a smaller construction_regex.'
        )

    char_adj: dict = {}   # (q, c) -> [targets]
    dot_adj:  dict = {}   # q -> [targets]  (wildcard edges)
    sigma = set()
    for frm, lbl, to in d['nfa_edges']:
        if lbl == 'eps':
            continue
        if lbl == 'dot':
            dot_adj.setdefault(frm, []).append(to)
        else:
            sigma.add(lbl)
            char_adj.setdefault((frm, lbl), []).append(to)

    DOT = '·'
    d['sigma'] = sorted(sigma) + ([DOT] if dot_adj else [])

    eps_cls = compute_eps_closures(d)   # {q: bitmask of ε-closure({q})}

    def closure(mask: int) -> int:
        out = 0
        for q in range(n):
            if mask >> q & 1:
                out |= eps_cls[q]
        return out

    def move(mask: int, c: str) -> int:
        out = 0
        for q in range(n):
            if not (mask >> q & 1):
                continue
            if c != DOT:
                for t in char_adj.get((q, c), []):
                    out |= 1 << t
            for t in dot_adj.get(q, []):    # wildcard fires on every byte
                out |= 1 << t
        return out

    rho: dict = {}
    for S in range(1, 1 << n):
        for c in d['sigma']:
            T = closure(move(S, c))
            if T:
                rho[(S, c)] = T
    d['rho'] = rho

    q0 = closure(1 << d['nfa_start'])
    d['q0_dfa'] = q0

    # Reachable from q̂₀ (forward BFS over ρ)
    reach, queue = {q0}, [q0]
    while queue:
        S = queue.pop()
        for c in d['sigma']:
            T = rho.get((S, c), 0)
            if T and T not in reach:
                reach.add(T)
                queue.append(T)
    d['reachable'] = reach

    # Productive: subsets from which some accepting subset is reachable
    acc_bit = 1 << d['nfa_accept']
    productive = {S for S in range(1, 1 << n) if S & acc_bit}
    changed = True
    while changed:
        changed = False
        for (S, _c), T in rho.items():
            if T in productive and S not in productive:
                productive.add(S)
                changed = True
    d['productive'] = productive

    d['useful'] = reach & productive

# ─────────────────────────────────────────────────────────────────────────────
# RI-DFA: I^B = {ε-closure({q}) | q ∈ Q_N}
# ─────────────────────────────────────────────────────────────────────────────

def compute_eps_closures(d: dict) -> dict[int, int]:
    """
    Returns {q: bitmask_of_ε_closure({q})} for every NFA state q.
    Uses only the ε-edges from d['nfa_edges'].
    """
    n = d['n']
    eps_adj: dict[int, list[int]] = {i: [] for i in range(n)}
    for frm, lbl, to in d['nfa_edges']:
        if lbl == 'eps':
            eps_adj[frm].append(to)

    result: dict[int, int] = {}
    for start in range(n):
        visited: set[int] = set()
        stack = [start]
        while stack:
            q = stack.pop()
            if q in visited:
                continue
            visited.add(q)
            for nxt in eps_adj[q]:
                stack.append(nxt)
        mask = 0
        for q in visited:
            mask |= (1 << q)
        result[start] = mask
    return result


def compute_ridfa_reachable(d: dict, i_b: set[int]) -> set[int]:
    """
    Filter approach: forward BFS from I^B using the precomputed P table.
    Includes ∅ (mask 0) if any transition leads there — used for comparison only.
    """
    visited = set(i_b)
    queue   = list(i_b)
    while queue:
        S = queue.pop(0)
        for c in d['sigma']:
            T = d['rho'].get((S, c), 0)
            if T not in visited:
                visited.add(T)
                queue.append(T)
    return visited


def build_ridfa_incremental(d: dict, i_b: set[int]) -> tuple[set[int], dict]:
    """
    Incremental RI-DFA construction — Algorithm 1 from the paper.

    Starts from I^B, expands reachable group-states via δ̂(p, a) = d['rho'][(p,a)],
    and explicitly skips ∅ (empty transitions), matching the pseudocode condition
    'if p' ≠ ∅'.

    Returns:
        P        – set of reachable group-state bitmasks (never contains ∅)
        delta_B  – {(S_mask, char): T_mask}  the RI-DFA transition function
    """
    P       : set[int] = set(i_b)
    delta_B : dict     = {}
    queue              = list(i_b)
    while queue:
        p = queue.pop(0)
        for a in d['sigma']:
            p_prime = d['rho'].get((p, a), 0)
            if p_prime != 0:                    # skip ∅  (pseudocode: if p' ≠ ∅)
                delta_B[(p, a)] = p_prime
                if p_prime not in P:
                    P.add(p_prime)
                    queue.append(p_prime)
    return P, delta_B

# ─────────────────────────────────────────────────────────────────────────────
# Helpers
# ─────────────────────────────────────────────────────────────────────────────

def slabel(mask: int, n: int) -> str:
    """Human-readable subset label: ∅ or {i,j,...}."""
    if mask == 0: return '\u2205'
    return '{' + ','.join(str(i) for i in range(n) if mask & (1 << i)) + '}'

def _fix_svg_tag(m: re.Match) -> str:
    t = re.sub(r'\s+width="[^"]*"',  '', m.group())
    t = re.sub(r'\s+height="[^"]*"', '', t)
    return t.replace('<svg', '<svg class="fp-svg"', 1)

def clean_svg(svg: str) -> str:
    svg = re.sub(r'<\?xml[^?]*\?>\s*', '', svg)
    svg = re.sub(r'<!DOCTYPE[^>]*>\s*', '', svg)
    svg = re.sub(r'<!--.*?-->\s*', '', svg, flags=re.DOTALL)
    svg = re.sub(r'<svg\s[^>]*>', _fix_svg_tag, svg, count=1)
    return svg.strip()

# ─────────────────────────────────────────────────────────────────────────────
# Graphviz helpers
# ─────────────────────────────────────────────────────────────────────────────

_GA = dict(rankdir='LR', bgcolor='transparent', pad='0.25', nodesep='0.45', ranksep='0.6')
_NA = dict(fontname='Helvetica', fontsize='12')
_EA = dict(fontname='Helvetica', fontsize='10', arrowsize='0.7')

def _nfa_node_attrs(q: int, d: dict) -> dict:
    acc  = q == d['nfa_accept']
    init = q == d['nfa_start']
    return dict(shape='doublecircle' if acc else 'circle', style='filled',
                fillcolor='#d1fae5' if acc else ('#dbeafe' if init else '#f9fafb'),
                color='#059669'    if acc else ('#3b82f6' if init else '#6b7280'),
                penwidth='2.0'     if (acc or init) else '1.2')

def build_nfa_svg(d: dict) -> str:
    if not HAS_GV: return ''
    dot = GVDigraph(format='svg')
    dot.graph_attr.update(_GA); dot.node_attr.update(_NA); dot.edge_attr.update(_EA)
    dot.node('__s', '', shape='point', width='0')
    for q in range(d['n']):
        dot.node(str(q), str(q), **_nfa_node_attrs(q, d))
    dot.edge('__s', str(d['nfa_start']), label='', color='#555')
    em: dict = {}
    for frm, lbl, to in d['nfa_edges']:
        disp = '\u03b5' if lbl == 'eps' else ('.' if lbl == 'dot' else lbl)
        em.setdefault((frm, to), [])
        if disp not in em[(frm, to)]: em[(frm, to)].append(disp)
    for (frm, to), labels in em.items():
        labels = sorted(labels, key=lambda l: (l != '\u03b5', l))
        only_eps = all(l == '\u03b5' for l in labels)
        attrs: dict = {'label': ', '.join(labels)}
        if only_eps: attrs |= {'style': 'dashed', 'color': '#9ca3af', 'fontcolor': '#9ca3af'}
        dot.edge(str(frm), str(to), **attrs)
    return clean_svg(dot.pipe(format='svg').decode())

def _dfa_node_attrs(mask: int, d: dict) -> dict:
    acc  = bool(mask & (1 << d['nfa_accept']))
    init = mask == d['q0_dfa']
    return dict(shape='doublecircle' if acc else 'circle', style='filled',
                fillcolor='#d1fae5' if acc else ('#dbeafe' if init else '#f9fafb'),
                color='#059669'    if acc else ('#3b82f6' if init else '#6b7280'),
                penwidth='2.0'     if (acc or init) else '1.2')

def build_dfa_svg(d: dict) -> str:
    if not HAS_GV: return ''
    n = d['n']
    useful = sorted(d['useful'])
    dot = GVDigraph(format='svg')
    dot.graph_attr.update(_GA); dot.node_attr.update(_NA); dot.edge_attr.update(_EA)
    dot.node('__s', '', shape='point', width='0')
    for S in useful:
        dot.node(str(S), slabel(S, n), **_dfa_node_attrs(S, d))
    dot.edge('__s', str(d['q0_dfa']), label='', color='#555')
    em: dict = {}
    for c in d['sigma']:
        for S in useful:
            T = d['rho'].get((S, c))
            if T is not None and T in d['useful']:
                em.setdefault((S, T), []).append(c)
    for (S, T), labels in em.items():
        dot.edge(str(S), str(T), label=', '.join(sorted(labels)))
    return clean_svg(dot.pipe(format='svg').decode())

def build_ridfa_svg(d: dict, ridfa_P: set, delta_B: dict, i_b: set) -> str:
    """
    RI-DFA graph: all states are doublecircle (F^B = P); I^B members are blue.
    Uses the incremental result directly — ridfa_P never contains ∅.
    """
    if not HAS_GV: return ''
    n      = d['n']
    states = sorted(ridfa_P)
    dot    = GVDigraph(format='svg')
    dot.graph_attr.update(_GA); dot.node_attr.update(_NA); dot.edge_attr.update(_EA)
    for S in states:
        is_init = S in i_b
        dot.node(str(S), slabel(S, n),
                 shape='doublecircle',
                 style='filled',
                 fillcolor='#dbeafe' if is_init else '#f9fafb',
                 color='#3b82f6'    if is_init else '#6b7280',
                 penwidth='2.0'     if is_init else '1.2')
    for idx, S in enumerate(sorted(i_b)):
        if S in ridfa_P:
            dot.node(f'__s{idx}', '', shape='point', width='0')
            dot.edge(f'__s{idx}', str(S), label='', color='#555')
    em: dict = {}
    for (S, a), T in delta_B.items():
        em.setdefault((S, T), []).append(a)
    for (S, T), labels in em.items():
        dot.edge(str(S), str(T), label=', '.join(sorted(labels)))
    return clean_svg(dot.pipe(format='svg').decode())

# ─────────────────────────────────────────────────────────────────────────────
# Table renderers
# ─────────────────────────────────────────────────────────────────────────────

def render_rho_table(d: dict) -> str:
    """ρ — flat list of all NFA transitions (q, symbol, q')."""
    rows = ''
    edges = sorted(d['nfa_edges'],
                   key=lambda e: (e[1] == 'eps', e[1] == 'dot', e[1], e[0], e[2]))
    for frm, lbl, to in edges:
        sym = '\u03b5' if lbl == 'eps' else ('\u22c5' if lbl == 'dot' else escape(lbl))
        eps_cls = ' class="eps-row"' if lbl == 'eps' else ''
        rows += (
            f'<tr{eps_cls}>'
            f'<td>{frm}</td>'
            f'<td class="sym">{sym}</td>'
            f'<td>{to}</td>'
            f'</tr>'
        )
    return (
        '<table class="rho-tbl">'
        '<thead><tr><th>q</th><th>symbol</th><th>q\'</th></tr></thead>'
        f'<tbody>{rows}</tbody>'
        '</table>'
    )

def _row_marker(mask: int, d: dict, start_masks: set) -> str:
    marks = []
    if mask in start_masks:              marks.append('\u2192')  # →
    if mask & (1 << d['nfa_accept']):   marks.append('\u2605')  # ★
    return ''.join(marks)

def render_p_table(d: dict, masks: list[int],
                   start_masks: set | None = None,
                   note_html: str = '') -> str:
    """
    P table for the given `masks` (rows).

    start_masks  – set of bitmasks that get the → marker (default: {q̂₀})
    note_html    – legend line rendered above the table
    """
    n       = d['n']
    sigma   = d['sigma']
    acc_bit = 1 << d['nfa_accept']
    if start_masks is None:
        start_masks = {d['q0_dfa']}

    col_heads = ''.join(f'<th>δ̂(S,&thinsp;<em>{escape(c)}</em>)</th>' for c in sigma)
    rows = ''
    for S in masks:
        lbl    = escape(slabel(S, n))
        marker = _row_marker(S, d, start_masks)
        is_start  = S in start_masks
        is_accept = bool(S & acc_bit)
        tr_cls = (' class="p-start"'  if is_start  else
                  ' class="p-accept"' if is_accept else '')
        cells = ''
        for c in sigma:
            T     = d['rho'].get((S, c), 0)
            t_lbl = escape(slabel(T, n))
            cell_cls = ' class="dead-cell"' if T == 0 else ''
            cells += f'<td{cell_cls}>{t_lbl}</td>'
        rows += (
            f'<tr{tr_cls}>'
            f'<td class="mark">{marker}</td>'
            f'<td class="s-lbl">{lbl}</td>'
            f'{cells}'
            f'</tr>'
        )
    note_part = f'<p class="tbl-note">{note_html}</p>' if note_html else ''
    return (
        note_part +
        '<table class="p-tbl">'
        f'<thead><tr><th></th><th>S</th>{col_heads}</tr></thead>'
        f'<tbody>{rows}</tbody>'
        '</table>'
    )

# ─────────────────────────────────────────────────────────────────────────────
# CSS + JS
# ─────────────────────────────────────────────────────────────────────────────

CSS = '''\
*,*::before,*::after{box-sizing:border-box;margin:0;padding:0}
body{font-family:system-ui,-apple-system,sans-serif;font-size:13px;
  background:#f0f2f5;color:#1c1c2e;padding:28px 16px;line-height:1.5}
.page{max-width:960px;margin:0 auto;display:flex;flex-direction:column;gap:22px}
/* header */
.hdr{background:#fff;border-radius:10px;border:1px solid #e2e5ec;padding:18px 24px}
.hdr h1{font-size:17px;font-weight:700;margin-bottom:8px}
.hdr p{font-size:12px;color:#555;margin-top:4px}
code{background:#f4f4f5;border-radius:3px;padding:1px 5px;font-size:12px}
/* section cards */
.sec{background:#fff;border-radius:10px;border:1px solid #e2e5ec;overflow:hidden}
.sec-hdr{padding:12px 22px;border-bottom:1px solid #f0f2f5;
  display:flex;align-items:baseline;gap:10px;flex-wrap:wrap}
.snum{display:inline-flex;align-items:center;justify-content:center;
  background:#e0e7ff;color:#3730a3;border-radius:50%;width:22px;height:22px;
  font-weight:700;font-size:11px;flex-shrink:0}
.sec-title{font-weight:600;font-size:13px}
.sec-sub{font-size:11px;color:#888}
.sec-body{padding:16px 22px;overflow-x:auto}
/* svg */
.fp-svg{max-height:300px;width:100%;display:block}
.no-gv{color:#aaa;font-style:italic;font-size:12px;padding:12px 0}
/* ρ table */
.rho-tbl{border-collapse:collapse;font-size:12px}
.rho-tbl th{background:#f7f8fa;padding:5px 18px;border:1px solid #e2e5ec;
  color:#555;text-align:left}
.rho-tbl td{padding:4px 18px;border:1px solid #f0f2f5;font-family:monospace}
.rho-tbl .sym{text-align:center;font-weight:600;min-width:40px}
.eps-row td{font-style:italic}
/* P table */
.tbl-note{font-size:11px;color:#888;margin-bottom:8px}
.p-tbl{border-collapse:collapse;font-size:12px;font-family:monospace}
.p-tbl th{background:#f7f8fa;padding:5px 14px;border:1px solid #e2e5ec;
  color:#555;text-align:left;white-space:nowrap;font-family:system-ui}
.p-tbl td{padding:3px 14px;border:1px solid #f0f2f5;white-space:nowrap}
.p-tbl .mark{text-align:center;width:28px;color:#555;font-family:system-ui;font-size:11px}
.p-tbl .s-lbl{font-weight:600;border-right:2px solid #e2e5ec;padding-right:16px}
.p-tbl .dead-cell{color:#bbb}
/* row accents */
.p-tbl tr.p-start td{border-left:3px solid #3b82f6}
.p-tbl tr.p-start td:first-child{border-left:3px solid #3b82f6}
.p-tbl tr.p-accept td{border-left:3px solid #059669}
.p-tbl tr.p-accept td:first-child{border-left:3px solid #059669}
'''

CMP_TAB_CSS = '''
/* ── compare tab bar ─────────────────────────────────────────── */
.cmp-wrap{
  max-width:960px;margin:0 auto 20px;
  font-family:system-ui,-apple-system,sans-serif;
}
.cmp-bar{
  display:inline-flex;gap:3px;padding:4px;
  background:#e4e7ee;border-radius:12px;
  border:1px solid #d8dce6;box-shadow:inset 0 1px 2px rgba(0,0,0,.04);
}
.cmp-btn{
  padding:9px 20px;font-size:13px;font-weight:600;line-height:1.2;
  border:none;border-radius:9px;background:transparent;
  cursor:pointer;color:#6b7280;
  transition:color .18s,background .18s,box-shadow .18s;
  white-space:nowrap;
}
.cmp-btn:hover:not(.active){color:#374151;background:rgba(255,255,255,.45)}
.cmp-btn.active{
  color:#1c1c2e;background:#fff;
  box-shadow:0 1px 3px rgba(0,0,0,.1),0 0 0 1px rgba(0,0,0,.05);
}
.cmp-btn:focus-visible{outline:2px solid #3b82f6;outline-offset:2px}
.cmp-pane{display:none}
.cmp-pane.active{display:block}
'''

CMP_SCRIPT = '''
<script>
function cmpSwitch(id){
  document.querySelectorAll('.cmp-pane').forEach(function(p){
    p.classList.remove('active');
  });
  document.querySelectorAll('.cmp-btn').forEach(function(b){
    b.classList.remove('active');
    b.setAttribute('aria-selected','false');
  });
  document.getElementById('cmp-'+id).classList.add('active');
  var btn=document.querySelector('[data-cmp="'+id+'"]');
  btn.classList.add('active');
  btn.setAttribute('aria-selected','true');
}
</script>
'''

# ─────────────────────────────────────────────────────────────────────────────
# HTML assembly
# ─────────────────────────────────────────────────────────────────────────────

def _sec_nfa(d: dict, nfa_svg: str, svg_or) -> str:
    n = d['n']
    return f'''<!-- ── Section 1: NFA graph ─────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">1</span>
    <span class="sec-title">Thompson NFA</span>
    <span class="sec-sub">
      |Q<sub>N</sub>| = {n} &nbsp;·&nbsp;
      NFA start state = <strong>{d["nfa_start"]}</strong> &nbsp;·&nbsp;
      NFA accept state = <strong>{d["nfa_accept"]}</strong>
    </span>
  </div>
  <div class="sec-body">{svg_or(nfa_svg)}</div>
</div>'''


def _sec_rho(d: dict) -> str:
    return f'''<!-- ── Section 2: ρ relation ────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">2</span>
    <span class="sec-title">NFA transition relation &nbsp; ρ ⊆ Q<sub>N</sub> × Σ × Q<sub>N</sub></span>
    <span class="sec-sub">{len(d["nfa_edges"])} transitions (ε in italics)</span>
  </div>
  <div class="sec-body">{render_rho_table(d)}</div>
</div>'''


def render_html(d: dict) -> str:
    n     = d['n']
    total = 1 << n
    q0    = d['q0_dfa']
    sigma = d['sigma']

    # ── DFA data ──────────────────────────────────────────────────────────────
    n_reach  = len(d['reachable'])
    n_use    = len(d['useful'])
    removed1 = total   - n_reach
    removed2 = n_reach - n_use
    q0_lbl   = escape(slabel(q0, n))

    dfa_note = (
        f'\u2192 q\u0302\u2080 = \u03b5-closure(&#123;{d["nfa_start"]}&#125;) = '
        f'<strong>{q0_lbl}</strong>'
        f'&nbsp;&nbsp;&nbsp; \u2605 accept subset'
        f'&nbsp;&nbsp;&nbsp; \u2205 = dead (no transition)'
    )

    # ── RI-DFA data ───────────────────────────────────────────────────────────
    eps_closures = compute_eps_closures(d)
    # I^B = ε-closure({q}) for each q ∈ Q_N  (duplicates removed by the set)
    i_b          = set(eps_closures.values())

    # Incremental algorithm (Algorithm 1): BFS from I^B, skip ∅
    ridfa_P, ridfa_delta = build_ridfa_incremental(d, i_b)
    n_ridfa       = len(ridfa_P)
    ridfa_removed = total - n_ridfa

    ib_labels = ', '.join(
        f'ε({q})={escape(slabel(eps_closures[q], n))}'
        for q in range(n)
    )
    ridfa_note = (
        f'\u2192 I<sup>B</sup>: {ib_labels}'
        f'&nbsp;&nbsp;&nbsp; \u2605 subsets containing NFA accept state'
        f'&nbsp;&nbsp;&nbsp; <em>all RI-DFA states are final (F<sup>B</sup> = P)</em>'
    )

    # ── SVGs ──────────────────────────────────────────────────────────────────
    nfa_svg   = build_nfa_svg(d)
    dfa_svg   = build_dfa_svg(d)
    ridfa_svg = build_ridfa_svg(d, ridfa_P, ridfa_delta, i_b)
    svg_or    = lambda svg: svg if svg else '<p class="no-gv">graphviz not available</p>'

    # ── P tables ──────────────────────────────────────────────────────────────
    all_masks    = list(range(total))
    p_full_dfa   = render_p_table(d, all_masks,
                                  start_masks={q0}, note_html=dfa_note)
    p_reach_dfa  = render_p_table(d, sorted(d['reachable']),
                                  start_masks={q0}, note_html=dfa_note)
    p_useful_dfa = render_p_table(d, sorted(d['useful']),
                                  start_masks={q0}, note_html=dfa_note)

    p_full_ridfa  = render_p_table(d, all_masks,
                                   start_masks=i_b, note_html=ridfa_note)
    p_reach_ridfa = render_p_table(d, sorted(ridfa_P),
                                   start_masks=i_b, note_html=ridfa_note)

    sigma_str = ' '.join(escape(c) for c in sigma)
    hdr_common = (
        f'    regex&nbsp;<code>{escape(d["regex"])}</code>\n'
        f'    &nbsp;·&nbsp; NFA: <strong>{n}</strong> states\n'
        f'    &nbsp;·&nbsp; subsets: <strong>2<sup>{n}</sup>&thinsp;=&thinsp;{total}</strong>\n'
        f'    &nbsp;·&nbsp; Σ&thinsp;=&thinsp;&#123;&thinsp;{sigma_str}&thinsp;&#125;'
    )
    sec_shared = _sec_nfa(d, nfa_svg, svg_or) + '\n\n' + _sec_rho(d)

    dfa_pane = f'''<div class="page">

<div class="hdr">
  <h1>Full-Table Powerset Construction</h1>
  <p>
{hdr_common}
  </p>
  <p>
    DFA: <strong>{n_use}</strong> states
    &nbsp;·&nbsp; start = {q0_lbl}
    &nbsp;·&nbsp; accept = subsets containing NFA state {d["nfa_accept"]}
  </p>
</div>

{sec_shared}

<!-- ── Section 3: full P table ─────────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">3</span>
    <span class="sec-title">
      State-transition function &nbsp;
      P : 2<sup>Q<sub>N</sub></sup> × Σ → 2<sup>Q<sub>N</sub></sup>
    </span>
    <span class="sec-sub">
      all {total} subsets &nbsp;·&nbsp;
      δ̂(S, c) = ε-closure(move(S, c))
    </span>
  </div>
  <div class="sec-body">{p_full_dfa}</div>
</div>

<!-- ── Section 4: reachable from q̂₀ ───────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">4</span>
    <span class="sec-title">P &nbsp; after removing subsets not reachable from q̂₀</span>
    <span class="sec-sub">
      forward BFS from {q0_lbl} &nbsp;·&nbsp;
      {n_reach} subsets kept &nbsp;·&nbsp; {removed1} removed
    </span>
  </div>
  <div class="sec-body">{p_reach_dfa}</div>
</div>

<!-- ── Section 5: productive paths ─────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">5</span>
    <span class="sec-title">P &nbsp; after removing subsets not on any path to an accept state</span>
    <span class="sec-sub">
      backward BFS from accept subsets &nbsp;·&nbsp;
      {n_use} subsets kept &nbsp;·&nbsp; {removed2} removed
    </span>
  </div>
  <div class="sec-body">{p_useful_dfa}</div>
</div>

<!-- ── Section 6: resulting DFA ─────────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">6</span>
    <span class="sec-title">Resulting DFA</span>
    <span class="sec-sub">
      {n_use} states &nbsp;·&nbsp;
      start = {q0_lbl} &nbsp;·&nbsp;
      accept = subsets containing NFA state {d["nfa_accept"]}
    </span>
  </div>
  <div class="sec-body">{svg_or(dfa_svg)}</div>
</div>

</div>'''

    ridfa_pane = f'''<div class="page">

<div class="hdr">
  <h1>Full-Table Powerset Construction</h1>
  <p>
{hdr_common}
  </p>
  <p>
    RI-DFA: <strong>{n_ridfa}</strong> states
    &nbsp;·&nbsp; |I<sup>B</sup>| = {len(i_b)} &nbsp;(ε-closures of all {n} NFA states)
    &nbsp;·&nbsp; F<sup>B</sup> = P (all states are final)
  </p>
</div>

{sec_shared}

<!-- ── Section 3: full P table ─────────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">3</span>
    <span class="sec-title">
      State-transition function &nbsp;
      P : 2<sup>Q<sub>N</sub></sup> × Σ → 2<sup>Q<sub>N</sub></sup>
    </span>
    <span class="sec-sub">
      all {total} subsets &nbsp;·&nbsp;
      δ̂(S, c) = ε-closure(move(S, c))
    </span>
  </div>
  <div class="sec-body">{p_full_ridfa}</div>
</div>

<!-- ── Section 4: reachable from any I^B ───────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">4</span>
    <span class="sec-title">P &nbsp; after removing subsets not reachable from any I<sup>B</sup></span>
    <span class="sec-sub">
      forward BFS from {len(i_b)} I<sup>B</sup> subsets (ε-closures of {n} NFA states) &nbsp;·&nbsp;
      {n_ridfa} subsets kept &nbsp;·&nbsp; {ridfa_removed} removed
    </span>
  </div>
  <div class="sec-body">{p_reach_ridfa}</div>
</div>

<!-- ── Section 5: resulting RI-DFA ─────────────────────────────────────── -->
<div class="sec">
  <div class="sec-hdr">
    <span class="snum">5</span>
    <span class="sec-title">Resulting RI-DFA</span>
    <span class="sec-sub">
      {n_ridfa} states &nbsp;·&nbsp;
      I<sup>B</sup> = {len(i_b)} ε-closure subsets (blue) &nbsp;·&nbsp;
      F<sup>B</sup> = P (all states final, shown as double circles)
    </span>
  </div>
  <div class="sec-body">{svg_or(ridfa_svg)}</div>
</div>

</div>'''

    return f'''<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<title>Full-Table Powerset — {escape(d["regex"])}</title>
<style>{CSS}{CMP_TAB_CSS}</style>
</head>
<body>
<header class="cmp-wrap">
  <div class="cmp-bar" role="tablist" aria-label="Construction views">
    <button class="cmp-btn active" role="tab" aria-selected="true"
            data-cmp="dfa" onclick="cmpSwitch('dfa')">DFA Construction</button>
    <button class="cmp-btn" role="tab" aria-selected="false"
            data-cmp="ridfa" onclick="cmpSwitch('ridfa')">RI-DFA Construction</button>
  </div>
</header>

<div id="cmp-dfa" class="cmp-pane active">
{dfa_pane}
</div>

<div id="cmp-ridfa" class="cmp-pane">
{ridfa_pane}
</div>

{CMP_SCRIPT}
</body>
</html>'''

# ─────────────────────────────────────────────────────────────────────────────
# Entry point
# ─────────────────────────────────────────────────────────────────────────────

def main():
    regex = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_REGEX
    out   = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_OUT

    print(f'[full-powerset-vis] regex = {regex!r}')
    log = run_binary(regex)
    d   = parse_log(log)
    compute_full_powerset(d)
    n   = d['n']

    eps_cls  = compute_eps_closures(d)
    i_b_main = set(eps_cls.values())
    ridfa_P_main, _ = build_ridfa_incremental(d, i_b_main)

    print(f'  NFA:            {n} states  →  2^{n} = {1 << n} subsets')
    print(f'  DFA reachable:  {len(d["reachable"])}  (of {1 << n})')
    print(f'  DFA useful:     {len(d["useful"])}  (DFA states)')
    print(f'  RI-DFA |I^B|:   {len(i_b_main)}  (unique ε-closures of {n} NFA states)')
    print(f'  RI-DFA states:  {len(ridfa_P_main)}')

    html = render_html(d)
    with open(out, 'w', encoding='utf-8') as f:
        f.write(html)
    print(f'[full-powerset-vis] → {out}')

if __name__ == '__main__':
    main()
