# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_simd.mk — RI-DFA reach-phase SIMD-vs-scalar A/B (Phase 3.5 + 3.6)
#
# Distinct from run-bench-anmlzoo / run-bench-automatazoo: those report the
# END-TO-END DFA-vs-RI-DFA speedup of the whole parallel pipeline. This target
# instead isolates the REACH KERNEL — it times the reach phase run serially (no
# thread-spawn, no join) so the scalar-vs-AVX-512-gather difference is not
# drowned out by framework overhead — and does so across SEVERAL real-world
# benchmarks at once, checking scalar≡SIMD accept/reject agreement.
#
# Every regex is wrapped as .*(R).* (the only meaningful real-world mode), so the
# benchmark set below is restricted to patterns that stay feasible under that
# wrapping (brill / snort_modem state-explode and are intentionally excluded).
#
# Builds bench_compare/reach_simd_ab.cpp with the host vector ISA so the gather
# path engages on AVX-512 x86; on non-AVX hosts (e.g. Apple Silicon) both columns
# are the scalar path (speedup ≈ 1, still a correctness check).
#
# Tunables: REACH_REPS, REACH_THREADS (space-separated), REACH_MAXLEN (per-input
#           byte cap). The benchmark set is the --bench list in the recipe below.
# ─────────────────────────────────────────────────────────────────────────────

REACHAB_SRC = bench_compare/reach_simd_ab.cpp
REACHAB_BIN = bin/reach_simd_ab

ifeq ($(shell uname -m),x86_64)
  REACHAB_ARCH ?= -march=native
else
  REACHAB_ARCH ?=
endif

REACH_REPS    ?= 5
REACH_THREADS ?= 2 4 8 16 32 48
REACH_MAXLEN  ?= 1000000

.PHONY: run-bench-reach-simd run-path-decay clean-bench-simd

$(REACHAB_BIN): $(REACHAB_SRC) $(COMMON_HDRS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(REACHAB_ARCH) -g $(INCLUDES) $(REACHAB_SRC) -o $(REACHAB_BIN) $(LDFLAGS)

# A few representative valid benchmarks from each suite (distinct automaton
# shapes: complex multi-gap signature, protein motif, web alternation, wide
# alternation). Add/remove --bench triples here to change the set. Inputs are the
# raw 3rd-party corpora, capped to REACH_MAXLEN bytes by the tool.
run-bench-reach-simd: $(REACHAB_BIN)
	@mkdir -p out
	@echo "=== RI-DFA reach-phase SIMD vs scalar A/B (arch: $(if $(REACHAB_ARCH),$(REACHAB_ARCH),scalar)) ==="
	@./$(REACHAB_BIN) --reps $(REACH_REPS) --threads "$(REACH_THREADS)" --maxlen $(REACH_MAXLEN) \
	    --csv out/reach_simd_ab.csv \
	    --bench anmlzoo_poweren   $(ANMLZOO_POWEREN_REGEX)   $(ANMLZOO_POWEREN_INPUT) \
	    --bench anmlzoo_protomata $(ANMLZOO_PROTOMATA_REGEX) $(ANMLZOO_PROTOMATA_INPUT) \
	    --bench azoo_jquery       $(AZOO_JQUERY_REGEX)       $(AZOO_SNORT_INPUT) \
	    --bench azoo_filemagic    $(AZOO_FILEMAGIC_REGEX)    $(AZOO_SNORT_INPUT)
	@command -v python3 >/dev/null 2>&1 \
	    && python3 bench_compare/plot_reach_simd_ab.py out/reach_simd_ab.csv out/reach_simd_ab.html \
	    || echo "(python3 missing — wrote out/reach_simd_ab.csv)"

run-path-decay:
	@echo "=== RI-DFA speculative path-decay demo (→ out/path_decay.html) ==="
	@bash bench_compare/run_path_decay.sh

clean-bench-simd:
	rm -f $(REACHAB_BIN) bin/path_decay out/reach_simd_ab.csv out/reach_simd_ab.html \
	      out/path_decay.html
	rm -rf out/path_decay
