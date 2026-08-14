#!/usr/bin/env python3
"""visualize_log.py — Convert a CSDPA verbose log to a self-contained HTML report.

Automaton diagrams are rendered using graphviz (same conventions as
automathon: left-to-right layout, doublecircle for accept states,
invisible start-node with entry arrow) but output as inline SVG so the
result is a single self-contained HTML file with no external dependencies.

Usage: python3 visualize_log.py <log_file> <output.html>
"""

import json
import re
import sys
from html import escape

try:
    from graphviz import Digraph as GVDigraph
    HAS_GRAPHVIZ = True
except ImportError:
    HAS_GRAPHVIZ = False

CHUNK_COLORS = [
    '#4e79a7', '#f28e2b', '#59a14f', '#e15759',
    '#76b7b2', '#edc948', '#b07aa1', '#ff9da7',
]

def chunk_color(i):
    return CHUNK_COLORS[i % len(CHUNK_COLORS)]

# ─────────────────────────────────────────────────────────────────────────────
# Group-state helpers  (CSDPA-RIDFA mode)
# ─────────────────────────────────────────────────────────────────────────────

def norm_gs(s: str) -> str:
    """Normalise empty group-state label '{}' → '∅'."""
    s = s.strip()
    return '∅' if re.fullmatch(r'\{\s*\}', s) else s


def parse_gs_set_str(s: str) -> list:
    """
    Parse a string like '{ {0} {4} {3,4} {0,1,3,4} }' into a list of
    group-state label strings: ['{0}', '{4}', '{3,4}', '{0,1,3,4}'].
    Uses r'\\{[^{}]*\\}' to match innermost braces (no nesting inside).
    """
    return [norm_gs(gs) for gs in re.findall(r'\{[^{}]*\}', s)]


def gs_pill(label: str, extra_cls: str = '') -> str:
    cls = 'gs-pill' + (' ' + extra_cls if extra_cls else '')
    disp = '∅' if label == '∅' else escape(label)
    return f'<span class="{cls}">{disp}</span>'


def gs_pills(labels, highlight=None, hl_cls: str = 'gs-pill-hl') -> str:
    if labels is None: return '<span class="empty">—</span>'
    if not labels:     return '<span class="empty">∅</span>'
    hl = set(highlight or [])
    return ''.join(gs_pill(lb, hl_cls if lb in hl else '') for lb in labels)


def gs_contains_accept(label: str, accept_state: int) -> bool:
    """True if group-state label contains `accept_state` as a member."""
    return label != '∅' and str(accept_state) in re.findall(r'\d+', label)


def gs_accept_labels(gs_list: list, accept_state: int) -> list:
    """Return group-state labels whose bitmask contains `accept_state`."""
    return [lb for lb in gs_list if gs_contains_accept(lb, accept_state)]


# ─────────────────────────────────────────────────────────────────────────────
# Automaton → inline SVG  (automathon conventions via graphviz)
# ─────────────────────────────────────────────────────────────────────────────

def _clean_svg(svg: str) -> str:
    """Strip XML/DOCTYPE preamble and make the SVG responsive."""
    svg = re.sub(r'<\?xml[^?]*\?>\s*', '', svg)
    svg = re.sub(r'<!DOCTYPE[^>]*>\s*', '', svg)
    svg = re.sub(r'<!--.*?-->\s*', '', svg, flags=re.DOTALL)
    # Drop fixed width/height so CSS can control size
    svg = re.sub(r'\s+width="[^"]*"',  '', svg, count=1)
    svg = re.sub(r'\s+height="[^"]*"', '', svg, count=1)
    # Inject CSS class (handle both '<svg ' and '<svg\n')
    svg = re.sub(r'<svg(?=[\s>])', '<svg class="fa-svg"', svg, count=1)
    return svg.strip()


def build_automaton_svg(graph_data: dict) -> str | None:
    """
    Build an inline SVG for an NFA or DFA graph using graphviz.Digraph,
    following the same graph-construction conventions as automathon.NFA.view()
    and automathon.DFA.view():
      - rankdir = LR
      - invisible start node + entry arrow
      - doublecircle for accept states
      - dashed grey edges for ε-transitions

    Returns the SVG string, or None if graphviz is unavailable.
    """
    if not HAS_GRAPHVIZ or not graph_data:
        return None

    nodes       = [str(n['id']) for n in graph_data['nodes']]
    start       = str(graph_data['start']) if graph_data['start'] is not None else None
    # `starts`: all I^B initial states (blue fill); `start` is I^RID (amber, gets the entry arrow).
    starts_set  = {str(s) for s in graph_data.get('starts', [])}
    accept      = {str(a) for a in graph_data['accept']}
    node_labels = {str(k): v for k, v in graph_data.get('node_labels', {}).items()}

    dot = GVDigraph(format='svg')
    dot.graph_attr.update({
        'rankdir':  'LR',
        'bgcolor':  'transparent',
        'fontname': 'Helvetica',
        'pad':      '0.25',
        'nodesep':  '0.45',
        'ranksep':  '0.6',
    })
    dot.node_attr.update({'fontname': 'Helvetica', 'fontsize': '12'})
    dot.edge_attr.update({'fontname': 'Helvetica', 'fontsize': '10', 'arrowsize': '0.7'})

    # Invisible start anchor (automathon convention: empty plaintext node)
    dot.node('__start__', '', shape='plaintext', width='0', height='0')

    # State nodes — three independent visual dimensions:
    #   SHAPE   : single circle  = not in F^RID
    #             double circle  = in F^RID (contains NFA accept state)
    #   FILL    : amber  = I^RID  (ε-closure of q₀, first-chunk join entry)
    #             blue   = I^B \ {I^RID}
    #             gray   = other reachable state (not in any initial set)
    #   BORDER  : blue   = in I^B  (both I^RID and plain I^B states share the blue
    #                               border, showing that I^RID ⊆ I^B)
    #             gray   = not in I^B
    # Entry arrow (amber) always points to I^RID.
    # Reading a node: amber fill inside blue border = "I^RID, which is also I^B".
    for q in nodes:
        is_acc  = q in accept
        is_irid = (q == start)
        is_ib   = (q in starts_set) and not is_irid

        label = node_labels.get(q, q)

        if is_irid:
            fillcolor = '#fef3c7'           # amber fill → I^RID / start
            # Blue border only when starts_set is present (RI-DFA), to convey I^RID ⊆ I^B.
            # For a plain NFA/DFA graph starts_set is empty, so use a neutral border.
            color    = '#3b82f6' if starts_set else '#d97706'
            penwidth = '2.5'
        elif is_ib:
            fillcolor = '#dbeafe'           # blue fill  → I^B
            color     = '#3b82f6'           # blue border → in I^B
            penwidth  = '1.8'
        else:
            fillcolor = '#f9fafb'           # gray fill  → not initial
            color     = '#6b7280'           # gray border
            penwidth  = '1.2'

        if is_acc:
            penwidth = str(max(float(penwidth), 1.8))

        attrs = {
            'shape':     'doublecircle' if is_acc else 'circle',
            'style':     'filled',
            'fillcolor': fillcolor,
            'color':     color,
            'penwidth':  penwidth,
        }
        dot.node(q, label, **attrs)

    # Entry arrow to I^RID — amber to match the fill colour
    if start:
        dot.edge('__start__', start, label='', arrowsize='0.7', color='#d97706')

    # Aggregate edges: (from, to) → list of labels
    edge_map: dict[tuple, dict] = {}
    for e in graph_data['edges']:
        key = (str(e['from']), str(e['to']))
        if key not in edge_map:
            edge_map[key] = {'labels': [], 'all_eps': True}
        lbl = e['label']
        if lbl not in edge_map[key]['labels']:
            edge_map[key]['labels'].append(lbl)
        if lbl != 'ε':
            edge_map[key]['all_eps'] = False

    for (frm, to), info in edge_map.items():
        # Sort labels: ε first, then alphabetical
        labels = sorted(info['labels'], key=lambda l: (l != 'ε', l))
        label_str = ', '.join(labels)
        attrs: dict = {'label': label_str}
        if info['all_eps']:
            attrs.update({'style': 'dashed', 'color': '#9ca3af', 'fontcolor': '#9ca3af'})
        dot.edge(frm, to, **attrs)

    svg_bytes = dot.pipe(format='svg')
    return _clean_svg(svg_bytes.decode('utf-8'))


