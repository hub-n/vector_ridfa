#pragma once
#include "nfa.hpp"
#include "powerset.hpp"
#include "simulate.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <ostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// Chunk splitting
// ---------------------------------------------------------------------------
// Divides text into c roughly equal pieces. If |text| < c the chunk count is
// reduced so every chunk has at least one character.

inline std::vector<std::string> split_chunks(const std::string& text, int c) {
    int n = static_cast<int>(text.size());
    if (n == 0) return {""};
    c = std::min(c, n);
    std::vector<std::string> chunks;
    chunks.reserve(c);
    int base  = n / c;
    int extra = n % c;
    int pos   = 0;
    for (int i = 0; i < c; ++i) {
        int len = base + (i < extra ? 1 : 0);
        chunks.push_back(text.substr(pos, len));
        pos += len;
    }
    return chunks;
}

// ---------------------------------------------------------------------------
// Automaton transition logging
// ---------------------------------------------------------------------------
// Written once per run so the visualiser can draw the graph.

inline void log_nfa_transitions(const NFA& nfa, std::ostream& out) {
    out << "\n=== NFA ===\n";
    out << "nfa-states = " << nfa.states.size() << "\n";
    out << "nfa-start  = " << nfa.start << "\n";
    out << "nfa-accept = " << nfa.accept << "\n";
    for (const auto& state : nfa.states) {
        for (const auto& [label, targets] : state.trans) {
            std::string lbl;
            if      (label == EPSILON)  lbl = "eps";
            else if (label == WILDCARD) lbl = "dot";
            else lbl = std::string(1, static_cast<char>(label));
            for (int t : targets)
                out << "nfa-edge: " << state.id << " " << lbl << " " << t << "\n";
        }
    }
}

inline void log_dfa_transitions(const DFA& dfa, std::ostream& out) {
    out << "\n=== DFA ===\n";
    out << "dfa-states = " << dfa.size() << "\n";
    out << "dfa-start  = " << dfa.start << "\n";
    // Accept states
    out << "dfa-accept = {";
    for (int q = 0; q < dfa.size(); ++q)
        if (dfa.accept[q]) out << " " << q;
    out << " }\n";
    // Transitions: group chars by target state, then compress into ranges
    for (int q = 0; q < dfa.size(); ++q) {
        std::map<int, std::vector<int>> by_target;
        for (int c = 1; c < 256; ++c) {
            int t = dfa.trans[q * 256 + c];
            if (t != -1) by_target[t].push_back(c);
        }
        for (auto& [target, chars] : by_target) {
            out << "dfa-edge: " << q << " ";
            // Compress consecutive char codes into range notation
            std::string lbl;
            int i = 0, n = static_cast<int>(chars.size());
            while (i < n) {
                int j = i;
                while (j + 1 < n && chars[j + 1] == chars[j] + 1) ++j;
                if (!lbl.empty()) lbl += ',';
                auto fmt = [](int c) -> std::string {
                    return std::isprint(c) && c != ' ' ? std::string(1, (char)c)
                                                       : "\\x" + std::to_string(c);
                };
                if (j - i >= 2) lbl += fmt(chars[i]) + "-" + fmt(chars[j]);
                else { lbl += fmt(chars[i]); if (j > i) lbl += ',' + fmt(chars[j]); }
                i = j + 1;
            }
            out << lbl << " " << target << "\n";
        }
    }
}

// ---------------------------------------------------------------------------
// Logging helpers
// ---------------------------------------------------------------------------

static void log_set(std::ostream& out, const std::set<int>& s) {
    out << "{ ";
    for (int v : s) out << v << " ";
    out << "}";
}

// ---------------------------------------------------------------------------
// DFA chunk automaton mapping  λᵢ : Q_dfa → Q_dfa ∪ {-1}
// ---------------------------------------------------------------------------
// dfa_map[q] = destination DFA state after reading chunk yᵢ from q.
// -1 → dead run.

using DFAChunkMap = std::vector<int>;

inline DFAChunkMap reach_dfa(const DFA& dfa, const std::string& chunk) {
    int Q = dfa.size();
    DFAChunkMap mapping(Q, -1);
    for (int q = 0; q < Q; ++q)
        mapping[q] = dfa_run(dfa, q, chunk);
    return mapping;
}

inline std::set<int> pis_dfa(const DFAChunkMap& map) {
    std::set<int> pis;
    for (int q = 0; q < static_cast<int>(map.size()); ++q)
        if (map[q] != -1) pis.insert(q);
    return pis;
}

// ---------------------------------------------------------------------------
// CSDPA join — DFA variant
// ---------------------------------------------------------------------------

