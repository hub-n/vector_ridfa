// ─────────────────────────────────────────────────────────────────────────────
// hs_baseline.cpp — serial Hyperscan-class baseline vs the parallel RI-DFA.
//
// For each benchmark (same --bench triples as reach_simd_ab) this tool runs
//   • Hyperscan/Vectorscan, 1 thread, block mode, on the RAW signature R —
//     its default unanchored ≥1-match semantics is exactly the engine's
//     .*(R).* acceptance, so both engines answer the same question. Two
//     timings are reported because they answer different questions:
//       full-sweep  — the match callback keeps scanning to the end of the
//                     buffer (sustained scan throughput; comparable to the
//                     engine, which always processes the whole text), and
//       first-match — the callback terminates the scan (time-to-answer;
//                     Hyperscan can exploit this, the RI-DFA join cannot, so
//                     this column is context, not the headline comparison).
//   • the parallel RI-DFA recognizer (vector reach when available) across a
//     thread sweep — the interesting output is the CROSSOVER: how many cores
//     the data-parallel recognizer needs to pass the serial state of the art.
//
// Accept/reject agreement between the two engines is checked on every
// benchmark (a third independent oracle besides the engine's own scalar≡SIMD
// check). Patterns are compiled with HS_FLAG_DOTALL so Hyperscan's `.`
// matches any byte, like the engine's wildcard.
//
// Needs the static Vectorscan prefix from third_party/fetch_vectorscan.sh
// (no-root, fully repo-local). See mk/bench_hyperscan.mk.
//
// Usage:
//   hs_baseline [--reps N] [--threads "2 4 8 …"] [--maxlen N] [--csv path]
//               --bench <name> <regexfile> <inputfile>  [--bench ...]
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"
#include "../src/ridfa_parallel.hpp"   // run_parallel_ridfa
#include "../src/ridfa_simd.hpp"       // available / target_name

#include <hs/hs.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open file: %s\n", path.c_str()); std::exit(1); }
    std::ostringstream ss; ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// ── Hyperscan match callbacks ────────────────────────────────────────────────
static int on_match_count(unsigned, unsigned long long, unsigned long long,
                          unsigned, void* ctx) {
    ++*static_cast<unsigned long long*>(ctx);
    return 0;                       // keep scanning — full-sweep semantics
}
static int on_match_stop(unsigned, unsigned long long, unsigned long long,
                         unsigned, void* ctx) {
    *static_cast<unsigned long long*>(ctx) = 1;
    return 1;                       // terminate scan — time-to-answer semantics
}

// One timed Hyperscan run (1 thread, block mode). Returns ms/rep; sets accept
// and, for the full sweep, the total match count of the last rep.
static double time_hs(const hs_database_t* db, hs_scratch_t* scratch,
                      const std::string& text, int reps, bool first_match,
                      bool& accept, unsigned long long& matches) {
    auto scan_once = [&]() -> unsigned long long {
        unsigned long long ctx = 0;
        const hs_error_t err = hs_scan(db, text.data(),
                                       static_cast<unsigned>(text.size()), 0,
                                       scratch,
                                       first_match ? on_match_stop : on_match_count,
                                       &ctx);
        if (err != HS_SUCCESS && err != HS_SCAN_TERMINATED) {
            std::fprintf(stderr, "hs_scan failed: %d\n", err);
            std::exit(1);
        }
        return ctx;
    };
    matches = scan_once();                                    // warm-up
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < reps; ++r) matches = scan_once();
    const auto t1 = std::chrono::steady_clock::now();
    accept = matches > 0;
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / reps;
}

// End-to-end parallel RI-DFA recognition (same shape as reach_simd_ab).
static double time_ridfa(const NFA& nfa, const RIDFA& ridfa,
                         const std::string& text, int threads, int reps,
                         bool& accept) {
    run_parallel_ridfa(nfa, ridfa, text, threads, nullptr);   // warm-up
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < reps; ++r)
        accept = run_parallel_ridfa(nfa, ridfa, text, threads, nullptr);
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / reps;
}

static double mbps(std::size_t bytes, double ms) {
    return (ms > 0) ? (static_cast<double>(bytes) / 1e6) / (ms / 1e3) : 0.0;
}

struct Bench { std::string name, regex_file, input_file; };

