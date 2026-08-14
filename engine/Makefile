# ─────────────────────────────────────────────────────────────────────────────
# engine/Makefile — top-level build orchestration
#
# User-facing targets, annotated with which reach kernel each one exercises:
# [scalar] = scalar reach path only (binary built without the host vector ISA);
# [vector] = Highway gather kernel (built with -march=native; engages on x86
# AVX2/AVX-512 hosts, falls back to scalar elsewhere); [A/B] runs both and
# compares them. The engine binary itself builds with plain $(CXXFLAGS), hence
# the [scalar] targets; override it (e.g. make CXXFLAGS="-std=c++17 -O2
# -march=native") to give those targets the vector kernel too.
#
#   make construction          — build & visualise DFA + RI-DFA construction
#                                [scalar — no reach phase, construction only]
#   make parallel              — run & visualise CSDPA-DFA / parallel RI-DFA
#                                [scalar]
#   make run-bench-compare     — Java vs C++ engine comparison benchmark + plot
#                                [scalar — kept vector-free so the Java
#                                comparison is like-for-like]
#   make run-bench-custom      — C++-only state-explosion benchmark + plot
#                                [scalar — same deliberately vector-free binary]
#   make run-bench-anmlzoo     — all ANMLZoo benchmarks + combined plot
#                                [A/B — bin/bench_simd runs scalar DFA, scalar
#                                RI-DFA, and vector RI-DFA engines side by side]
#   make run-bench-automatazoo — all AutomataZoo benchmarks + combined plot
#                                [A/B — same engine set as run-bench-anmlzoo]
#   make run-probes            — cache config + per-change improvements
#                                [both: cache-layout probes are deliberately
#                                scalar; the ILP gather sweep is vector]
#   make run-bench-reach-simd  — reach-phase scalar-vs-SIMD A/B across several
#                                real-world benchmarks (isolates the gather kernel)
#                                [A/B]
#   make run-compare-chunk     — single-chunk single-tile scalar-vs-vector A/B
#                                (one 16-path tile, all lanes alive: pure gather)
#                                [A/B]
#   make run-path-decay        — speculative active-paths-per-char demo (tabbed plot)
#                                [scalar — instrumented path counting, no kernel timing]
#   make fetch-benchmarks      — one-time fetch of the third-party benchmark
#                                corpora (ANMLZoo / AutomataZoo, ~55 MB) that
#                                the real-world targets above read; they are not
#                                tracked in this repo (needs network).
#                                See ../benchmarks/README.md
#   make fetch-vectorscan      — one-time no-root bootstrap of the static
#                                Vectorscan (Hyperscan-API) baseline library
#                                into third_party/hs/ (needs network)
#   make run-bench-hyperscan   — serial Hyperscan-class baseline vs parallel
#                                RI-DFA crossover on the real-world benchmarks
#                                [A/B — Hyperscan 1 thread vs RI-DFA thread
#                                sweep with the vector reach kernel]
#
# Layout (see also each subdirectory's own comments):
#   src/              engine core — NFA/DFA/RI-DFA construction, parallel runner
#   viz/              construction & parallel-run visualisations
#   bench_compare/    Java-vs-C++ engine comparison benchmark
#   bench_thirdparty/ third-party automata benchmarks (e.g. ANMLZoo)
#
# Targets are split by concern into included makefiles:
#   mk/engine.mk           construction, parallel run
#   mk/bench_compare.mk    Java-vs-C++ comparison benchmarks (incl. plotting)
#   mk/bench_thirdparty.mk ANMLZoo benchmark suite (incl. plotting)
#   mk/bench_automatazoo.mk AutomataZoo benchmark suite (incl. plotting)
#   mk/bench_cache.mk      transition-table cache-layout A/B probe + ILP sweep
#   mk/bench_simd.mk       reach-phase SIMD vs scalar A/B (Phase 3.5/3.6)
#   mk/bench_chunk.mk      single-chunk single-tile scalar-vs-vector A/B
#   mk/bench_hyperscan.mk  serial Hyperscan-class baseline vs parallel RI-DFA
# ─────────────────────────────────────────────────────────────────────────────

CXX      ?= c++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
LDFLAGS  ?=
INCLUDES  = -Isrc -isystem third_party/highway

TARGET = bin/thompson_nfa
SRCS   = src/main.cpp

COMMON_HDRS = src/nfa.hpp src/simulate.hpp src/powerset.hpp \
              src/ridfa.hpp src/ridfa_simd.hpp src/csdpa.hpp src/ridfa_parallel.hpp

# Link pthreads on Linux; macOS links it automatically
UNAME := $(shell uname)
ifeq ($(UNAME), Linux)
    LDFLAGS += -lpthread
endif

# Java artifact shared by the RI-DFA inspector (engine) and the comparison benchmark
ARTIFACT_JAR = ../artifact/repar.jar

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) $(COMMON_HDRS) src/config.hpp
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(SRCS) -o $(TARGET) $(LDFLAGS)

include mk/engine.mk
include mk/bench_compare.mk
include mk/bench_thirdparty.mk
include mk/bench_automatazoo.mk
include mk/bench_cache.mk
include mk/bench_simd.mk
include mk/bench_chunk.mk
include mk/bench_hyperscan.mk

clean: clean-engine clean-bench-compare clean-bench-thirdparty clean-bench-automatazoo clean-bench-cache clean-bench-simd clean-bench-chunk clean-bench-hyperscan
	rm -rf bin
