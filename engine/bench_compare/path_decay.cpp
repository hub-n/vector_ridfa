// ─────────────────────────────────────────────────────────────────────────────
// path_decay.cpp — visualise the speculation problem.
//
// For a regex + input split into N chunks, records, for EACH chunk, how many of
// the |I^Bmin| speculative paths are still alive at each character (up to
// --maxchar). The speculative chunks (CA2..CAn) start from all |I^Bmin| entry
// states; this shows how fast almost all of them die — i.e. how much of the
// speculation is wasted, and where the few survivors sit.
//
// Also tracks distinct alive *states* (≤ alive *paths*): the gap is convergence
// (many lanes collapse to the same state). Emits one JSON file for the plotter.
//
// Usage:
//   path_decay --regex <file|literal> --input <file> [--chunks N] [--maxchar M]
//              [--name LABEL] --out file.json
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"
#include "../src/csdpa.hpp"    // split_chunks

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

static std::string read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open file: %s\n", p.c_str()); std::exit(1); }
    std::ostringstream s; s << f.rdbuf();
    std::string r = s.str();
    while (!r.empty() && (r.back() == '\n' || r.back() == '\r')) r.pop_back();
    return r;
}

int main(int argc, char** argv) {
    std::string regex_arg, input_arg, name = "bench", out_arg;
    int  nchunks = 4, maxchar = 32;
    bool unanchored = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto v = [&](const char* n) -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", n); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--regex")      regex_arg = v("--regex");
        else if (a == "--input")      input_arg = v("--input");
        else if (a == "--chunks")     nchunks   = std::atoi(v("--chunks").c_str());
        else if (a == "--maxchar")    maxchar   = std::atoi(v("--maxchar").c_str());
        else if (a == "--name")       name      = v("--name");
        else if (a == "--out")        out_arg   = v("--out");
        else if (a == "--unanchored") unanchored = true;   // wrap .*(re).* = substring search
        else { std::fprintf(stderr, "unknown arg: %s\n", a.c_str()); std::exit(1); }
    }
    if (regex_arg.empty() || input_arg.empty() || out_arg.empty()) {
        std::fprintf(stderr, "usage: path_decay --regex <file|literal> --input <file> "
                             "[--chunks N] [--maxchar M] [--name L] --out file.json\n");
        return 1;
    }

    std::string rex;
    { std::ifstream pr(regex_arg); rex = pr.good() ? read_file(regex_arg) : regex_arg; }
    if (unanchored) rex = ".*(" + rex + ").*";   // whole-string match ⇔ pattern is a substring

    NFA   nfa = ThompsonBuilder(rex).build();
    RIDFA r;
    try {
        r = build_ridfa(nfa);                 // unanchored .* can explode the DFA
        minimize_ridfa_initial(r);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%-14s  skip — %s\n", name.c_str(), e.what());
        return 0;                             // skip (no JSON); runner continues
    }
    const std::string text = read_file(input_arg);

    // |I^Bmin| speculative entry states.
    const std::vector<int>& real = r.ib_min;
    const int V = static_cast<int>(real.size());

    const auto chunks = split_chunks(text, nchunks);
    const int  actual = static_cast<int>(chunks.size());
    const std::uint16_t* col  = r.trans_sink.data();
    const int            Ps   = r.sink_stride;
    const int            SINK = r.sink_idx;
    const int            P    = r.size();

    // ── Sequential whole-string run (the real DFA trajectory from the start). ─
    // Reject if it dies (hits SINK) before the end, OR if it reads the whole
    // text but ends in a non-accepting state. (A subset-simulated NFA dies at
    // the SAME char — the DFA dead state == the NFA's active set going empty.)
    const int   N      = static_cast<int>(text.size());
    const int   i_rid  = r.initial_idx[nfa.start];
    int         dfa_die = -1;                       // 0-based char that kills the run, or -1
    std::uint32_t cur  = static_cast<std::uint32_t>(i_rid);
    for (int p = 0; p < N; ++p) {
        cur = col[r.sym_class[static_cast<unsigned char>(text[p])] * Ps + cur];
        if (cur == static_cast<std::uint32_t>(SINK)) { dfa_die = p; break; }
    }
    const bool  accept = (dfa_die < 0) && r.accepting[cur];
    const char* reason = (dfa_die >= 0) ? "died"
                       : accept         ? "end-accept" : "end-nonaccept";

    std::ofstream o(out_arg);
    o << "{\n\"name\":\"" << name << "\",\"ibmin\":" << V
      << ",\"chunks\":" << actual << ",\"maxchar\":" << maxchar
      << ",\"unanchored\":" << (unanchored ? "true" : "false")
      << ",\"verdict\":\"" << (accept ? "ACCEPT" : "REJECT") << "\""
      << ",\"dfa_die\":" << dfa_die << ",\"textlen\":" << N
      << ",\"reason\":\"" << reason << "\""
      << ",\n\"data\":[\n";

    std::vector<int> mark(static_cast<std::size_t>(P) + 1, -1);   // distinct-state marker
    for (int c = 0; c < actual; ++c) {
        const std::string& ch = chunks[c];
        const int          mc = std::min(maxchar, static_cast<int>(ch.size()));
        std::vector<std::uint32_t> st(real.begin(), real.end());  // every chunk speculates from I^Bmin
        std::vector<int> active(mc), distinct(mc);
        for (int p = 0; p < mc; ++p) {
            int a = 0, d = 0;
            for (int i = 0; i < V; ++i)
                if (st[i] != static_cast<std::uint32_t>(SINK)) {
                    ++a;
                    if (mark[st[i]] != p) { mark[st[i]] = p; ++d; }   // first time this state seen at pos p
                }
            active[p] = a; distinct[p] = d;
            const std::size_t      cls  = r.sym_class[static_cast<unsigned char>(ch[p])];
            const std::uint16_t*   base = col + cls * Ps;
            for (int i = 0; i < V; ++i) st[i] = base[st[i]];          // advance (SINK self-loops)
        }
        o << "  {\"chunk\":" << c << ",\"active\":[";
        for (int p = 0; p < mc; ++p) o << (p ? "," : "") << active[p];
        o << "],\"distinct\":[";
        for (int p = 0; p < mc; ++p) o << (p ? "," : "") << distinct[p];
        o << "]}" << (c + 1 < actual ? "," : "") << "\n";
    }
    o << "]\n}\n";

    if (dfa_die >= 0)
        std::printf("%-14s  |I^Bmin|=%-4d  %s  (seq DFA dies @char %d / %d)\n",
                    name.c_str(), V, accept ? "ACCEPT" : "REJECT", dfa_die, N);
    else
        std::printf("%-14s  |I^Bmin|=%-4d  %s  (seq DFA reads all %d chars, %s)\n",
                    name.c_str(), V, accept ? "ACCEPT" : "REJECT", N, reason);
    return 0;
}
