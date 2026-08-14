#!/usr/bin/env bash
# ─────────────────────────────────────────────────────────────────────────────
# fetch_benchmarks.sh — restore the third-party automata benchmark corpora
#
# The ANMLZoo / AutomataZoo / ondrik trees are NOT tracked in this repo: they
# are ~390 MB of third-party data that would dominate every clone. This script
# re-creates exactly the files the engine's benchmark targets read, at exactly
# the paths mk/bench_thirdparty.mk and mk/bench_automatazoo.mk expect:
#
#   ANMLZoo-1.0/<Bench>/inputs/*.input                5 files, 14.0 MB
#   AutomataZoo-master/Protomata/benchmarks/inputs/30k_prots.input  11.7 MB
#   AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap      29.1 MB
#
# and, only with --with-ondrik, the optional 182 MB VTF automata set:
#
#   artifact/ondrik/armcNFA_inclTest_*.vtf           1084 files, 182 MB
#
# Everything lands under the repo root, nothing touches the system, no sudo.
# Every download is pinned to an upstream commit SHA and verified against a
# SHA-256 recorded from the original in-tree copies, so a rerun either
# reproduces those files byte-for-byte or fails loudly.
#
# Usage:
#   ./benchmarks/fetch_benchmarks.sh                # required corpora (~55 MB)
#   ./benchmarks/fetch_benchmarks.sh --with-ondrik  # + the optional VTF set
#   ./benchmarks/fetch_benchmarks.sh --check        # verify, download nothing
#
# Already-present files with a matching checksum are skipped, so the script is
# idempotent and safe to rerun. See README.md in this directory for the manual
# (no-script) instructions and for licensing/provenance of each corpus.
# ─────────────────────────────────────────────────────────────────────────────
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

# ── Pinned upstream revisions ────────────────────────────────────────────────
# ANMLZoo release v1.0 (tag v1.0 → this commit); AutomataZoo and
# automata-benchmarks have no releases, so master is pinned by SHA.
ANMLZOO_REPO=jackwadden/ANMLZoo
ANMLZOO_SHA=86dac3be1acd9beb741d90122118ad939317a8dd
AZOO_REPO=tjt7a/AutomataZoo
AZOO_SHA=43fef5993c9ecd6d7d6f8f82258fad9f3eaef2e2
ONDRIK_REPO=ondrik/automata-benchmarks
ONDRIK_SHA=3da0a1cae9a32a2e13fdb38f623fd27e59b20707
ONDRIK_SUBDIR=nfa/armc/Bakery4pBinEnc-FbOneOne-Nondet-Partial

WITH_ONDRIK=0
CHECK_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --with-ondrik) WITH_ONDRIK=1 ;;
    --check)       CHECK_ONLY=1 ;;
    -h|--help)     sed -n '2,34p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "unknown option: $arg (try --help)" >&2; exit 2 ;;
  esac
done

# ── Required corpora: "<sha256>  <dest path>  <upstream path>" ───────────────
# Upstream paths are relative to the pinned repo root.
ANMLZOO_FILES=(
  "d00e2121df9376bd9077e93a6ac4e329e5f717886cd4036b4ba0fecd293b141c ANMLZoo-1.0/Brill/inputs/brill_1MB.input Brill/inputs/brill_1MB.input"
  "f4e9d74a75abc174106a5b29dcd8279abab357f4d68a0453c892724682a75b3f ANMLZoo-1.0/PowerEN/inputs/poweren_1MB.input PowerEN/inputs/poweren_1MB.input"
  # bench_compare/run_path_decay.sh picks its PowerEN corpus with
  # `ls PowerEN/inputs/*.input | head -1`, which sorts poweren_10MB before
  # poweren_1MB. Fetching it keeps that script measuring the same corpus it
  # always has; run-bench-anmlzoo itself only ever reads the 1MB file.
  "06dcd131cbb6a7f531774bf0f7145fa9666661a38d0edb26d39cda5aa162a13d ANMLZoo-1.0/PowerEN/inputs/poweren_10MB.input PowerEN/inputs/poweren_10MB.input"
  "8bd8346aea4abea47d4c1aa30289246a4c3ec74913c0f2ede994e5862e75d60c ANMLZoo-1.0/Protomata/inputs/uniprot_fasta_1MB.input Protomata/inputs/uniprot_fasta_1MB.input"
  "2dcafd422d41e2fe6682456706bc644f44c45eea3d3d873b787eee3fc133b8f7 ANMLZoo-1.0/Snort/inputs/snort_1MB.input Snort/inputs/snort_1MB.input"
)
AZOO_FILES=(
  "1e7c5c3e958e4ca072081e4ab1a589e98748c0d23841b851326af6ec47d30d43 AutomataZoo-master/Protomata/benchmarks/inputs/30k_prots.input Protomata/benchmarks/inputs/30k_prots.input"
  "cfb442509ba251dc960dceece05951fdbf5d1abe3fe60aae56067d1608e630de AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap Snort/benchmarks/inputs/wrccdc2012.pcap"
)

