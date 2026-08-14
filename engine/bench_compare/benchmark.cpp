// ─────────────────────────────────────────────────────────────────────────────
// benchmark.cpp  —  C++ parallel RI-DFA vs DFA recognition benchmark
//
// Mirrors Java ReParTest/meDfaVsDfa  (artifact/ReParTest.jpp,
// function measureBenchPpopp + measureBenchTransPpopp)
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/simulate.hpp"
#include "../src/powerset.hpp"
#include "../src/ridfa.hpp"
#include "../src/ridfa_parallel.hpp"   // run_parallel_ridfa, split_chunks

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <queue>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
// Timing
// ─────────────────────────────────────────────────────────────────────────────

static long now_ns() {
    using clock = std::chrono::steady_clock;
    return static_cast<long>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            clock::now().time_since_epoch()).count());
}

// ─────────────────────────────────────────────────────────────────────────────
// Timed recognition helpers  (REP_MEA-averaged, no logging)
// ─────────────────────────────────────────────────────────────────────────────

// simd=false forces the scalar reach path, simd=true the AVX-512 gather path.
// Forcing explicitly (rather than leaving the auto default) keeps the scalar
// RI-DFA series genuinely scalar even when the binary is built with the vector
// ISA — so the scalar baseline is identical regardless of build flags.
static long measure_ridfa(const NFA& nfa, const RIDFA& ridfa,
                           const std::string& text, int nthreads, int rep_mea,
                           bool simd = false) {
    ridfa_simd::set_mode(simd ? 1 : 0);
    long total = 0;
    for (int k = 0; k < rep_mea; ++k) {
        long t1 = now_ns();
        bool ok = run_parallel_ridfa(nfa, ridfa, text, nthreads, nullptr);
        long t2 = now_ns();
        total += (t2 - t1);
        if (!ok) std::fprintf(stderr, "WARN: RI-DFA%s REJECT on '%s'\n",
                              simd ? "-SIMD" : "", text.substr(0,20).c_str());
    }
    return total / rep_mea;
}

static long measure_dfa(const NFA& nfa, const DFA& dfa,
                         const std::string& text, int nthreads, int rep_mea) {
    long total = 0;
    for (int k = 0; k < rep_mea; ++k) {
        long t1 = now_ns();
        bool ok = csdpa_dfa(nfa, dfa, text, nthreads, nullptr);
        long t2 = now_ns();
        total += (t2 - t1);
        if (!ok) std::fprintf(stderr, "WARN: DFA REJECT on '%s'\n", text.substr(0,20).c_str());
    }
    return total / rep_mea;
}

// ─────────────────────────────────────────────────────────────────────────────
// Transition counting
// ─────────────────────────────────────────────────────────────────────────────

// DFA: one transition per character per starting state; a run stops at the
// dead state (same early exit as reach_dfa / dfa_run).
// CA1 starts from only dfa.start (mirrors count_ridfa_trans chunk-0 treatment).
// CA2..N start from all Q states (speculation).
static long count_dfa_trans(const DFA& dfa, const std::string& text, int nthreads) {
    std::atomic<long> total{0};
    auto chunks = split_chunks(text, nthreads);
    int  actual = static_cast<int>(chunks.size());
    int  Q      = dfa.size();

    // Build prefix offsets into flat text
    std::vector<int> off(actual + 1, 0);
    for (int ci = 0; ci < actual; ++ci)
        off[ci + 1] = off[ci] + static_cast<int>(chunks[ci].size());

    std::vector<std::thread> workers;
    workers.reserve(actual);

    // CA1 — only the DFA's actual initial state
    workers.emplace_back([&]() {
        long cnt = 0;
        int state = dfa.start;
        for (int pos = off[0]; pos < off[1]; ++pos) {
            ++cnt;
            state = dfa.trans[state * 256 + static_cast<unsigned char>(text[pos])];
            if (state == -1) break;
        }
        total.fetch_add(cnt, std::memory_order_relaxed);
    });

    // CA2..N — all Q starting states (speculation)
    for (int ci = 1; ci < actual; ++ci) {
        workers.emplace_back([&, ci]() {
            long cnt = 0;
            for (int q = 0; q < Q; ++q) {
                int state = q;
                for (int pos = off[ci]; pos < off[ci + 1]; ++pos) {
                    ++cnt;
                    state = dfa.trans[state * 256 + static_cast<unsigned char>(text[pos])];
                    if (state == -1) break;
                }
            }
            total.fetch_add(cnt, std::memory_order_relaxed);
        });
    }
    for (auto& t : workers) t.join();
    return total.load();
}

