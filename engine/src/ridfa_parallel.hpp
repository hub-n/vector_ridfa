#pragma once
#include "csdpa.hpp"
#include "ridfa.hpp"
#include "ridfa_simd.hpp"
#include <algorithm>
#include <ostream>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ---------------------------------------------------------------------------
// RI-DFA parallel operation
// ---------------------------------------------------------------------------
// Logging helpers for group-states (identified by their index; -1 = dead/∅)
// ---------------------------------------------------------------------------

static void log_gs(std::ostream& out, const RIDFA& ridfa, int idx) {
    out << "{";
    if (idx >= 0) {
        bool first = true;
        for (int q : ridfa.members[idx]) {
            if (!first) out << ",";
            out << q;
            first = false;
        }
    }
    out << "}";
}

static void log_gs_set(std::ostream& out, const RIDFA& ridfa, const std::set<int>& s) {
    out << "{ ";
    for (int idx : s) { log_gs(out, ridfa, idx); out << " "; }
    out << "}";
}

// ---------------------------------------------------------------------------
// RI-DFA graph logging  (for visualize_log.py)
// ---------------------------------------------------------------------------

inline void log_ridfa_graph(const RIDFA& ridfa, const NFA& nfa, std::ostream& out) {
    out << "\n=== RIDFA-GRAPH ===\n";
    out << "ridfa-accept-nfa = " << nfa.accept << "\n";

    // State labels: index → group-state set notation
    for (int i = 0; i < ridfa.size(); ++i) {
        out << "ridfa-label: " << i << " ";
        log_gs(out, ridfa, i);
        out << "\n";
    }

    // I^Bmin initial states: the precomputed speculative seed set (all unique
    // I^B when un-minimized, representatives only after delegation).
    for (int idx : ridfa.ib_min)
        out << "ridfa-init: " << idx << "\n";

    // Delegation map (if minimized)
    for (int q = 0; q < ridfa.n; ++q)
        if (!ridfa.delegate.empty() && ridfa.delegate[q] != q)
            out << "ridfa-delegate: " << q << " -> " << ridfa.delegate[q] << "\n";

    // I^RID = ε-closure({q₀}) — the entry used in the join phase
    out << "ridfa-i-rid: " << ridfa.initial_idx[nfa.start] << "\n";

    // Transitions, sorted for deterministic output — read from flat trans[] array
    std::vector<std::tuple<int, char, int>> edges;
    for (int si = 0; si < ridfa.size(); ++si)
        for (int c = 0; c < 256; ++c) {
            const int ti = ridfa.trans[static_cast<std::size_t>(si) * 256 + c];
            if (ti >= 0)
                edges.emplace_back(si, static_cast<char>(c), ti);
        }
    std::sort(edges.begin(), edges.end());
    for (const auto& [f, a, t] : edges)
        out << "ridfa-edge: " << f << " " << a << " " << t << "\n";
}

// ---------------------------------------------------------------------------
// RI-DFA chunk mapping  λᵢ : I^B → P∪{∅}
// For every unique I^B initial state index, run the RI-DFA on the chunk.
// Keys and values are state indices; value -1 = dead run.
// ---------------------------------------------------------------------------

using RIDFAChunkMap = std::unordered_map<int, int>;

// Characters between merge checkpoints of the scalar reach path (the vector
// kernel's equivalent cadence is COMPACT_INTERVAL). Convergence is permanent in
// a deterministic automaton, so checking only at checkpoint boundaries still
// catches every merge — at most one interval of duplicated work per pair.
constexpr int RIDFA_MERGE_INTERVAL = 64;

