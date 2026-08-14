// ─────────────────────────────────────────────────────────────────────────────
// gather_spike.cpp — go/no-go spike for vectorising the RI-DFA reach phase.
//
// Puts the many speculative paths of a chunk into vector lanes and computes the
// transition lookup with one indexed load (gather) per character. Reports three
// numbers so you can decide whether a full vector reach phase is worth it:
//
//   1. avg lines / gather   — PORTABLE software model (runs on any CPU, incl.
//      Apple Silicon). For each 16-lane gather it counts the distinct 64-byte
//      cache lines the 16 indices touch, for BOTH layouts. This is the
//      coalescing quality: symbol-major wins only if this is well below 16.
//   2. scalar ns/transition — branchless symbol-major baseline (sink table).
//   3. gather ns/transition — Highway gather kernel (engages only when the
//      compiled target + CPU have native gather, i.e. x86 AVX2/AVX-512;
//      otherwise reported as "not available").
//
// The gather kernel (src/ridfa_simd.hpp, google/highway) compiles on every
// target; ridfa_simd::available() gates the sweep at runtime, so the file is
// safe to build and run anywhere (model + scalar always report).
//
// Options (all optional):
//   --regex <file|string>  regex source (file path preferred, else a literal).
//                          Default: synthetic [ab]*a[ab]{k}.
//   --input <file>         representative text to scan as the chunk.
//                          Default: random bytes drawn from the regex's alphabet Σ.
//   --k <n>                synthetic explosion exponent (when no --regex). Default 11.
//   --chunk <n>            synthetic/random chunk length (when no --input). Default 1<<20.
//   --reps <n>             repetitions. Default 5.
//
// A real regex + representative input is the meaningful go/no-go: wide alphabets
// and structured text keep the speculative lanes diverse (unlike the synthetic,
// whose lanes converge), which is what actually stresses the gather.
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"
#include "../src/ridfa_simd.hpp"   // shared gather kernel (gather_ilp_dispatch)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

