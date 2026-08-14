// ─────────────────────────────────────────────────────────────────────────────
// reach_simd_ab.cpp — RI-DFA REACH-PHASE A/B: scalar reach vs the AVX-512
// multi-tile gather (Phase 3.5 correctness + 3.6 timing), across SEVERAL real-
// world benchmarks in one run.
//
// Unlike run-bench-anmlzoo / run-bench-automatazoo (which report the end-to-end
// DFA-vs-RI-DFA speedup of the whole pipeline), this tool isolates the reach
// kernel: for each benchmark and thread/chunk count it times
//   • e2e   : full parallel recognition (split + thread-spawn + reach + join)
//   • reach : the reach work alone, run serially — no thread-spawn, no join —
//             so the scalar-vs-SIMD difference is not drowned out by framework
//             overhead (which dominates the end-to-end time on fast-dying input).
// and checks scalar≡SIMD accept/reject agreement (3.5).
//
// Every regex is wrapped as .*(R).* (real-world substring-search semantics — the
// only meaningful mode here), so only benchmarks that stay feasible under that
// wrapping should be passed (brill / snort_modem state-explode and are excluded).
//
// Build with -march=native on an AVX-512 box for SIMD to engage; elsewhere both
// columns are the scalar path (speedup ≈ 1, still a correctness check). Writes a
// CSV (bench-tagged rows) for plot_reach_simd_ab.py.
//
// Usage:
//   reach_simd_ab [--reps N] [--threads "2 4 8 …"] [--maxlen N] [--csv path]
//                 --bench <name> <regexfile> <inputfile>  [--bench ...]
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"
#include "../src/ridfa_parallel.hpp"   // run_parallel_ridfa
#include "../src/ridfa_simd.hpp"       // set_mode / available

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

static std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open file: %s\n", path.c_str()); std::exit(1); }
    std::ostringstream ss; ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// End-to-end: full parallel recognition (split + thread-spawn + reach + join).
static double time_recognition(const NFA& nfa, const RIDFA& ridfa,
                               const std::string& text, int threads, int reps,
                               bool& accept) {
    run_parallel_ridfa(nfa, ridfa, text, threads, nullptr);   // warm-up
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < reps; ++r)
        accept = run_parallel_ridfa(nfa, ridfa, text, threads, nullptr);
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / reps;
}

// Reach-only: the reach work alone — split into the same chunks but run the
// reach for every chunk SERIALLY (no std::thread spawn, no join phase), so the
// measurement isolates the reach kernel (scalar vs SIMD) from the thread-spawn
// and join overhead that dominates the end-to-end time on fast-dying workloads.
static double time_reach_only(const NFA& nfa, const RIDFA& ridfa,
                              const std::string& text, int chunks_n, int reps, int mode) {
    const auto chunks = split_chunks(text, chunks_n);
    const int  actual = static_cast<int>(chunks.size());
    const int  i_rid  = ridfa.initial_idx[nfa.start];
    ridfa_simd::set_mode(mode);

    auto pass = [&]() -> long long {
        long long s = ridfa_run_idx(ridfa, i_rid, chunks[0]);   // CA1: single anchored path
        for (int i = 1; i < actual; ++i)                         // CA2..N: speculative reach
            s += static_cast<long long>(reach_ridfa(ridfa, chunks[i]).size());
        return s;
    };

    long long sink = pass();                                     // warm-up
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < reps; ++r) sink += pass();
    const auto t1 = std::chrono::steady_clock::now();
    if (sink == 0x7fffffffffffffffLL) std::fputc(0, stderr);     // keep `sink` live
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / reps;
}

struct Bench { std::string name, regex_file, input_file; };