inline RIDFAChunkMap reach_ridfa_scalar(const RIDFA& ridfa, const std::string& chunk) {
    // The speculative seed set I^Bmin is precomputed once (ridfa.ib_min). All
    // seeds advance in synchronized RIDFA_MERGE_INTERVAL-character phases; at
    // each phase boundary dead paths are dropped and paths that converged to
    // the same state are merged (identical futures — one representative runs
    // on for all of them, the rest record a parent link and stop costing a
    // table lookup per character). Under .*R.* wrapping most seeds collapse
    // into the same searching state within a few characters, so the per-chunk
    // work decays from |I^Bmin| paths toward a single path.
    const std::vector<int>& seeds = ridfa.ib_min;
    const int V = static_cast<int>(seeds.size());
    const int L = static_cast<int>(chunk.size());
    RIDFAChunkMap mapping;
    mapping.reserve(seeds.size());
    if (V == 0) return mapping;

    // Active paths (state[i], pid[i]), the merge forest parent[pid], and the
    // per-checkpoint state → representative-pid table (reset after each pass).
    std::vector<int> state(seeds), pid(V), parent(V), out(V, -1);
    for (int i = 0; i < V; ++i) pid[i] = parent[i] = i;
    std::vector<int> rep_pid(static_cast<std::size_t>(ridfa.size()), -1);

    int n = V, pos = 0;
    while (pos < L && n > 0) {
        const int hi = (pos + RIDFA_MERGE_INTERVAL < L) ? pos + RIDFA_MERGE_INTERVAL : L;
        int w = 0;
        for (int i = 0; i < n; ++i) {
            const int e = ridfa_run_idx(ridfa, state[i], chunk, pos, hi);
            if (e < 0) continue;                                  // dead: drop
            const int r = rep_pid[e];
            if (r >= 0) { parent[pid[i]] = r; continue; }         // converged: merge
            rep_pid[e] = pid[i];
            state[w] = e; pid[w] = pid[i]; ++w;
        }
        for (int j = 0; j < w; ++j) rep_pid[state[j]] = -1;
        n = w; pos = hi;
    }

    for (int i = 0; i < n; ++i) out[pid[i]] = state[i];   // surviving paths
    // Merged paths inherit their representative's outcome (walk to the forest
    // root; roots are final — either a survivor's end state or -1 = dead).
    for (int v = 0; v < V; ++v) {
        int r = v;
        while (parent[r] != r) r = parent[r];
        mapping[seeds[v]] = out[r];
    }
    return mapping;
}

// reach_ridfa — dispatches to the Highway multi-tile gather kernel when this
// build's vector target + CPU support it (and the sink table exists), else the
// scalar path. Both produce the identical start_idx → end_idx map.
inline RIDFAChunkMap reach_ridfa(const RIDFA& ridfa, const std::string& chunk) {
    if (ridfa_simd::use_simd() && !ridfa.trans_sink.empty())
        return ridfa_simd::reach_ridfa_simd(ridfa, chunk);
    return reach_ridfa_scalar(ridfa, chunk);
}

// ---------------------------------------------------------------------------
// Interface function  if: 2^P → 2^{I^B}
//
//   if(S) = ∪_{p ∈ S} { ε-closure({q}) | q ∈ p }
//         = { initial_idx[q] | ∃p ∈ S, q ∈ members[p] }
//
// Maps the PLAS of chunk i (a set of group-state indices) to the PIS of chunk
// i+1 (a subset of I^B), by extracting every NFA state q that appears in any
// group-state of S and returning the index of its ε-closure {q} ∈ I^B.
// ---------------------------------------------------------------------------

inline std::set<int> interface_fn(const std::set<int>& plas, const RIDFA& ridfa) {
    std::set<int> result;
    for (int p : plas)
        for (int q : ridfa.members[p])
            // init_min[q] already routes q through its representative's I^Bmin
            // entry (identity when un-minimized), so no delegate[] branch here.
            result.insert(ridfa.init_min[q]);
    return result;
}