# ─────────────────────────────────────────────────────────────────────────────
# Log parser  (unchanged from previous version)
# ─────────────────────────────────────────────────────────────────────────────

def parse_set_str(s):
    return sorted(int(x) for x in re.findall(r'\d+', s))


def _parse_ridfa_graph_block(lines: list) -> dict | None:
    """
    Parse the =RIDFA-GRAPH= block emitted by log_ridfa_graph().
    Returns a graph_data dict compatible with build_automaton_svg(), or None.
    """
    node_labels: dict = {}   # str(idx) -> gs_label  e.g. "{0,1,3,4}"
    starts: list     = []    # all I^B state indices (strings)
    i_rid: str | None = None  # I^RID state index (string)
    accept_nfa: int | None = None
    edges: list      = []
    in_block = False

    for raw in lines:
        s = raw.strip()
        if s == '=== RIDFA-GRAPH ===':
            in_block = True
            continue
        if in_block and s.startswith('==='):
            break
        if not in_block:
            continue

        m = re.match(r'ridfa-accept-nfa\s*=\s*(\d+)', s)
        if m: accept_nfa = int(m.group(1))

        m = re.match(r'ridfa-label:\s*(\d+)\s+(\S.*)', s)
        if m: node_labels[m.group(1)] = norm_gs(m.group(2).strip())

        m = re.match(r'ridfa-init:\s*(\d+)', s)
        if m: starts.append(m.group(1))

        m = re.match(r'ridfa-i-rid:\s*(\d+)', s)
        if m: i_rid = m.group(1)

        m = re.match(r'ridfa-edge:\s*(\d+)\s+(\S+)\s+(\d+)', s)
        if m:
            edges.append({'from': m.group(1), 'to': m.group(3),
                          'label': m.group(2), 'epsilon': False})

    if not node_labels:
        return None

    # F^RID: group-states whose label contains the NFA accept state
    accept_ids = []
    if accept_nfa is not None:
        accept_ids = [idx for idx, lbl in node_labels.items()
                      if gs_contains_accept(lbl, accept_nfa)]

    nodes = [{'id': k} for k in sorted(node_labels, key=int)]
    return {
        'nodes':       nodes,
        'node_labels': node_labels,
        'start':       i_rid,       # single arrow to I^RID
        'starts':      starts,      # all I^B → colored blue
        'accept':      accept_ids,
        'edges':       edges,
    }