// RI-DFA: one δ^B lookup per character per starting group-state.
// CA1 starts from I^RID only; CA2..N start from all unique I^B states.
static long count_ridfa_trans(const NFA& nfa, const RIDFA& ridfa,
                               const std::string& text, int nthreads) {
    std::atomic<long> total{0};
    auto chunks = split_chunks(text, nthreads);
    int  actual = static_cast<int>(chunks.size());

    // Precomputed unique I^Bmin start indices (representatives only if minimized)
    const std::vector<int>& ib_idx = ridfa.ib_min;

    const int i_rid_idx = ridfa.initial_idx[nfa.start];

    // Build prefix offsets
    std::vector<int> off(actual + 1, 0);
    for (int ci = 0; ci < actual; ++ci)
        off[ci + 1] = off[ci] + static_cast<int>(chunks[ci].size());

    std::vector<std::thread> workers;
    workers.reserve(actual);

    // CA1 — only I^RID; flat-array transition
    workers.emplace_back([&, i_rid_idx]() {
        long cnt = 0;
        int cur = i_rid_idx;
        for (int pos = 0; pos < off[1] && cur >= 0; ++pos) {
            ++cnt;
            cur = ridfa.trans[cur * 256 + static_cast<unsigned char>(text[pos])];
        }
        total.fetch_add(cnt, std::memory_order_relaxed);
    });

    // CA2..N — all unique I^Bmin starting states; flat-array transition
    for (int ci = 1; ci < actual; ++ci) {
        workers.emplace_back([&, ci]() {
            long cnt = 0;
            for (int start_idx : ib_idx) {
                int cur = start_idx;
                for (int pos = off[ci]; pos < off[ci + 1] && cur >= 0; ++pos) {
                    ++cnt;
                    cur = ridfa.trans[cur * 256 + static_cast<unsigned char>(text[pos])];
                }
            }
            total.fetch_add(cnt, std::memory_order_relaxed);
        });
    }
    for (auto& t : workers) t.join();
    return total.load();
}

// NFA: transitions = for each NFA state × each character in chunk, count
// the symbol transitions fired in the subset simulation.
// CA parallel structure: each CA starts from every NFA state (= reach_nfa).
static long count_nfa_trans(const NFA& nfa, const std::string& text, int nthreads) {
    std::atomic<long> total{0};
    auto chunks = split_chunks(text, nthreads);
    int  actual = static_cast<int>(chunks.size());
    int  Q      = static_cast<int>(nfa.states.size());

    // Build prefix offsets
    std::vector<int> off(actual + 1, 0);
    for (int ci = 0; ci < actual; ++ci)
        off[ci + 1] = off[ci] + static_cast<int>(chunks[ci].size());

    std::vector<std::thread> workers;
    workers.reserve(actual);
    for (int ci = 0; ci < actual; ++ci) {
        workers.emplace_back([&, ci]() {
            long cnt = 0;
            for (int q = 0; q < Q; ++q) {
                std::set<int> cur = epsilon_closure(nfa, {q});
                for (int pos = off[ci]; pos < off[ci + 1]; ++pos) {
                    unsigned char ch = static_cast<unsigned char>(text[pos]);
                    // Count symbol transitions fired from each active NFA state
                    for (int s : cur) {
                        auto it = nfa.states[static_cast<std::size_t>(s)].trans.find(
                                      static_cast<int>(ch));
                        if (it != nfa.states[static_cast<std::size_t>(s)].trans.end())
                            cnt += static_cast<long>(it->second.size());
                        auto wit = nfa.states[static_cast<std::size_t>(s)].trans.find(WILDCARD);
                        if (wit != nfa.states[static_cast<std::size_t>(s)].trans.end())
                            cnt += static_cast<long>(wit->second.size());
                    }
                    auto after = move(nfa, cur, ch);
                    if (after.empty()) break;
                    cur = epsilon_closure(nfa, after);
                }
            }
            total.fetch_add(cnt, std::memory_order_relaxed);
        });
    }
    for (auto& t : workers) t.join();
    return total.load();
}

