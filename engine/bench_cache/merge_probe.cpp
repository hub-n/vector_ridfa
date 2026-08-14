// ─────────────────────────────────────────────────────────────────────────────
// merge_probe.cpp — isolate the gain of CONVERGING-PATH MERGING in the reach
// kernels (part of PROBE 1 / make run-probes).
//
// Dead-lane dropping and path merging are different mechanisms: under .*(R).*
// wrapping the wildcard keeps speculative paths ALIVE, so they rarely die —
// they converge into the same searching state instead. This probe separates the
// two effects by timing, per real-world benchmark, on one whole-input chunk:
//
//   scalar seq      — one full-chunk run per I^Bmin seed (pre-phasing engine)
//   scalar drop     — 64-char phases, dead paths dropped, NO merging
//   scalar merge    — the production reach_ridfa_scalar (drop + merge)
//   vector drop     — lane compaction only, NO merging (pre-merge production
//                     kernel, replicated here from the public phase/compact
//                     building blocks)
//   vector merge    — the production gather_ilp_compact (compact + merge)
//
// drop → merge, same loop structure, is the isolated merging gain for each
// kernel. The probe also reports the mean active paths per character (at phase
// granularity) without/with merging — the work-decay signal behind the gain —
// and validates every variant's λ map against the scalar-seq ground truth.
//
// Usage:
//   merge_probe [--reps N] [--maxlen N] [--csv path]
//               --bench <name> <regexfile> <inputfile>  [--bench ...]
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"
#include "../src/ridfa_parallel.hpp"
#include "../src/ridfa_simd.hpp"

#include <chrono>
#include <cstdint>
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

// ── Scalar variants ──────────────────────────────────────────────────────────

// Pre-phasing production scalar: one full-chunk run per seed (also the ground
// truth every other variant is validated against).
static RIDFAChunkMap reach_scalar_seq(const RIDFA& ridfa, const std::string& chunk) {
    RIDFAChunkMap m;
    m.reserve(ridfa.ib_min.size());
    for (int s : ridfa.ib_min) m[s] = ridfa_run_idx(ridfa, s, chunk);
    return m;
}

// Phased scalar with switchable merging — merge=true mirrors the production
// reach_ridfa_scalar, merge=false is the same loop with only dead-path dropping.
// paths_chars (if given) accumulates Σ active-paths × phase-length, i.e. the
// nominal work in path-characters at phase granularity.
static RIDFAChunkMap reach_scalar_phased(const RIDFA& ridfa, const std::string& chunk,
                                         bool merge, double* paths_chars = nullptr) {
    const std::vector<int>& seeds = ridfa.ib_min;
    const int V = static_cast<int>(seeds.size());
    const int L = static_cast<int>(chunk.size());
    RIDFAChunkMap mapping;
    mapping.reserve(seeds.size());
    if (V == 0) return mapping;

    std::vector<int> state(seeds), pid(V), parent(V), out(V, -1);
    for (int i = 0; i < V; ++i) pid[i] = parent[i] = i;
    std::vector<int> rep_pid(static_cast<std::size_t>(ridfa.size()), -1);

    int n = V, pos = 0;
    while (pos < L && n > 0) {
        const int hi = (pos + RIDFA_MERGE_INTERVAL < L) ? pos + RIDFA_MERGE_INTERVAL : L;
        if (paths_chars) *paths_chars += static_cast<double>(n) * (hi - pos);
        int w = 0;
        for (int i = 0; i < n; ++i) {
            const int e = ridfa_run_idx(ridfa, state[i], chunk, pos, hi);
            if (e < 0) continue;                                  // dead: drop
            if (merge) {
                const int r = rep_pid[e];
                if (r >= 0) { parent[pid[i]] = r; continue; }     // converged: merge
                rep_pid[e] = pid[i];
            }
            state[w] = e; pid[w] = pid[i]; ++w;
        }
        if (merge)
            for (int j = 0; j < w; ++j) rep_pid[state[j]] = -1;
        n = w; pos = hi;
    }

    for (int i = 0; i < n; ++i) out[pid[i]] = state[i];
    for (int v = 0; v < V; ++v) {
        int r = v;
        while (parent[r] != r) r = parent[r];
        mapping[seeds[v]] = out[r];
    }
    return mapping;
}

// ── Vector variants ──────────────────────────────────────────────────────────