def parse_log(path):
    with open(path, encoding='utf-8') as f:
        lines = f.readlines()

    d = {
        'mode': 'Unknown', 'regex': '',
        'q_nfa': None, 'q_dfa': None,
        'start': None, 'accept': None, 'dfa_accept': [],
        'chunks_count': 0, 'text': '',
        'chunk_list': [],
        'nfa_graph': None,
        'dfa_graph': None,
        'ridfa_graph': None,
        'ca_list': [],
        'join_steps': [],
        'final_plas': [], 'result': 'Unknown',
        # RIDFA-specific
        'i_rid': None, 'ib_unique': None,
        'ridfa_ca_list': [], 'ridfa_join_steps': [],
        'final_plas_gs': [],
    }

    # ── header fields ────────────────────────────────────────────────────────
    for raw in lines:
        line = raw.strip()

        def get_int(pat):
            m = re.search(pat, line)
            return int(m.group(1)) if m else None

        if   '=== CSDPA-NFA ===' in line:   d['mode'] = 'CSDPA-NFA'
        elif '=== CSDPA-DFA ===' in line:   d['mode'] = 'CSDPA-DFA'
        elif '=== CSDPA-RIDFA ===' in line: d['mode'] = 'CSDPA-RIDFA'

        m = re.match(r'regex\s*=\s*(.*)', line)
        if m: d['regex'] = m.group(1).strip()
        v = get_int(r'regex automaton.*\|Q\|\s*=\s*(\d+)')
        if v is not None: d['q_nfa'] = v
        v = get_int(r'NFA states.*\|Q_nfa\|\s*=\s*(\d+)')
        if v is not None: d['q_nfa'] = v
        # RIDFA header: "NFA states  |Q_N|   = 6"
        v = get_int(r'NFA states.*\|Q_N\|\s*=\s*(\d+)')
        if v is not None: d['q_nfa'] = v
        v = get_int(r'DFA states.*\|Q_dfa\|\s*=\s*(\d+)')
        if v is not None: d['q_dfa'] = v
        v = get_int(r'start state q0\s*=\s*(\d+)')
        if v is not None: d['start'] = v
        v = get_int(r'^accept state\s*=\s*(\d+)')
        if v is not None: d['accept'] = v
        v = get_int(r'DFA start\s*=\s*(\d+)')
        if v is not None: d['start'] = v
        # RIDFA header: "NFA start = 2", "NFA accept = 5"
        v = get_int(r'^NFA start\s*=\s*(\d+)')
        if v is not None: d['start'] = v
        v = get_int(r'^NFA accept\s*=\s*(\d+)')
        if v is not None: d['accept'] = v
        m = re.search(r'DFA accept states\s*=\s*(\{[^}]*\})', line)
        if m: d['dfa_accept'] = parse_set_str(m.group(1))
        v = get_int(r'^chunks\s*=\s*(\d+)')
        if v is not None: d['chunks_count'] = v
        m = re.match(r'text\s*=\s*"(.*)"', line)
        if m: d['text'] = m.group(1)
        m = re.match(r'chunk \d+ = "(.*)"', line)
        if m: d['chunk_list'].append(m.group(1))
        # RIDFA-specific header fields
        # Matches: "I^RID = e-closure({2}) = {0,2,3,4}"  (greedily up to last =)
        m = re.match(r'I\^RID\s*=.*=\s*(\{[^{}]*\})', line)
        if m: d['i_rid'] = norm_gs(m.group(1))
        v = get_int(r'\|I\^B\|\s*\(unique\)\s*=\s*(\d+)')
        if v is not None: d['ib_unique'] = v

    # ── automaton transitions ─────────────────────────────────────────────────
    def parse_graph_block(lines, edge_prefix, state_key, start_key, accept_key):
        nodes_set, edges = set(), []
        start, accept = None, []
        for raw in lines:
            s = raw.strip()
            m = re.match(rf'{state_key}\s*=\s*(\d+)', s)
            if m:
                for i in range(int(m.group(1))): nodes_set.add(i)
            m = re.match(rf'{start_key}\s*=\s*(\d+)', s)
            if m: start = int(m.group(1))
            m = re.match(rf'{accept_key}\s*=\s*(\d+)$', s)
            if m: accept = [int(m.group(1))]
            m = re.search(rf'{accept_key}\s*=\s*\{{([^}}]*)\}}', s)
            if m: accept = [int(x) for x in m.group(1).split()
                            if x.strip().lstrip('-').isdigit() and int(x) >= 0]
            m = re.match(rf'{edge_prefix}:\s*(\d+)\s+(\S+)\s+(\d+)', s)
            if m:
                frm, lbl, to = int(m.group(1)), m.group(2), int(m.group(3))
                nodes_set.add(frm); nodes_set.add(to)
                display = 'ε' if lbl == 'eps' else ('.' if lbl == 'dot' else lbl)
                edges.append({'from': frm, 'to': to,
                              'label': display, 'epsilon': lbl == 'eps'})
        if not nodes_set: return None
        return {'nodes': [{'id': i} for i in sorted(nodes_set)],
                'edges': edges, 'start': start, 'accept': accept}

    d['nfa_graph'] = parse_graph_block(lines, 'nfa-edge',
                                        'nfa-states', 'nfa-start', 'nfa-accept')
    d['dfa_graph'] = parse_graph_block(lines, 'dfa-edge',
                                        'dfa-states', 'dfa-start', 'dfa-accept')
    d['ridfa_graph'] = _parse_ridfa_graph_block(lines)

    # ── reach phase ──────────────────────────────────────────────────────────
    ca_list = []
    i = 0
    while i < len(lines):
        m = re.match(r'^CA(\d+)\s+chunk\s*=\s*"(.*)"', lines[i].strip())
        if m:
            ca = {'num': int(m.group(1)), 'chunk': m.group(2), 'pis': [], 'mapping': {}}
            i += 1
            while i < len(lines):
                s = lines[i].strip()
                if re.match(r'^CA\d+\s+chunk', s) or re.match(r'^---', s): break
                pm = re.search(r'PIS_\d+.*=\s*(\{[^}]*\})', s)
                if pm: ca['pis'] = parse_set_str(pm.group(1))
                mm = re.match(r'(\d+)\s+->\s+(\{[^}]*\})', s)
                if mm: ca['mapping'][int(mm.group(1))] = parse_set_str(mm.group(2))
                elif re.match(r'(\d+)\s+->\s+(\d+)$', s):
                    parts = s.split('->'); ca['mapping'][int(parts[0])] = [int(parts[1])]
                i += 1
            ca_list.append(ca)
        else:
            i += 1
    d['ca_list'] = ca_list

    # ── join phase ───────────────────────────────────────────────────────────
    join_steps = []
    i = 0
    while i < len(lines):
        m = re.match(r'^--- join chunk (\d+)\s+\("(.*)"\) ---', lines[i].strip())
        if m:
            step = {'num': int(m.group(1)), 'chunk': m.group(2),
                    'pis': None, 'lambda_domain': None,
                    'incoming': None, 'effective': None, 'plas': None}
            i += 1
            while i < len(lines):
                s = lines[i].strip()
                if re.match(r'^---', s) or re.match(r'^(accept|final|result|DFA accept)', s): break
                pm = re.search(r'PIS_\d+.*=\s*(\{[^}]*\})', s)
                if pm and 'effective' not in s and 'incoming' not in s:
                    step['pis'] = parse_set_str(pm.group(1))
                lm = re.search(r'lambda_\d+\s+\(domain\).*=\s*(\{[^}]*\})', s)
                if lm: step['lambda_domain'] = parse_set_str(lm.group(1))
                im = re.search(r'incoming.*=\s*(\{[^}]*\})', s)
                if im: step['incoming'] = parse_set_str(im.group(1))
                em = re.search(r'effective.*=\s*(\{[^}]*\})', s)
                if em: step['effective'] = parse_set_str(em.group(1))
                om = re.match(r'\s+PLAS_\d+\s*=\s*(\{[^}]*\})', lines[i])
                if om: step['plas'] = parse_set_str(om.group(1))
                i += 1
            join_steps.append(step)
        else:
            i += 1
    d['join_steps'] = join_steps

    # ── RIDFA reach phase ────────────────────────────────────────────────────
    ridfa_ca_list = []
    i = 0
    while i < len(lines):
        m = re.match(r'^CA(\d+)\s+chunk\s*=\s*"(.*)"', lines[i].strip())
        if m:
            ca = {'num': int(m.group(1)), 'chunk': m.group(2),
                  'ib_entries': 0, 'mapping': []}
            i += 1
            while i < len(lines):
                s = lines[i].strip()
                if re.match(r'^CA\d+\s+chunk', s) or re.match(r'^---', s): break
                em = re.match(r'lambda_\d+\s+\((\d+)\s+I\^B\s+entries\)', s)
                if em: ca['ib_entries'] = int(em.group(1))
                # CA1 format: "lambda_1 (I^RID only, 1 entry):"
                if re.match(r'lambda_\d+\s+\(I\^RID\s+only', s):
                    ca['ib_entries'] = 1
                    ca['ridfa_ca1']  = True
                # group-state mapping:  {0,1} -> {0,2,3,4}
                gm = re.match(r'(\{[^{}]*\})\s*->\s*(\{[^{}]*\})', s)
                if gm:
                    ca['mapping'].append((norm_gs(gm.group(1)), norm_gs(gm.group(2))))
                i += 1
            if ca['mapping']:          # only add if genuinely RIDFA entries
                ridfa_ca_list.append(ca)
        else:
            i += 1
    d['ridfa_ca_list'] = ridfa_ca_list

    # ── RIDFA join phase ─────────────────────────────────────────────────────
    ridfa_join_steps = []
    i = 0
    while i < len(lines):
        m = re.match(r'^--- join chunk (\d+)\s+\("(.*)"\) ---', lines[i].strip())
        if m:
            step = {'num': int(m.group(1)), 'chunk': m.group(2),
                    'pis_gs': [], 'incoming_gs': None,
                    'if_plas_gs': [], 'effective_gs': [], 'plas_gs': []}
            i += 1
            while i < len(lines):
                s = lines[i].strip()
                if re.match(r'^---', s) or s.startswith('F^RID') or \
                   re.match(r'^result\b', s): break
                # Step 1: "PIS_1 = I^RID = { {gs} }"
                if re.search(r'PIS_\d+\s*=\s*I\^RID', s):
                    step['pis_gs'] = parse_gs_set_str(s)
                # Step 2+: "PIS_N (domain lambda_N) = { {gs} ... }"
                elif re.match(r'\s*PIS_\d+\s+\(domain', s):
                    step['pis_gs'] = parse_gs_set_str(s)
                # Step 2+: "incoming PLAS_N = { {gs} ... }"
                elif 'incoming' in s.lower() and 'PLAS_' in s:
                    step['incoming_gs'] = parse_gs_set_str(s)
                # Step 2+: "if(PLAS_N) cap PIS_{N+1} = { {gs} ... }" — effective (intersection)
                elif 'if(PLAS' in s and 'cap' in s:
                    step['effective_gs'] = parse_gs_set_str(s)
                # Step 2+: bare "if(PLAS_N) = { {gs} ... }" — full interface fn result
                elif 'if(PLAS' in s and 'cap' not in s:
                    step['if_plas_gs'] = parse_gs_set_str(s)
                # All steps: "PLAS_N = { {gs} ... }" (not incoming / if(...) / cap lines)
                elif re.match(r'\s*PLAS_\d+\s*=', lines[i]) \
                     and 'incoming' not in s.lower() \
                     and 'if(' not in s and 'cap' not in s:
                    step['plas_gs'] = parse_gs_set_str(s)
                i += 1
            ridfa_join_steps.append(step)
        else:
            i += 1
    d['ridfa_join_steps'] = ridfa_join_steps

    # ── final ────────────────────────────────────────────────────────────────
    for raw in lines:
        s = raw.strip()
        m = re.match(r'result\s*=\s*(ACCEPT|REJECT)', s)
        if m: d['result'] = m.group(1)
        m = re.match(r'final PLAS\s*=\s*(\{[^}]*\})', s)
        if m: d['final_plas'] = parse_set_str(m.group(1))
        # RIDFA final PLAS contains group-state labels, not bare integers
        if re.match(r'final PLAS\s*=', s):
            gs = parse_gs_set_str(s)
            if gs: d['final_plas_gs'] = gs

    return d


