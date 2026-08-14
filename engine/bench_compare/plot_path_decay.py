#!/usr/bin/env python3
"""
plot_path_decay.py — one HTML, one tab per benchmark, with an anchored /
.*-unanchored toggle inside each, and a per-chunk grid of charts showing how
many speculative paths stay alive at each character.

Reads every *.json produced by path_decay (names `X` and `X_unanch` are paired
into one tab X). Self-contained Chart.js page.

Usage (from engine/):  python3 bench_compare/plot_path_decay.py [json_dir] [out.html]
"""

import glob
import json
import os
import sys
from pathlib import Path


def variant_html(gi, k, b):
    """Heading + caption + per-chunk canvas grid for one variant (k=0 anch, 1 unanch)."""
    die, tl, reason = b.get("dfa_die", -1), b.get("textlen", 0), b.get("reason", "")
    if die >= 0:
        seq = f"sequential DFA dies at char {die:,} of {tl:,}"
    elif reason == "end-nonaccept":
        seq = f"sequential DFA reads all {tl:,} chars, ends in a non-accepting state"
    else:
        seq = f"sequential DFA reads all {tl:,} chars, ends in an accepting state"
    vcol = "#0a7" if b.get("verdict") == "ACCEPT" else "#c33"
    cards = "".join(
        f'<div class="chart"><canvas id="c_{gi}_{k}_{ci}" width="360" height="220"></canvas></div>'
        for ci in range(len(b["data"])))
    return (f'<h3>|I^Bmin| = {b["ibmin"]} speculative paths, {b["chunks"]} chunks &mdash; '
            f'verdict: <span style="color:{vcol}">{b.get("verdict","?")}</span> '
            f'<span style="font-weight:400;color:#555">({seq})</span></h3>'
            f'<p class="cap">Each chart = one chunk. x = char within the chunk, y = active '
            f'speculative paths (log) — solid = active paths, dashed = distinct alive states. '
            f'A line that <b>flattens</b> = converges to that many &gt; 0; a line that '
            f'<b>stops</b> = dropped to 0 (all dead → forces REJECT).</p>'
            f'<div class="grid">{cards}</div>')


def main():
    json_dir = sys.argv[1] if len(sys.argv) > 1 else 'out/path_decay'
    out_path = sys.argv[2] if len(sys.argv) > 2 else 'out/path_decay.html'

    benches = [json.load(open(f)) for f in sorted(glob.glob(os.path.join(json_dir, '*.json')))]
    if not benches:
        sys.exit(f"no *.json in {json_dir}")

    # Group `X` (anchored) and `X_unanch` (unanchored) into one tab X.
    groups, order = {}, []
    for b in benches:
        nm = b["name"]
        base, kind = (nm[:-7], "unanchored") if nm.endswith("_unanch") else (nm, "anchored")
        if base not in groups:
            groups[base] = {}; order.append(base)
        groups[base][kind] = b

    tabs, panels, data_js = [], [], []
    for gi, base in enumerate(order):
        g = groups[base]
        a = 'active' if gi == 0 else ''
        tabs.append(f'<button class="tab {a}" onclick="show({gi})" title="{base}">{base}</button>')

        anch, un = g.get("anchored"), g.get("unanchored")
        tg = ('<div class="toggle">'
              f'<button class="tg active" {"" if anch else "disabled"} onclick="tog({gi},0)">anchored (whole-string)</button>'
              f'<button class="tg" {"" if un else "disabled"} onclick="tog({gi},1)">.* unanchored (substring search)</button>'
              '</div>')
        v0 = variant_html(gi, 0, anch) if anch else '<p class="cap">(no anchored run)</p>'
        v1 = (variant_html(gi, 1, un) if un else
              '<p class="cap">(no unanchored run — the .* wrap exploded the DFA past the 65535-state limit)</p>')
        panels.append(
            f'<div class="panel {a}" id="panel_{gi}">{tg}'
            f'<div class="variant" id="var_{gi}_0">{v0}</div>'
            f'<div class="variant hidden" id="var_{gi}_1">{v1}</div></div>')
        data_js.append([anch["data"] if anch else None, un["data"] if un else None])

    html = f"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<title>RI-DFA speculative path decay</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.0/dist/chart.umd.min.js"></script>
