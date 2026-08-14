# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_cache.mk — transition-table cache-layout A/B probe
#
# Builds the single-threaded cache probe (bench_cache/cache_probe.cpp) in three
# layout variants — row-major int32, full symbol-major int16 (256 columns), and
# alphabet-compressed symbol-major int16 (n_classes columns) — and runs them
# under a cache profiler via bench_cache/run_cache_probe.sh, which auto-detects the
# host: perf hardware counters on Linux; a wall-clock cache-cliff sweep + xctrace
# CPU Counters recording on macOS. Isolates ONLY the transition lookup so misses
# attribute to one source line. The sweep uses the bare synthetic [ab]*a[ab]{k}
# blow-up; it also runs a few real-world ANMLZoo/AutomataZoo signatures wrapped in
# .* (row int32 vs the engine's symbol int16). All results render into the tabbed
# bench_cache/probes.html, styled like the other suite reports. See bench_cache/.
# ─────────────────────────────────────────────────────────────────────────────

CACHE_SRC     = bench_cache/cache_probe.cpp
CACHE_RUNNER  = bench_cache/run_cache_probe.sh
CACHE_HDRS    = src/nfa.hpp src/simulate.hpp src/ridfa.hpp src/ridfa_simd.hpp
CACHE_I32     = bench_cache/probe_i32
CACHE_I16F    = bench_cache/probe_i16full
CACHE_I16     = bench_cache/probe_i16

SPIKE_SRC     = bench_cache/gather_spike.cpp
SPIKE_BIN     = bench_cache/gather_spike
SPIKE_K      ?= 11
SPIKE_CHUNK  ?= 1048576
SPIKE_REPS   ?= 5
# ILP sweep tile count: the sweep replicates the real start states up to this
# many tiles so every swept G forms full groups (measures the ILP knee instead
# of a workload cap). Empty → auto (max(native tiles, 64)). Runtime ∝ this.
SPIKE_SWEEP_TILES ?=
# Optional real-workload inputs: SPIKE_REGEX = regex file or literal,
# SPIKE_INPUT = representative text file. Empty → synthetic [ab]*a[ab]{k}.
SPIKE_REGEX  ?=
SPIKE_INPUT  ?=
# On x86 enable the host's vector ISA so __AVX512F__ lights up (no-op on arm).
ifeq ($(shell uname -m),x86_64)
  SPIKE_ARCH ?= -march=native
else
  SPIKE_ARCH ?=
endif

.PHONY: run-probes run-gather-spike spike-asm clean-bench-cache

# ── PROBE 1 — cache config + the improvement from each implemented change ──────
#    Cache-layout A/B/C (row int32 → symbol int16 → alphabet-compressed) shows
#    the cache-cliff + layout/shrink wins on the synthetic sweep; a few real-world
#    signatures (wrapped in .*) show the row-vs-symbol layout win on real automata;
#    the multi-tile ILP gather sweep shows the latency-hiding win; the path-merging
#    probe (bench_cache/merge_probe.cpp) isolates the converging-path-merging gain
#    per reach kernel (drop-only vs drop+merge) plus the active-path decay behind
#    it (tunables: MERGE_REPS, MERGE_MAXLEN). All render into the tabbed
#    bench_cache/probes.html. The runner builds the cache-probe variants, the
#    gather spike, and the merge probe itself; pass SPIKE_REGEX / SPIKE_INPUT for
#    a real ILP workload (real-world cache + merge benches are fixed sets inside
#    the runner).
run-probes:
	@echo "=== PROBE 1: cache config + per-change improvements (→ bench_cache/probes.html) ==="
	@SPIKE_REGEX="$(SPIKE_REGEX)" SPIKE_INPUT="$(SPIKE_INPUT)" SPIKE_REPS="$(SPIKE_REPS)" \
	 SPIKE_K="$(SPIKE_K)" SPIKE_CHUNK="$(SPIKE_CHUNK)" SPIKE_SWEEP_TILES="$(SPIKE_SWEEP_TILES)" bash $(CACHE_RUNNER)

# Low-level diagnostic engine behind PROBE 1's ILP chart (also prints the
# occupancy / refill-ceiling / compaction analyses). Not a user-facing probe.
# kernel (guarded; scalar elsewhere) + portable coalescing model.
$(SPIKE_BIN): $(SPIKE_SRC) $(CACHE_HDRS)
	$(CXX) $(CXXFLAGS) -g $(SPIKE_ARCH) $(INCLUDES) $(SPIKE_SRC) -o $(SPIKE_BIN) $(LDFLAGS)

run-gather-spike: $(SPIKE_BIN)
	@echo "=== RI-DFA reach-phase vector gather spike (arch: $(SPIKE_ARCH)) ==="
	@./$(SPIKE_BIN) --k $(SPIKE_K) --chunk $(SPIKE_CHUNK) --reps $(SPIKE_REPS) \
	    $(if $(SPIKE_SWEEP_TILES),--sweep-tiles "$(SPIKE_SWEEP_TILES)") \
	    $(if $(SPIKE_REGEX),--regex "$(SPIKE_REGEX)") $(if $(SPIKE_INPUT),--input "$(SPIKE_INPUT)")

# Diagnostic for the G>3 ILP cliff: emit the per-G gather_ilp<N> inner loops as
# demangled Intel-syntax assembly so you can see, side by side, whether G=3 stays
# register-resident/independent and what changes at G=4 (stack traffic on %rsp,
# fewer distinct gather-mask k-regs, or a serialising reg-reg chain). Writes
# bench_cache/gather_spike.s and prints the hot loop of gather_ilp<3> vs <4>.
spike-asm: $(SPIKE_SRC) $(CACHE_HDRS)
	$(CXX) $(CXXFLAGS) $(SPIKE_ARCH) $(INCLUDES) -S -masm=intel \
	    -fverbose-asm $(SPIKE_SRC) -o bench_cache/gather_spike.s
	@echo "=== wrote bench_cache/gather_spike.s ==="
	@echo "--- gather_ilp<3> (working) vs gather_ilp<4> (collapsed): inspect for [rsp] spills / k-reg count ---"
	@echo "  grep -nE 'gather_ilp<(3|4)' bench_cache/gather_spike.s   # find the two symbols, then read each loop"
	@echo "  (or on the built binary: objdump -d -M intel --demangle $(SPIKE_BIN) | grep -A400 'gather_ilp<4' | grep -iE 'gather|rsp|kmov|vpand')"

clean-bench-cache:
	rm -rf $(CACHE_I32) $(CACHE_I16F) $(CACHE_I16) $(SPIKE_BIN) bench_cache/merge_probe \
	       bench_cache/*.dSYM bench_cache/*.trace \
	       bench_cache/perf.* bench_cache/sweep.csv bench_cache/ilp.csv bench_cache/real_sweep.csv \
	       bench_cache/merge.csv bench_cache/cache_plot.html bench_cache/probes.html
