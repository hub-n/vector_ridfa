# bench_thirdparty/

Benchmarks that run the RI-DFA / DFA engine against third-party automata
benchmark suites, reusing the same C++ benchmark binary and table format as
`bench_compare/` (see `make run-bench-custom`). A fourth set,
[`automatark/`](automatark/), holds construction-only patterns from the
Automatark collection: they extend the automaton-size report but are not
timed (Automatark ships no input corpora) — see `automatark/README.md`.

The input corpora these benchmarks run against are **not tracked in this
repository** — they are fetched on demand. Run this once before the first
benchmark (see [`benchmarks/README.md`](../../benchmarks/README.md) for what it
pulls, how it is pinned, and how to do it by hand):

    ../benchmarks/fetch_benchmarks.sh

The `.regex` files under this directory *are* tracked, so the patterns being
measured stay readable and reviewable offline; only the multi-megabyte inputs
are fetched. Benchmark targets fail with a pointer to that script if a corpus
is missing.

All implemented ANMLZoo benchmarks run with a single command:

    make run-bench-anmlzoo          # optionally REP=<n>

Each benchmark writes its table output to `out/anmlzoo_<name>_bench.txt`;
all results are then rendered into one combined HTML report,
`out/anmlzoo_plot.html` (a cross-benchmark overview tab plus one tab per
benchmark with speedup, absolute-time, and transition-ratio charts).

## anmlzoo/protomata/

`protomata_fgx_motif.regex` holds a single pattern taken from the
[ANMLZoo](https://github.com/jackwadden/ANMLZoo) Protomata suite
(`Protomata/regex/2340sigs.1chip.regex`, line 244):
`([FX])([IVFYX])([GX])([LMX])([MX])([GX])`, a 6-residue PROSITE-style protein
motif (small per-position amino-acid character classes — builds a 52-state
NFA). It is run against
prefixes of the suite's `Protomata/inputs/uniprot_fasta_1MB.input` corpus
(real UniProt protein sequences in FASTA format), generated at make-time. Run
with `make run-bench-anmlzoo` (all ANMLZoo benchmarks).

## anmlzoo/snort/

`snort_page_url_param.regex` holds a single pattern taken from the
[ANMLZoo](https://github.com/jackwadden/ANMLZoo) Snort suite (`Snort/regex/snort.1chip.regex`,
line 233): `page=(https?|ftps?|php)`, a real Snort IDS signature for detecting
remote-file-inclusion attempts via a `page=` URL parameter pointing at a
remote scheme (alternation + optional groups — builds a 42-state NFA). It is
run against prefixes of the
suite's `Snort/inputs/snort_1MB.input` corpus (captured network traffic
containing HTTP headers/content), generated at make-time. Run with
`make run-bench-anmlzoo`.

`snort_id3_tag.regex` holds a second pattern from the same suite
(`Snort/regex/snort.1chip.regex`, line 1569): `T(PE(1|2)|IT2)`, a Snort
signature fragment matching ID3v2 tag-frame identifiers (`TPE1`/`TPE2`/`TIT2`
— artist/band/title) used to detect media-file metadata in traffic. It is
structurally different from `page=(https?|ftps?|php)` — nested groups and
alternation rather than a flat top-level alternation — and builds a 20-state
NFA. It reuses the same `snort_1MB.input` corpus prefixes as the benchmark
above. Run with `make run-bench-anmlzoo`.

## anmlzoo/brill/

`brill_tag_rule.regex` holds a pattern from the
[ANMLZoo](https://github.com/jackwadden/ANMLZoo) Brill suite (`Brill/regex/brill.1chip.regex`,
line 1, `/.../` delimiters stripped): `` +[^ ]*\/AT +[^ ]+ +[^ ]+ ``, a Brill
part-of-speech tagging rule matching a Brown-corpus token tagged `AT`
(article) followed by two more tokens. Its negated character classes each
expand to a ~254-way union in the Thompson construction, giving a 3068-state
NFA — far beyond the former 64-state group-state mask, and only runnable
since the cap was removed. It is run against prefixes of the suite's
`Brill/inputs/brill_1MB.input` corpus (tagged Brown-corpus text), generated
at make-time. Run with `make run-bench-anmlzoo`.

## anmlzoo/poweren/

`poweren_complx_sig.regex` holds a pattern from the
[ANMLZoo](https://github.com/jackwadden/ANMLZoo) PowerEN suite
(`PowerEN/regex/complx_01000_00123.1chip.regex`, line 1637):
`7qiv8OU(iYr|2Iy|Q6V)aqn.*TdW0Or7P(a8r)?.*In1PO8H5FstH7SX`, a complex
synthetic IBM PowerEN signature with long literal runs, group alternation, an
optional group, and two `.*` gaps. It builds a 104-state NFA — also beyond
the former 64-state cap. It is run against prefixes of the suite's
`PowerEN/inputs/poweren_1MB.input` corpus, generated at make-time. Run with
`make run-bench-anmlzoo`.
