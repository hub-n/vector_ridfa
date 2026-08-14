# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_hyperscan.mk — serial Hyperscan-class baseline vs parallel RI-DFA
#
# Answers the crossover question: how many cores does the data-parallel RI-DFA
# recognizer need to pass the state-of-the-art SERIAL matcher on the same
# regex + input + accept/reject answer? Hyperscan cannot be exactly chunk-
# parallelized within one buffer for these patterns (unbounded .* gaps ⇒ no
# bounded chunk overlap) — which is the RI-DFA paper's motivation — so the
# baseline runs on 1 thread by design and the RI-DFA side sweeps threads.
#
# The baseline is the Vectorscan fork (Hyperscan-API-compatible, maintained;
# intel/hyperscan is frozen at 5.4.2), built ONCE per machine as a repo-local
# static library by third_party/fetch_vectorscan.sh — no root, no system
# installs; see that script. If the prefix is missing, the target explains how
# to bootstrap instead of failing the build (same graceful-degradation pattern
# as the optional Java benchmark).
#
# Tunables: HS_REPS, HS_THREADS (space-separated sweep), HS_MAXLEN. The
# benchmark set mirrors run-bench-reach-simd (state-explosive patterns under
# the .*(R).* wrapping are excluded for the ENGINE's sake, not Hyperscan's).
# ─────────────────────────────────────────────────────────────────────────────

HS_PREFIX = third_party/hs
HS_LIB    = $(firstword $(wildcard $(HS_PREFIX)/lib/libhs.a $(HS_PREFIX)/lib64/libhs.a))

HSAB_SRC = bench_compare/hs_baseline.cpp
HSAB_BIN = bin/hs_baseline

ifeq ($(shell uname -m),x86_64)
  HSAB_ARCH ?= -march=native
else
  HSAB_ARCH ?=
endif

HS_REPS    ?= 5
HS_THREADS ?= 1 2 4 8 16 32 48
HS_MAXLEN  ?= 1000000

.PHONY: fetch-vectorscan run-bench-hyperscan clean-bench-hyperscan

# One-time, no-root, repo-local bootstrap (needs network; ~10 min).
fetch-vectorscan:
	@bash third_party/fetch_vectorscan.sh

$(HSAB_BIN): $(HSAB_SRC) $(COMMON_HDRS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(HSAB_ARCH) -g $(INCLUDES) -I$(HS_PREFIX)/include \
	    $(HSAB_SRC) $(HS_LIB) -o $(HSAB_BIN) $(LDFLAGS)

run-bench-hyperscan:
ifeq ($(HS_LIB),)
	@echo "hyperscan baseline not bootstrapped — run:  make fetch-vectorscan"
	@echo "(one-time, no root; builds a static Vectorscan under $(HS_PREFIX)/)"
else
	@$(MAKE) --no-print-directory $(HSAB_BIN)
	@mkdir -p out
	@echo "=== Serial Hyperscan-class baseline vs parallel RI-DFA (arch: $(if $(HSAB_ARCH),$(HSAB_ARCH),scalar)) ==="
	@./$(HSAB_BIN) --reps $(HS_REPS) --threads "$(HS_THREADS)" --maxlen $(HS_MAXLEN) \
	    --csv out/hs_baseline.csv \
	    --bench anmlzoo_poweren   $(ANMLZOO_POWEREN_REGEX)   $(ANMLZOO_POWEREN_INPUT) \
	    --bench anmlzoo_protomata $(ANMLZOO_PROTOMATA_REGEX) $(ANMLZOO_PROTOMATA_INPUT) \
	    --bench azoo_jquery       $(AZOO_JQUERY_REGEX)       $(AZOO_SNORT_INPUT) \
	    --bench azoo_filemagic    $(AZOO_FILEMAGIC_REGEX)    $(AZOO_SNORT_INPUT)
	@command -v python3 >/dev/null 2>&1 \
	    && python3 bench_compare/plot_hs_baseline.py out/hs_baseline.csv out/hs_baseline.html \
	    || echo "(python3 missing — wrote out/hs_baseline.csv)"
endif

clean-bench-hyperscan:
	rm -f $(HSAB_BIN) out/hs_baseline.csv out/hs_baseline.html