<style>
  body{{font:14px/1.5 -apple-system,Segoe UI,Roboto,sans-serif;margin:24px;color:#1a1a1a}}
  h1{{font-size:20px;margin:0 0 12px}}
  .tabs{{display:flex;gap:3px}}
  .tab{{flex:1 1 0;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;
        font-size:12px;padding:6px 6px;border:1px solid #ccc;border-radius:8px 8px 0 0;
        background:#f4f4f4;cursor:pointer;text-align:center}}
  .tab.active{{background:#0a7;color:#fff;border-color:#0a7}}
  .panel{{display:none;border:1px solid #e2e2e2;border-radius:0 10px 10px 10px;padding:14px}}
  .panel.active{{display:block}}
  .toggle{{margin:0 0 12px}}
  .tg{{font:inherit;font-size:12px;padding:5px 11px;margin-right:5px;border:1px solid #ccc;
       border-radius:6px;background:#f4f4f4;cursor:pointer}}
  .tg.active{{background:#357;color:#fff;border-color:#357}}
  .tg:disabled{{opacity:.4;cursor:not-allowed}}
  .variant.hidden{{display:none}}
  .panel h3{{font-size:14px;margin:0 0 6px}}
  .cap{{color:#555;margin:0 0 12px}}
  .grid{{display:flex;flex-wrap:wrap;gap:14px}}
  .chart{{border:1px solid #eee;border-radius:8px;padding:6px}}
</style></head><body>
<h1>RI-DFA speculative path decay &mdash; active paths per character, per chunk</h1>
<div class="tabs">{''.join(tabs)}</div>
{''.join(panels)}
<script>
const DATA = {json.dumps(data_js)};
const rendered = {{}};
function chart(gi,k,ci,ch){{
  const nz = v => (v === 0 ? null : v);
  new Chart(document.getElementById('c_'+gi+'_'+k+'_'+ci),{{
    type:'line',
    data:{{labels:ch.active.map((_,i)=>i), datasets:[
      {{label:'active paths', data:ch.active.map(nz), borderColor:'#c33', backgroundColor:'#c33', pointRadius:1.5, borderWidth:2}},
      {{label:'distinct states', data:ch.distinct.map(nz), borderColor:'#39c', backgroundColor:'#39c', borderDash:[4,3], pointRadius:0, borderWidth:1.5}}
    ]}},
    options:{{responsive:false, animation:false, spanGaps:false,
      plugins:{{legend:{{display: ci===0, labels:{{boxWidth:12,font:{{size:10}}}}}},
        title:{{display:true, text:'chunk '+ch.chunk, font:{{size:12}}}},
        tooltip:{{callbacks:{{label:c=>c.dataset.label+': '+c.parsed.y}}}}}},
      scales:{{x:{{title:{{display:true,text:'char in chunk'}},ticks:{{font:{{size:9}}}}}},
               y:{{type:'logarithmic',title:{{display:true,text:'active paths (log)'}},min:1,ticks:{{font:{{size:9}}}}}}}}}}
  }});
}}
function render(gi,k){{
  const key=gi+'_'+k; if(rendered[key]) return; rendered[key]=true;
  const d=DATA[gi][k]; if(!d) return;
  d.forEach((ch,ci)=>chart(gi,k,ci,ch));
}}
function tog(gi,k){{
  document.getElementById('var_'+gi+'_0').classList.toggle('hidden', k!==0);
  document.getElementById('var_'+gi+'_1').classList.toggle('hidden', k!==1);
  document.querySelectorAll('#panel_'+gi+' .tg').forEach((b,i)=>{{ if(!b.disabled) b.classList.toggle('active', i===k); }});
  render(gi,k);
}}
function show(gi){{
  document.querySelectorAll('.tab').forEach((t,i)=>t.classList.toggle('active', i===gi));
  document.querySelectorAll('.panel').forEach((p,i)=>p.classList.toggle('active', i===gi));
  render(gi,0);
}}
show(0);
</script></body></html>"""

    Path(out_path).write_text(html)
    print(f"→ {out_path}")


if __name__ == '__main__':
    main()