// Pre-merge production vector kernel: periodic lane compaction (dead-drop only),
// replicated from the public gather_phase_dispatch / compact_lanes blocks.
static void gather_compact_droponly(const std::uint16_t* col, int Ps, int sink,
                                    const std::uint32_t* starts, int V,
                                    const char* chunk, int L,
                                    const std::uint8_t* sym_class,
                                    std::uint32_t* out, int interval) {
    using namespace ridfa_simd;
    const std::uint32_t SINK = static_cast<std::uint32_t>(sink);
    for (int i = 0; i < V; ++i) out[i] = SINK;
    if (V == 0 || L == 0) { for (int i = 0; i < V; ++i) out[i] = starts[i]; return; }

    const int cap = ((V + VLEN - 1) / VLEN) * VLEN;
    std::vector<std::uint32_t> state(cap), pid(cap);
    for (int i = 0; i < V;   ++i) { state[i] = starts[i]; pid[i] = static_cast<std::uint32_t>(i); }
    for (int i = V; i < cap; ++i) { state[i] = SINK;      pid[i] = 0; }

    int n = cap, pos = 0;
    while (pos < L && n > 0) {
        const int hi = (pos + interval < L) ? pos + interval : L;
        gather_phase_dispatch(G_DEFAULT, col, Ps, state.data(), n / VLEN,
                              chunk, pos, hi, sym_class);
        pos = hi;
        const int w    = compact_lanes(state.data(), pid.data(), n, SINK);
        const int wpad = ((w + VLEN - 1) / VLEN) * VLEN;
        for (int i = w; i < wpad; ++i) { state[i] = SINK; pid[i] = 0; }
        n = wpad;
    }
    for (int i = 0; i < n; ++i)
        if (state[i] != SINK) out[pid[i]] = state[i];
}

// λ map via a vector kernel — merge=true uses the production gather_ilp_compact,
// merge=false the drop-only replica above.
static RIDFAChunkMap reach_vector(const RIDFA& ridfa, const std::string& chunk, bool merge) {
    const std::vector<int>& seeds = ridfa.ib_min;
    RIDFAChunkMap mapping;
    const int V = static_cast<int>(seeds.size());
    if (V == 0) return mapping;

    std::vector<std::uint32_t> starts(seeds.begin(), seeds.end());
    std::vector<std::uint32_t> out(static_cast<std::size_t>(V));
    const auto fn = merge ? ridfa_simd::gather_ilp_compact : gather_compact_droponly;
    fn(ridfa.trans_sink.data(), ridfa.sink_stride, ridfa.sink_idx,
       starts.data(), V, chunk.data(), static_cast<int>(chunk.size()),
       ridfa.sym_class.data(), out.data(), ridfa_simd::COMPACT_INTERVAL);

    mapping.reserve(static_cast<std::size_t>(V));
    for (int i = 0; i < V; ++i)
        mapping[seeds[i]] = (out[i] == static_cast<std::uint32_t>(ridfa.sink_idx))
                                ? -1 : static_cast<int>(out[i]);
    return mapping;
}

template <class F>
static double time_ms(F&& f, int reps) {
    f();  // warm-up
    const auto t0 = std::chrono::steady_clock::now();
    for (int r = 0; r < reps; ++r) f();
    const auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / reps;
}

struct Bench { std::string name, regex_file, input_file; };

