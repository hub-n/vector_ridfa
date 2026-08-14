#!/usr/bin/env bash
# ─────────────────────────────────────────────────────────────────────────────
# run_cache_probe.sh — A/B/C the RI-DFA transition-table layout under a cache
# profiler: row-major int32, full symbol-major int16 (256 byte columns), and
# alphabet-compressed symbol-major int16 (n_classes = |Σ|+1 columns). The
# full→compressed pair isolates the alphabet-shrinking win. Builds all three
# from the SAME source, then auto-detects the host and runs the inspector:
#
#   Linux   → perf stat (hardware cache-miss counters)
#   macOS   → wall-clock k-sweep A/B (visualises the cache cliff) + best-effort
#             xctrace "CPU Counters" recording (open in Instruments for HW view)
#
# Run from the engine/ directory:   bench_cache/run_cache_probe.sh
#
# Tunables (env):
#   Linux:  PF_K PF_CHUNK PF_REPS      (perf: large, amortises build cost)
#   macOS:  MAC_KS                     (space-separated k sweep)
#           MAC_CHUNK MAC_REPS         (per-point workload)
#           MAC_XK MAC_XCHUNK MAC_XREPS(xctrace recording workload)
# ─────────────────────────────────────────────────────────────────────────────
set -u
cd "$(dirname "$0")/.." || exit 1   # → engine/

CXX=${CXX:-c++}
SRC=bench_cache/cache_probe.cpp
I32=bench_cache/probe_i32
I16F=bench_cache/probe_i16full
I16=bench_cache/probe_i16
SPIKE=bench_cache/gather_spike
MERGE=bench_cache/merge_probe

# Enable the host vector ISA so the Highway static target has native gather on
# x86 (no-op on arm).
ARCH=""
[ "$(uname -m)" = "x86_64" ] && ARCH="-march=native"

echo "=== building cache probes (3 layouts) + gather spike + merge probe (-O2 -g $ARCH) ==="
$CXX -std=c++17 -O2 -g -Isrc -DPROBE_ROWMAJOR_I32    "$SRC" -o "$I32"  || exit 1
$CXX -std=c++17 -O2 -g -Isrc -DPROBE_SYMBOL_I16_FULL "$SRC" -o "$I16F" || exit 1
$CXX -std=c++17 -O2 -g -Isrc -DPROBE_SYMBOL_I16      "$SRC" -o "$I16"  || exit 1
$CXX -std=c++17 -O2 -g $ARCH -Isrc -isystem third_party/highway bench_cache/gather_spike.cpp -o "$SPIKE" || exit 1
$CXX -std=c++17 -O2 -g $ARCH -Isrc -isystem third_party/highway -pthread bench_cache/merge_probe.cpp -o "$MERGE" || exit 1
echo "ok"

# Extract the "ns/transition=" field from a probe run.
ns_of() { "$1" "$2" "$3" "$4" | grep -o 'ns/transition=[0-9.]*' | cut -d= -f2; }
# Extract "|P|=" (state count) for a given k from the i32 binary (cheap line 1).
p_of()  { "$I32" "$1" 64 1 | grep -o '|P|=[0-9]*' | cut -d= -f2; }
# Extract "n_classes=" (compressed column count) for a given k.
nc_of() { "$I32" "$1" 64 1 | grep -o 'n_classes=[0-9]*' | cut -d= -f2; }

# ─────────────────────────────────────────────────────────────────────────────
run_linux() {
    PF_K=${PF_K:-11}; PF_CHUNK=${PF_CHUNK:-1048576}; PF_REPS=${PF_REPS:-10}

    if command -v perf >/dev/null 2>&1; then
        local EVENTS=instructions,L1-dcache-loads,L1-dcache-load-misses,LLC-loads,LLC-load-misses
        echo
        echo "=== perf stat (k=$PF_K chunk=$PF_CHUNK reps=$PF_REPS) ==="
        for tag in i32 i16full i16; do
            echo "--- $tag ---"
            "bench_cache/probe_$tag" "$PF_K" "$PF_CHUNK" "$PF_REPS" | sed -n '3p'
            perf stat -e "$EVENTS" "bench_cache/probe_$tag" "$PF_K" "$PF_CHUNK" "$PF_REPS" \
                >/dev/null 2>"bench_cache/perf.$tag.txt" || \
                perf stat -e instructions,cache-references,cache-misses \
                    "bench_cache/probe_$tag" "$PF_K" "$PF_CHUNK" "$PF_REPS" \
                    >/dev/null 2>"bench_cache/perf.$tag.txt"
            grep -E "misses|loads|references|instructions" "bench_cache/perf.$tag.txt"
        done
        echo "(L1-dcache-load-misses and LLC-load-misses should drop sharply for i16)"
    else
        echo; echo "WARN: perf not found — skipping hardware-counter run."
    fi
}