// ── Optional per-region hardware counters (Linux perf_event) ─────────────────
// Used by the ILP sweep to tell *why* G>3 collapses: a jump in instructions/
// gather at the cliff means the compiler added instructions (spill / gather-mask
// refill = codegen); flat instructions but ~3x cycles/gather means the same
// instruction stream is stalling (a shared resource — e.g. one gather writemask
// register — serialises the chains = hardware/scheduling, not codegen). Counts
// user-space only, so it needs no privilege beyond perf_event_paranoid <= 2
// (the usual default); if unavailable the sweep just omits the two columns.
#if defined(__linux__)
#include <asm/unistd.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct PerfRegion {
    int fd_insn = -1, fd_cyc = -1;
    static long open_one(std::uint64_t config, int group) {
        perf_event_attr a{};
        a.type = PERF_TYPE_HARDWARE;
        a.size = sizeof(a);
        a.config = config;
        a.disabled = (group < 0) ? 1 : 0;
        a.exclude_kernel = 1;
        a.exclude_hv = 1;
        return syscall(__NR_perf_event_open, &a, 0, -1, group, 0);
    }
    bool start() {
        fd_insn = static_cast<int>(open_one(PERF_COUNT_HW_INSTRUCTIONS, -1));
        if (fd_insn < 0) return false;
        fd_cyc = static_cast<int>(open_one(PERF_COUNT_HW_CPU_CYCLES, fd_insn));
        ioctl(fd_insn, PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
        ioctl(fd_insn, PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
        return true;
    }
    void stop(std::uint64_t& insn, std::uint64_t& cyc) {
        ioctl(fd_insn, PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
        insn = cyc = 0;
        if (read(fd_insn, &insn, sizeof(insn)) != (ssize_t)sizeof(insn)) insn = 0;
        if (fd_cyc >= 0 && read(fd_cyc, &cyc, sizeof(cyc)) != (ssize_t)sizeof(cyc)) cyc = 0;
        if (fd_cyc >= 0) close(fd_cyc);
        close(fd_insn);
        fd_insn = fd_cyc = -1;
    }
};
#else
struct PerfRegion {                       // non-Linux: counters unavailable
    bool start() { return false; }
    void stop(std::uint64_t& insn, std::uint64_t& cyc) { insn = cyc = 0; }
};
#endif

static constexpr int VLEN = ridfa_simd::VLEN;  // lanes per tile (16 on AVX-512, 8 on AVX2)
static constexpr int LINE = 64;             // cache-line bytes

static std::string explosion_regex(int k) {
    std::string r = "[ab]*a";
    for (int i = 0; i < k; ++i) r += "[ab]";
    return r;
}

// Read a whole file, trimming trailing newlines (mirrors benchmark.cpp).
static std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open file: %s\n", path.c_str()); std::exit(1); }
    std::ostringstream ss; ss << f.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// Count distinct values among n (<=16) u32 line ids — no allocation.
static int distinct(const std::uint32_t* a, int n) {
    int m = 0; std::uint32_t seen[VLEN];
    for (int i = 0; i < n; ++i) {
        bool f = false;
        for (int j = 0; j < m; ++j) if (seen[j] == a[i]) { f = true; break; }
        if (!f) seen[m++] = a[i];
    }
    return m;
}

// The multi-tile gather kernel now lives in src/ridfa_simd.hpp (shared with the
// engine). This spike times ridfa_simd::gather_ilp_dispatch around the call.

int main(int argc, char** argv) {
    std::string regex_arg, input_arg, csv_arg;
    int k = 11, chunklen = (1 << 20), reps = 5;
    int sweep_tiles_arg = 0;   // 0 = auto (inflate to fill the widest G in the sweep)
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&](const char* name) -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", name); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--regex") regex_arg = val("--regex");
        else if (a == "--input") input_arg = val("--input");
        else if (a == "--k")     k        = std::atoi(val("--k").c_str());
        else if (a == "--chunk") chunklen = std::atoi(val("--chunk").c_str());
        else if (a == "--reps")  reps     = std::atoi(val("--reps").c_str());
        else if (a == "--csv")   csv_arg  = val("--csv");   // write ILP sweep rows here
        else if (a == "--sweep-tiles") sweep_tiles_arg = std::atoi(val("--sweep-tiles").c_str());
        else { std::fprintf(stderr, "unknown arg: %s\n", a.c_str()); std::exit(1); }
    }

    // ── Regex source: --regex (file path or literal), else synthetic ──────────
    std::string rex, rex_label;
    if (!regex_arg.empty()) {
        std::ifstream probe(regex_arg);
        if (probe.good()) { rex = read_file(regex_arg); rex_label = "file " + regex_arg; }
        else              { rex = regex_arg;            rex_label = "literal"; }
    } else {
        rex = explosion_regex(k);
        rex_label = "synthetic [ab]*a[ab]{" + std::to_string(k) + "}";
    }

    NFA   nfa   = ThompsonBuilder(rex).build();
    RIDFA ridfa = build_ridfa(nfa);
    minimize_ridfa_initial(ridfa);
    const int P = ridfa.size();

    // Sink-augmented symbol-major table — built once by build_ridfa, shared by
    // the engine and this spike (src/ridfa_simd.hpp).
    const std::uint16_t* col      = ridfa.trans_sink.data();
    const std::size_t    col_size = ridfa.trans_sink.size();
    const int            Ps       = ridfa.sink_stride;
    const int            SINK     = ridfa.sink_idx;

    // Speculative paths = unique I^Bmin entries, padded to a multiple of VLEN by
    // cycling real starts (keeps every lane a genuine state — no sink bias in
    // the coalescing model).
    const std::vector<int>& real = ridfa.ib_min;
    const int V     = static_cast<int>(real.size());
    const int tiles = (V + VLEN - 1) / VLEN;
    std::vector<std::uint32_t> starts(static_cast<std::size_t>(tiles) * VLEN);
    for (std::size_t i = 0; i < starts.size(); ++i) starts[i] = real[i % V];

    // ── Text source: --input file, else random bytes over the alphabet Σ ──────
    std::string chunk, text_label;
    if (!input_arg.empty()) {
        chunk = read_file(input_arg);
        text_label = "file " + input_arg;
    } else {
        chunk.assign(static_cast<std::size_t>(chunklen), 'a');
        std::mt19937 rng(0xC0FFEE);
        if (!ridfa.sigma.empty())
            for (auto& ch : chunk)
                ch = static_cast<char>(ridfa.sigma[rng() % ridfa.sigma.size()]);
        text_label = "random over Sigma (len " + std::to_string(chunklen) + ")";
    }
    const int L = static_cast<int>(chunk.size());
    if (L == 0) { std::fprintf(stderr, "empty input text — nothing to scan\n"); return 1; }

    std::printf("regex:  %s  ->  %.60s%s\n", rex_label.c_str(), rex.c_str(),
                rex.size() > 60 ? "..." : "");
    std::printf("input:  %s\n", text_label.c_str());
    std::printf("|P|=%d  |Sigma|=%zu  n_classes=%d  sink=%d  stride=%d  paths(V)=%d  tiles=%d  chunk=%d  reps=%d\n",
                P, ridfa.sigma.size(), ridfa.n_classes, SINK, Ps, V, tiles, L, reps);
    std::printf("sink symbol-major table = %zu KB  (uint16, %d compressed columns vs 256 bytes)\n",
                (col_size * sizeof(std::uint16_t)) >> 10, ridfa.n_classes);

    // ── 1. PORTABLE coalescing model: distinct 64-byte lines per 16-lane gather
    //       symbol-major idx = sym_class[c]*Ps + s  (uint16 → 32 states / line)
    //       row-major   idx = s*256 + c             (int32  → 16 states / line)
    {
        const int sym_per_line = LINE / static_cast<int>(sizeof(std::uint16_t)); // 32
        const int row_per_line = LINE / static_cast<int>(sizeof(std::int32_t));  // 16
        double sym_sum = 0, row_sum = 0; long ng = 0;
        std::vector<std::uint32_t> st(VLEN), sl(VLEN), rl(VLEN);
        for (int t = 0; t < tiles; ++t) {
            for (int l = 0; l < VLEN; ++l) st[l] = starts[t * VLEN + l];
            for (int i = 0; i < L; ++i) {
                const unsigned c   = static_cast<unsigned char>(chunk[i]);
                const unsigned cls = ridfa.sym_class[c];   // compressed column
                for (int l = 0; l < VLEN; ++l) {
                    sl[l] = static_cast<std::uint32_t>((cls * Ps + st[l]) / sym_per_line);
                    rl[l] = static_cast<std::uint32_t>((st[l] * 256u + c) / row_per_line);
                }
                sym_sum += distinct(sl.data(), VLEN);
                row_sum += distinct(rl.data(), VLEN);
                ++ng;
                for (int l = 0; l < VLEN; ++l)
                    st[l] = col[static_cast<std::size_t>(cls) * Ps + st[l]];
            }
        }
        std::printf("\n[coalescing model]  distinct 64B lines per 16-lane gather (lower = better)\n");
        std::printf("  symbol-major uint16 : %5.2f / 16\n", sym_sum / ng);
        std::printf("  row-major   int32   : %5.2f / 16   (what the old layout would gather)\n",
                    row_sum / ng);
    }

    // ── 1b. LIVE-LANE OCCUPANCY PROBE — the data-driven yes/no ────────────────
    // Simulates the V speculative paths position-synchronised, compacting dead
    // lanes EVERY character (per-char compaction = the densest tiles SIMD could
    // ever have — the best case). Reports how many lanes stay alive together and
    // a rough model speedup. If even this ideal can't keep occupancy high, a
    // vectorised reach cannot win: the surviving tail runs as sparse, latency-
    // bound 1-tile gathers that scalar's cheap dependent load beats.
    {
        std::vector<std::uint32_t> st(real.begin(), real.end());
        std::vector<int> pid(V), length(V, L);   // per-path id and length (default L = survived)
        for (int i = 0; i < V; ++i) pid[i] = i;
        int       n = V;                         // active (alive) lane count
        double    sum_live = 0, sum_live2 = 0, simd_ns = 0;
        long long gathers = 0, tr_wide = 0, tr_sub = 0;
        const double T_DENSE = 2.7, T_LAT = 9.0, T_SCALAR = 1.5;   // ns, from the spike
        for (int t = 0; t < L && n > 0; ++t) {
            const std::size_t      cls  = ridfa.sym_class[static_cast<unsigned char>(chunk[t])];
            const std::uint16_t*   base = col + cls * Ps;
            sum_live  += n;
            sum_live2 += static_cast<double>(n) * n;
            if (n >= 5 * VLEN) tr_wide += n; else if (n < VLEN) tr_sub += n;
            const int tiles = (n + VLEN - 1) / VLEN;
            gathers += tiles;
            // position time: the tile gathers overlap (independent), so the
            // position costs max(tiles*throughput, one gather latency).
            simd_ns += (tiles * T_DENSE > T_LAT) ? tiles * T_DENSE : T_LAT;
            int w = 0;                            // advance + drop dead (per-char compaction)
            for (int i = 0; i < n; ++i) {
                const std::uint32_t s = base[st[i]];
                if (s != static_cast<std::uint32_t>(SINK)) { st[w] = s; pid[w] = pid[i]; ++w; }
                else length[pid[i]] = t + 1;      // path pid[i] died after reading char t
            }
            n = w;
        }
        const double ww_live   = sum_live > 0 ? sum_live2 / sum_live : 0;
        const double fill      = gathers  > 0 ? sum_live / gathers   : 0;
        const double scalar_ns = sum_live * T_SCALAR;
        const double spd       = simd_ns  > 0 ? scalar_ns / simd_ns  : 0;
        std::printf("\n[live-lane occupancy probe]  ideal per-char compaction (densest possible tiles)\n");
        std::printf("  scalar transitions (sum live)      : %.0f\n", sum_live);
        std::printf("  mean live lanes                    : %.1f / %d\n", sum_live / L, V);
        std::printf("  work-weighted live lanes           : %.1f   (lanes alive beside a typical transition)\n", ww_live);
        std::printf("  avg useful lanes / gather          : %.1f / 16\n", fill);
        std::printf("  transitions at live>=80 (full ILP) : %.1f%%\n", sum_live > 0 ? 100.0 * tr_wide / sum_live : 0);
        std::printf("  transitions at 0<live<16 (sub-tile): %.1f%%\n", sum_live > 0 ? 100.0 * tr_sub  / sum_live : 0);
        std::printf("  reach work (sum live)              : %.0f  (%.3fx chunk length)\n",
                    sum_live, sum_live / (double)L);
        std::printf("  [kernel model on those transitions : scalar %.3f ms vs ideal-SIMD %.3f ms = %.2fx]\n",
                    scalar_ns / 1e6, simd_ns / 1e6, spd);

        // Two independent gates decide whether vectorising reach can help
        // END-TO-END: (1) is there enough transition work for it to matter, and
        // (2) is occupancy dense enough that the gather is efficient.
        const char* verdict;
        const char* why;
        if (sum_live < (double)L) {
            verdict = "CANNOT";
            why = "reach is TRIVIAL — paths die almost immediately (work << one chunk pass); "
                  "reach isn't the bottleneck (per-chunk setup/overhead dominates), so vectorising "
                  "the transitions can't move end-to-end no matter how fast the kernel is";
        } else if (ww_live < VLEN) {
            verdict = "CANNOT";
            why = "occupancy collapses to a SPARSE tail (few lanes alive together) — the gather is "
                  "latency-bound on 1-tile survivors and scalar's cheap dependent load wins";
        } else if (ww_live >= 5 * VLEN) {
            verdict = "CAN";
            why = "DENSE and substantial — many lanes alive together over real work; the gather "
                  "hides latency across full tiles and wins";
        } else {
            verdict = "MARGINAL";
            why = "partial occupancy — some ILP but tiles rarely full; gather roughly ties scalar";
        }
        std::printf("  VERDICT: vectorised reach %s help end-to-end on this workload\n", verdict);
        std::printf("           (%s)\n", why);

        // ── Refill ceiling + path-length distribution ────────────────────────
        // Lane refill (backfill a dead lane with the next unstarted path) keeps
        // tiles full while paths remain, but cannot parallelise a single long
        // path. With W = 16*G lanes its speedup ceiling is
        //   min(W, total_work / longest_path)
        // (a W-machine makespan ≈ max(longest_path, total_work/W)). So it wins
        // only when work is spread over many paths with no dominant survivor.
        const int W = VLEN * ridfa_simd::G_DEFAULT;
        int    longest = 0;
        double total_work = 0;
        for (int i = 0; i < V; ++i) { total_work += length[i]; longest = std::max(longest, length[i]); }
        const double refill_ceiling = longest > 0 ? std::min((double)W, total_work / longest) : 0;

        // Work-weighted length buckets (where the reach work actually sits).
        struct Bucket { const char* name; int lo, hi; long long cnt; double work; };
        Bucket bk[] = {
            {"died@1 (instant)",        1, 1,        0, 0},
            {"2..15",                   2, 15,       0, 0},
            {"16..255",                 16, 255,     0, 0},
            {"256..chunk-1",            256, L - 1,  0, 0},
            {"survived (==L)",          L, L,        0, 0},
        };
        for (int i = 0; i < V; ++i)
            for (auto& b : bk)
                if (length[i] >= b.lo && length[i] <= b.hi) { b.cnt++; b.work += length[i]; break; }

        std::printf("\n[refill ceiling + path-length distribution]  (lanes W = 16*G = %d)\n", W);
        std::printf("  longest path                  : %d chars  (%.1f%% of all reach work)\n",
                    longest, total_work > 0 ? 100.0 * longest / total_work : 0);
        std::printf("  refill speedup ceiling        : %.1fx   = min(W=%d, work/longest=%.1f)\n",
                    refill_ceiling, W, longest > 0 ? total_work / longest : 0);
        std::printf("  path-length distribution (count, %% of work):\n");
        for (const auto& b : bk)
            std::printf("    %-18s : %6lld paths   %5.1f%% of work\n",
                        b.name, b.cnt, total_work > 0 ? 100.0 * b.work / total_work : 0);
        const char* rv =
            total_work < (double)L      ? "refill irrelevant — reach work is trivial (overhead-bound)"
          : refill_ceiling >= 5 * VLEN  ? "refill CAN help — work spreads over many paths; lanes stay full"
          : refill_ceiling >= VLEN      ? "refill MARGINAL — moderate diversity; partial fill"
                                        : "refill CANNOT help — a few long survivors bound it; lanes drain to a sparse tail";
        std::printf("  REFILL VERDICT: %s\n", rv);
    }

    // ── Ground-truth λ from the canonical engine (ridfa_run_idx) ─────────────
    //    Per path: start state → end state, or -1 if dead. Computed once; every
    //    kernel's λ output is checked against it — the FULL start→end mapping the
    //    join phase consumes, not just a checksum. (SINK in a kernel = dead = -1.)
    std::printf("\n  computing ground-truth lambda (1 pass via ridfa_run_idx)...\n");
    std::vector<int> gt(static_cast<std::size_t>(tiles) * VLEN);
    for (std::size_t i = 0; i < gt.size(); ++i)
        gt[i] = ridfa_run_idx(ridfa, static_cast<int>(starts[i]), chunk);

    std::vector<std::uint32_t> out(static_cast<std::size_t>(tiles) * VLEN);
    auto lambda_bad = [&](const std::vector<std::uint32_t>& o) -> long {
        long bad = 0;
        for (std::size_t i = 0; i < gt.size(); ++i) {
            const int got = (o[i] == static_cast<std::uint32_t>(SINK)) ? -1
                                                                       : static_cast<int>(o[i]);
            if (got != gt[i]) ++bad;
        }
        return bad;
    };

    // ── 2. Scalar symbol-major baseline (branchless; emits λ into out[]) ──────
    double ns_scalar;
    {
        const auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r)
            for (int t = 0; t < tiles; ++t)
                for (int l = 0; l < VLEN; ++l) {
                    std::uint32_t s = starts[t * VLEN + l];
                    for (int i = 0; i < L; ++i) {
                        const std::size_t cls = ridfa.sym_class[static_cast<unsigned char>(chunk[i])];
                        s = col[cls * Ps + s];
                    }
                    out[t * VLEN + l] = s;
                }
        const auto t1 = std::chrono::steady_clock::now();
        ns_scalar = std::chrono::duration<double, std::nano>(t1 - t0).count()
                    / (double)reps / tiles / VLEN / L;
    }
    const long bad_scalar = lambda_bad(out);

    // ── 3. Throughput + λ-validated ILP sweep ────────────────────────────────
    std::printf("\n[throughput]  ns per transition (lane-transition);  lambda = full start->end map vs engine\n");
    std::printf("  scalar symbol-major : %7.4f   (lambda %s)\n",
                ns_scalar, bad_scalar ? "FAIL" : "OK");

    std::ofstream csv;
    if (!csv_arg.empty()) {
        csv.open(csv_arg);
        csv << "G,ns_lane,ns_gather,vs_scalar,vs_g1,scalar_ns,lambda\n";
    }
    if (!ridfa_simd::available()) {
        std::printf("  vector gather       : not available on this build/CPU (needs x86 AVX2/AVX-512) — ILP CSV has no rows\n");
        return 0;
    }
    // Inflate the tile count so the sweep actually measures the ILP knee. The
    // real workload has only `tiles` tiles (here often < the widest G), so on
    // its own the sweep can't fill a G-wide group and every G > tiles reads the
    // serial-tail rate — a workload cap, not a hardware knee. Replicate the real
    // start states (cycling) up to `sweep_tiles` so groups of every swept G are
    // full; the replicated tiles are independent and deterministic, so the λ
    // check against the (replicated) ground truth still validates correctness.
    const int base_lanes = tiles * VLEN;
    const int sweep_tiles = sweep_tiles_arg > 0 ? sweep_tiles_arg : std::max(tiles, 64);
    const int sweep_lanes = sweep_tiles * VLEN;
    std::vector<std::uint32_t> starts_big(static_cast<std::size_t>(sweep_lanes));
    std::vector<std::uint32_t> out_big(static_cast<std::size_t>(sweep_lanes));
    std::vector<int>           gt_big(static_cast<std::size_t>(sweep_lanes));
    for (int i = 0; i < sweep_lanes; ++i) {
        starts_big[i] = starts[i % base_lanes];
        gt_big[i]     = gt[i % base_lanes];
    }
    auto lambda_bad_big = [&](const std::vector<std::uint32_t>& o) -> long {
        long bad = 0;
        for (int i = 0; i < sweep_lanes; ++i) {
            const int got = (o[i] == static_cast<std::uint32_t>(SINK)) ? -1 : static_cast<int>(o[i]);
            if (got != gt_big[i]) ++bad;
        }
        return bad;
    };

    std::printf("\n[%s multi-tile ILP sweep]  G tiles interleaved in G vectors (char-synchronised)\n",
                ridfa_simd::target_name());
    std::printf("  (native tiles=%d; sweeping %d replicated tiles so every G forms full groups"
                " — raise with --sweep-tiles)\n", tiles, sweep_tiles);
    // Probe whether hardware counters are available (one throwaway region).
    bool have_perf = false;
    {
        PerfRegion pc;
        if (pc.start()) { std::uint64_t a = 0, b = 0; pc.stop(a, b); have_perf = (a > 0); }
    }
    if (have_perf)
        std::printf("    %3s %12s %12s %11s %9s  %-6s %8s %8s %6s\n",
                    "G", "ns/lane", "ns/gather", "vs scalar", "vs G=1", "lambda",
                    "instr/g", "cyc/g", "IPC");
    else
        std::printf("    %3s %12s %12s %11s %9s  %s\n",
                    "G", "ns/lane", "ns/gather", "vs scalar", "vs G=1", "lambda");
    double ns_g1 = 0, ns_g8 = 0;
    for (int G : {1, 2, 3, 4, 5, 6, 8, 12, 16}) {
        PerfRegion pc;
        const bool counting = have_perf && pc.start();
        const auto t0 = std::chrono::steady_clock::now();
        ridfa_simd::gather_ilp_dispatch(G, col, Ps, starts_big.data(), sweep_tiles,
                                        chunk.data(), L, ridfa.sym_class.data(),
                                        reps, out_big.data());
        const auto t1 = std::chrono::steady_clock::now();
        std::uint64_t insn = 0, cyc = 0;
        if (counting) pc.stop(insn, cyc);
        const double ns_total = std::chrono::duration<double, std::nano>(t1 - t0).count();
        const double gathers = (double)reps * sweep_tiles * L;   // one gather per tile per char
        const double ns_lane = ns_total / (double)reps / sweep_tiles / VLEN / L;
        if (G == 1) ns_g1 = ns_lane;
        if (G == 8) ns_g8 = ns_lane;
        const long bad = lambda_bad_big(out_big);
        if (counting) {
            const double ipg = insn / gathers, cpg = cyc / gathers;
            std::printf("    %3d %12.4f %12.4f %10.2fx %8.2fx  %-6s %8.1f %8.1f %6.2f\n",
                        G, ns_lane, ns_lane * VLEN, ns_scalar / ns_lane, ns_g1 / ns_lane,
                        bad ? "FAIL" : "MATCH", ipg, cpg, cpg > 0 ? ipg / cpg : 0.0);
        } else {
            std::printf("    %3d %12.4f %12.4f %10.2fx %8.2fx  %s\n",
                        G, ns_lane, ns_lane * VLEN, ns_scalar / ns_lane, ns_g1 / ns_lane,
                        bad ? "FAIL" : "MATCH");
        }
        if (csv) csv << G << ',' << ns_lane << ',' << ns_lane * VLEN << ','
                     << ns_scalar / ns_lane << ',' << ns_g1 / ns_lane << ','
                     << ns_scalar << ',' << (bad ? "FAIL" : "MATCH") << '\n';
    }
    std::printf("  (ns/gather x core GHz = cycles/gather; expect the curve to flatten near G = L/T ~ 5)\n");
    if (have_perf)
        std::printf("  (instr/g = retired instructions per gather; a jump at the cliff = codegen\n"
                    "   [spill/mask-refill]. flat instr/g but ~Nx cyc/g = the chains serialise on a\n"
                    "   shared resource [e.g. one gather writemask k-reg] = not codegen.)\n");

    // ── Lane-compaction kernel (the engine's actual reach path): drops dead
    //    lanes each phase so they don't grind to the chunk's end. Effective
    //    ns/lane is over the nominal V*L work, so the work compaction saves
    //    shows up as a lower number than the no-compact G=8.
    {
        std::vector<std::uint32_t> startsV(real.begin(), real.end());
        std::vector<std::uint32_t> outc(static_cast<std::size_t>(V));
        const auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r)
            ridfa_simd::gather_ilp_compact(col, Ps, SINK, startsV.data(), V,
                                           chunk.data(), L, ridfa.sym_class.data(),
                                           outc.data(), ridfa_simd::COMPACT_INTERVAL);
        const auto t1 = std::chrono::steady_clock::now();
        const double ns_eff =
            std::chrono::duration<double, std::nano>(t1 - t0).count()
            / (double)reps / ((double)V * L);
        long bad = 0;
        for (int i = 0; i < V; ++i) {
            const int e = (outc[i] == static_cast<std::uint32_t>(SINK)) ? -1 : (int)outc[i];
            if (e != gt[i]) ++bad;
        }
        std::printf("\n[lane compaction]  G=%d interval=%d  (the engine's reach kernel)\n",
                    ridfa_simd::G_DEFAULT, ridfa_simd::COMPACT_INTERVAL);
        std::printf("  effective ns/lane : %7.4f   (%.2fx vs G=8 no-compact)   lambda %s\n",
                    ns_eff, (ns_eff > 0 ? ns_g8 / ns_eff : 0.0), bad ? "FAIL" : "MATCH");
    }
    return 0;
}
