#pragma once
#include "nfa.hpp"
#include "simulate.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <numeric>
#include <ostream>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
// RI-DFA  B = (P, Σ, δ^B, I^B, F^B).
//
//   I^B  = { ε-closure({q}) | q ∈ Q_N }     one per NFA state (may have
//                                             duplicates for identical closures)
//   F^B  = P                                 all group-states are final
//   δ^B  = ε-closure(move(·, a))             standard powerset transition
//
// Group-states (sets of NFA states) are interned to dense integer indices;
// members[i] holds the sorted NFA states of group-state i. No fixed-width
// bitmask is used, so |Q_N| is unbounded. The reach-phase hot loop operates
// on int indices over the flat trans[] table, independent of |Q_N|.
// ─────────────────────────────────────────────────────────────────────────────
struct RIDFA {
    int                        n = 0;  // NFA state count
    std::vector<unsigned char> sigma;  // alphabet Σ (wildcard expands to all bytes)

    // members[i] = sorted NFA states of group-state i, in BFS discovery order.
    std::vector<std::vector<int>> members;

    // accepting[i] != 0 iff group-state i contains the NFA accept state
    // (the F^RID test of the join phase).
    std::vector<char> accepting;

    // initial_idx[q] = index of ε-closure({q}) in members[].  I^B as indices.
    std::vector<int> initial_idx;

    // Flat transition table: trans[i * 256 + c] = next state index, or -1 (dead).
    // Row-major (state-major): one 256-wide row per group-state. Used during
    // construction, minimization, and logging.
    std::vector<int> trans;

    // Alphabet compression. The hot-path symbol-major table (trans_sm) carries
    // one column per *symbol class* rather than one per byte value. Recognized
    // bytes (those in sigma) take dense classes 0..|Σ|-1; every unrecognized
    // byte maps to a single shared dead class whose column is entirely DEAD. So
    // a byte not in the regex's alphabet still costs exactly one indexed load —
    // into one shared all-DEAD column — instead of one of up to 254 distinct
    // dead columns, and the table shrinks from 256·P to n_classes·P entries.
    //   sym_class[b] = trans_sm column for byte b  (the compressed symbol index)
    //   n_classes    = number of columns = trans_sm's stride dimension
    // With a wildcard present |Σ| == 256, sym_class is the identity, n_classes
    // == 256, and no compression occurs (the dead class is unused).
    int                          n_classes = 0;
    std::array<std::uint8_t, 256> sym_class{};

    // Symbol-major transpose of trans, for cache-friendly multi-path runs:
    //   trans_sm[sym_class[byte] * P + i] = next state of (state i, byte), or DEAD.
    // For a fixed byte, all states' next-state entries form one contiguous
    // P-long column, so the many speculative paths of a chunk (which all read
    // the SAME byte and table, differing only in state i) gather from a single
    // small column instead of P scattered 256-wide rows. Built once by
    // build_ridfa() after the reachable-state set is final; P == size().
    //
    // Entries are uint16_t: half the footprint of int32 (and twice the states
    // per cache line), which doubles intra-line sharing for a future SIMD
    // gather. Requires P <= 65535 (the DEAD sentinel reserves 0xFFFF); enforced
    // in build_ridfa(). The scalar read here is portable — no SIMD/AVX-512.
    static constexpr std::uint16_t DEAD = 0xFFFF;  // dead-transition sentinel
    std::vector<std::uint16_t> trans_sm;

    // Sink-augmented symbol-major table for the branchless SIMD gather reach
    // path (see ridfa_simd.hpp): one extra self-looping SINK row so dead lanes
    // stay in-bounds without masking. Built by build_ridfa (via
    // build_sink_symbol_major) and shared read-only across reach-phase threads.
    std::vector<std::uint16_t> trans_sink;  // n_classes * (P+1) uint16 (+guard)
    int sink_stride = 0;                     // column stride = P + 1
    int sink_idx    = 0;                     // SINK state index = P

    // Nerode initial-state minimization (set by minimize_ridfa_initial).
    // delegate[q] = representative NFA state index for NFA state q.
    //   delegate[q] == q  →  q is a representative; its closure stays in I^Bmin.
    //   delegate[q] != q  →  q is delegated; use initial_idx[delegate[q]] instead.
    // Empty = no minimization applied (NME mode, full I^B used).
    std::vector<int> delegate;