sha256_of() { shasum -a 256 "$1" 2>/dev/null | cut -d' ' -f1; }

# Count .vtf files without tripping `set -o pipefail` when the dir is absent
# (find exits nonzero on a missing path, which pipefail would turn into a
# script-wide abort before we ever get a chance to create it).
count_vtf() {
  { find artifact/ondrik -name 'armcNFA_inclTest_*.vtf' 2>/dev/null || true; } \
    | wc -l | tr -d ' '
}

# fetch <repo> <sha> <upstream-path> <dest> <expected-sha256>
fetch() {
  local repo=$1 sha=$2 upstream=$3 dest=$4 want=$5
  if [ -f "$dest" ] && [ "$(sha256_of "$dest")" = "$want" ]; then
    echo "  ok      $dest"
    return 0
  fi
  if [ "$CHECK_ONLY" = 1 ]; then
    if [ -f "$dest" ]; then echo "  BAD     $dest (checksum mismatch)"
    else                    echo "  MISSING $dest"; fi
    return 1
  fi
  echo "  fetch   $dest"
  mkdir -p "$(dirname "$dest")"
  curl -fsSL --retry 3 --retry-delay 2 -o "$dest.part" \
    "https://raw.githubusercontent.com/$repo/$sha/$upstream"
  local got; got="$(sha256_of "$dest.part")"
  if [ "$got" != "$want" ]; then
    rm -f "$dest.part"
    echo "ERROR: checksum mismatch for $dest" >&2
    echo "  expected $want" >&2
    echo "  got      $got" >&2
    exit 1
  fi
  mv "$dest.part" "$dest"
}

rc=0

echo "ANMLZoo v1.0 ($ANMLZOO_REPO @ ${ANMLZOO_SHA:0:12})"
for spec in "${ANMLZOO_FILES[@]}"; do
  read -r want dest upstream <<<"$spec"
  fetch "$ANMLZOO_REPO" "$ANMLZOO_SHA" "$upstream" "$dest" "$want" || rc=1
done

echo "AutomataZoo ($AZOO_REPO @ ${AZOO_SHA:0:12})"
for spec in "${AZOO_FILES[@]}"; do
  read -r want dest upstream <<<"$spec"
  fetch "$AZOO_REPO" "$AZOO_SHA" "$upstream" "$dest" "$want" || rc=1
done

# ── Optional: the ondrik VTF automata set (182 MB, 1084 files) ───────────────
# Not read by anything under engine/ — it belongs to the original ACM artifact's
# `java -cp revtf.jar pbsp.ReVtf ondrik` run (see artifact/README.TXT step 6).
# Fetched as one tarball rather than 1084 requests, extracting only the one
# directory we need.
if [ "$WITH_ONDRIK" = 1 ]; then
  echo "ondrik automata-benchmarks ($ONDRIK_REPO @ ${ONDRIK_SHA:0:12})"
  n=$(count_vtf)
  if [ "$n" = 1084 ]; then
    echo "  ok      artifact/ondrik/ ($n files)"
  elif [ "$CHECK_ONLY" = 1 ]; then
    echo "  MISSING artifact/ondrik/ (found $n of 1084 .vtf files)"; rc=1
  else
    echo "  fetch   artifact/ondrik/ (tarball, ~1084 files)"
    mkdir -p artifact/ondrik
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    curl -fsSL --retry 3 --retry-delay 2 \
      "https://codeload.github.com/$ONDRIK_REPO/tar.gz/$ONDRIK_SHA" \
      | tar -xz -C "$tmp" "automata-benchmarks-$ONDRIK_SHA/$ONDRIK_SUBDIR"
    mv "$tmp/automata-benchmarks-$ONDRIK_SHA/$ONDRIK_SUBDIR"/*.vtf artifact/ondrik/
    rm -rf "$tmp"; trap - EXIT
    n=$(count_vtf)
    [ "$n" = 1084 ] || { echo "ERROR: expected 1084 .vtf files, got $n" >&2; exit 1; }
    echo "  ok      artifact/ondrik/ ($n files)"
  fi
fi

if [ "$rc" != 0 ]; then
  echo
  echo "Some corpora are missing or corrupt. Run without --check to fetch them."
  exit 1
fi

echo
if [ "$CHECK_ONLY" = 1 ]; then
  echo "All required benchmark corpora present and verified."
else
  echo "Done. Benchmarks are ready:"
  echo "    cd engine && make run-bench-anmlzoo"
  echo "    cd engine && make run-bench-automatazoo"
fi