# ── Shared wall-clock cache-cliff sweep: A/B both layouts across a growing ─────
#    automaton, print the table, write bench_cache/sweep.csv, and (if python3 is
#    present) render bench_cache/cache_plot.html. Runs on every platform.
run_sweep() {
    SWEEP_KS=${SWEEP_KS:-"4 6 8 10 11 12 13"}
    SWEEP_CHUNK=${SWEEP_CHUNK:-262144}; SWEEP_REPS=${SWEEP_REPS:-5}
    local csv=bench_cache/sweep.csv

    echo
    echo "=== wall-clock cache-cliff sweep ==="
    echo "    Each row A/B/C-times one δ(state,char) lookup under three table layouts,"
    echo "    on the same automaton/text, while the table grows (column meanings below)."
    echo "    full16 → compressed16 isolates the alphabet-shrinking win (same layout,"
    echo "    columns drop from 256 byte values to n_classes = |Σ|+1 symbol classes)."
    echo
    printf "  %-4s %8s %5s %11s %11s %11s %10s %10s %10s %8s %8s\n" \
           "k" "|P|" "|Σ|" "i32(KB)" "full16(KB)" "comp16(KB)" \
           "row ns/tr" "full ns/tr" "comp ns/tr" "lay×" "shrink×"
    echo "k,P,sigma,nclasses,kb32,kb16,kb16c,row_ns,full_ns,comp_ns,speedup,shrink" > "$csv"
    for k in $SWEEP_KS; do
        local P=$(p_of "$k")
        [ -z "$P" ] && continue
        local NC=$(nc_of "$k")
        [ -z "$NC" ] && continue
        local SIG=$(( NC > 256 ? 256 : NC - 1 ))
        local kb32=$(( P * 256 * 4 / 1024 ))
        local kb16=$(( P * 256 * 2 / 1024 ))
        local kb16c=$(( P * NC * 2 / 1024 ))
        local rns=$(ns_of "$I32"  "$k" "$SWEEP_CHUNK" "$SWEEP_REPS")
        local fns=$(ns_of "$I16F" "$k" "$SWEEP_CHUNK" "$SWEEP_REPS")
        local cns=$(ns_of "$I16"  "$k" "$SWEEP_CHUNK" "$SWEEP_REPS")
        local spd=$(awk -v a="$rns" -v b="$cns" 'BEGIN{ if(b>0) printf "%.2f", a/b; else print 0 }')
        local shr=$(awk -v a="$fns" -v b="$cns" 'BEGIN{ if(b>0) printf "%.2f", a/b; else print 0 }')
        printf "  %-4s %8s %5s %11s %11s %11s %10s %10s %10s %7sx %7sx\n" \
               "$k" "$P" "$SIG" "$kb32" "$kb16" "$kb16c" "$rns" "$fns" "$cns" "$spd" "$shr"
        echo "$k,$P,$SIG,$NC,$kb32,$kb16,$kb16c,$rns,$fns,$cns,$spd,$shr" >> "$csv"
    done
    echo
    echo "  columns:  k = regex [ab]*a[ab]{k} size knob   |P| = group-states (table rows)"
    echo "            |Σ| = recognized bytes   i32/full16/comp16(KB) = table footprint"
    echo "            (|P|x256x4, |P|x256x2, |P|xn_classesx2)   row/full/comp ns/tr = ns per"
    echo "            δ lookup   lay× = row/comp (layout+shrink)   shrink× = full/comp (alphabet only)"
}