// ─────────────────────────────────────────────────────────────────────────────
// Helpers
// ─────────────────────────────────────────────────────────────────────────────

static std::string label_length(int len) {
    if (len >= 1000000) { char b[32]; std::snprintf(b,sizeof(b),"%.0fM",len/1e6); return b; }
    if (len >= 1000)    { char b[32]; std::snprintf(b,sizeof(b),"%.0fK",len/1e3); return b; }
    return std::to_string(len);
}

static std::string read_file(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open file: " + path);
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// ─────────────────────────────────────────────────────────────────────────────
// measureBenchPpopp — exact mirror of Java measureBenchPpopp
// ─────────────────────────────────────────────────────────────────────────────

static void measure_bench_trans_ppopp(const NFA& nfa, const DFA& dfa, const RIDFA& ridfa,
                                       const std::vector<std::string>& texts,
                                       const std::string& bench,
                                       int nrsteps, int nrincr, int startstep);

static void measure_bench_ppopp(const std::string&              rex,
                                 const std::vector<std::string>& texts,
                                 const std::string&              bench,
                                 int                             nrsteps,
                                 int                             nrincr,
                                 int                             startstep,
                                 int                             rep_mea,
                                 bool                            count_trans,
                                 bool                            want_simd = false) {
    // ── Build automata ────────────────────────────────────────────────────────
    NFA nfa = ThompsonBuilder(rex).build();

    // powerset_construction uses BFS from the start state and only visits reachable
    // states — handles arbitrarily large NFAs including state-explosion benchmarks.
    DFA dfa_powerset = powerset_construction(nfa);

    // Classic baseline = minimal DFA (paper Fig. 2 / Sect. 5): trim and merge
    // Nerode-equivalent states of the powerset DFA. Fewer states = fewer
    // speculative runs per chunk, the fair counterpart of the RI-DFA's
    // initial-state reduction below.
    DFA dfa = minimize_dfa(dfa_powerset);

    RIDFA ridfa = build_ridfa(nfa);
    minimize_ridfa_initial(ridfa);

    // Speculation interface size (runs per chunk for CA2..N) = |I^Bmin|.
    const std::size_t ibmin = ridfa.ib_min.size();
    std::printf("automata: |Q_N|=%zu  |DFA_powerset|=%d  |DFA_min|=%d  "
                "RI-DFA |P|=%d  |I^Bmin|=%zu\n",
                nfa.states.size(), dfa_powerset.size(), dfa.size(),
                ridfa.size(), ibmin);

    // Vector RI-DFA is measured only when requested AND the binary was built
    // with a supported vector ISA (available() is false on scalar builds / non
    // AVX-512 CPUs), so on this Mac the run is exactly the scalar benchmark.
    const bool run_simd = want_simd && ridfa_simd::available();
    std::printf("engines: scalar-DFA, scalar-RI-DFA%s\n",
                run_simd ? ", vector-RI-DFA (AVX-512)" : "");

    int ntexts = static_cast<int>(texts.size());
    int nrRuns = 0;

    std::printf("\n\n--------------- %s -----------------\n", bench.c_str());
    if (nrsteps > 1) {
        std::printf("\n%s recognizion using increasing threads from %d step %d nrincr to %d\n",
                    bench.c_str(), startstep, nrincr, startstep + nrsteps * nrincr);
    } else {
        std::printf("\n%s recognizion using %d threads\n", bench.c_str(), startstep);
    }
    std::printf("\n");

    // ── Sanity check + warm-up ────────────────────────────────────────────────
    // Verify all engines agree on the first text before timing anything. The
    // scalar RI-DFA check forces mode 0; if the vector path is in play we also
    // verify it agrees (set_mode 1) so a broken gather kernel can't slip by.
    {
        bool r_nfa   = nfa_accepts(nfa, texts[0]);
        ridfa_simd::set_mode(0);
        bool r_ridfa = run_parallel_ridfa(nfa, ridfa, texts[0], startstep, nullptr);
        bool r_dfa   = csdpa_dfa(nfa, dfa, texts[0], startstep, nullptr);
        bool r_simd  = r_ridfa;
        if (run_simd) {
            ridfa_simd::set_mode(1);
            r_simd = run_parallel_ridfa(nfa, ridfa, texts[0], startstep, nullptr);
        }
        if (r_nfa != r_ridfa || r_nfa != r_dfa || r_nfa != r_simd) {
            std::fprintf(stderr,
                "ERROR: engines disagree on first text!  NFA=%d  RI-DFA=%d  DFA=%d  RI-DFA-SIMD=%d\n",
                r_nfa, r_ridfa, r_dfa, r_simd);
            std::exit(1);
        }
    }

    // ── Per-text verdict ──────────────────────────────────────────────────────
    // All engines agree (checked above), so the single-threaded DFA run is the
    // authoritative, cheap verdict. Under search mode (.*(R).*) ACCEPT means the
    // pattern occurs somewhere in the scanned text prefix.
    std::printf("%s verdict (ACCEPT = pattern occurs in scanned text) [text length]\n",
                bench.c_str());
    std::printf("%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
    std::printf("\n%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", dfa_accepts(dfa, texts[j]) ? "ACCEPT" : "REJECT");
    std::printf("\n\n");

    // ── Time matrices ─────────────────────────────────────────────────────────
    std::vector<std::vector<double>> matrix  (ntexts, std::vector<double>(nrsteps)); // scalar ratio
    std::vector<std::vector<double>> tmRi_ms (ntexts, std::vector<double>(nrsteps)); // abs RI-DFA [ms]
    std::vector<std::vector<double>> tmDfa_ms(ntexts, std::vector<double>(nrsteps)); // abs DFA    [ms]
    std::vector<std::vector<double>> matrixV (ntexts, std::vector<double>(nrsteps)); // SIMD ratio (DFA/SIMD)
    std::vector<std::vector<double>> tmRiV_ms(ntexts, std::vector<double>(nrsteps)); // abs RI-DFA-SIMD [ms]

    for (int j = 0; j < ntexts; ++j) {
        for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
            long tmRi, tmDfa;
            // Alternate measurement order per cell to cancel cache-warming bias
            if ((j + nrs) % 2 == 0) {
                tmRi  = measure_ridfa(nfa, ridfa, texts[j], i, rep_mea);  nrRuns++;
                tmDfa = measure_dfa  (nfa, dfa,   texts[j], i, rep_mea);  nrRuns++;
            } else {
                tmDfa = measure_dfa  (nfa, dfa,   texts[j], i, rep_mea);  nrRuns++;
                tmRi  = measure_ridfa(nfa, ridfa, texts[j], i, rep_mea);  nrRuns++;
            }
            matrix  [j][nrs] = static_cast<double>(tmDfa) / static_cast<double>(tmRi);
            tmRi_ms [j][nrs] = tmRi  / 1e6;
            tmDfa_ms[j][nrs] = tmDfa / 1e6;

            if (run_simd) {
                long tmRiV = measure_ridfa(nfa, ridfa, texts[j], i, rep_mea, /*simd=*/true);
                nrRuns++;
                matrixV [j][nrs] = static_cast<double>(tmDfa) / static_cast<double>(tmRiV);
                tmRiV_ms[j][nrs] = tmRiV / 1e6;
            }
        }
    }

    // ── Table 1: speedup [threads][text length] ───────────────────────────────
    std::printf("%s time speedup of RI-DFA vs DFA (time DFA / time RI-DFA) [n. of threads][text length]\n",
                bench.c_str());
    std::printf("%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
    std::printf("\n");
    for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
        std::printf("%5d", i);
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8.2f", matrix[j][nrs]);
        std::printf("\n");
    }

    // ── Table 2: speedup [text length][threads] ───────────────────────────────
    std::printf("%s time speedup of RI-DFA vs DFA (time DFA / time RI-DFA) [text length][n. of threads]\n",
                bench.c_str());
    std::printf("%8s", "");
    for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr)
        std::printf("%8d", i);
    std::printf("\n");
    for (int j = 0; j < ntexts; ++j) {
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
        for (int nrs = 0; nrs < nrsteps; ++nrs)
            std::printf("%8.2f", matrix[j][nrs]);
        std::printf("\n");
    }
    std::printf("nr of recognizions %d\n", nrRuns);
    std::printf("\n");

    // ── Table 3: absolute RI-DFA time [ms] [threads][text length] ────────────
    std::printf("%s absolute time RI-DFA [ms] [n. of threads][text length]\n", bench.c_str());
    std::printf("%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
    std::printf("\n");
    for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
        std::printf("%5d", i);
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8.1f", tmRi_ms[j][nrs]);
        std::printf("\n");
    }

    // ── Table 4: absolute DFA time [ms] [threads][text length] ───────────────
    std::printf("%s absolute time DFA [ms] [n. of threads][text length]\n", bench.c_str());
    std::printf("%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
    std::printf("\n");
    for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
        std::printf("%5d", i);
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8.1f", tmDfa_ms[j][nrs]);
        std::printf("\n");
    }
    std::printf("\n");

    // ── Vector RI-DFA tables (only when the SIMD reach path was exercised) ────
    if (run_simd) {
        std::printf("%s absolute time RI-DFA-SIMD [ms] [n. of threads][text length]\n",
                    bench.c_str());
        std::printf("%5s", "");
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
        std::printf("\n");
        for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
            std::printf("%5d", i);
            for (int j = 0; j < ntexts; ++j)
                std::printf("%8.1f", tmRiV_ms[j][nrs]);
            std::printf("\n");
        }

        std::printf("%s time speedup of RI-DFA-SIMD vs DFA (time DFA / time RI-DFA-SIMD) [n. of threads][text length]\n",
                    bench.c_str());
        std::printf("%5s", "");
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
        std::printf("\n");
        for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
            std::printf("%5d", i);
            for (int j = 0; j < ntexts; ++j)
                std::printf("%8.2f", matrixV[j][nrs]);
            std::printf("\n");
        }
        std::printf("\n");
    }

    if (count_trans)
        measure_bench_trans_ppopp(nfa, dfa, ridfa, texts, bench, nrsteps, nrincr, startstep);
}

