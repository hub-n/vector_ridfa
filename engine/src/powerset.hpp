#pragma once
#include "nfa.hpp"
#include "simulate.hpp"
#include <map>
#include <queue>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// ---------------------------------------------------------------------------
// DFA produced by powerset construction
// ---------------------------------------------------------------------------
// Flat transition table: trans[q * 256 + c] = next state index, or -1 (dead).
// Same memory layout as RIDFA::trans (1024-byte row per state, accept flags
// in a separate array), so DFA and RI-DFA runs pay identical lookup costs.

struct DFA {
    int               start = 0;
    std::vector<int>  trans;   // trans[q * 256 + c] = next state, or -1
    std::vector<char> accept;  // accept[q] != 0 iff state q is accepting

    int size() const { return static_cast<int>(accept.size()); }

    int add_state(bool is_accept = false) {
        trans.resize(trans.size() + 256, -1);
        accept.push_back(is_accept ? 1 : 0);
        return size() - 1;
    }
};

// ---------------------------------------------------------------------------
// Powerset (subset) construction: NFA -> DFA
//
// Each DFA state corresponds to a non-empty set of NFA states (reachable
// via epsilon-closure). Transitions are computed for every byte 0-255;
// the existing move() + epsilon_closure() helpers handle wildcard '.'
// expansion automatically, since move() already merges WILDCARD edges into
// every character transition.
// ---------------------------------------------------------------------------
inline DFA powerset_construction(const NFA& nfa) {
    using StateSet = std::set<int>;

    DFA dfa;

    // Map from NFA state set -> DFA state id
    std::map<StateSet, int> state_map;

    auto get_or_create = [&](const StateSet& ss) -> int {
        auto it = state_map.find(ss);
        if (it != state_map.end()) return it->second;
        // A DFA state is accepting iff it contains the NFA's accept state
        int id = dfa.add_state(ss.count(nfa.accept) > 0);
        state_map[ss] = id;
        return id;
    };

    StateSet start_set = epsilon_closure(nfa, {nfa.start});
    dfa.start = get_or_create(start_set);

    std::queue<StateSet> worklist;
    worklist.push(start_set);

    while (!worklist.empty()) {
        StateSet current = worklist.front();
        worklist.pop();
        int current_id = state_map.at(current);

        for (int c = 0; c < 256; ++c) {
            StateSet next = epsilon_closure(
                nfa, move(nfa, current, static_cast<unsigned char>(c)));

            if (next.empty()) continue; // dead transition, leave as -1

            bool is_new = state_map.find(next) == state_map.end();
            int next_id = get_or_create(next);
            dfa.trans[current_id * 256 + c] = next_id;

            if (is_new) worklist.push(next);
        }
    }

    return dfa;
}

// ---------------------------------------------------------------------------
// dfa_run — process text starting from state `start`.
// Returns the destination state index, or -1 if the automaton died.
// One flat-array read per character; the exact counterpart of ridfa_run_idx.
// ---------------------------------------------------------------------------
inline int dfa_run(const DFA& dfa, int start, const std::string& text) {
    int cur = start;
    for (std::size_t i = 0; i < text.size() && cur >= 0; ++i)
        cur = dfa.trans[cur * 256 + static_cast<unsigned char>(text[i])];
    return cur;
}

// ---------------------------------------------------------------------------
// DFA simulation: O(|text|), one table lookup per character
// ---------------------------------------------------------------------------
inline bool dfa_accepts(const DFA& dfa, const std::string& text) {
    const int end = dfa_run(dfa, dfa.start, text);
    return end >= 0 && dfa.accept[end];
}

// ---------------------------------------------------------------------------
// minimize_dfa — classic baseline: trim + Nerode merge of the powerset DFA
//
// Step 1: remove non-productive states (those that cannot reach an accept
//         state); together with the construction's reachability this leaves
//         exactly the states on an accepting path.
// Step 2: Moore partition refinement merges Nerode-equivalent states, with
//         the true accept states (not the all-states-final CA view).
//
// The result is the minimal DFA for L, rebuilt in BFS order from the start
// state. It recognizes the same language and is what the classic CSDPA
// device uses as chunk automaton.
// ---------------------------------------------------------------------------
inline DFA minimize_dfa(const DFA& dfa) {
    const int N = dfa.size();

    // ── Step 1: productive states (backward BFS from accept states) ──────────
    std::vector<std::vector<int>> rev(N);
    for (int q = 0; q < N; ++q)
        for (int c = 0; c < 256; ++c) {
            const int t = dfa.trans[q * 256 + c];
            if (t >= 0) rev[t].push_back(q);
        }
    std::vector<char> prod(N, 0);
    std::queue<int> bfs;
    for (int q = 0; q < N; ++q)
        if (dfa.accept[q]) { prod[q] = 1; bfs.push(q); }
    while (!bfs.empty()) {
        const int q = bfs.front(); bfs.pop();
        for (int p : rev[q])
            if (!prod[p]) { prod[p] = 1; bfs.push(p); }
    }

    if (!prod[dfa.start]) {            // empty language
        DFA out;
        out.add_state(false);
        return out;
    }

    // ── Step 2: Moore refinement (non-productive / missing targets = dead) ───
    std::vector<int> cls(N, -1);
    for (int q = 0; q < N; ++q)
        if (prod[q]) cls[q] = dfa.accept[q] ? 1 : 0;

    int ncls;
    {
        std::set<int> distinct;
        for (int q = 0; q < N; ++q)
            if (prod[q]) distinct.insert(cls[q]);
        ncls = static_cast<int>(distinct.size());
    }

    while (true) {
        std::unordered_map<std::vector<int>, int, IntVecHash> sig_id;
        std::vector<int> next_cls(N, -1);
        std::vector<int> sig(257);
        for (int q = 0; q < N; ++q) {
            if (!prod[q]) continue;
            sig[0] = cls[q];
            for (int c = 0; c < 256; ++c) {
                const int t = dfa.trans[q * 256 + c];
                sig[c + 1] = (t >= 0 && prod[t]) ? cls[t] : -1;
            }
            const auto [it, inserted] =
                sig_id.emplace(sig, static_cast<int>(sig_id.size()));
            next_cls[q] = it->second;
        }
        const int next_ncls = static_cast<int>(sig_id.size());
        cls = std::move(next_cls);
        if (next_ncls == ncls) break;  // partition stable
        ncls = next_ncls;
    }

    // ── Rebuild: one state per class, BFS order from the start class ─────────
    std::vector<int> rep(ncls, -1);
    for (int q = 0; q < N; ++q)
        if (prod[q] && rep[cls[q]] < 0) rep[cls[q]] = q;

    DFA out;
    std::vector<int> cls_to_id(ncls, -1);
    std::queue<int> order;
    cls_to_id[cls[dfa.start]] = out.add_state(dfa.accept[dfa.start] != 0);
    order.push(cls[dfa.start]);
    out.start = 0;

    while (!order.empty()) {
        const int kc  = order.front(); order.pop();
        const int sid = cls_to_id[kc];
        const int q   = rep[kc];
        for (int c = 0; c < 256; ++c) {
            const int t = dfa.trans[q * 256 + c];
            if (t < 0 || !prod[t]) continue;
            const int tc = cls[t];
            if (cls_to_id[tc] < 0) {
                cls_to_id[tc] = out.add_state(dfa.accept[t] != 0);
                order.push(tc);
            }
            out.trans[sid * 256 + c] = cls_to_id[tc];
        }
    }
    return out;
}