# ── ILP gather sweep: G interleaved tiles, on a real regex+input if given (env
#    SPIKE_REGEX / SPIKE_INPUT), else the synthetic automaton. Writes ilp.csv.
run_ilp() {
    local csv=bench_cache/ilp.csv
    local args=(--reps "${SPIKE_REPS:-5}")
    [ -n "${SPIKE_K:-}" ]     && args+=(--k     "$SPIKE_K")
    [ -n "${SPIKE_CHUNK:-}" ] && args+=(--chunk "$SPIKE_CHUNK")
    [ -n "${SPIKE_SWEEP_TILES:-}" ] && args+=(--sweep-tiles "$SPIKE_SWEEP_TILES")
    [ -n "${SPIKE_REGEX:-}" ] && args+=(--regex "$SPIKE_REGEX")
    [ -n "${SPIKE_INPUT:-}" ] && args+=(--input "$SPIKE_INPUT")
    args+=(--csv "$csv")
    echo
    echo "=== ILP gather sweep (multi-tile AVX-512; scalar elsewhere) ==="
    ./"$SPIKE" "${args[@]}"
}

# ── Real-world cache layout: a few ANMLZoo / AutomataZoo signatures, each
#    wrapped in .* by the probe (the only meaningful real-world mode), comparing
#    row-major int32 vs the engine's symbol-major int16 table. Emits ONLY the
#    columns that get plotted (bench, |P|, table KB, row ns, sym ns, lay×).
run_realworld() {
    RW_CHUNK=${RW_CHUNK:-262144}; RW_REPS=${RW_REPS:-5}
    local csv=bench_cache/real_sweep.csv
    # name|regexfile|inputfile — only patterns that stay feasible under .* wrapping.
    local benches=(
      "anmlzoo_poweren|bench_thirdparty/anmlzoo/poweren/poweren_complx_sig.regex|../ANMLZoo-1.0/PowerEN/inputs/poweren_1MB.input"
      "anmlzoo_protomata|bench_thirdparty/anmlzoo/protomata/protomata_fgx_motif.regex|../ANMLZoo-1.0/Protomata/inputs/uniprot_fasta_1MB.input"
      "azoo_jquery|bench_thirdparty/automatazoo/snort_jquery/snort_jquery_datepicker.regex|../AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap"
      "azoo_filemagic|bench_thirdparty/automatazoo/snort_filemagic/snort_filemagic.regex|../AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap"
    )
    echo
    echo "=== real-world cache layout (row int32 vs symbol int16), regexes wrapped in .* ==="
    printf "  %-18s %8s %10s %11s %11s %8s\n" "bench" "|P|" "kb(i32)" "row ns/tr" "sym ns/tr" "lay×"
    echo "bench,P,kb32,row_ns,sym_ns,layx" > "$csv"
    local rw_ns; rw_ns() { "$1" 0 "$RW_CHUNK" "$2" --regex "$3" --input "$4" \
                           | grep -o 'ns/transition=[0-9.]*' | cut -d= -f2; }
    for entry in "${benches[@]}"; do
        IFS='|' read -r name rf inf <<< "$entry"
        if [ ! -f "$rf" ] || [ ! -f "$inf" ]; then
            echo "  $name: regex/input missing — skip"; continue
        fi
        local P=$("$I32" 0 "$RW_CHUNK" 1 --regex "$rf" --input "$inf" \
                  | grep -o '|P|=[0-9]*' | head -1 | cut -d= -f2)
        [ -z "$P" ] && continue
        local rns=$(rw_ns "$I32" "$RW_REPS" "$rf" "$inf")
        local sns=$(rw_ns "$I16" "$RW_REPS" "$rf" "$inf")
        local kb32=$(( P * 256 * 4 / 1024 ))
        local layx=$(awk -v a="$rns" -v b="$sns" 'BEGIN{ if(b>0) printf "%.2f", a/b; else print 0 }')
        printf "  %-18s %8s %10s %11s %11s %7sx\n" "$name" "$P" "$kb32" "$rns" "$sns" "$layx"
        echo "$name,$P,$kb32,$rns,$sns,$layx" >> "$csv"
    done
}