// ---------------------------------------------------------------------------
// Join phase for RI-DFA parallel operation
//
// Step 1:  PIS₁ = I^RID = { ε-closure({q₀}) }
//          PLAS₁ = { λ₁(p) | p ∈ PIS₁, λ₁(p) ≠ ∅ }
//
// Step i≥2: PIS_i = if(PLAS_{i-1})
//            PLAS_i = { λᵢ(p) | p ∈ PIS_i, λᵢ(p) ≠ ∅ }
//
// Accept iff any p ∈ PLAS_final satisfies p ∩ {nfa.accept} ≠ ∅
// (F^RID = { p ∈ P | p ∩ F ≠ ∅ }, i.e. ridfa.accepting[p])
// ---------------------------------------------------------------------------

inline bool join_ridfa(const NFA& nfa,
                       const RIDFA& ridfa,
                       const std::vector<RIDFAChunkMap>& maps,
                       const std::vector<std::string>& chunks,
                       std::ostream* log) {
    // I^RID = ε-closure({q₀})
    const int i_rid = ridfa.initial_idx[nfa.start];

    // --- Chunk 1 (anchored to I^RID) ---
    const auto it1 = maps[0].find(i_rid);
    const int  r1  = (it1 != maps[0].end()) ? it1->second : -1;

    std::set<int> plas;
    if (r1 >= 0) plas.insert(r1);

    if (log) {
        *log << "\n--- join chunk 1  (\"" << chunks[0] << "\") ---\n";
        *log << "  I^RID = e-closure({" << nfa.start << "})   = ";
        log_gs(*log, ridfa, i_rid); *log << "\n";
        *log << "  PIS_1 = I^RID                = { ";
        log_gs(*log, ridfa, i_rid); *log << " }\n";
        *log << "  lambda_1(";
        log_gs(*log, ridfa, i_rid);
        *log << ")               = "; log_gs(*log, ridfa, r1); *log << "\n";
        *log << "  PLAS_1                       = "; log_gs_set(*log, ridfa, plas); *log << "\n";
    }

    if (plas.empty()) {
        if (log) *log << "  -> dead after chunk 1\n";
        return false;
    }

    // --- Chunks 2 … c ---
    for (int i = 1; i < static_cast<int>(maps.size()); ++i) {
        // PIS_i = domain(λᵢ) = { p ∈ I^B | λᵢ(p) ≠ ∅ }
        std::set<int> pis_domain;
        for (const auto& [p, res] : maps[i])
            if (res >= 0) pis_domain.insert(p);

        // if(PLAS_{i-1})
        std::set<int> if_plas = interface_fn(plas, ridfa);

        // Effective = if(PLAS_{i-1}) ∩ PIS_i  — states passed to λᵢ
        std::set<int> effective;
        for (int p : if_plas)
            if (pis_domain.count(p)) effective.insert(p);

        // PLAS_i = { λᵢ(p) | p ∈ effective }
        std::set<int> next;
        for (int p : effective) {
            const auto it = maps[i].find(p);
            if (it != maps[i].end() && it->second >= 0)
                next.insert(it->second);
        }

        if (log) {
            *log << "\n--- join chunk " << (i + 1) << "  (\"" << chunks[i] << "\") ---\n";
            *log << "  PIS_" << (i+1) << " (domain lambda_" << (i+1) << ")  = ";
            log_gs_set(*log, ridfa, pis_domain); *log << "\n";
            *log << "  incoming PLAS_" << i << "            = ";
            log_gs_set(*log, ridfa, plas); *log << "\n";
            *log << "  if(PLAS_" << i << ")                  = ";
            log_gs_set(*log, ridfa, if_plas); *log << "\n";
            *log << "  if(PLAS_" << i << ") cap PIS_" << (i+1) << "      = ";
            log_gs_set(*log, ridfa, effective); *log << "\n";
            *log << "  PLAS_" << (i+1) << "                     = ";
            log_gs_set(*log, ridfa, next); *log << "\n";
        }

        plas = std::move(next);
        if (plas.empty()) {
            if (log) *log << "  -> dead after chunk " << (i + 1) << "\n";
            return false;
        }
    }

    // Acceptance: F^RID = { p | p ∩ {nfa.accept} ≠ ∅ }
    bool accepted = false;
    for (int p : plas)
        if (ridfa.accepting[p]) { accepted = true; break; }

    if (log) {
        *log << "\nF^RID = group-states containing NFA accept state " << nfa.accept << "\n";
        *log << "final PLAS   = "; log_gs_set(*log, ridfa, plas); *log << "\n";
        *log << "result       = " << (accepted ? "ACCEPT" : "REJECT") << "\n";
    }
    return accepted;
}

