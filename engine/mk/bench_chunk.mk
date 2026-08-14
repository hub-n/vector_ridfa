# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_chunk.mk — single-chunk, single-tile scalar-vs-vector A/B
#
# Distinct from run-bench-reach-simd (which times the whole reach phase across
# several real-world benchmarks): this target isolates ONE chunk of ONE 16-path
# tile, single-threaded, with every lane kept alive for the whole chunk, so the
# measurement is the pure single-tile gather-vs-sequential-loads comparison the
# RI-DFA reach phase rests on. The regex and chunk are artificial (a multigap
# .*g0.*g1.* signature whose gap-states survive any text).
#
# Builds with the host vector ISA so the AVX-512 gather engages on x86; on a
# non-AVX host (e.g. Apple Silicon) the vector column falls back to scalar
# (speedup ≈ 1, correctness still checked).
#
# Tunables: CHUNK_REPS, CHUNK_LEN (chars), CHUNK_GAPS (≥16 to fill a tile).
# ─────────────────────────────────────────────────────────────────────────────

CHUNKAB_SRC = bench_compare/compare_chunk.cpp
CHUNKAB_BIN = bin/compare_chunk

ifeq ($(shell uname -m),x86_64)
  CHUNKAB_ARCH ?= -march=native
else
  CHUNKAB_ARCH ?=
endif

CHUNK_REPS ?= 20
CHUNK_LEN  ?= 1000000
CHUNK_GAPS ?= 20

.PHONY: run-compare-chunk clean-bench-chunk

$(CHUNKAB_BIN): $(CHUNKAB_SRC) $(COMMON_HDRS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(CHUNKAB_ARCH) -g $(INCLUDES) $(CHUNKAB_SRC) -o $(CHUNKAB_BIN) $(LDFLAGS)

run-compare-chunk: $(CHUNKAB_BIN)
	@mkdir -p out
	@echo "=== RI-DFA single-chunk single-tile scalar-vs-vector A/B (arch: $(if $(CHUNKAB_ARCH),$(CHUNKAB_ARCH),scalar)) ==="
	@./$(CHUNKAB_BIN) --reps $(CHUNK_REPS) --len $(CHUNK_LEN) --gaps $(CHUNK_GAPS) \
	    --csv out/compare_chunk.csv

clean-bench-chunk:
	rm -f $(CHUNKAB_BIN) out/compare_chunk.csv