# ─────────────────────────────────────────────────────────────────────────────
# Transition count analysis
# ─────────────────────────────────────────────────────────────────────────────

def compute_transitions(d):
    """
    Count character-processing steps in the reach phase.

    CSDPA-NFA/DFA:
      CA1   — only start state q₀ used: 1 × |chunk₁|
      CAᵢ   — all |Q| states tried: |Q| × |chunkᵢ|
    CSDPA-RIDFA:
      All CAs run over the full I^B set: |I^B| × |chunkᵢ|
    Serial — a plain left-to-right run: |text|
    """
    mode = d['mode']
    chunks = d['chunk_list']

    if mode == 'CSDPA-RIDFA':
        q = d.get('ib_unique') or 0
        if not chunks or not q:
            return None
        per_chunk = []
        for i, chunk in enumerate(chunks):
            if i == 0:
                # CA1 is anchored to I^RID — only 1 starting group-state
                n_starts    = 1
                starts_note = '(I<sup>RID</sup> only)'
            else:
                n_starts    = q
                starts_note = f'(all {q} I<sup>B</sup> states)'
            trans = n_starts * len(chunk)
            per_chunk.append({
                'ca': i + 1, 'chunk': chunk,
                'starts': n_starts, 'length': len(chunk), 'transitions': trans,
                'starts_note': starts_note,
            })
    else:
        # Use DFA state count for CSDPA-DFA, NFA state count otherwise.
        q = (d['q_dfa'] if mode == 'CSDPA-DFA' and d['q_dfa'] else d['q_nfa']) or 0
        if not chunks or not q:
            return None
        per_chunk = []
        for i, chunk in enumerate(chunks):
            n_starts = 1 if i == 0 else q       # CA1 is anchored to q₀
            trans    = n_starts * len(chunk)
            per_chunk.append({
                'ca': i + 1, 'chunk': chunk,
                'starts': n_starts, 'length': len(chunk), 'transitions': trans,
                'starts_note': '(q₀ only)' if i == 0 else f'(all {q} states)',
            })

    text_len    = sum(len(c) for c in chunks)
    total_csdpa = sum(r['transitions'] for r in per_chunk)
    bottleneck  = max(r['transitions'] for r in per_chunk)   # parallel wall-clock

    return {
        'per_chunk':  per_chunk,
        'total':      total_csdpa,
        'serial':     text_len,
        'bottleneck': bottleneck,
        'q':          q,
    }


# ─────────────────────────────────────────────────────────────────────────────
# HTML rendering helpers
# ─────────────────────────────────────────────────────────────────────────────

