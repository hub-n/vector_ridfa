# Third-party benchmark corpora

The engine's real-world benchmark targets read input corpora from three
third-party automata benchmark suites. Those corpora are **not tracked in this
repository** — together they are ~390 MB of data that nobody edits and that
would be paid for on every clone, forever. They are fetched on demand instead.

Everything here is reproducible: each download is pinned to an upstream commit
SHA and verified against a SHA-256 recorded from the original in-tree copies,
so a fetch either reproduces the exact bytes the published results were
measured on, or fails loudly.

## Quick start

```sh
./benchmarks/fetch_benchmarks.sh     # ~55 MB, needs network + curl
cd engine && make run-bench-anmlzoo
cd engine && make run-bench-automatazoo
```

Other modes:

| Command | Effect |
| --- | --- |
| `fetch_benchmarks.sh` | Fetch the corpora the benchmarks require (~55 MB) |
| `fetch_benchmarks.sh --with-ondrik` | Also fetch the optional VTF automata set (+182 MB) |
| `fetch_benchmarks.sh --check` | Verify what is present; download nothing |

The script is idempotent — files that already exist with the right checksum are
skipped — so rerunning it is cheap and is the fastest way to repair a partial
or corrupted tree.

## What gets fetched, and what reads it

Paths are relative to the repository root, and are exactly the paths the
makefiles expect. Nothing needs to be configured after fetching.

| Path | Size | Read by |
| --- | --- | --- |
| `ANMLZoo-1.0/Protomata/inputs/uniprot_fasta_1MB.input` | 1.0 MB | `mk/bench_thirdparty.mk` → `run-bench-anmlzoo` |
| `ANMLZoo-1.0/Snort/inputs/snort_1MB.input` | 1.0 MB | same (two patterns share this corpus) |
| `ANMLZoo-1.0/PowerEN/inputs/poweren_1MB.input` | 1.0 MB | same |
| `ANMLZoo-1.0/PowerEN/inputs/poweren_10MB.input` | 10 MB | `bench_compare/run_path_decay.sh` only — see note below |
| `ANMLZoo-1.0/Brill/inputs/brill_1MB.input` | 1.0 MB | `bench_compare/run_path_decay.sh` |
| `AutomataZoo-master/Protomata/benchmarks/inputs/30k_prots.input` | 11.7 MB | `mk/bench_automatazoo.mk` → `run-bench-automatazoo` |
| `AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap` | 29.1 MB | same (three Snort patterns share this corpus) |
| `artifact/ondrik/armcNFA_inclTest_*.vtf` (1084 files) | 182 MB | *optional* — nothing under `engine/`; see below |

`poweren_10MB.input` is the one entry that is not read by a `run-bench-*`
target. `bench_compare/run_path_decay.sh` selects its PowerEN corpus with
`ls PowerEN/inputs/*.input | head -1`, and `poweren_10MB` sorts ahead of
`poweren_1MB`, so that script has always measured the 10 MB corpus. It is
fetched to keep that behaviour identical rather than silently switching the
script to a corpus ten times smaller. `run_path_decay.sh` skips any benchmark
whose input is absent, so it degrades gracefully if you skip the fetch.

The **regex patterns themselves are tracked in this repo**, under
`engine/bench_thirdparty/{anmlzoo,automatazoo,automatark}/`, one small `.regex`
file per benchmark with a README recording which upstream line it was taken
from. Only the large input corpora are fetched. That is why the benchmarks stay
fully documented and reviewable offline — you can read exactly what is being
measured without downloading anything.

## Upstream sources

| Suite | Upstream | Pinned revision |
| --- | --- | --- |
| ANMLZoo 1.0 | <https://github.com/jackwadden/ANMLZoo> | tag `v1.0` = `86dac3be1acd9beb741d90122118ad939317a8dd` |
| AutomataZoo | <https://github.com/tjt7a/AutomataZoo> | `master` @ `43fef5993c9ecd6d7d6f8f82258fad9f3eaef2e2` |
| ondrik automata-benchmarks | <https://github.com/ondrik/automata-benchmarks> | `master` @ `3da0a1cae9a32a2e13fdb38f623fd27e59b20707` |

AutomataZoo has no tagged releases, so `master` is pinned by SHA rather than by
branch name. Note that AutomataZoo tracks `*.fasta`, `*.mnrl` and `*.anml`
through Git LFS — but none of the files this repo needs (`.input`, `.pcap`) are
LFS-tracked, so a plain download gets real content, not pointer stubs. If you
clone AutomataZoo yourself and find 130-byte `.fasta` files, that is LFS, not
corruption.

