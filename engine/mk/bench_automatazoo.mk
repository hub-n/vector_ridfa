# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_automatazoo.mk — AutomataZoo benchmark suite
#
# AutomataZoo (https://github.com/tjt7a/AutomataZoo) is the successor to
# ANMLZoo. This file runs several patterns drawn from it — distinct from the
# ANMLZoo set in mk/bench_thirdparty.mk, which is left untouched — and renders
# them with the same combined HTML report (bench_thirdparty/plot_anmlzoo.py).
#
# Patterns (regex sources in bench_thirdparty/automatazoo/):
#   protomata    — a PROSITE-style protein motif (small per-residue classes).
#   snort_jquery — a flat-alternation Snort web signature.
#   snort_filemagic — a wide-alternation file-format magic-byte detector.
#   snort_lha    — an LHA/LZH archive-header signature.
#
# NOTE: the snort_modem bounded-gap (.{1,16}) signature is intentionally excluded
# from the search-mode suite — wrapping it in .*( ).* makes the determinised DFA
# state-explode beyond what can be built, so it is infeasible to process here.
#
# Single command: make run-bench-automatazoo  (optionally REP=<n>)
# Output: out/automatazoo_<name>_bench.txt per benchmark, out/automatazoo_plot.html
# ─────────────────────────────────────────────────────────────────────────────

AZOO_LENGTHS = 62500 125000 250000 500000 1000000
AZOO_SWEEP   = 9 8 2
AZOO_PLOT    = out/automatazoo_plot.html

# Selection knobs (see mk/bench_thirdparty.mk for the shared BENCH_SIMD binary).
#   AZOO_BENCHES — subset of patterns to run (space-separated keys below).
#   AZOO_ENGINES — engine set; empty = auto (all available, incl. vector RI-DFA
#                  on AVX-512). e.g. AZOO_ENGINES=dfa,ridfa drops the vector run.
AZOO_BENCHES ?= protomata snort_jquery snort_filemagic snort_lha
AZOO_ENGINES ?=
AZOO_ENG_FLAG = $(if $(AZOO_ENGINES),--engines $(AZOO_ENGINES),)

# Shared Snort pcap corpus (used by the jquery / filemagic / lha patterns).
AZOO_SNORT_INPUT    = ../AutomataZoo-master/Snort/benchmarks/inputs/wrccdc2012.pcap

# ── AutomataZoo / Protomata — PROSITE protein motif ──────────────────────────
AZOO_PROTO_REGEX    = bench_thirdparty/automatazoo/protomata/protomata_lmag_motif.regex
AZOO_PROTO_INPUT    = ../AutomataZoo-master/Protomata/benchmarks/inputs/30k_prots.input
AZOO_PROTO_TEXT_DIR = out/automatazoo_protomata
AZOO_PROTO_TEXTS    = $(addprefix $(AZOO_PROTO_TEXT_DIR)/text_,$(addsuffix .txt,$(AZOO_LENGTHS)))

# ── AutomataZoo / Snort — jQuery datepicker web signature (flat alternation) ─
AZOO_JQUERY_REGEX    = bench_thirdparty/automatazoo/snort_jquery/snort_jquery_datepicker.regex
AZOO_JQUERY_TEXT_DIR = out/automatazoo_snort_jquery
AZOO_JQUERY_TEXTS    = $(addprefix $(AZOO_JQUERY_TEXT_DIR)/text_,$(addsuffix .txt,$(AZOO_LENGTHS)))

# ── AutomataZoo / Snort — file-format magic-byte detector (wide alternation) ─
AZOO_FILEMAGIC_REGEX    = bench_thirdparty/automatazoo/snort_filemagic/snort_filemagic.regex
AZOO_FILEMAGIC_TEXT_DIR = out/automatazoo_snort_filemagic
AZOO_FILEMAGIC_TEXTS    = $(addprefix $(AZOO_FILEMAGIC_TEXT_DIR)/text_,$(addsuffix .txt,$(AZOO_LENGTHS)))

# ── AutomataZoo / Snort — LHA/LZH archive-header signature (class in literals) ─
AZOO_LHA_REGEX    = bench_thirdparty/automatazoo/snort_lha/snort_lha_header.regex
AZOO_LHA_TEXT_DIR = out/automatazoo_snort_lha
AZOO_LHA_TEXTS    = $(addprefix $(AZOO_LHA_TEXT_DIR)/text_,$(addsuffix .txt,$(AZOO_LENGTHS)))

.PHONY: run-bench-automatazoo clean-bench-automatazoo

# Missing-corpus guard — see the MISSING_CORPUS definition in bench_thirdparty.mk
# (included just above this file by ../Makefile).
$(AZOO_SNORT_INPUT) $(AZOO_PROTO_INPUT):
	$(MISSING_CORPUS)

# Slice increasing-length prefixes out of the Snort pcap corpus
$(AZOO_JQUERY_TEXT_DIR)/text_%.txt: $(AZOO_SNORT_INPUT)
	@mkdir -p $(AZOO_JQUERY_TEXT_DIR)
	head -c $* $(AZOO_SNORT_INPUT) > $@

$(AZOO_FILEMAGIC_TEXT_DIR)/text_%.txt: $(AZOO_SNORT_INPUT)
	@mkdir -p $(AZOO_FILEMAGIC_TEXT_DIR)
	head -c $* $(AZOO_SNORT_INPUT) > $@