def pills(states, highlight=None, base_cls='pill', hl_cls='pill pill-hl'):
    if states is None:  return '<span class="empty">—</span>'
    if not states:      return '<span class="empty">∅</span>'
    hl = set(highlight) if highlight else set()
    return ''.join(
        f'<span class="{hl_cls if s in hl else base_cls}">{s}</span>'
        for s in states
    )


def render_html(d):
    nc     = len(d['chunk_list'])
    colors = [chunk_color(i) for i in range(nc)]

    # ── automaton diagrams ────────────────────────────────────────────────────
    def graph_section(title, subtitle, graph_data):
        svg = build_automaton_svg(graph_data)
        if not svg: return ''
        n_states = len(graph_data['nodes'])
        n_edges  = len(graph_data['edges'])
        has_multi_starts = bool(graph_data.get('starts'))
        if has_multi_starts:
            # RI-DFA: fill = initial category, shape = F^RID
            legend = (
                '<span class="gl irid-gl">I<sup>RID</sup> ⊆ I<sup>B</sup></span>'
                '<span class="gl init-gl">I<sup>B</sup></span>'
                '<span class="gl frid-gl">F<sup>RID</sup> (double)</span>'
            )
        else:
            legend = (
                '<span class="gl start-gl">start</span>'
                '<span class="gl accept-gl">accept</span>'
            )
        if any(e.get('epsilon') for e in graph_data.get('edges', [])):
            legend += '<span class="gl eps-gl">ε-transition</span>'
        return f'''
<div class="graph-card">
  <div class="graph-header">
    <span class="graph-title">{title}</span>
    <span class="graph-sub">{subtitle} · {n_states} states, {n_edges} edges</span>
    <span class="graph-legend">{legend}</span>
  </div>
  <div class="graph-body">{svg}</div>
</div>'''

    is_ridfa = d['mode'] == 'CSDPA-RIDFA'

    nfa_panel = graph_section(
        'Thompson NFA',
        f'|Q| = {d["q_nfa"]}' if d['q_nfa'] else '',
        d.get('nfa_graph'),
    )
    if is_ridfa:
        ridfa_gd = d.get('ridfa_graph')
        ib  = d.get('ib_unique') or '?'
        ridfa_panel = graph_section(
            'RI-DFA',
            f'|P| = {len(ridfa_gd["nodes"])},  |I<sup>B</sup>| = {ib}' if ridfa_gd else '',
            ridfa_gd,
        )
        dfa_panel = ''
    else:
        ridfa_panel = ''
        dfa_panel = graph_section(
            'Powerset DFA',
            f'|Q| = {d["q_dfa"]}' if d['q_dfa'] else '',
            d.get('dfa_graph'),
        )
    automaton_section = nfa_panel + ridfa_panel + dfa_panel

    # ── chunk split bar ──────────────────────────────────────────────────────
    split_html = ''
    for i, ch in enumerate(d['chunk_list']):
        c = colors[i]
        chars = ''.join(f'<span class="ch">{escape(c2)}</span>' for c2 in ch)
        split_html += (
            f'<span class="chunk-seg" style="--cc:{c}">'
            f'{chars}'
            f'<sup class="cidx">{i+1}</sup>'
            f'</span>'
        )

    # ── transition count table ────────────────────────────────────────────────
    tc = compute_transitions(d)
    trans_section = ''
    if tc:
        ca_rows = ''
        for r in tc['per_chunk']:
            c_col = colors[(r['ca'] - 1) % len(colors)]
            starts_note = r.get('starts_note', '')
            ca_rows += f'''
<tr>
  <td><span class="cnum" style="background:{c_col}">{r["ca"]}</span>
      <code class="ca-chunk" style="--cc:{c_col}">"{escape(r["chunk"])}"</code></td>
  <td class="tc-num">{r["starts"]} <span class="pis-note">{starts_note}</span></td>
  <td class="tc-num">{r["length"]}</td>
  <td class="tc-num tc-hi">{r["transitions"]}</td>
</tr>'''

        trans_section = f'''
<div>
  <h2>Transition counts &nbsp;<span style="font-weight:400;text-transform:none;font-size:11px;color:#aaa">reach phase — character-processing steps</span></h2>
  <table class="join-tbl tc-tbl">
    <thead>
      <tr>
        <th>Chunk automaton</th>
        <th>Starting states</th>
        <th>Chunk length</th>
        <th class="th-plas">Transitions</th>
      </tr>
    </thead>
    <tbody>{ca_rows}</tbody>
    <tfoot>
      <tr class="tc-total">
        <td colspan="3">Total (CSDPA reach phase)</td>
        <td class="tc-num tc-hi">{tc["total"]}</td>
      </tr>
    </tfoot>
  </table>
</div>'''

    # ── reach phase cards ─────────────────────────────────────────────────────
    reach_html = ''

    if is_ridfa:
        # RIDFA: group-state → group-state mapping
        i_rid = d.get('i_rid')
        for ca in d['ridfa_ca_list']:
            idx = ca['num'] - 1
            c   = colors[idx] if idx < len(colors) else '#888'
            # In the join, CA1 uses I^RID (ε-closure of q₀) as the starting gs.
            if ca.get('ridfa_ca1') and i_rid:
                badge_html = (
                    f'I<sup>RID</sup> = <span class="gs-set-wrap">{{</span>'
                    f'{gs_pill(i_rid, "gs-pill-irid")}'
                    f'<span class="gs-set-wrap">}}</span>'
                    f' <span class="pis-note">(anchored — 1 entry)</span>'
                )
            elif ca['num'] == 1 and i_rid:
                # fallback if log format unrecognised
                badge_html = (
                    f'I<sup>RID</sup> = <span class="gs-set-wrap">{{</span>'
                    f'{gs_pill(i_rid, "gs-pill-irid")}'
                    f'<span class="gs-set-wrap">}}</span>'
                )
            else:
                badge_html = (
                    f'<span class="pis-note">{ca["ib_entries"]} I<sup>B</sup> entries (λ domain)</span>'
                )
            rows = ''
            for from_gs, to_gs in ca['mapping']:
                is_irid_row = (from_gs == i_rid)
                row_cls = ' pis-row' if is_irid_row else ''
                dead_cls = 'gs-pill-dead' if to_gs == '∅' else ''
                rows += (
                    f'<tr class="mrow{row_cls}">'
                    f'<td class="from">{gs_pill(from_gs)}</td>'
                    f'<td class="arr">→</td>'
                    f'<td>{gs_pill(to_gs, dead_cls)}</td></tr>'
                )
            reach_html += f'''
<details class="ca-card" style="--cc:{c}">
  <summary>
    <span class="ca-id">CA{ca["num"]}</span>
    <code class="ca-chunk">"{escape(ca["chunk"])}"</code>
    <span class="ca-pis">{badge_html}</span>
  </summary>
  <div class="ca-body">
    <p class="section-label">λ<sub>{ca["num"]}</sub> mapping
      <span class="note">{"(only I<sup>RID</sup> entry computed)" if ca.get("ridfa_ca1") else "(shaded row = I<sup>RID</sup> entry used in join)"}</span></p>
    <table class="map-tbl">
      <thead><tr><th>from group-state</th><th></th><th>to group-state</th></tr></thead>
      <tbody>{rows}</tbody>
    </table>
  </div>
</details>'''
    else:
        for ca in d['ca_list']:
            idx  = ca['num'] - 1
            c    = colors[idx] if idx < len(colors) else '#888'
            pis_set = set(ca['pis'])

            # CA1 always starts from the fixed initial state, not the full λ domain.
            if ca['num'] == 1 and d['start'] is not None:
                header_pis     = [d['start']]
                pis_badge_html = (
                    f'{pills(header_pis)}'
                    f'<span class="pis-note">start state q₀</span>'
                )
                highlight_rows = {d['start']}
            else:
                header_pis     = ca['pis']
                pis_badge_html = pills(header_pis)
                highlight_rows = pis_set

            rows = ''
            for q in sorted(ca['mapping']):
                dest = ca['mapping'][q]
                if ca['num'] == 1 and d['start'] is not None and q != d['start']:
                    continue
                rows += (
                    f'<tr class="mrow{" pis-row" if q in highlight_rows else ""}">'
                    f'<td class="from">{q}</td><td class="arr">→</td>'
                    f'<td>{pills(dest)}</td></tr>'
                )
            reach_html += f'''
<details class="ca-card" style="--cc:{c}">
  <summary>
    <span class="ca-id">CA{ca["num"]}</span>
    <code class="ca-chunk">"{escape(ca["chunk"])}"</code>
    <span class="ca-pis">PIS = {pis_badge_html}</span>
  </summary>
  <div class="ca-body">
    <p class="section-label">λ<sub>{ca["num"]}</sub> mapping
      <span class="note">(shaded = {"start-state row" if ca["num"] == 1 else "states in PIS"})</span></p>
    <table class="map-tbl">
      <thead><tr><th>from q</th><th></th><th>to states</th></tr></thead>
      <tbody>{rows}</tbody>
    </table>
  </div>
</details>'''

    # ── join phase table ──────────────────────────────────────────────────────
    join_rows = ''

    if is_ridfa:
        all_plas_gs = []
        for step in d['ridfa_join_steps']:
            all_plas_gs += step.get('plas_gs', [])
        acc_gs_hl = gs_accept_labels(all_plas_gs, d['accept']) \
                    if d['accept'] is not None else []

        for step in d['ridfa_join_steps']:
            idx      = step['num'] - 1
            c        = colors[idx] if idx < len(colors) else '#888'
            pis_gs   = step['pis_gs']      or []
            plas_gs  = step['plas_gs']     or []
            if_gs    = step['if_plas_gs']  or []
            eff_gs   = step['effective_gs'] or []

            if step['num'] == 1:
                incoming_cell = (
                    '<span class="no-incoming">∅</span>'
                    '<span class="pis-note"> — no preceding chunk</span>'
                )
                # No interface fn for chunk 1; effective = PIS_1 = I^RID
                if_cell  = '<span class="no-incoming">—</span>'
                eff_cell = '<span class="no-incoming">—</span>'
            else:
                inc_gs        = step['incoming_gs'] or []
                incoming_cell = gs_pills(inc_gs)
                if_cell       = gs_pills(if_gs)
                eff_cell      = gs_pills(eff_gs, highlight=eff_gs, hl_cls='gs-pill-hl')

            join_rows += f'''
<tr>
  <td class="jchunk">
    <span class="cnum" style="background:{c}">{step["num"]}</span>
    <code>"{escape(step["chunk"])}"</code>
  </td>
  <td class="jpis">{gs_pills(pis_gs)}</td>
  <td class="jinc">{incoming_cell}</td>
  <td class="jif">{if_cell}</td>
  <td class="jeff">{eff_cell}</td>
  <td class="jplas">{gs_pills(plas_gs, highlight=acc_gs_hl, hl_cls="gs-pill-acc")}</td>
</tr>'''
    else:
        for step in d['join_steps']:
            idx       = step['num'] - 1
            c         = colors[idx] if idx < len(colors) else '#888'
            effective = step['effective'] or []
            plas      = step['plas']      or []
            pis       = step['pis']       or []
            acc_hl    = [d['accept']] if d['accept'] is not None else d['dfa_accept']

            if step['num'] == 1:
                incoming_cell = (
                    '<span class="no-incoming">∅</span>'
                    '<span class="pis-note"> — no preceding chunk</span>'
                )
            else:
                incoming      = step['incoming'] or []
                incoming_cell = pills(incoming, highlight=effective, hl_cls='pill pill-eff')

            join_rows += f'''
<tr>
  <td class="jchunk">
    <span class="cnum" style="background:{c}">{step["num"]}</span>
    <code>"{escape(step["chunk"])}"</code>
  </td>
  <td class="jpis">{pills(pis, highlight=effective, hl_cls="pill pill-eff")}</td>
  <td class="jinc">{incoming_cell}</td>
  <td class="jeff">{pills(effective, base_cls="pill pill-eff")}</td>
  <td class="jplas">{pills(plas, highlight=acc_hl, hl_cls="pill pill-acc")}</td>
</tr>'''

    # ── join table header adapts for RIDFA ────────────────────────────────────
    if is_ridfa:
        join_thead = '''
      <tr>
        <th>Chunk</th>
        <th>PIS<br><span class="th-desc">I<sup>RID</sup> for 1st chunk;<br>p ∈ I<sup>B</sup> s.t. δ<sup>B</sup>(p,&thinsp;y<sub>i</sub>) defined for others</span></th>
        <th>Incoming PLAS<br><span class="th-desc">∅ for chunk 1</span></th>
        <th class="th-if">if(PLAS)<br><span class="th-desc">interface fn</span></th>
        <th class="th-eff">if(PLAS) ∩ PIS<br><span class="th-desc">input to λ<sub>i</sub></span></th>
        <th class="th-plas">PLAS out<br><span class="th-desc">λ<sub>1</sub>(PIS<sub>1</sub>) for 1st chunk;<br>λ<sub>i</sub>(if(PLAS<sub>i−1</sub>) ∩ PIS<sub>i</sub>) for others</span></th>
      </tr>'''
    else:
        join_thead = '''
      <tr>
        <th>Chunk</th>
        <th>PIS<br><span class="th-desc">domain of λ</span></th>
        <th>Incoming PLAS<br><span class="th-desc">I₁ for chunk 1</span></th>
        <th class="th-eff">Effective<br><span class="th-desc">PLAS ∩ PIS</span></th>
        <th class="th-plas">PLAS out</th>
      </tr>'''

    # ── meta ──────────────────────────────────────────────────────────────────
    res_cls = 'res-accept' if d['result'] == 'ACCEPT' else 'res-reject'
    if is_ridfa:
        ib  = d.get('ib_unique') or '?'
        q_str   = f'|Q<sub>N</sub>| = {d["q_nfa"]}' if d['q_nfa'] else ''
        acc_str = f'NFA state {d["accept"]}'
        final_plas_cell = gs_pills(
            d.get('final_plas_gs', []),
            highlight=gs_accept_labels(d.get('final_plas_gs', []), d['accept'])
                      if d['accept'] is not None else [],
            hl_cls='gs-pill-acc',
        )
    elif d['mode'] == 'CSDPA-NFA':
        q_str   = f'|Q| = {d["q_nfa"]}'
        acc_str = f'state {d["accept"]}'
        final_plas_cell = pills(d['final_plas'], highlight=[d['accept']], hl_cls='pill pill-acc')
    else:
        q_str   = f'|Q<sub>nfa</sub>| = {d["q_nfa"]},  |Q<sub>dfa</sub>| = {d["q_dfa"]}'
        acc_str = '{' + ', '.join(str(x) for x in d['dfa_accept']) + '}'
        final_plas_cell = pills(d['final_plas'], highlight=d['dfa_accept'], hl_cls='pill pill-acc')

    acc_hl = [d['accept']] if d['accept'] is not None else d['dfa_accept']

    return f'''<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<title>CSDPA — {escape(d["text"])}</title>
<style>
*,*::before,*::after{{box-sizing:border-box;margin:0;padding:0}}
body{{font-family:system-ui,-apple-system,sans-serif;font-size:14px;
  background:#f0f2f5;color:#1c1c2e;padding:28px 20px;line-height:1.5}}
.page{{max-width:960px;margin:0 auto;display:flex;flex-direction:column;gap:20px}}
.card{{background:#fff;border-radius:10px;border:1px solid #e2e5ec;padding:20px 24px}}
h2{{font-size:11px;font-weight:700;letter-spacing:.08em;text-transform:uppercase;
  color:#888;margin-bottom:14px}}
/* result */
.result-row{{display:flex;align-items:center;gap:14px;margin-bottom:16px}}
.res-accept{{background:#d1fae5;color:#065f46;border-radius:6px;padding:5px 18px;
  font-size:18px;font-weight:700;letter-spacing:.12em}}
.res-reject{{background:#fee2e2;color:#991b1b;border-radius:6px;padding:5px 18px;
  font-size:18px;font-weight:700;letter-spacing:.12em}}
.meta-grid{{display:grid;grid-template-columns:auto 1fr;gap:3px 16px;font-size:13px}}
.meta-grid .k{{color:#888}}
.meta-grid code{{background:#f5f5f5;border-radius:3px;padding:0 5px;font-size:12px}}
/* automaton graph */
.graph-card{{background:#fff;border-radius:10px;border:1px solid #e2e5ec;overflow:hidden;margin-bottom:0}}
.graph-header{{display:flex;align-items:center;gap:10px;padding:12px 18px;
  border-bottom:1px solid #f0f2f5;flex-wrap:wrap}}
.graph-title{{font-weight:600;font-size:13px}}
.graph-sub{{font-size:12px;color:#888}}
.graph-legend{{margin-left:auto;display:flex;gap:12px;font-size:11px;color:#666;align-items:center}}
.gl{{display:flex;align-items:center;gap:5px}}
.start-gl::before{{content:"";display:inline-block;width:14px;height:14px;
  border-radius:50%;border:2.5px solid #d97706;background:#fef3c7}}
.accept-gl::before{{content:"";display:inline-block;width:14px;height:14px;
  border-radius:50%;border:2px solid #059669;background:#d1fae5}}
.eps-gl::before{{content:"";display:inline-block;width:22px;height:0;
  border-top:2px dashed #9ca3af;margin-right:2px}}
.init-gl::before{{content:"";display:inline-block;width:14px;height:14px;
  border-radius:50%;border:2px solid #3b82f6;background:#dbeafe}}
.irid-gl::before{{content:"";display:inline-block;width:14px;height:14px;
  border-radius:50%;border:2.5px solid #3b82f6;background:#fef3c7}}
.frid-gl::before{{content:"";display:inline-block;width:10px;height:10px;
  border-radius:50%;border:2px solid #6b7280;background:#f9fafb;
  box-shadow:0 0 0 2px #fff,0 0 0 4px #6b7280;margin:2px}}
.graph-body{{padding:12px 16px;overflow-x:auto;background:#fafafa}}
.fa-svg{{display:block;max-height:360px;width:100%}}
/* split bar */
.split-bar{{font-family:'SF Mono','Fira Code',monospace;font-size:22px;letter-spacing:.08em;
  background:#fff;padding:14px 18px;border-radius:8px;border:1px solid #e2e5ec;
  display:inline-flex;flex-wrap:wrap;align-items:baseline;gap:2px}}
.chunk-seg{{background:color-mix(in srgb,var(--cc) 12%,white);
  border-bottom:3px solid var(--cc);padding:2px 3px 0;border-radius:3px 3px 0 0}}
.ch{{display:inline-block}}
.cidx{{font-size:9px;font-family:system-ui;font-weight:700;
  color:var(--cc);margin-left:1px;vertical-align:super}}
/* pills */
.pill{{display:inline-block;background:#eef0fb;color:#3949ab;border-radius:4px;
  padding:1px 6px;font-size:12px;font-family:monospace;margin:1px}}
.pill-eff{{background:#fef3c7;color:#92400e;border:1px solid #fbbf24;
  display:inline-block;border-radius:4px;padding:1px 6px;font-size:12px;font-family:monospace;margin:1px}}
.pill-acc{{background:#d1fae5;color:#065f46;border:1px solid #6ee7b7;font-weight:700;
  display:inline-block;border-radius:4px;padding:1px 6px;font-size:12px;font-family:monospace;margin:1px}}
.empty{{color:#bbb;font-style:italic;font-size:12px}}
/* group-state pills (RIDFA) */
.gs-pill{{display:inline-block;background:#f0f4ff;color:#1e40af;border-radius:4px;
  padding:1px 7px;font-size:11px;font-family:monospace;margin:1px 2px;
  border:1px solid #c7d2fe;white-space:nowrap}}
.gs-pill-hl{{background:#fef3c7;color:#92400e;border-color:#fbbf24}}
.gs-pill-acc{{background:#d1fae5;color:#065f46;border-color:#6ee7b7;font-weight:700}}
.gs-pill-dead{{background:#f5f5f5;color:#9ca3af;border-color:#e5e7eb}}
.gs-pill-irid{{background:#fef3c7;color:#92400e;border-color:#d97706;font-weight:600}}
.gs-set-wrap{{font-family:monospace;font-size:13px;color:#6b7280;font-weight:600;padding:0 1px}}
/* CA cards */
.ca-card{{border:1px solid #e2e5ec;border-left:4px solid var(--cc);border-radius:8px;
  background:#fff;margin-bottom:8px;overflow:hidden}}
.ca-card summary{{display:flex;align-items:center;gap:10px;padding:10px 14px;
  cursor:pointer;list-style:none;user-select:none}}
.ca-card summary::-webkit-details-marker{{display:none}}
.ca-card summary::before{{content:"▶";font-size:10px;color:#aaa;flex-shrink:0}}
.ca-card[open] summary::before{{content:"▼"}}
.ca-id{{font-weight:700;font-size:13px;min-width:32px}}
.ca-chunk{{background:color-mix(in srgb,var(--cc) 10%,white);color:var(--cc);
  border-radius:4px;padding:1px 8px;font-size:13px}}
.ca-pis{{margin-left:auto;font-size:12px;color:#666}}
.ca-body{{padding:12px 14px 16px;border-top:1px solid #f0f2f5}}
.section-label{{font-size:12px;color:#888;margin-bottom:8px}}
.note{{font-size:11px;color:#bbb}}
.map-tbl{{border-collapse:collapse;font-size:13px;width:100%}}
.map-tbl th{{color:#999;font-weight:500;padding:4px 8px;border-bottom:1px solid #f0f2f5;text-align:left}}
.map-tbl td{{padding:3px 8px;vertical-align:top}}
.map-tbl .from{{font-family:monospace;color:#3949ab;font-weight:600}}
.map-tbl .arr{{color:#ccc;padding:0 4px}}
.pis-row{{background:#fafbff}}
/* join table */
.join-tbl{{border-collapse:collapse;width:100%;font-size:13px;background:#fff;
  border-radius:10px;overflow:hidden;border:1px solid #e2e5ec}}
.join-tbl th{{background:#f7f8fa;padding:9px 14px;text-align:left;font-weight:600;
  color:#555;border-bottom:2px solid #e2e5ec;white-space:normal;min-width:80px}}
.th-desc{{font-weight:400;font-size:10px;color:#888;line-height:1.4}}
.join-tbl td{{padding:9px 14px;border-bottom:1px solid #f0f2f5;vertical-align:top}}
.join-tbl tr:last-child td{{border-bottom:none}}
.jchunk{{white-space:nowrap}}
.cnum{{display:inline-block;color:#fff;border-radius:50%;width:20px;height:20px;
  text-align:center;line-height:20px;font-size:11px;font-weight:700;margin-right:6px}}
.jif{{background:#f5f3ff}}.jeff{{background:#fffbeb}}.jplas{{background:#f0fdf4}}
.th-if{{background:#f5f3ff!important}}.th-eff{{background:#fffbeb!important}}.th-plas{{background:#f0fdf4!important}}
/* transition count table */
.tc-tbl tfoot td{{background:#f7f8fa;font-weight:700;border-top:2px solid #e2e5ec}}
.tc-num{{text-align:right;font-variant-numeric:tabular-nums;font-family:monospace}}
.tc-hi{{font-weight:700;color:#1c1c2e}}
/* first-chunk annotations */
.pis-note{{font-size:10px;color:#888;font-style:italic;margin-left:6px;vertical-align:middle}}
.no-incoming{{color:#9ca3af;font-weight:600;font-size:14px;vertical-align:middle}}
</style>
</head>
<body>
<div class="page">

<div class="card">
  <div class="result-row"><span class="{res_cls}">{d["result"]}</span></div>
  <div class="meta-grid">
    <span class="k">Mode</span>       <span><strong>{d["mode"]}</strong></span>
    <span class="k">Regex</span>      <span><code>{escape(d["regex"])}</code></span>
    <span class="k">Text</span>       <span><code>"{escape(d["text"])}"</code></span>
    <span class="k">States</span>     <span>{q_str}</span>
    <span class="k">Accept</span>     <span>{acc_str}</span>
    <span class="k">Chunks</span>     <span>{d["chunks_count"]}</span>
    <span class="k">Final PLAS</span> <span>{final_plas_cell}</span>
  </div>
</div>

{automaton_section}

<div>
  <h2>Chunk Split</h2>
  <div class="split-bar">{split_html}</div>
</div>

{trans_section}

<div>
  <h2>Reach Phase &nbsp;<span style="font-weight:400;text-transform:none;font-size:11px;color:#aaa">parallel — one thread per chunk</span></h2>
  {reach_html}
</div>

<div>
  <h2>Join Phase &nbsp;<span style="font-weight:400;text-transform:none;font-size:11px;color:#aaa">serial left-to-right</span></h2>
  <table class="join-tbl">
    <thead>{join_thead}</thead>
    <tbody>{join_rows}</tbody>
  </table>
</div>

</div>
</body>
</html>'''


# ─────────────────────────────────────────────────────────────────────────────
# Entry point
# ─────────────────────────────────────────────────────────────────────────────

def main():
    if len(sys.argv) < 3:
        print(f'Usage: {sys.argv[0]} <log_file> <output.html>', file=sys.stderr)
        sys.exit(2)
    log_path, html_path = sys.argv[1], sys.argv[2]
    data = parse_log(log_path)
    html = render_html(data)
    with open(html_path, 'w', encoding='utf-8') as f:
        f.write(html)
    print(f'[visualize] {log_path} -> {html_path}')

if __name__ == '__main__':
    main()