// ─────────────────────────────────────────────────────────────────────────────
// measureBenchTransPpopp — exact mirror of Java measureBenchTransPpopp
// ─────────────────────────────────────────────────────────────────────────────

static void measure_bench_trans_ppopp(const NFA& nfa, const DFA& dfa, const RIDFA& ridfa,
                                       const std::vector<std::string>& texts,
                                       const std::string& bench,
                                       int nrsteps, int nrincr, int startstep) {
    int ntexts = static_cast<int>(texts.size());
    int nrRuns = 0;

    std::vector<std::vector<double>> matrixd(ntexts, std::vector<double>(nrsteps));  // DFA/RI-DFA
    std::vector<std::vector<double>> matrixn(ntexts, std::vector<double>(nrsteps));  // NFA/RI-DFA

    for (int j = 0; j < ntexts; ++j) {
        for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
            long transRi  = count_ridfa_trans(nfa, ridfa, texts[j], i);  nrRuns++;
            long transDfa = count_dfa_trans(dfa, texts[j], i);            nrRuns++;
            long transNfa = count_nfa_trans(nfa, texts[j], i);            nrRuns++;

            matrixd[j][nrs] = (transRi > 0) ? static_cast<double>(transDfa) / transRi : 0.0;
            matrixn[j][nrs] = (transRi > 0) ? static_cast<double>(transNfa) / transRi : 0.0;
        }
    }

    // Table 3: DFA/RI-DFA transition ratio [threads][lengths]
    std::printf("%s transition ratio of RI-DFA vs DFA (n. transitions DFA / n. transitions RI-DFA) [n. of threads][lengths]\n",
                bench.c_str());
    std::printf("%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
    std::printf("\n");
    for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
        std::printf("%5d", i);
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8.2f", matrixd[j][nrs]);
        std::printf("\n");
    }

    // Table 4: NFA/RI-DFA transition ratio [threads][lengths]
    std::printf("%s transition ratio of RI-DFA vs NFA (n. transitions NFA / n. transitions RI-DFA) [n. of threads][lengths]\n",
                bench.c_str());
    std::printf("%5s", "");
    for (int j = 0; j < ntexts; ++j)
        std::printf("%8s", label_length(static_cast<int>(texts[j].size())).c_str());
    std::printf("\n");
    for (int nrs = 0, i = startstep; nrs < nrsteps; ++nrs, i += nrincr) {
        std::printf("%5d", i);
        for (int j = 0; j < ntexts; ++j)
            std::printf("%8.2f", matrixn[j][nrs]);
        std::printf("\n");
    }

    std::printf("nr of recognizions %d\n", nrRuns);
}

