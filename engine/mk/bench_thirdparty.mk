# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_thirdparty.mk — third-party automata benchmark suites
#
# Runs the engine against popular third-party automata benchmarks (e.g.
# ANMLZoo — see ../ANMLZoo-1.0/), with regex sources in bench_thirdparty/.
# A single target, run-bench-anmlzoo, runs every implemented ANMLZoo pattern
# (reusing the C++ benchmark binary $(BENCH) in its custom mode, same table
# format and thread sweep as run-bench-custom) and renders all results into
# one combined HTML report.
# ─────────────────────────────────────────────────────────────────────────────

# ── ANMLZoo / Protomata — 6-residue protein-motif pattern over UniProt FASTA text
ANMLZOO_PROTOMATA_REGEX = bench_thirdparty/anmlzoo/protomata/protomata_fgx_motif.regex
ANMLZOO_PROTOMATA_INPUT = ../ANMLZoo-1.0/Protomata/inputs/uniprot_fasta_1MB.input
ANMLZOO_PROTOMATA_TEXT_DIR = out/anmlzoo_protomata
ANMLZOO_PROTOMATA_LENGTHS = 62500 125000 250000 500000 1000000
ANMLZOO_PROTOMATA_TEXTS = $(addprefix $(ANMLZOO_PROTOMATA_TEXT_DIR)/text_,$(addsuffix .txt,$(ANMLZOO_PROTOMATA_LENGTHS)))

# ── ANMLZoo / Snort — "page=<scheme>" URL-parameter signature over network traffic
ANMLZOO_SNORT_REGEX = bench_thirdparty/anmlzoo/snort/snort_page_url_param.regex
ANMLZOO_SNORT_INPUT = ../ANMLZoo-1.0/Snort/inputs/snort_1MB.input
ANMLZOO_SNORT_TEXT_DIR = out/anmlzoo_snort
ANMLZOO_SNORT_LENGTHS = 62500 125000 250000 500000 1000000
ANMLZOO_SNORT_TEXTS = $(addprefix $(ANMLZOO_SNORT_TEXT_DIR)/text_,$(addsuffix .txt,$(ANMLZOO_SNORT_LENGTHS)))

# ── ANMLZoo / Snort — ID3v2 tag-frame signature ("TPE1"/"TPE2"/"TIT2") — same
# network-traffic corpus as above, but a structurally different pattern
# (nested groups + alternation vs. the flat alternation of page=…).
ANMLZOO_SNORT_ID3_REGEX = bench_thirdparty/anmlzoo/snort/snort_id3_tag.regex

# NOTE: ANMLZoo / Brill (POS-tagging rule with negated classes, 3068-state
# Thompson NFA) is intentionally excluded from the search-mode suite: wrapping it
# in .*( ).* expands Σ to 256 and makes the determinised DFA state-explode beyond
# what can be built, so it is infeasible to process here.

# ── ANMLZoo / PowerEN — complex synthetic signature over PowerEN traffic
# (long literal runs + optional groups + two .* gaps: 104-state Thompson NFA —
# also beyond the former 64-state cap)
ANMLZOO_POWEREN_REGEX = bench_thirdparty/anmlzoo/poweren/poweren_complx_sig.regex
ANMLZOO_POWEREN_INPUT = ../ANMLZoo-1.0/PowerEN/inputs/poweren_1MB.input
ANMLZOO_POWEREN_TEXT_DIR = out/anmlzoo_poweren
ANMLZOO_POWEREN_LENGTHS = 62500 125000 250000 500000 1000000
ANMLZOO_POWEREN_TEXTS = $(addprefix $(ANMLZOO_POWEREN_TEXT_DIR)/text_,$(addsuffix .txt,$(ANMLZOO_POWEREN_LENGTHS)))

# Thread sweep shared by all ANMLZoo runs: 9 steps from 2, step 8 (2,10,…,66)
ANMLZOO_SWEEP = 9 8 2

ANMLZOO_PLOT = out/anmlzoo_plot.html

# ── SIMD-capable benchmark binary (shared by both real-world suites) ──────────
# The default bin/bench is built scalar-only (no vector ISA). The ANMLZoo /
# AutomataZoo runs use a separate binary built with the host ISA so the AVX-512
# reach path is compiled in on x86; on ARM/non-AVX hosts (e.g. Apple Silicon)
# REALWORLD_ARCH is empty, so it is an ordinary scalar build and the suites run
# exactly as before. Kept separate so run-bench-compare / -custom are unaffected.
ifeq ($(shell uname -m),x86_64)
  REALWORLD_ARCH ?= -march=native
else
  REALWORLD_ARCH ?=
