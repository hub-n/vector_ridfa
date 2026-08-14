# bench_thirdparty/automatazoo/

Benchmarks drawn from [AutomataZoo](https://github.com/tjt7a/AutomataZoo), the successor
to ANMLZoo. They run the RI-DFA / DFA engine the same way as the ANMLZoo
benchmarks (`../README.md`), reusing the C++ benchmark binary and the combined
HTML report. The ANMLZoo set is independent and left untouched.

Run all three with a single command:

    make run-bench-automatazoo      # optionally REP=<n>

Each writes `out/automatazoo_<name>_bench.txt`; all are then rendered into
`out/automatazoo_plot.html` (cross-benchmark overview tab plus one tab per
benchmark, with speedup, absolute-time, and transition-ratio charts).

These three are distinct from the ANMLZoo patterns already implemented.

## snort_modem/ — RI-DFA-favorable (DFA state explosion)

`snort_modem_gap.regex` is derived from line 1 of AutomataZoo's
`Snort/benchmarks/automata/snort.regex`:
`/ \x2D .{1,20}\x07(LAN|PROXY|MODEM|MODEM BUSY|UNKNOWN)\x07Win/`, a Snort IDS
signature for a modem-banner string. Cleaned to the engine's supported syntax:
`\x2D` → `-`, the two `\x07` bell bytes → spaces, and the bounded gap shortened
to `.{1,16}` and expanded to nested optional wildcards (the engine has no
`{n,m}` quantifier). The bounded `.{1,16}` gap forces the DFA to remember the
position within a 16-character window — a state explosion (minimal DFA ≈ 332
states) — while the NFA and RI-DFA stay linear (|I^Bmin| ≈ 71). The RI-DFA
therefore speculates with far fewer initial states, the regime where the paper
expects it to win. Run against prefixes of the suite's `wrccdc2012.pcap`
network capture.

## protomata/ — PROSITE protein motif

`protomata_lmag_motif.regex` is line 28 of AutomataZoo's
`Protomata/code/protomata_noslash.regex`:
`(([LX])([MX])([AX])([EZQZX])([GX])([LX])([YX])([NBX]))`, an 8-residue
PROSITE-style protein motif with small per-position amino-acid classes.
Distinct from the ANMLZoo Protomata FGx motif. Run against prefixes of the
suite's `Protomata/benchmarks/inputs/30k_prots.input` protein corpus.

## snort_jquery/ — flat-alternation web signature

`snort_jquery_datepicker.regex` is line 120 of AutomataZoo's
`Snort/benchmarks/automata/snort.regex`:
`(var jquery_datepicker=)|(jquery_datepicker.replace)`, a Snort web signature
matching a jQuery datepicker reference. A flat top-level alternation of two
literal phrases. Run against prefixes of the same `wrccdc2012.pcap` capture.

## snort_filemagic/ — file-format magic-byte detector

`snort_filemagic.regex` is derived from line 1029 of AutomataZoo's
`Snort/benchmarks/automata/snort.regex`:
`/\x0D\x0A?(MZ|PK|BZh|BZ|GIF8|BM|IC|PI|CI|CP)/`. The leading `\x0D\x0A?`
(CR + optional LF) is dropped (the engine has no `\xHH` escape), leaving the
wide flat alternation of variable-length file-format magic bytes
`(MZ|PK|BZh|BZ|GIF8|BM|IC|PI|CI|CP)` — PE/MZ executables, PK/ZIP, bzip2, GIF,
BMP, etc. Run against prefixes of the same `wrccdc2012.pcap` capture.

## snort_lha/ — LHA/LZH archive-header signature

`snort_lha_header.regex` is line 125 of AutomataZoo's
`Snort/benchmarks/automata/snort.regex`: `/-lh[014567d]-/`, a Snort signature
matching the LHA/LZH compressed-archive method header (`-lh0-`, `-lh5-`, …).
A character class embedded between two literal dashes — structurally distinct
from the flat alternations above. Run against prefixes of the same
`wrccdc2012.pcap` capture.
