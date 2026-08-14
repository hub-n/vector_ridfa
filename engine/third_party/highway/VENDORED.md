# Vendored: google/highway (headers only)

- Source: https://github.com/google/highway
- Version: 1.4.0 (tag), commit 2607d3b5b0113992fe84d3848859eae13b3b52c1
- Contents: `LICENSE` + `hwy/**/*.h` (tests excluded). Headers only — the engine
  uses Highway **static dispatch** (the vector target is fixed by the compile
  flags, e.g. `-march=native`), which needs no compiled `libhwy`.
- Used by: `src/ridfa_simd.hpp` (RI-DFA reach-phase gather kernel).
- To update: check out the new tag, re-copy `LICENSE` and the `hwy/` headers,
  and bump this file.