int main(int argc, char** argv) {
    std::string csv_arg;
    int  reps   = 5;
    long maxlen = 1000000;
    std::vector<Bench> benches;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&](const char* n) -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", n); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--reps")   reps    = std::atoi(val("--reps").c_str());
        else if (a == "--maxlen") maxlen  = std::atol(val("--maxlen").c_str());
        else if (a == "--csv")    csv_arg = val("--csv");
        else if (a == "--bench") {
            if (i + 3 >= argc) { std::fprintf(stderr, "--bench needs <name> <regexfile> <inputfile>\n"); return 1; }
            benches.push_back({argv[i + 1], argv[i + 2], argv[i + 3]});
            i += 3;
        }
        else { std::fprintf(stderr, "unknown arg: %s\n", a.c_str()); std::exit(1); }
    }
    if (benches.empty()) {
        std::fprintf(stderr,
            "usage: merge_probe [--reps N] [--maxlen N] [--csv path]\n"
            "                   --bench <name> <regexfile> <inputfile>  [--bench ...]\n");
        return 1;
    }

    const bool simd = ridfa_simd::use_simd();
    std::printf("=== path-merging probe — drop-only vs drop+merge, per reach kernel ===\n");
    std::printf("    regexes wrapped as .*(R).*   reps=%d   maxlen=%ld   vector: %s\n\n",
                reps, maxlen, simd ? ridfa_simd::target_name() : "unavailable (scalar host)");
    std::printf("  %-18s %6s %8s | %9s %9s | %8s %8s %8s | %8s %8s | %6s %6s | %s\n",
                "bench", "|P|", "|I^Bmin|", "pth/ch-", "pth/ch+",
                "sc_seq", "sc_drop", "sc_mrg", "vc_drop", "vc_mrg",
                "sc×", "vc×", "lambda");

    std::ofstream csv;
    if (!csv_arg.empty()) {
        csv.open(csv_arg);
        csv << "bench,P,V,paths_drop,paths_merge,sc_seq_ms,sc_drop_ms,sc_merge_ms,"
               "vec_drop_ms,vec_merge_ms,sc_mergex,vec_mergex,lambda\n";
    }

    bool all_ok = true;
    for (const Bench& b : benches) {
        const std::string rex = ".*(" + read_file(b.regex_file) + ").*";
        NFA   nfa   = ThompsonBuilder(rex).build();
        RIDFA ridfa = build_ridfa(nfa);
        minimize_ridfa_initial(ridfa);

        std::string text = read_file(b.input_file);
        if (maxlen > 0 && static_cast<long>(text.size()) > maxlen)
            text.resize(static_cast<std::size_t>(maxlen));
        const double L = static_cast<double>(text.size());
        const int    V = static_cast<int>(ridfa.ib_min.size());

        // λ-map validation of every variant against the scalar-seq ground truth,
        // on the whole input and on a many-chunk split (partial-phase edges).
        bool ok = true;
        for (int nchunks : {1, 97}) {
            for (const auto& ch : split_chunks(text, nchunks)) {
                const auto gt = reach_scalar_seq(ridfa, ch);
                ok &= reach_scalar_phased(ridfa, ch, false) == gt;
                ok &= reach_scalar_phased(ridfa, ch, true)  == gt;
                ok &= reach_ridfa_scalar(ridfa, ch)         == gt;   // production
                if (simd) {
                    ok &= reach_vector(ridfa, ch, false) == gt;
                    ok &= reach_vector(ridfa, ch, true)  == gt;
                }
            }
        }
        all_ok &= ok;

        // Mean active paths per character, without/with merging (phase granularity).
        double pc_drop = 0, pc_merge = 0;
        reach_scalar_phased(ridfa, text, false, &pc_drop);
        reach_scalar_phased(ridfa, text, true,  &pc_merge);
        pc_drop /= L; pc_merge /= L;

        // Timings on the whole capped input as one chunk.
        volatile std::size_t sink = 0;
        const double sc_seq  = time_ms([&] { sink += reach_scalar_seq(ridfa, text).size(); }, reps);
        const double sc_drop = time_ms([&] { sink += reach_scalar_phased(ridfa, text, false).size(); }, reps);
        const double sc_mrg  = time_ms([&] { sink += reach_ridfa_scalar(ridfa, text).size(); }, reps);
        double vc_drop = 0, vc_mrg = 0;
        if (simd) {
            vc_drop = time_ms([&] { sink += reach_vector(ridfa, text, false).size(); }, reps);
            vc_mrg  = time_ms([&] { sink += reach_vector(ridfa, text, true).size(); }, reps);
        }
        (void)sink;

        const double scx = (sc_mrg > 0) ? sc_drop / sc_mrg : 0.0;
        const double vcx = (vc_mrg > 0) ? vc_drop / vc_mrg : 0.0;
        std::printf("  %-18s %6d %8d | %9.2f %9.2f | %8.3f %8.3f %8.3f | %8.3f %8.3f | %5.2fx %5.2fx | %s\n",
                    b.name.c_str(), ridfa.size(), V, pc_drop, pc_merge,
                    sc_seq, sc_drop, sc_mrg, vc_drop, vc_mrg, scx, vcx,
                    ok ? "MATCH" : "FAIL");
        if (csv) csv << b.name << ',' << ridfa.size() << ',' << V << ','
                     << pc_drop << ',' << pc_merge << ','
                     << sc_seq << ',' << sc_drop << ',' << sc_mrg << ','
                     << vc_drop << ',' << vc_mrg << ','
                     << scx << ',' << vcx << ',' << (ok ? "MATCH" : "FAIL") << '\n';
    }

    std::printf("\n  columns:  pth/ch-, pth/ch+ = mean active paths per char, drop-only vs"
                " drop+merge\n            sc_seq = per-seed full-chunk scalar   sc_drop/vc_drop ="
                " phased, dead-drop only\n            sc_mrg/vc_mrg = production kernels (drop+merge)"
                "   sc×/vc× = drop ÷ merge\n            (all ms per whole-input reach;"
                " the drop → merge pair isolates the merging gain)\n");
    std::printf("  lambda maps (all variants vs scalar-seq ground truth): %s\n",
                all_ok ? "ALL MATCH" : "MISMATCH!");
    return all_ok ? 0 : 2;
}