endif
BENCH_SIMD = bin/bench_simd
$(BENCH_SIMD): $(BENCH_SRCS) $(COMMON_HDRS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(REALWORLD_ARCH) $(INCLUDES) $(BENCH_SRCS) -o $(BENCH_SIMD) $(LDFLAGS)

# Selection knobs (default = run as much as possible):
#   ANMLZOO_BENCHES — subset of patterns to run (space-separated keys below).
#   ANMLZOO_ENGINES — engine set; empty lets the binary auto-pick all available
#                     (scalar DFA + scalar RI-DFA + vector RI-DFA when supported).
#                     e.g. ANMLZOO_ENGINES=dfa,ridfa drops the vector RI-DFA.
ANMLZOO_BENCHES ?= protomata snort snort_id3 poweren
ANMLZOO_ENGINES ?=
ANMLZOO_ENG_FLAG = $(if $(ANMLZOO_ENGINES),--engines $(ANMLZOO_ENGINES),)

.PHONY: run-bench-anmlzoo clean-bench-thirdparty fetch-benchmarks

# One-time fetch of the ANMLZoo / AutomataZoo input corpora (~55 MB, needs
# network). Idempotent and checksum-verified — see ../benchmarks/README.md.
# Pass ARGS=--with-ondrik to add the optional 182 MB VTF automata set.
fetch-benchmarks:
	@bash ../benchmarks/fetch_benchmarks.sh $(ARGS)

# ── Missing-corpus guard ─────────────────────────────────────────────────────
# The ANMLZoo/AutomataZoo corpora are fetched on demand, not tracked (they are
# ~390 MB of third-party data — see ../benchmarks/README.md). These rules only
# ever fire when a corpus is absent: without them make would abort with a bare
# "No rule to make target '../ANMLZoo-1.0/…'", which says nothing about the
# one command that fixes it. MISSING_CORPUS is shared with bench_automatazoo.mk.
define MISSING_CORPUS
	@echo "" >&2
	@echo "ERROR: missing benchmark corpus: $@" >&2
	@echo "" >&2
	@echo "  Third-party benchmark corpora are not tracked in this repository." >&2
	@echo "  Fetch them (~55 MB, one time) with:" >&2
	@echo "" >&2
	@echo "      ../benchmarks/fetch_benchmarks.sh" >&2
	@echo "" >&2
	@echo "  See ../benchmarks/README.md for manual setup instructions." >&2
	@echo "" >&2
	@exit 1
endef

$(ANMLZOO_PROTOMATA_INPUT) $(ANMLZOO_SNORT_INPUT) $(ANMLZOO_POWEREN_INPUT):
	$(MISSING_CORPUS)

# Slice increasing-length prefixes out of the 1MB UniProt FASTA corpus
$(ANMLZOO_PROTOMATA_TEXT_DIR)/text_%.txt: $(ANMLZOO_PROTOMATA_INPUT)
	@mkdir -p $(ANMLZOO_PROTOMATA_TEXT_DIR)
	head -c $* $(ANMLZOO_PROTOMATA_INPUT) > $@

# Slice increasing-length prefixes out of the 1MB Snort network-traffic corpus
$(ANMLZOO_SNORT_TEXT_DIR)/text_%.txt: $(ANMLZOO_SNORT_INPUT)
	@mkdir -p $(ANMLZOO_SNORT_TEXT_DIR)
	head -c $* $(ANMLZOO_SNORT_INPUT) > $@

# Slice increasing-length prefixes out of the 1MB PowerEN traffic corpus
$(ANMLZOO_POWEREN_TEXT_DIR)/text_%.txt: $(ANMLZOO_POWEREN_INPUT)
	@mkdir -p $(ANMLZOO_POWEREN_TEXT_DIR)
	head -c $* $(ANMLZOO_POWEREN_INPUT) > $@

# ── ANMLZoo benchmark suite — DFA vs RI-DFA speedup & transition-count ratios
# Runs all implemented ANMLZoo patterns back to back, then plots everything
# into a single HTML report (one tab per benchmark + cross-benchmark overview).
#
# Runs in search mode (--search): each bare signature R is recognized as
# .*(R).*, so these measure realistic streaming substring matching — the start
# state self-loops and the automaton stays alive over the whole stream (no early
# death), ACCEPT means the signature occurs in the corpus, and Σ expands to 256
# (alphabet compression off) as a deliberate consequence of the .* wrap. Stderr
# WARN/REJECT lines may still appear when a signature is simply absent; the
# engines still agree (checked once up front) and the measurements remain valid.
#
# Output: out/anmlzoo_<name>_bench.txt per benchmark, out/anmlzoo_plot.html
# Builds the SIMD-capable binary; on AVX-512 hosts each run adds a vector RI-DFA
# series alongside the scalar DFA / scalar RI-DFA baseline. Pattern selection via
# ANMLZOO_BENCHES, engine selection via ANMLZOO_ENGINES (see above).
run-bench-anmlzoo: $(BENCH_SIMD) $(ANMLZOO_PROTOMATA_TEXTS) $(ANMLZOO_SNORT_TEXTS) $(ANMLZOO_POWEREN_TEXTS)
	@mkdir -p out
	@echo "engines: $(if $(ANMLZOO_ENGINES),$(ANMLZOO_ENGINES),auto)   patterns: $(ANMLZOO_BENCHES)   arch: $(if $(REALWORLD_ARCH),$(REALWORLD_ARCH),scalar)"
	@if echo " $(ANMLZOO_BENCHES) " | grep -qw protomata; then \
	  echo "=== ANMLZoo/Protomata (reps=$(REP), regex=$$(cat $(ANMLZOO_PROTOMATA_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(ANMLZOO_ENG_FLAG) anmlzoo_protomata $(ANMLZOO_PROTOMATA_REGEX) $(ANMLZOO_SWEEP) $(ANMLZOO_PROTOMATA_TEXTS) 2>/dev/null | tee out/anmlzoo_protomata_bench.txt; \
	  echo "→ out/anmlzoo_protomata_bench.txt"; echo ""; \
	fi
	@if echo " $(ANMLZOO_BENCHES) " | grep -qw snort; then \
	  echo "=== ANMLZoo/Snort (reps=$(REP), regex=$$(cat $(ANMLZOO_SNORT_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(ANMLZOO_ENG_FLAG) anmlzoo_snort $(ANMLZOO_SNORT_REGEX) $(ANMLZOO_SWEEP) $(ANMLZOO_SNORT_TEXTS) 2>/dev/null | tee out/anmlzoo_snort_bench.txt; \
	  echo "→ out/anmlzoo_snort_bench.txt"; echo ""; \
	fi
	@if echo " $(ANMLZOO_BENCHES) " | grep -qw snort_id3; then \
	  echo "=== ANMLZoo/Snort-ID3 (reps=$(REP), regex=$$(cat $(ANMLZOO_SNORT_ID3_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(ANMLZOO_ENG_FLAG) anmlzoo_snort_id3 $(ANMLZOO_SNORT_ID3_REGEX) $(ANMLZOO_SWEEP) $(ANMLZOO_SNORT_TEXTS) 2>/dev/null | tee out/anmlzoo_snort_id3_bench.txt; \
	  echo "→ out/anmlzoo_snort_id3_bench.txt"; echo ""; \
	fi
	@if echo " $(ANMLZOO_BENCHES) " | grep -qw poweren; then \
	  echo "=== ANMLZoo/PowerEN (reps=$(REP), regex=$$(cat $(ANMLZOO_POWEREN_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(ANMLZOO_ENG_FLAG) anmlzoo_poweren $(ANMLZOO_POWEREN_REGEX) $(ANMLZOO_SWEEP) $(ANMLZOO_POWEREN_TEXTS) 2>/dev/null | tee out/anmlzoo_poweren_bench.txt; \
	  echo "→ out/anmlzoo_poweren_bench.txt"; echo ""; \
	fi
	@python3 bench_thirdparty/plot_anmlzoo.py $(ANMLZOO_PLOT) --title ANMLZoo \
	    "Protomata FGx motif=out/anmlzoo_protomata_bench.txt" \
	    "Snort page= URL param=out/anmlzoo_snort_bench.txt" \
	    "Snort ID3 tag=out/anmlzoo_snort_id3_bench.txt" \
	    "PowerEN complx sig=out/anmlzoo_poweren_bench.txt"
	@echo "→ $(ANMLZOO_PLOT)"

clean-bench-thirdparty:
	rm -rf $(ANMLZOO_PROTOMATA_TEXT_DIR) $(ANMLZOO_SNORT_TEXT_DIR) \
	       $(ANMLZOO_POWEREN_TEXT_DIR)
	rm -f $(BENCH_SIMD) \
	      out/anmlzoo_protomata_bench.txt out/anmlzoo_protomata_plot.html \
	      out/anmlzoo_snort_bench.txt     out/anmlzoo_snort_plot.html \
	      out/anmlzoo_snort_id3_bench.txt out/anmlzoo_snort_id3_plot.html \
	      out/anmlzoo_poweren_bench.txt \
	      $(ANMLZOO_PLOT)