// ─────────────────────────────────────────────────────────────────────────────
// config.ini helpers
// ─────────────────────────────────────────────────────────────────────────────

// Read key = value from a simple INI file (# comments, optional spaces).
static std::string read_ini_value(const std::string& key,
                                   const std::string& path = "config.ini") {
    std::ifstream f(path);
    if (!f) return "";
    std::string line;
    while (std::getline(f, line)) {
        // Strip inline comment
        const auto hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        // Trim key
        std::string k = line.substr(0, eq);
        while (!k.empty() && std::isspace(static_cast<unsigned char>(k.back())))  k.pop_back();
        while (!k.empty() && std::isspace(static_cast<unsigned char>(k.front()))) k.erase(k.begin());
        if (k != key) continue;
        // Trim value
        std::string v = line.substr(eq + 1);
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back())))  v.pop_back();
        return v;
    }
    return "";
}

// ─────────────────────────────────────────────────────────────────────────────
// find_shortest_match — BFS on the powerset DFA for the shortest non-empty
// accepted string. No NFA size cap (the DFA is built reachable-only).
// ─────────────────────────────────────────────────────────────────────────────

static std::string find_shortest_match(const NFA& nfa) {
    const DFA dfa = powerset_construction(nfa);
    const int N   = dfa.size();

    std::vector<int>  parent(N, -1);
    std::vector<int>  via(N, -1);     // byte read on the edge parent → state
    std::vector<char> seen(N, 0);
    std::queue<int>   bfs;

    seen[dfa.start] = 1;
    bfs.push(dfa.start);

    auto reconstruct = [&](int s) {
        std::string path;
        for (int cur = s; via[cur] >= 0; cur = parent[cur])
            path += static_cast<char>(via[cur]);
        std::reverse(path.begin(), path.end());
        return path;
    };

    while (!bfs.empty()) {
        const int s = bfs.front(); bfs.pop();
        for (int c = 0; c < 256; ++c) {
            const int t = dfa.trans[s * 256 + c];
            if (t < 0 || seen[t]) continue;
            seen[t]   = 1;
            parent[t] = s;
            via[t]    = c;
            if (dfa.accept[t])
                return reconstruct(t);   // shortest non-empty accepted string
            bfs.push(t);
        }
    }
    return "";
}

