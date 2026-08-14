#!/usr/bin/env python3
"""
merge_compare.py  <dfa.html> <ridfa.html> <out.html>

Combines two visualize_log.py HTML outputs into a single file with a
toggle tab bar.  Each view is rendered exactly as it would appear
standalone — only a thin tab strip is added at the top.
"""

import re
import sys


def extract_style(html: str) -> str:
    m = re.search(r'<style>(.*?)</style>', html, re.S)
    return m.group(1) if m else ''


def extract_body(html: str) -> str:
    """Return everything between <body> and </body>."""
    m = re.search(r'<body>(.*?)</body>', html, re.S)
    return m.group(1).strip() if m else html


def merge(dfa_path: str, ridfa_path: str, out_path: str) -> None:
    dfa_html   = open(dfa_path,   encoding='utf-8').read()
    ridfa_html = open(ridfa_path, encoding='utf-8').read()

    style       = extract_style(dfa_html)          # identical in both
    dfa_body    = extract_body(dfa_html)
    ridfa_body  = extract_body(ridfa_html)
    dfa_tab   = 'CSDPA — DFA'
    ridfa_tab = 'Parallel RI-DFA'

    tab_css = '''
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

    script = '''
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

    html = f'''<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<title>CSDPA compare — DFA vs Parallel RI-DFA</title>
<style>
{style}
{tab_css}
</style>
</head>
<body>
<header class="cmp-wrap">
  <div class="cmp-bar" role="tablist" aria-label="Compare views">
    <button class="cmp-btn active" role="tab" aria-selected="true"
            data-cmp="dfa" onclick="cmpSwitch('dfa')">{dfa_tab}</button>
    <button class="cmp-btn" role="tab" aria-selected="false"
            data-cmp="ridfa" onclick="cmpSwitch('ridfa')">{ridfa_tab}</button>
  </div>
</header>

<div id="cmp-dfa" class="cmp-pane active">
{dfa_body}
</div>

<div id="cmp-ridfa" class="cmp-pane">
{ridfa_body}
</div>

{script}
</body>
</html>'''

    with open(out_path, 'w', encoding='utf-8') as f:
        f.write(html)
    print(f'[merge] {dfa_path} + {ridfa_path} → {out_path}')


if __name__ == '__main__':
    if len(sys.argv) != 4:
        print(f'Usage: {sys.argv[0]} <dfa.html> <ridfa.html> <out.html>')
        sys.exit(1)
    merge(sys.argv[1], sys.argv[2], sys.argv[3])
