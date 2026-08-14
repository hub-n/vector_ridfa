#pragma once
#include "nfa.hpp"
#include <cstddef>
#include <set>
#include <stack>
#include <vector>

static constexpr int WILDCARD = -2;

// Hash functor for std::vector<int> keys (interned state sets, refinement
// signatures). FNV-style combine; shared by powerset.hpp and ridfa.hpp.
struct IntVecHash {
    std::size_t operator()(const std::vector<int>& v) const {
        std::size_t h = 1469598103934665603ull;
        for (int x : v) {
            h ^= static_cast<std::size_t>(x) + 0x9e3779b97f4a7c15ull
                 + (h << 6) + (h >> 2);
        }
        return h;
    }
};

// Compute the epsilon-closure of a set of states: all states reachable via
// zero or more epsilon transitions from the given set.
static std::set<int> epsilon_closure(const NFA& nfa, const std::set<int>& states) {
    std::set<int> closure = states;
    std::stack<int> work;
    for (int s : states) work.push(s);

    while (!work.empty()) {
        int s = work.top(); work.pop();
        auto it = nfa.states[s].trans.find(EPSILON);
        if (it == nfa.states[s].trans.end()) continue;
        for (int t : it->second) {
            if (closure.insert(t).second)
                work.push(t);
        }
    }
    return closure;
}

// Compute the set of states reachable from `states` by reading character `ch`
// (before taking epsilon transitions).
static std::set<int> move(const NFA& nfa, const std::set<int>& states, unsigned char ch) {
    std::set<int> result;
    for (int s : states) {
        // literal transition on ch
        auto it = nfa.states[s].trans.find(static_cast<int>(ch));
        if (it != nfa.states[s].trans.end())
            for (int t : it->second) result.insert(t);

        // wildcard '.' transition
        auto wit = nfa.states[s].trans.find(WILDCARD);
        if (wit != nfa.states[s].trans.end())
            for (int t : wit->second) result.insert(t);
    }
    return result;
}

// Simulate the NFA on `text` using the standard subset construction at runtime
// (no explicit DFA construction — just track active state sets).
// Returns true iff the NFA accepts the entire string.
inline bool nfa_accepts(const NFA& nfa, const std::string& text) {
    std::set<int> current = epsilon_closure(nfa, {nfa.start});

    for (unsigned char ch : text) {
        std::set<int> after_move = move(nfa, current, ch);
        if (after_move.empty()) return false; // dead
        current = epsilon_closure(nfa, after_move);
    }

    // Accept if any state in current is the accept state
    return current.count(nfa.accept) > 0;
}