// ─────────────────────────────────────────────────────────────────────────────
// bigdata benchmark — mirrors Java testBigData / meDfaVsDfa
// ─────────────────────────────────────────────────────────────────────────────

static void run_bigdata(int rep_mea, bool count_trans,
                        const std::string& rex   = "((hfj)z)*",
                        const std::string& piece = "hfjz") {

    // Largest text: 13 107 200 chars  (= piece × 3 276 800)
    const int MAX_LEN = 13107200;
    std::string base;
    base.reserve(static_cast<std::size_t>(MAX_LEN));
    while (static_cast<int>(base.size()) < MAX_LEN) base += piece;
    base.resize(static_cast<std::size_t>(MAX_LEN));

    const int raw_lengths[] = {409600, 819200, 1638400, 3276800, 6553600, 13107200};
    const int n_len = static_cast<int>(sizeof(raw_lengths) / sizeof(raw_lengths[0]));

    std::vector<std::string> texts;
    texts.reserve(static_cast<std::size_t>(n_len));
    for (int i = 0; i < n_len; ++i)
        texts.push_back(base.substr(0, static_cast<std::size_t>(raw_lengths[i])));

    // Main sweep: threads 2, 10, 18, … 66  (CORE_STEPS=9, CORE_STEP=8)
    measure_bench_ppopp(rex, texts, "bigdata", 9, 8, 2, rep_mea, count_trans);

    // Fixed 58-thread measurement (mirrors Java's second measureBenchPpopp call)
    measure_bench_ppopp(rex, texts, "bigdata", 1, 1, 58, rep_mea, count_trans);
}

