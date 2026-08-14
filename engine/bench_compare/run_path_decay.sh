#!/usr/bin/env bash
# ─────────────────────────────────────────────────────────────────────────────
# run_path_decay.sh — build path_decay, run it on several real-world ANMLZoo
# benchmarks, and render one tabbed HTML (one tab per benchmark) showing how the
# speculative paths die per character, per chunk.
#
# Tunables (env): CHUNKS, MAXCHAR, ZOO (path to ANMLZoo-1.0 dataset).
# ─────────────────────────────────────────────────────────────────────────────
set -u
cd "$(dirname "$0")/.." || exit 1   # → engine/

CXX=${CXX:-c++}
LDF=""
[ "$(uname -s)" = "Linux" ] && LDF="-lpthread"
BIN=bin/path_decay
CHUNKS=${CHUNKS:-4}; MAXCHAR=${MAXCHAR:-32}
ZOO=${ZOO:-../ANMLZoo-1.0}
OUT=out/path_decay

echo "=== building path_decay ==="
mkdir -p bin "$OUT"
rm -f "$OUT"/*.json
$CXX -std=c++17 -O2 -g -Isrc bench_compare/path_decay.cpp -o "$BIN" $LDF || exit 1

# name | regex (file or literal) | input | [extra args] — skipped if input missing
run_one() {
    local name=$1 rex=$2 inp=$3; shift 3
    if [ ! -f "$inp" ]; then echo "  skip $name (no input: $inp)"; return; fi
    ./"$BIN" --name "$name" --regex "$rex" --input "$inp" \
             --chunks "$CHUNKS" --maxchar "$MAXCHAR" "$@" --out "$OUT/$name.json"
}
# run a real benchmark BOTH ways: anchored (whole-string) and .* unanchored (substring search)
run_both() {
    run_one "$1"           "$2" "$3"
    run_one "${1}_unanch"  "$2" "$3" --unanchored
}

echo "=== running benchmarks (chunks=$CHUNKS maxchar=$MAXCHAR) ==="
SNORT_IN="$ZOO/Snort/inputs/snort_1MB.input"
PROTO_IN="$ZOO/Protomata/inputs/uniprot_fasta_1MB.input"

# bigdata — the paper's recognition benchmark: ((hfj)z)* on a "regular text"
# (hfjz repeated) that IS in the language, so the automaton stays alive & ACCEPTs.
HFJZ="$OUT/_hfjz.txt"
python3 -c "open('$HFJZ','w').write('hfjz'*262144)" 2>/dev/null || printf '%.0shfjz' $(seq 1 262144) > "$HFJZ"
run_one bigdata '((hfj)z)*' "$HFJZ"

# real IDS / text benchmarks — each run anchored AND .* unanchored
run_both brill          bench_thirdparty/anmlzoo/brill/brill_tag_rule.regex              "$ZOO/Brill/inputs/brill_1MB.input"
run_both snort_page     bench_thirdparty/anmlzoo/snort/snort_page_url_param.regex        "$SNORT_IN"
run_both protomata_fgx  bench_thirdparty/anmlzoo/protomata/protomata_fgx_motif.regex     "$PROTO_IN"
PWR=$(ls "$ZOO"/PowerEN/inputs/*.input 2>/dev/null | head -1)
[ -n "$PWR" ] && run_both poweren bench_thirdparty/anmlzoo/poweren/poweren_complx_sig.regex "$PWR"
run_both snort_id3      bench_thirdparty/anmlzoo/snort/snort_id3_tag.regex               "$SNORT_IN"
run_both snort_modem    bench_thirdparty/automatazoo/snort_modem/snort_modem_gap.regex   "$SNORT_IN"
run_both snort_lha      bench_thirdparty/automatazoo/snort_lha/snort_lha_header.regex     "$SNORT_IN"
run_both protomata_lmag bench_thirdparty/automatazoo/protomata/protomata_lmag_motif.regex "$PROTO_IN"

echo "=== plotting ==="
if command -v python3 >/dev/null 2>&1; then
    python3 bench_compare/plot_path_decay.py "$OUT" out/path_decay.html \
        && echo "  open: open out/path_decay.html"
else
    echo "  (python3 not found — JSONs in $OUT)"
fi
