# ─────────────────────────────────────────────────────────────────────────────
# mk/engine.mk — engine-itself targets
#
# RI-DFA / DFA construction & visualisation, and parallel execution.
# ─────────────────────────────────────────────────────────────────────────────

# Read construction_regex from config.ini at make-time (single line: CRLF breaks \ continuations)
CFG_REGEX := $(shell sed -n 's/^[[:space:]]*construction_regex[[:space:]]*=[[:space:]]*//p' config.ini | head -1 | tr -d '\r')

.PHONY: construction parallel clean-engine

# ── DFA + RI-DFA automaton construction (both in one toggleable HTML)
construction: all
	@echo "Building construction visualization for '$(CFG_REGEX)'..."
	@python3 viz/visualize_full_powerset.py "$(CFG_REGEX)" out/construction.html >/dev/null 2>&1
	@echo "→ out/construction.html"

# ── CSDPA-DFA + Parallel RI-DFA processing (both in one toggleable HTML)
parallel: all
	@echo "Running CSDPA-DFA..."
	@./$(TARGET) --csdpa-dfa   --output out/parallel-dfa.log   --html out/parallel-dfa.html   config.ini \
	 >/dev/null 2>&1; echo "  $$( grep '^result' out/parallel-dfa.log | tail -1 )"
	@echo "Running Parallel RI-DFA..."
	@./$(TARGET) --csdpa-ridfa --output out/parallel-ridfa.log --html out/parallel-ridfa.html config.ini \
	 >/dev/null 2>&1; echo "  $$( grep '^result' out/parallel-ridfa.log | tail -1 )"
	@python3 viz/merge_compare.py out/parallel-dfa.html out/parallel-ridfa.html out/parallel.html >/dev/null 2>&1
	@rm -f out/parallel-dfa.html out/parallel-ridfa.html
	@echo "→ out/parallel.html"

clean-engine:
	rm -f out/parallel-dfa.log  out/parallel-dfa.html \
	      out/parallel-ridfa.log out/parallel-ridfa.html \
	      out/parallel.html out/construction.html