int main(int argc, char** argv) {
    std::string csv_arg, threads_arg = "1 2 4 8 16 32 48";
    int  reps   = 5;
    long maxlen = 1000000;
    std::vector<Bench> benches;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&](const char* n) -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", n); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--reps")    reps        = std::atoi(val("--reps").c_str());
        else if (a == "--threads") threads_arg = val("--threads");
        else if (a == "--maxlen")  maxlen      = std::atol(val("--maxlen").c_str());
        else if (a == "--csv")     csv_arg     = val("--csv");
        else if (a == "--bench") {
            if (i + 3 >= argc) { std::fprintf(stderr, "--bench needs <name> <regexfile> <inputfile>\n"); return 1; }
            benches.push_back({argv[i + 1], argv[i + 2], argv[i + 3]});
            i += 3;
        }
        else { std::fprintf(stderr, "unknown arg: %s\n", a.c_str()); std::exit(1); }
    }
    if (benches.empty()) {
        std::fprintf(stderr,
            "usage: hs_baseline [--reps N] [--threads \"2 4 8 ...\"] [--maxlen N] [--csv path]\n"
            "                   --bench <name> <regexfile> <inputfile>  [--bench ...]\n");
        return 1;
    }

    std::vector<int> threads;
    { std::istringstream is(threads_arg); int t; while (is >> t) threads.push_back(t); }

    std::printf("Serial Hyperscan-class baseline vs parallel RI-DFA — %zu benchmark(s)\n",
                benches.size());
    std::printf("hyperscan: %s (Vectorscan fork, static, 1 thread, block mode, DOTALL)\n",
                hs_version());
    std::printf("ridfa    : .*(R).* recognition, %s reach kernel   reps=%d   maxlen=%ld\n\n",
                ridfa_simd::available() ? ridfa_simd::target_name() : "scalar",
                reps, maxlen);

    std::ofstream csv;
    if (!csv_arg.empty()) {
        csv.open(csv_arg);
        csv << "bench,threads,hs_full_ms,hs_first_ms,ridfa_e2e_ms,ridfa_vs_hs_full,"
               "accept_hs,accept_ridfa,correct\n";
    }

    bool all_ok = true;
    for (const Bench& b : benches) {
        const std::string raw = read_file(b.regex_file);

        // ── Hyperscan side: raw R, unanchored, DOTALL ≡ engine's .*(R).* ──────
        hs_database_t*      db  = nullptr;
        hs_compile_error_t* err = nullptr;
        if (hs_compile(raw.c_str(), HS_FLAG_DOTALL, HS_MODE_BLOCK, nullptr,
                       &db, &err) != HS_SUCCESS) {
            std::fprintf(stderr, "=== %s ===\n  SKIPPED — hs_compile: %s\n\n",
                         b.name.c_str(), err ? err->message : "?");
            hs_free_compile_error(err);
            continue;
        }
        hs_scratch_t* scratch = nullptr;
        if (hs_alloc_scratch(db, &scratch) != HS_SUCCESS) {
            std::fprintf(stderr, "hs_alloc_scratch failed\n"); return 1;
        }

        // ── Engine side: same wrapped construction as the other benches ───────
        const std::string rex = ".*(" + raw + ").*";
        NFA   nfa   = ThompsonBuilder(rex).build();
        RIDFA ridfa = build_ridfa(nfa);
        minimize_ridfa_initial(ridfa);

        std::string text = read_file(b.input_file);
        if (maxlen > 0 && static_cast<long>(text.size()) > maxlen)
            text.resize(static_cast<std::size_t>(maxlen));

        bool acc_full = false, acc_first = false;
        unsigned long long n_matches = 0, dummy = 0;
        const double hs_full  = time_hs(db, scratch, text, reps, false, acc_full, n_matches);
        const double hs_first = time_hs(db, scratch, text, reps, true,  acc_first, dummy);

        std::printf("=== %s ===\n", b.name.c_str());
        std::printf("  regex: %s  ->  %.50s%s\n", b.regex_file.c_str(),
                    raw.c_str(), raw.size() > 50 ? "…" : "");
        std::printf("  input: %s  (%zu chars)   |P|=%d  |I^Bmin|=%zu\n",
                    b.input_file.c_str(), text.size(), ridfa.size(), ridfa.ib_min.size());
        std::printf("  hyperscan 1-thread: full-sweep %.3f ms (%.0f MB/s, %llu matches)   "
                    "first-match %.3f ms   accept=%s\n",
                    hs_full, mbps(text.size(), hs_full), n_matches,
                    hs_first, acc_full ? "yes" : "no");
        std::printf("  %7s | %13s %9s | %10s | %s\n",
                    "threads", "ridfa_e2e(ms)", "MB/s", "vs HS full", "correct");

        for (int t : threads) {
            bool acc_r = false;
            const double e2e = time_ridfa(nfa, ridfa, text, t, reps, acc_r);
            const bool   ok  = (acc_r == acc_full);
            all_ok &= ok;
            const double spd = (e2e > 0) ? hs_full / e2e : 0.0;   // >1 = RI-DFA faster
            std::printf("  %7d | %13.3f %9.0f | %9.2fx | %s\n",
                        t, e2e, mbps(text.size(), e2e), spd, ok ? "MATCH" : "FAIL");
            if (csv) csv << b.name << ',' << t << ',' << hs_full << ',' << hs_first << ','
                         << e2e << ',' << spd << ',' << acc_full << ',' << acc_r << ','
                         << (ok ? "MATCH" : "FAIL") << '\n';
        }
        std::printf("\n");

        hs_free_scratch(scratch);
        hs_free_database(db);
    }

    std::printf("correctness (hyperscan vs RI-DFA accept/reject across all benchmarks): %s\n",
                all_ok ? "ALL MATCH" : "MISMATCH!");
    return all_ok ? 0 : 2;
}