    // Derived seed maps, precomputed once and valid in BOTH modes (NME and
    // minimized) so the runtime never has to branch on delegate.empty():
    //   init_min[q] = initial_idx[delegate[q]]  — the I^Bmin entry NFA state q
    //                 routes to (identity when un-minimized). The interface
    //                 function reads this directly instead of the delegate[]
    //                 double-indirection.
    //   ib_min      = the deduplicated speculative seed set I^Bmin (the unique
    //                 representative initial indices), in first-seen order. The
    //                 reach phase iterates this directly, so it is no longer
    //                 rebuilt on every chunk.
    // build_ridfa() fills both with the un-minimized I^B; minimize_ridfa_initial
    // overwrites them with the reduced interface (see recompute_seed_maps).
    std::vector<int> init_min;
    std::vector<int> ib_min;

    int size() const { return static_cast<int>(members.size()); }
};

// ─────────────────────────────────────────────────────────────────────────────
// recompute_seed_maps — (re)derive init_min[] and ib_min[] from initial_idx[]
// and the current delegate[] map. Called once by build_ridfa (delegate empty →
// identity / full I^B) and again by minimize_ridfa_initial after delegation.
// ─────────────────────────────────────────────────────────────────────────────
inline void recompute_seed_maps(RIDFA& ridfa) {
    const int n = ridfa.n;
    ridfa.init_min.resize(static_cast<std::size_t>(n));
    for (int q = 0; q < n; ++q) {
        const int rep = ridfa.delegate.empty() ? q : ridfa.delegate[q];
        ridfa.init_min[q] = ridfa.initial_idx[rep];
    }
    ridfa.ib_min.clear();
    std::unordered_set<int> seen;
    for (int q = 0; q < n; ++q) {
        if (!ridfa.delegate.empty() && ridfa.delegate[q] != q) continue;  // reps only
        const int idx = ridfa.initial_idx[q];
        if (seen.insert(idx).second) ridfa.ib_min.push_back(idx);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// build_ridfa — incremental construction
//
// Pseudocode:
//   P  := { ε-closure({q}) | q ∈ Q_N }   δ^B := ∅
//   OUTER: foreach p ∈ P do
//     INNER: foreach a ∈ Σ do
//       p' := ε-closure(move(p, a))
//       if p' ≠ ∅ then
//         if p' ∉ P then P := P ∪ {p'}
//         δ^B := δ^B ∪ { p →a→ p' }
//
// Writes human-readable progress to `log`.
// ─────────────────────────────────────────────────────────────────────────────
// Forward declaration: build_ridfa populates the sink table via this (defined
// after ridfa_run_idx, below).
inline std::vector<std::uint16_t>
build_sink_symbol_major(const RIDFA& ridfa, int* stride, int* sink);

inline RIDFA build_ridfa(const NFA& nfa, std::ostream* log = nullptr) {
    auto emit = [&](const std::string& s) { if (log) *log << s; };
    const int n = static_cast<int>(nfa.states.size());

    RIDFA ridfa;
    ridfa.n = n;

    // ── Collect Σ. A wildcard edge fires on every byte (see move()), so the
    //    presence of any '.' expands Σ to all 256 byte values to stay
    //    consistent with the DFA's powerset construction.
    {
        std::vector<char> seen(256, 0);
        bool wild = false;
        for (const auto& st : nfa.states)
            for (const auto& [c, _] : st.trans) {
                if      (c == EPSILON)  continue;
                else if (c == WILDCARD) wild = true;
                else                    seen[static_cast<unsigned char>(c)] = 1;
            }
        for (int c = 0; c < 256; ++c)
            if (wild || seen[c])
                ridfa.sigma.push_back(static_cast<unsigned char>(c));
    }

    // ── Alphabet compression map: recognized bytes → dense classes [0,|Σ|);
    //    all other bytes → one shared dead class. Lets trans_sm carry n_classes
    //    columns instead of 256 (see RIDFA::trans_sm). When |Σ| == 256 (wildcard)
    //    this is the identity map and the dead class is unused.
    {
        const int sz = static_cast<int>(ridfa.sigma.size());
        const int dead_class = (sz < 256) ? sz : 0;  // unused when sz == 256
        ridfa.n_classes = (sz < 256) ? sz + 1 : 256;
        ridfa.sym_class.fill(static_cast<std::uint8_t>(dead_class));
        for (int k = 0; k < sz; ++k)
            ridfa.sym_class[ridfa.sigma[k]] = static_cast<std::uint8_t>(k);
    }

    emit("[RI-DFA] Building — NFA states: " + std::to_string(n) +
         "  Σ: " + std::to_string(ridfa.sigma.size()) + " symbols\n");

    // ── Intern table: canonical sorted member vector → state index ───────────
    std::unordered_map<std::vector<int>, int, IntVecHash> idx_of;
    auto intern = [&](std::vector<int>&& m) -> int {
        auto it = idx_of.find(m);
        if (it != idx_of.end()) return it->second;
        const int id = ridfa.size();
        ridfa.accepting.push_back(
            std::binary_search(m.begin(), m.end(), nfa.accept) ? 1 : 0);
        idx_of.emplace(m, id);
        ridfa.members.push_back(std::move(m));
        ridfa.trans.resize(ridfa.trans.size() + 256, -1);
        return id;
    };

    // ── Scratch-buffer subset operations (no per-call std::set) ──────────────
    // mark[] is cleared after each use by walking the produced vector.
    std::vector<char> mark(n, 0);

    // ε-closure of the marked states already in `res`, then canonical sort.
    auto close_and_sort = [&](std::vector<int>& res) {
        for (std::size_t i = 0; i < res.size(); ++i) {
            const auto it = nfa.states[res[i]].trans.find(EPSILON);
            if (it == nfa.states[res[i]].trans.end()) continue;
            for (int t : it->second)
                if (!mark[t]) { mark[t] = 1; res.push_back(t); }
        }
        for (int s : res) mark[s] = 0;
        std::sort(res.begin(), res.end());
    };

    // δ^B(p, a) = ε-closure(move(p, a)) as a canonical sorted vector.
    auto delta = [&](const std::vector<int>& src, unsigned char a) {
        std::vector<int> res;
        for (int s : src) {
            const auto add = [&](int label) {
                const auto it = nfa.states[s].trans.find(label);
                if (it == nfa.states[s].trans.end()) return;
                for (int t : it->second)
                    if (!mark[t]) { mark[t] = 1; res.push_back(t); }
            };
            add(static_cast<int>(a));
            add(WILDCARD);
        }
        close_and_sort(res);
        return res;
    };

    // ── Initialise P with I^B = { ε-closure({q}) } ────────────────────────────
    ridfa.initial_idx.resize(n);
    for (int q = 0; q < n; ++q) {
        std::vector<int> m{q};
        mark[q] = 1;
        close_and_sort(m);
        ridfa.initial_idx[q] = intern(std::move(m));
    }
    emit("[RI-DFA] |I^B| (unique): " + std::to_string(ridfa.size()) +
         "  (= " + std::to_string(n) + " NFA states, e-closures may overlap)\n");

    // ── Expand reachable group-states. States are only appended, so a plain
    //    index scan over members[] is the BFS worklist.
    std::size_t ntrans = 0;
    for (int i = 0; i < ridfa.size(); ++i) {
        // Copy: intern() may reallocate members[] while expanding state i.
        const std::vector<int> p = ridfa.members[i];
        for (unsigned char a : ridfa.sigma) {
            std::vector<int> dest = delta(p, a);
            if (dest.empty()) continue;
            const int j = intern(std::move(dest));
            ridfa.trans[static_cast<std::size_t>(i) * 256 + a] = j;
            ++ntrans;
        }
    }

    if (log)
        *log << "[RI-DFA] |P| (group-states): " << ridfa.size()
             << "  |delta^B| transitions: " << ntrans << "\n";

    // ── Symbol-major, alphabet-compressed transpose:
    //      trans_sm[sym_class[a] * P + i] = trans[i * 256 + a]  for a ∈ Σ.
    //    Built once now that P is final, so the hot reach loop (every path
    //    reads the same byte from the same column) is cache-friendly. Stored as
    //    uint16_t; dead (-1) becomes the DEAD sentinel, and the shared dead-class
    //    column is left fully DEAD by the initial fill (handles every byte ∉ Σ).
    {
        const int P = ridfa.size();
        if (P > static_cast<int>(RIDFA::DEAD))  // 0..P-1 must not collide with 0xFFFF
            throw std::runtime_error(
                "RI-DFA has " + std::to_string(P) +
                " group-states, exceeding the uint16 transition-table limit (65535)");
        ridfa.trans_sm.assign(
            static_cast<std::size_t>(ridfa.n_classes) * P, RIDFA::DEAD);
        for (int i = 0; i < P; ++i) {
            const std::size_t row = static_cast<std::size_t>(i) * 256;
            for (std::size_t k = 0; k < ridfa.sigma.size(); ++k) {
                const int nxt = ridfa.trans[row + ridfa.sigma[k]];
                if (nxt >= 0)
                    ridfa.trans_sm[k * P + i] = static_cast<std::uint16_t>(nxt);
            }
        }
    }

    // Sink-augmented variant for the SIMD gather reach path (Phase 3); built
    // once here and shared read-only by all reach-phase threads.
    ridfa.trans_sink =
        build_sink_symbol_major(ridfa, &ridfa.sink_stride, &ridfa.sink_idx);

    // Seed maps for the un-minimized interface (delegate is still empty here, so
    // init_min is the identity and ib_min is the full unique I^B). Overwritten by
    // minimize_ridfa_initial if the caller minimizes.
    recompute_seed_maps(ridfa);

    return ridfa;
}

// ─────────────────────────────────────────────────────────────────────────────
// minimize_ridfa_initial — Nerode-based reduction of the initial-state interface
//
// Computes the Nerode (language-equivalence) classes of all RI-DFA states by
// Moore partition refinement over P ∪ {dead} — O(rounds × |P| × |Σ|) instead
// of the quadratic table-filling, so it scales to large automata — then
// restricts the effect to the initial states: among equivalent initial states,
// one becomes the representative and the rest delegate to it.
//
// After this call:
//   - initial states in I^Bmin = { initial_idx[q] | delegate[q] == q }
//   - the interface function routes every delegated NFA state q through
//     initial_idx[delegate[q]] instead of initial_idx[q]
// ─────────────────────────────────────────────────────────────────────────────
inline void minimize_ridfa_initial(RIDFA& ridfa, std::ostream* log = nullptr) {
    const int N = ridfa.size();
    if (N == 0 || ridfa.n == 0) return;

    // States 0..N-1 are P; N is the dead state (refined like any other state,
    // so live states with empty language merge with each other and with dead).
    const int DEAD = N;

    std::vector<int> cls(static_cast<std::size_t>(N) + 1);
    for (int i = 0; i < N; ++i) cls[i] = ridfa.accepting[i] ? 1 : 0;
    cls[DEAD] = 0;

    int ncls;
    {
        std::set<int> distinct(cls.begin(), cls.end());
        ncls = static_cast<int>(distinct.size());
    }

    const std::size_t siglen = ridfa.sigma.size() + 1;
    while (true) {
        std::unordered_map<std::vector<int>, int, IntVecHash> sig_id;
        std::vector<int> next_cls(static_cast<std::size_t>(N) + 1);
        std::vector<int> sig(siglen);
        for (int i = 0; i <= N; ++i) {
            sig[0] = cls[i];
            for (std::size_t a = 0; a < ridfa.sigma.size(); ++a) {
                int t = DEAD;
                if (i != DEAD) {
                    const int r =
                        ridfa.trans[static_cast<std::size_t>(i) * 256 + ridfa.sigma[a]];
                    if (r >= 0) t = r;
                }
                sig[a + 1] = cls[t];
            }
            const auto [it, inserted] =
                sig_id.emplace(sig, static_cast<int>(sig_id.size()));
            next_cls[i] = it->second;
        }
        const int next_ncls = static_cast<int>(sig_id.size());
        cls = std::move(next_cls);
        if (next_ncls == ncls) break;  // partition stable
        ncls = next_ncls;
    }

    // ── Delegation: for each pair of Nerode-equivalent initial states, the
    //    higher-indexed NFA state delegates to the lower-indexed one's rep ─────
    ridfa.delegate.resize(static_cast<std::size_t>(ridfa.n));
    std::iota(ridfa.delegate.begin(), ridfa.delegate.end(), 0);

    // Group NFA states by the Nerode class of their initial closure: the first
    // NFA state seen per class becomes the representative for all later ones.
    std::unordered_map<int, int> class_rep;  // class id → representative NFA state
    int delegations = 0;
    for (int q = 0; q < ridfa.n; ++q) {
        const int c = cls[ridfa.initial_idx[q]];
        const auto [it, inserted] = class_rep.emplace(c, q);
        if (!inserted) {
            ridfa.delegate[q] = it->second;
            ++delegations;
        }
    }

    // Refresh the derived seed maps now that delegation is final: ib_min becomes
    // the reduced interface I^Bmin and init_min routes each NFA state to its rep.
    recompute_seed_maps(ridfa);

    if (log) {
        std::unordered_set<int> before(ridfa.initial_idx.begin(), ridfa.initial_idx.end());
        std::unordered_set<int> reps;
        for (int q = 0; q < ridfa.n; ++q)
            if (ridfa.delegate[q] == q) reps.insert(ridfa.initial_idx[q]);

        *log << "[RI-DFA] Nerode minimization of initial states:\n";
        *log << "  |I^B| before : " << before.size() << "  (unique ε-closures)\n";
        *log << "  delegations  : " << delegations << "\n";
        *log << "  |I^Bmin|     : " << reps.size() << "  (unique representatives)\n";
        for (int q = 0; q < ridfa.n; ++q)
            if (ridfa.delegate[q] != q)
                *log << "  NFA state " << q << " delegates to NFA state "
                     << ridfa.delegate[q] << "\n";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// ridfa_run_idx — process text[from..to) starting from state index `start`.
//
// Returns the destination state index, or -1 if the automaton died.
// Reads the alphabet-compressed symbol-major trans_sm[] column: one tiny L1
// lookup (sym_class[byte]) plus one array read per character — same cost as DFA
// simulation. This is the hot-path function used in the reach phase; the
// symbol-major layout makes the parallel multi-path runs (which all index the
// same column for a given byte) cache-friendly, and the alphabet compression
// keeps that column footprint to n_classes·P rather than 256·P.
// ─────────────────────────────────────────────────────────────────────────────
inline int ridfa_run_idx(const RIDFA&       ridfa,
                          int                start,
                          const std::string& text,
                          int                from = 0,
                          int                to   = -1) {
    if (to < 0) to = static_cast<int>(text.size());
    const std::size_t      P  = static_cast<std::size_t>(ridfa.size());
    const std::uint16_t*   sm = ridfa.trans_sm.data();
    std::uint16_t cur = static_cast<std::uint16_t>(start);  // start is a valid index
    for (int i = from; i < to; ++i) {
        const std::size_t col = ridfa.sym_class[static_cast<unsigned char>(text[i])];
        cur = sm[col * P + cur];
        if (cur == RIDFA::DEAD) return -1;
    }
    return static_cast<int>(cur);
}

// ─────────────────────────────────────────────────────────────────────────────
// build_sink_symbol_major — symbol-major table specialised for branchless SIMD.
//
// Like trans_sm (same alphabet-compressed, n_classes-wide column layout), but
// with one extra self-looping SINK row so dead transitions stay IN-BOUNDS and
// need no per-lane masking — a prerequisite for a clean vector gather (one
// unconditional indexed load per character, dead lanes park at SINK and
// self-loop). uint16, column-major over a stride of P+1, n_classes columns:
//
//   out[k*(P+1) + s]    = δ(s, byte), or SINK if dead    (s in [0,P), k = sym_class[byte])
//   out[k*(P+1) + SINK] = SINK for every column k        (SINK = P)
//
// A caller picks the column for a byte the same way the scalar hot path does:
// k = ridfa.sym_class[byte]; every out-of-alphabet byte shares the all-SINK
// dead-class column. Sets *stride = P+1 and *sink = P. The trailing guard slack
// absorbs the 1-halfword over-read of a 32-bit (dword) gather landing on the
// last element. Requires P+1 <= 65535 (guaranteed by build_ridfa's uint16 limit).
// ─────────────────────────────────────────────────────────────────────────────
inline std::vector<std::uint16_t>
build_sink_symbol_major(const RIDFA& ridfa, int* stride, int* sink) {
    const int P    = ridfa.size();
    const int Ps   = P + 1;            // column stride: states + sink row
    const int SINK = P;                // sink state index
    const int C    = ridfa.n_classes;  // compressed column count (= |Σ|+1, or 256)

    // Default-fill with SINK: dead cells, the sink row, the dead-class column,
    // and the guard slack all become self-loops for free; only live transitions
    // are overwritten below. Same n_classes·P footprint as trans_sm, plus 1 row.
    std::vector<std::uint16_t> out(
        static_cast<std::size_t>(C) * Ps + 32, static_cast<std::uint16_t>(SINK));

    // Place each recognised symbol's live transitions in its compressed column.
    for (int s = 0; s < P; ++s) {
        const std::size_t row = static_cast<std::size_t>(s) * 256;
        for (std::size_t k = 0; k < ridfa.sigma.size(); ++k) {
            const unsigned char b   = ridfa.sigma[k];
            const int           col = ridfa.sym_class[b];
            const int           nxt = ridfa.trans[row + b];
            if (nxt >= 0)
                out[static_cast<std::size_t>(col) * Ps + s] =
                    static_cast<std::uint16_t>(nxt);
        }
    }
    *stride = Ps;
    *sink   = SINK;
    return out;
}
