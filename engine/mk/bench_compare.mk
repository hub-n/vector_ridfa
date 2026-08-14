# ─────────────────────────────────────────────────────────────────────────────
# mk/bench_compare.mk — Java-vs-C++ engine comparison benchmarks
#
# Builds and runs the C++ and Java RI-DFA/DFA recognition benchmarks side by
# side and plots the results (plotting is folded into both run-bench-* targets,
# there is no separate plot step). Sources live in bench_compare/; archived
# sample runs live in bench_compare/results/.
# ─────────────────────────────────────────────────────────────────────────────

BENCH      = bin/bench
BENCH_SRCS = bench_compare/benchmark.cpp

# Java comparison-benchmark paths
BENCH_JAVA_SRC = bench_compare/BenchAbsoluteTime.java
BENCH_JAVA_OUT = bench_compare/out

.PHONY: run-bench-compare run-bench-custom _compile-bench-java clean-bench-compare

$(BENCH): $(BENCH_SRCS) $(COMMON_HDRS)
	@mkdir -p bin
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(BENCH_SRCS) -o $(BENCH) $(LDFLAGS)

# ── Internal: compile Java benchmark (non-fatal if Java absent) ───────────────
_compile-bench-java:
	@mkdir -p $(BENCH_JAVA_OUT)
	@javac -cp $(ARTIFACT_JAR) $(BENCH_JAVA_SRC) -d $(BENCH_JAVA_OUT) 2>/dev/null \
	    && echo "→ Java benchmark compiled" \
	    || echo "WARN: Java compilation skipped (requires Java 19+)"

# Override reps for both benchmark targets below
REP ?= 3

# ── C++ vs Java comparison — always uses the default ((hfj)z)* regex ──────────
# Both engines run with --default / "default" to ignore config.ini bench_regex.
# Output: out/cpp_bench.txt, out/java_bench_abs.txt, out/bench_plot.html
run-bench-compare: $(BENCH) _compile-bench-java
	@mkdir -p out
	@echo "=== C++ comparison benchmark (reps=$(REP), regex=((hfj)z)*) ==="
	@./$(BENCH) --rep $(REP) --default | tee out/cpp_bench.txt
	@echo "→ out/cpp_bench.txt"
	@echo ""
	@echo "=== Java comparison benchmark (reps=$(REP)) ==="
	@java -cp $(ARTIFACT_JAR):$(BENCH_JAVA_OUT) pbsp.BenchAbsoluteTime $(REP) default \
	    || echo "WARN: Java benchmark skipped (requires Java 19+)"
	@python3 bench_compare/plot_bench.py out/cpp_bench.txt out/java_bench_abs.txt out/bench_plot.html
	@echo "→ out/bench_plot.html"

# ── C++ only — uses bench_regex from config.ini (for state-explosion tests) ───
# Java is not run; the plot shows C++ lines only.
# Output: out/cpp_bench.txt, out/bench_plot.html
run-bench-custom: $(BENCH)
	@mkdir -p out
	@echo "=== C++ custom benchmark (reps=$(REP)) ==="
	@./$(BENCH) --rep $(REP) | tee out/cpp_bench.txt
	@echo "→ out/cpp_bench.txt"
	@python3 bench_compare/plot_bench.py out/cpp_bench.txt "" out/bench_plot.html
	@echo "→ out/bench_plot.html"

clean-bench-compare:
	rm -rf $(BENCH_JAVA_OUT)
	rm -f out/cpp_bench.txt out/java_bench_abs.txt out/bench_plot.html