int main(int argc, char** argv) {
    std::string csv_arg, threads_arg = "2 4 8 16 32 48";
    int reps = 5;
    long maxlen = 1000000;            // cap each input to keep the kernel A/B snappy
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
            "usage: reach_simd_ab [--reps N] [--threads \"2 4 8 ...\"] [--maxlen N] [--csv path]\n"
            "                     --bench <name> <regexfile> <inputfile>  [--bench ...]\n");
        return 1;
    }

    std::vector<int> threads;
    { std::istringstream is(threads_arg); int t; while (is >> t) threads.push_back(t); }

    std::printf("RI-DFA reach-phase A/B (scalar vs vector gather) — %zu benchmark(s)\n", benches.size());
    std::printf("regex wrapping: .*(R).* (real-world substring search)   reps=%d   maxlen=%ld\n", reps, maxlen);
    if (ridfa_simd::available())
        std::printf("SIMD: available — %s (engages on the SIMD column)\n\n", ridfa_simd::target_name());
    else
        std::printf("SIMD: NOT available (scalar build/CPU — A/B will be ~1x; correctness still checked)\n\n");

    std::ofstream csv;
    if (!csv_arg.empty()) {
        csv.open(csv_arg);
        csv << "bench,threads,e2e_scalar_ms,e2e_simd_ms,e2e_speedup,"
               "reach_scalar_ms,reach_simd_ms,reach_speedup,correct\n";
    }

    bool all_ok = true;
    for (const Bench& b : benches) {
        // Always wrap in .*(R).* — bare matching of a real-world signature is
        // meaningless (it would die in the first few chars). See run-bench-*.
        const std::string raw = read_file(b.regex_file);
        const std::string rex = ".*(" + raw + ").*";
        NFA   nfa   = ThompsonBuilder(rex).build();
        RIDFA ridfa = build_ridfa(nfa);
        minimize_ridfa_initial(ridfa);

        std::string text = read_file(b.input_file);
        if (maxlen > 0 && static_cast<long>(text.size()) > maxlen)
            text.resize(static_cast<std::size_t>(maxlen));

        std::printf("=== %s ===\n", b.name.c_str());
        std::printf("  regex: %s  ->  .*(%.50s%s).*\n", b.regex_file.c_str(),
                    raw.c_str(), raw.size() > 50 ? "…" : "");
        std::printf("  input: %s  (%zu chars)   |P|=%d  |I^Bmin|=%zu\n",
                    b.input_file.c_str(), text.size(), ridfa.size(), ridfa.ib_min.size());
        std::printf("  %7s | %12s %12s %8s | %13s %13s %8s | %s\n",
                    "threads", "e2e_scal(ms)", "e2e_simd(ms)", "spd",
                    "reach_scal(ms)", "reach_simd(ms)", "spd", "correct");

        for (int t : threads) {
            bool acc_s = false, acc_v = false;
            ridfa_simd::set_mode(0);  const double e2e_s = time_recognition(nfa, ridfa, text, t, reps, acc_s);
            ridfa_simd::set_mode(1);  const double e2e_v = time_recognition(nfa, ridfa, text, t, reps, acc_v);
            const double rch_s = time_reach_only(nfa, ridfa, text, t, reps, 0);   // forced scalar
            const double rch_v = time_reach_only(nfa, ridfa, text, t, reps, 1);   // SIMD if available
            const bool   ok    = (acc_s == acc_v);
            all_ok &= ok;
            const double e2e_spd = (e2e_v > 0) ? e2e_s / e2e_v : 0.0;
            const double rch_spd = (rch_v > 0) ? rch_s / rch_v : 0.0;
            std::printf("  %7d | %12.3f %12.3f %7.2fx | %13.3f %13.3f %7.2fx | %s\n",
                        t, e2e_s, e2e_v, e2e_spd, rch_s, rch_v, rch_spd, ok ? "MATCH" : "FAIL");
            if (csv) csv << b.name << ',' << t << ',' << e2e_s << ',' << e2e_v << ',' << e2e_spd << ','
                         << rch_s << ',' << rch_v << ',' << rch_spd << ','
                         << (ok ? "MATCH" : "FAIL") << '\n';
        }
        std::printf("\n");
        ridfa_simd::set_mode(-1);
    }

    std::printf("correctness (scalar vs SIMD accept/reject across all benchmarks): %s\n",
                all_ok ? "ALL MATCH" : "MISMATCH!");
    return all_ok ? 0 : 2;
}