Each suite carries its own upstream licensing; the `LICENSE` files sit next to
the data in the upstream repositories. Fetching rather than vendoring also
keeps this repository free of their redistribution terms.

## Manual setup (no script)

If the machine has no `curl`, or you are working from an existing local clone
of the suites, the corpora are plain files — put them at the paths in the table
above by any means you like. Two equivalent routes:

**Direct download.** Every file is reachable at a pinned raw URL of the form
`https://raw.githubusercontent.com/<repo>/<sha>/<upstream path>`, where the
upstream path is the table path minus the `ANMLZoo-1.0/` or
`AutomataZoo-master/` prefix. For example:

```sh
mkdir -p ANMLZoo-1.0/Snort/inputs
curl -fL -o ANMLZoo-1.0/Snort/inputs/snort_1MB.input \
  https://raw.githubusercontent.com/jackwadden/ANMLZoo/86dac3be1acd9beb741d90122118ad939317a8dd/Snort/inputs/snort_1MB.input
```

**From a full clone.** Clone each suite at the pinned SHA and copy or symlink
the seven files across:

```sh
git clone https://github.com/jackwadden/ANMLZoo.git
git -C ANMLZoo checkout 86dac3be1acd9beb741d90122118ad939317a8dd
cp ANMLZoo/Snort/inputs/snort_1MB.input ANMLZoo-1.0/Snort/inputs/
# … and the other four ANMLZoo inputs, then likewise for AutomataZoo
```

Directory names matter (`ANMLZoo-1.0`, `AutomataZoo-master`) because the
makefiles reference them by those names; a symlink from those names to a clone
elsewhere on disk works fine.

Afterwards, confirm you got the right bytes:

```sh
./benchmarks/fetch_benchmarks.sh --check
```

## The optional `artifact/ondrik/` set

`artifact/ondrik/` is 1084 NFAs in VTF notation, a verbatim copy of
`nfa/armc/Bakery4pBinEnc-FbOneOne-Nondet-Partial/` from the ondrik
automata-benchmarks repository. **Nothing under `engine/` reads it.** It belongs
to the original ACM artifact and is used only by step 6 of
`artifact/README.TXT`:

```sh
java -cp revtf.jar pbsp.ReVtf ondrik
```

which reports the frequency distribution of NFA-to-minimal-DFA state ratios
across those automata. Fetch it only if you intend to reproduce that specific
figure — it is 182 MB, four times the size of everything else here combined.

## What stayed in the repository

`artifact/` still contains the parts of the ACM artifact for *Minimizing
speculation overhead in a parallel recognizer for regular texts* that have no
public download and are small enough not to matter:

- `repar.jar` (0.8 MB) — `engine/Makefile` links against this as `ARTIFACT_JAR`,
  and `bench_compare/BenchAbsoluteTime.java` compiles against it. The
  comparison benchmarks do not build without it.
- `revtf.jar`, `ReParallel.jpp`, `ReParTest.jpp`, `ReParallelMeasure.jpp`,
  `ReVtf.jpp`, `vtf.bnf`, `README.TXT` (~3.5 MB total) — the reference
  implementation. `engine/bench_compare/benchmark.cpp` and
  `BenchAbsoluteTime.java` both cite `ReParTest.jpp` as the Java behaviour they
  mirror, so it is documentation for the C++ port even though it is never run.
- `bigdata0.txt`, `bigdata1.txt`, `bigre.txt` (12 KB) — inputs for the artifact's
  own small `bigdata` tests.

Three large corpora that belonged only to the artifact's own big-data test
variants were removed and are **not** re-fetchable by the script, because they
have no verified public source: `traffic.json` (62 MB), `bible.html` (6 MB) and
`pz_cDNAs.fasta.txt` (244 KB). They were read only by `ReParTest.jpp` — a JSON
traffic log, an HTML bible text and a cDNA FASTA corpus, each used as a
large-text input for one `bigdata` variant. No target under `engine/` touches
them. To restore them, get them from the original artifact distribution, or
from the pre-slimming Git bundle described below, and drop them in `artifact/`.

## Recovering the original state

Before the corpora were removed, the complete repository — full history and
every file — was archived as a Git bundle next to the checkout:

```
../aca26-ridfa-pre-slim.bundle   (126 MB)
```

To get any removed file back exactly as it was:

```sh
git clone ../aca26-ridfa-pre-slim.bundle /tmp/aca26-full
cp /tmp/aca26-full/artifact/traffic.json artifact/
```

Keep that bundle somewhere durable if `traffic.json`, `bible.html` or
`pz_cDNAs.fasta.txt` matter to you — it is the only copy of them that this
project controls.