// ---------------------------------------------------------------------------
// Parallel RI-DFA top-level
// ---------------------------------------------------------------------------

inline bool run_parallel_ridfa(const NFA&         nfa,
                        const RIDFA&        ridfa,
                        const std::string&  text,
                        int                 c,
                        std::ostream*       log) {
    auto chunks = split_chunks(text, c);
    int  actual = static_cast<int>(chunks.size());

    if (log) {
        log_nfa_transitions(nfa, *log);
        log_ridfa_graph(ridfa, nfa, *log);
        *log << "\n=== CSDPA-RIDFA ===\n";
        *log << "NFA states  |Q_N|   = " << nfa.states.size() << "\n";
        *log << "RIDFA states |P|    = " << ridfa.size() << "\n";
        *log << "NFA start           = " << nfa.start << "\n";
        *log << "NFA accept          = " << nfa.accept << "\n";
        *log << "I^RID               = e-closure({" << nfa.start << "}) = ";
        log_gs(*log, ridfa, ridfa.initial_idx[nfa.start]); *log << "\n";
        std::unordered_set<int> unique_ib(ridfa.initial_idx.begin(), ridfa.initial_idx.end());
        *log << "|I^B| (unique)      = " << unique_ib.size() << "\n";
        if (!ridfa.delegate.empty())
            *log << "|I^Bmin| (after delegation) = " << ridfa.ib_min.size() << "\n";
        *log << "chunks              = " << actual << "\n";
        *log << "text                = \"" << text << "\"\n\n";
        for (int i = 0; i < actual; ++i)
            *log << "  chunk " << (i + 1) << " = \"" << chunks[i] << "\"\n";
        *log << "\n--- reach phase (all chunk automata run in parallel) ---\n";
    }

    // Reach phase: all CAs run in parallel.
    // CA1 is anchored to I^RID (only one starting group-state is needed).
    // CA2..N run speculatively from the full I^B set.
    const int i_rid_idx = ridfa.initial_idx[nfa.start];
    std::vector<RIDFAChunkMap> maps(actual);
    std::vector<std::thread>   workers;
    workers.reserve(actual);
    // CA1 — only I^RID; fast array-based run
    workers.emplace_back([&, i_rid_idx]() {
        maps[0][i_rid_idx] = ridfa_run_idx(ridfa, i_rid_idx, chunks[0]);
    });
    // CA2..N — full I^B
    for (int i = 1; i < actual; ++i)
        workers.emplace_back([&, i]() { maps[i] = reach_ridfa(ridfa, chunks[i]); });
    for (auto& t : workers) t.join();

    if (log) {
        for (int i = 0; i < actual; ++i) {
            *log << "\nCA" << (i + 1) << "  chunk = \"" << chunks[i] << "\"\n";
            if (i == 0) {
                *log << "  lambda_1 (I^RID only, 1 entry):\n";
            } else {
                *log << "  lambda_" << (i + 1) << " (" << maps[i].size() << " I^B entries):\n";
            }
            // Print in consistent order (sort by start state index)
            std::vector<std::pair<int, int>> entries(maps[i].begin(), maps[i].end());
            std::sort(entries.begin(), entries.end());
            for (const auto& [from, to] : entries) {
                *log << "    "; log_gs(*log, ridfa, from);
                *log << " -> "; log_gs(*log, ridfa, to); *log << "\n";
            }
        }
        *log << "\n--- join phase (serial) ---\n";
    }

    return join_ridfa(nfa, ridfa, maps, chunks, log);
}