$(AZOO_LHA_TEXT_DIR)/text_%.txt: $(AZOO_SNORT_INPUT)
	@mkdir -p $(AZOO_LHA_TEXT_DIR)
	head -c $* $(AZOO_SNORT_INPUT) > $@

# Slice increasing-length prefixes out of the Protomata protein corpus
$(AZOO_PROTO_TEXT_DIR)/text_%.txt: $(AZOO_PROTO_INPUT)
	@mkdir -p $(AZOO_PROTO_TEXT_DIR)
	head -c $* $(AZOO_PROTO_INPUT) > $@

# ── AutomataZoo benchmark suite — DFA vs RI-DFA speedup & transition ratios ──
# Runs all three AutomataZoo patterns, then plots everything into one HTML
# report (cross-benchmark overview + one tab per benchmark).
#
# Runs in search mode (--search): each bare signature R is recognized as
# .*(R).*, so these measure realistic streaming substring matching — the start
# state self-loops and the automaton stays alive over the whole stream (no early
# death), ACCEPT means the signature occurs in the corpus, and Σ expands to 256
# (alphabet compression off) as a deliberate consequence of the .* wrap. Stderr
# WARN/REJECT lines may still appear when a signature is simply absent; the
# engines still agree (checked once up front) and the measurements remain valid.
run-bench-automatazoo: $(BENCH_SIMD) $(AZOO_PROTO_TEXTS) $(AZOO_JQUERY_TEXTS) $(AZOO_FILEMAGIC_TEXTS) $(AZOO_LHA_TEXTS)
	@mkdir -p out
	@echo "engines: $(if $(AZOO_ENGINES),$(AZOO_ENGINES),auto)   patterns: $(AZOO_BENCHES)   arch: $(if $(REALWORLD_ARCH),$(REALWORLD_ARCH),scalar)"
	@if echo " $(AZOO_BENCHES) " | grep -qw protomata; then \
	  echo "=== AutomataZoo/Protomata (reps=$(REP), regex=$$(cat $(AZOO_PROTO_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(AZOO_ENG_FLAG) automatazoo_protomata $(AZOO_PROTO_REGEX) $(AZOO_SWEEP) $(AZOO_PROTO_TEXTS) 2>/dev/null | tee out/automatazoo_protomata_bench.txt; \
	  echo "→ out/automatazoo_protomata_bench.txt"; echo ""; \
	fi
	@if echo " $(AZOO_BENCHES) " | grep -qw snort_jquery; then \
	  echo "=== AutomataZoo/Snort-jQuery (reps=$(REP), regex=$$(cat $(AZOO_JQUERY_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(AZOO_ENG_FLAG) automatazoo_snort_jquery $(AZOO_JQUERY_REGEX) $(AZOO_SWEEP) $(AZOO_JQUERY_TEXTS) 2>/dev/null | tee out/automatazoo_snort_jquery_bench.txt; \
	  echo "→ out/automatazoo_snort_jquery_bench.txt"; echo ""; \
	fi
	@if echo " $(AZOO_BENCHES) " | grep -qw snort_filemagic; then \
	  echo "=== AutomataZoo/Snort-FileMagic (reps=$(REP), regex=$$(cat $(AZOO_FILEMAGIC_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(AZOO_ENG_FLAG) automatazoo_snort_filemagic $(AZOO_FILEMAGIC_REGEX) $(AZOO_SWEEP) $(AZOO_FILEMAGIC_TEXTS) 2>/dev/null | tee out/automatazoo_snort_filemagic_bench.txt; \
	  echo "→ out/automatazoo_snort_filemagic_bench.txt"; echo ""; \
	fi
	@if echo " $(AZOO_BENCHES) " | grep -qw snort_lha; then \
	  echo "=== AutomataZoo/Snort-LHA (reps=$(REP), regex=$$(cat $(AZOO_LHA_REGEX))) ==="; \
	  ./$(BENCH_SIMD) --rep $(REP) --search $(AZOO_ENG_FLAG) automatazoo_snort_lha $(AZOO_LHA_REGEX) $(AZOO_SWEEP) $(AZOO_LHA_TEXTS) 2>/dev/null | tee out/automatazoo_snort_lha_bench.txt; \
	  echo "→ out/automatazoo_snort_lha_bench.txt"; echo ""; \
	fi
	@python3 bench_thirdparty/plot_anmlzoo.py $(AZOO_PLOT) --title AutomataZoo \
	    "Protomata LMAG motif=out/automatazoo_protomata_bench.txt" \
	    "Snort jQuery datepicker=out/automatazoo_snort_jquery_bench.txt" \
	    "Snort file-magic=out/automatazoo_snort_filemagic_bench.txt" \
	    "Snort LHA header=out/automatazoo_snort_lha_bench.txt"
	@echo "→ $(AZOO_PLOT)"

clean-bench-automatazoo:
	rm -rf $(AZOO_PROTO_TEXT_DIR) $(AZOO_JQUERY_TEXT_DIR) \
	       $(AZOO_FILEMAGIC_TEXT_DIR) $(AZOO_LHA_TEXT_DIR)
	rm -f out/automatazoo_protomata_bench.txt \
	      out/automatazoo_snort_jquery_bench.txt \
	      out/automatazoo_snort_filemagic_bench.txt \
	      out/automatazoo_snort_lha_bench.txt \
	      $(AZOO_PLOT)