# ── Path-merging probe: isolates the converging-path-merging gain per reach
#    kernel (drop-only vs drop+merge, scalar and vector) on real-world
#    signatures, plus the active-paths-per-char decay behind it. → merge.csv
run_merge() {
    MERGE_REPS=${MERGE_REPS:-5}; MERGE_MAXLEN=${MERGE_MAXLEN:-1000000}
    local csv=bench_cache/merge.csv
    # name|regexfile|inputfile — only patterns that stay feasible under .* wrapping.
    local benches=(
      "anmlzoo_snort_id3|bench_thirdparty/anmlzoo/snort/snort_id3_tag.regex|../ANMLZoo-1.0/Snort/inputs/snort_1MB.input"
      "anmlzoo_poweren|bench_thirdparty/anmlzoo/poweren/poweren_complx_sig.regex|../ANMLZoo-1.0/PowerEN/inputs/poweren_1MB.input"
      "anmlzoo_protomata|bench_thirdparty/anmlzoo/protomata/protomata_fgx_motif.regex|../ANMLZoo-1.0/Protomata/inputs/uniprot_fasta_1MB.input"
      "azoo_jquery|bench_thirdparty/automatazoo/snort_jquery/snort_jquery_datepicker.regex|../AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap"
      "azoo_filemagic|bench_thirdparty/automatazoo/snort_filemagic/snort_filemagic.regex|../AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap"
    )
    local args=(--reps "$MERGE_REPS" --maxlen "$MERGE_MAXLEN" --csv "$csv")
    local found=0
    for entry in "${benches[@]}"; do
        IFS='|' read -r name rf inf <<< "$entry"
        if [ ! -f "$rf" ] || [ ! -f "$inf" ]; then
            echo "  $name: regex/input missing — skip"; continue
        fi
        args+=(--bench "$name" "$rf" "$inf"); found=1
    done
    echo
    if [ "$found" = 1 ]; then
        ./"$MERGE" "${args[@]}"
    else
        echo "WARN: no merge-probe benchmark inputs found — skipping path-merging probe."
    fi
}

# ─────────────────────────────────────────────────────────────────────────────
run_macos() {
    MAC_XK=${MAC_XK:-12}; MAC_XCHUNK=${MAC_XCHUNK:-1048576}; MAC_XREPS=${MAC_XREPS:-10}

    if command -v xctrace >/dev/null 2>&1; then
        echo
        echo "=== xctrace CPU Counters recording (k=$MAC_XK) ==="
        echo "    Records both layouts into .trace bundles. Open them in Instruments and read the"
        echo "    CPU Counters track (Cycles / bottleneck breakdown; memory-bound row-major shows a"
        echo "    larger back-end/processing bottleneck and lower IPC than symbol-major)."
        for tag in i32 i16full i16; do
            rm -rf "bench_cache/cpu_$tag.trace"
            if xctrace record --template 'CPU Counters' \
                   --output "bench_cache/cpu_$tag.trace" \
                   --launch -- "bench_cache/probe_$tag" "$MAC_XK" "$MAC_XCHUNK" "$MAC_XREPS" \
                   >/dev/null 2>&1; then
                echo "    saved bench_cache/cpu_$tag.trace   (open: open bench_cache/cpu_$tag.trace)"
            else
                echo "    WARN: xctrace recording failed for $tag (skipping)."
            fi
        done
    else
        echo; echo "(xctrace not found — wall-clock sweep above is the cache signal.)"
    fi
}

# All sweeps always run; the platform handler then adds host-specific HW profiling.
run_sweep                         # synthetic cache-cliff sweep → sweep.csv
run_ilp                           # multi-tile ILP sweep        → ilp.csv
run_realworld                     # real-world layout (.* wrapped) → real_sweep.csv
run_merge                         # path-merging gain (drop vs merge) → merge.csv
case "$(uname -s)" in
    Linux)  run_linux  ;;
    Darwin) run_macos  ;;
    *)      echo; echo "(no platform-specific profiler for '$(uname -s)' — sweeps above are the signal.)" ;;
esac

# ── One combined visualisation from all CSVs ─────────────────────────────────
echo
if command -v python3 >/dev/null 2>&1; then
    python3 bench_cache/plot_cache.py bench_cache/sweep.csv bench_cache/probes.html \
            bench_cache/ilp.csv bench_cache/real_sweep.csv bench_cache/merge.csv \
        && echo "→ bench_cache/probes.html   (open: open bench_cache/probes.html)"
else
    echo "(python3 not found — wrote the CSVs; run plot_cache.py to chart.)"
fi