// ─────────────────────────────────────────────────────────────────────────────
// main
// ─────────────────────────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    int  rep_mea    = 3;
    bool count_trans = true;
    bool search_mode = false;   // --search: wrap a custom regex R as .*(R).*
    bool want_simd   = true;    // measure vector RI-DFA too (auto-dropped if the
                                // build/CPU lacks AVX-512); toggled by --engines

    // Parse optional leading flags
    int arg_start = 1;
    while (arg_start < argc && std::strncmp(argv[arg_start], "--", 2) == 0) {
        std::string flag = argv[arg_start];
        if (flag == "--rep" && arg_start + 1 < argc) {
            rep_mea = std::atoi(argv[arg_start + 1]);
            arg_start += 2;
        } else if (flag == "--no-trans") {
            count_trans = false;
            ++arg_start;
        } else if (flag == "--search") {
            // Real-world (ANMLZoo/AutomataZoo) substring-search semantics:
            // recognize .*(R).* instead of bare R, so the start state self-loops
            // and the automaton stays alive scanning the whole stream for the
            // signature (ACCEPT = signature occurs). Only the custom positional
            // mode honours this; the default/synthetic benchmarks ignore it.
            search_mode = true;
            ++arg_start;
        } else if (flag == "--engines" && arg_start + 1 < argc) {
            // Select which automata to measure. Scalar DFA and scalar RI-DFA
            // always run as the baseline pair; this flag's only effect is to
            // enable/disable the optional vector RI-DFA. Including any of
            // "simd"/"vector"/"ridfa-simd" turns it on, otherwise off.
            const std::string csv = argv[arg_start + 1];
            want_simd = csv.find("simd") != std::string::npos ||
                        csv.find("vector") != std::string::npos;
            arg_start += 2;
        } else if (flag == "--default") {
            // Force the hardcoded ((hfj)z)* / hfjz defaults, ignoring config.ini.
            // Used by run-bench-compare so the comparison always uses the same regex.
            ++arg_start;
            // handled below: rex and piece will stay empty, then the empty-check
            // falls through to the hardcoded defaults
        } else {
            std::fprintf(stderr, "unknown flag: %s\n", argv[arg_start]);
            ++arg_start;
        }
    }

    int positional = argc - arg_start;

    if (positional == 0) {
        // Default / config-driven bigdata benchmark.
        // Skip config.ini if --default was passed (comparison mode).
        bool forced_default = false;
        for (int a = 1; a < argc; ++a)
            if (std::string(argv[a]) == "--default") { forced_default = true; break; }

        std::string rex   = forced_default ? "" : read_ini_value("bench_regex");
        std::string piece = forced_default ? "" : read_ini_value("bench_text_piece");

        if (rex.empty()) {
            // Fall back to the hardcoded bigdata defaults
            rex   = "((hfj)z)*";
            piece = "hfjz";
        } else if (piece.empty()) {
            // Auto-generate the text piece via BFS on the NFA
            NFA nfa_tmp = ThompsonBuilder(rex).build();
            piece = find_shortest_match(nfa_tmp);
            if (piece.empty()) {
                std::fprintf(stderr,
                    "ERROR: could not auto-generate a text piece for regex '%s'.\n"
                    "       Set bench_text_piece in config.ini.\n", rex.c_str());
                return 1;
            }
            if (!nfa_accepts(nfa_tmp, piece + piece)) {
                std::fprintf(stderr,
                    "ERROR: auto-generated piece \"%s\" is not repeatable for regex '%s'.\n"
                    "       Set bench_text_piece in config.ini manually.\n",
                    piece.c_str(), rex.c_str());
                return 1;
            }
            std::printf("  auto-generated bench_text_piece: \"%s\"\n", piece.c_str());
        }

        std::printf("RI-DFA vs DFA Parallel Recognition Benchmark\n");
        std::printf("  regex:   %s\n",   rex.c_str());
        std::printf("  text:    '%s' repeated to 6 lengths (400K-13M chars)\n", piece.c_str());
        std::printf("  threads: 2..66 step 8, then fixed 58\n");
        std::printf("  reps:    %d\n", rep_mea);
        std::printf("  hw threads available: %u\n\n",
                    std::thread::hardware_concurrency());
        run_bigdata(rep_mea, count_trans, rex, piece);

    } else if (positional >= 6) {
        // Custom benchmark: <name> <re> <nrsteps> <nrincr> <nrstart> <file>...
        std::string name   = argv[arg_start];
        std::string re_arg = argv[arg_start + 1];
        int nrsteps        = std::atoi(argv[arg_start + 2]);
        int nrincr         = std::atoi(argv[arg_start + 3]);
        int nrstart        = std::atoi(argv[arg_start + 4]);

        // <re> is a file path (preferred) or literal regex
        std::string rex;
        bool        from_file = false;
        {
            std::ifstream probe(re_arg);
            from_file = probe.good();
            rex = from_file ? read_file(re_arg) : re_arg;
        }

        // Search mode: wrap the bare signature R as .*(R).* so the run measures
        // realistic streaming substring matching (start state self-loops, no
        // early death, ACCEPT = R occurs). The wrapping wildcard expands Σ to
        // 256, which disables alphabet compression — intended for these runs.
        if (search_mode) rex = ".*(" + rex + ").*";

        if (from_file)
            std::printf("regex file: %s  ->  %s\n", re_arg.c_str(), rex.c_str());
        else
            std::printf("regex (literal): %s\n", rex.c_str());
        if (search_mode)
            std::printf("search mode: substring matching (pattern wrapped as .*(...).*; "
                        "Sigma expands to 256, alphabet compression off)\n");

        std::vector<std::string> texts;
        for (int i = arg_start + 5; i < argc; ++i) {
            std::string t = read_file(argv[i]);
            std::printf("text file: %s  (%zu chars)\n", argv[i], t.size());
            texts.push_back(std::move(t));
        }
        if (texts.empty()) { std::fprintf(stderr, "error: no text files provided\n"); return 1; }

        std::printf("\nRI-DFA vs DFA Parallel Recognition Benchmark — %s\n", name.c_str());
        std::printf("  threads: from %d step %d, %d steps\n", nrstart, nrincr, nrsteps);
        std::printf("  reps: %d\n", rep_mea);
        std::printf("  hw threads available: %u\n", std::thread::hardware_concurrency());
        if (want_simd && !ridfa_simd::available())
            std::printf("  vector RI-DFA requested but unavailable on this build/CPU — "
                        "running scalar only\n");
        std::printf("\n");

        measure_bench_ppopp(rex, texts, name, nrsteps, nrincr, nrstart, rep_mea,
                            count_trans, want_simd);

    } else {
        std::fprintf(stderr,
            "Usage:\n"
            "  %s [--rep <n>] [--no-trans]\n"
            "      Default bigdata benchmark (matches Java meDfaVsDfa)\n\n"
            "  %s [--rep <n>] [--no-trans] [--search] [--engines <csv>] <name> <re> <nrsteps> <nrincr> <nrstart> <file>...\n"
            "      Custom benchmark — <re> is a regex file or literal string.\n"
            "      --search  recognizes .*(<re>).* (real-world substring matching).\n"
            "      --engines csv with 'simd'/'vector' adds the vector RI-DFA series\n"
            "                (scalar DFA + scalar RI-DFA always run as the baseline).\n",
            argv[0], argv[0]);
        return 1;
    }

    std::printf("\ndone.\n");
    return 0;
}