inline bool join_dfa(const DFA& dfa,
                     const std::vector<DFAChunkMap>& maps,
                     const std::vector<std::string>& chunks,
                     std::ostream* log) {
    // --- Chunk 1 ---
    std::set<int> pis1   = pis_dfa(maps[0]);
    int r1 = maps[0][dfa.start];
    std::set<int> plas;
    if (r1 != -1) plas.insert(r1);

    if (log) {
        std::set<int> eff1 = {dfa.start};
        *log << "\n--- join chunk 1  (\"" << chunks[0] << "\") ---\n";
        *log << "  PIS_1      (I_1 = {start})   = "; log_set(*log, eff1);  *log << "\n";
        *log << "  lambda_1   (domain)           = "; log_set(*log, pis1); *log << "\n";
        *log << "  effective  (I_1 ∩ PIS_1)     = "; log_set(*log, eff1);  *log << "\n";
        *log << "  PLAS_1                        = "; log_set(*log, plas);  *log << "\n";
    }

    if (plas.empty()) { if (log) *log << "  -> dead after chunk 1\n"; return false; }

    // --- Chunks 2 … c ---
    for (int i = 1; i < static_cast<int>(maps.size()); ++i) {
        std::set<int> pis_i = pis_dfa(maps[i]);

        std::set<int> effective;
        for (int q : plas)
            if (pis_i.count(q)) effective.insert(q);

        std::set<int> next;
        for (int q : effective) {
            int dest = maps[i][q];
            if (dest != -1) next.insert(dest);
        }

        if (log) {
            *log << "\n--- join chunk " << (i + 1) << "  (\"" << chunks[i] << "\") ---\n";
            *log << "  PIS_" << (i+1) << "      (domain λ_" << (i+1) << ")      = "; log_set(*log, pis_i);    *log << "\n";
            *log << "  incoming   PLAS_" << i << "            = "; log_set(*log, plas);     *log << "\n";
            *log << "  effective  (PLAS ∩ PIS)           = "; log_set(*log, effective); *log << "\n";
            *log << "  PLAS_" << (i+1) << "                        = "; log_set(*log, next);     *log << "\n";
        }

        plas = std::move(next);
        if (plas.empty()) { if (log) *log << "  -> dead after chunk " + std::to_string(i + 1) + "\n"; return false; }
    }

    bool accepted = false;
    for (int q : plas) if (dfa.accept[q]) { accepted = true; break; }

    if (log) {
        std::set<int> accept_states;
        for (int q = 0; q < dfa.size(); ++q)
            if (dfa.accept[q]) accept_states.insert(q);
        *log << "\nDFA accept states = "; log_set(*log, accept_states); *log << "\n";
        *log << "final PLAS        = "; log_set(*log, plas); *log << "\n";
        *log << "result            = " << (accepted ? "ACCEPT" : "REJECT") << "\n";
    }
    return accepted;
}

// ---------------------------------------------------------------------------
// CSDPA top-level — DFA variant
// ---------------------------------------------------------------------------

inline bool csdpa_dfa(const NFA& nfa,
                      const DFA& dfa,
                      const std::string& text,
                      int c,
                      std::ostream* log) {
    auto chunks = split_chunks(text, c);
    int  actual = static_cast<int>(chunks.size());

    if (log) {
        std::set<int> accept_states;
        for (int q = 0; q < dfa.size(); ++q)
            if (dfa.accept[q]) accept_states.insert(q);

        log_nfa_transitions(nfa, *log);
        log_dfa_transitions(dfa, *log);
        *log << "\n=== CSDPA-DFA ===\n";
        *log << "NFA states  |Q_nfa| = " << nfa.states.size() << "\n";
        *log << "DFA states  |Q_dfa| = " << dfa.size() << "\n";
        *log << "DFA start           = " << dfa.start << "\n";
        *log << "DFA accept states   = "; log_set(*log, accept_states); *log << "\n";
        *log << "chunks              = " << actual << "\n";
        *log << "text                = \"" << text << "\"\n\n";
        for (int i = 0; i < actual; ++i)
            *log << "  chunk " << (i + 1) << " = \"" << chunks[i] << "\"\n";
        *log << "\n--- reach phase (all chunk automata run in parallel) ---\n";
    }

    // Reach phase: all CAs run in parallel.
    // CA1 is anchored to the DFA initial state (I_1 = {q0}); a single run,
    // mirroring run_parallel_ridfa's I^RID anchoring of CA1.
    // CA2..N run speculatively from all |Q| states.
    std::vector<DFAChunkMap> maps(actual);
    std::vector<std::thread> workers;
    workers.reserve(actual);
    workers.emplace_back([&]() {
        maps[0].assign(dfa.size(), -1);
        maps[0][dfa.start] = dfa_run(dfa, dfa.start, chunks[0]);
    });
    for (int i = 1; i < actual; ++i)
        workers.emplace_back([&, i]() { maps[i] = reach_dfa(dfa, chunks[i]); });
    for (auto& t : workers) t.join();

    if (log) {
        for (int i = 0; i < actual; ++i) {
            std::set<int> pis = pis_dfa(maps[i]);
            *log << "\nCA" << (i + 1) << "  chunk = \"" << chunks[i] << "\"\n";
            *log << "  PIS_" << (i+1) << " (domain of lambda_" << (i+1) << ") = ";
            log_set(*log, pis); *log << "\n";
            if (i == 0)
                *log << "  lambda_1 (anchored to start, 1 run):\n";
            else
                *log << "  lambda_" << (i+1) << " mapping:\n";
            for (int q = 0; q < static_cast<int>(maps[i].size()); ++q) {
                if (maps[i][q] == -1) continue;
                *log << "    " << q << " -> " << maps[i][q] << "\n";
            }
        }
        *log << "\n--- join phase (serial) ---\n";
    }

    return join_dfa(dfa, maps, chunks, log);
}
