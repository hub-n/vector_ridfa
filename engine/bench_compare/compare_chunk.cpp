// ─────────────────────────────────────────────────────────────────────────────
// compare_chunk.cpp — single-chunk, single-tile SCALAR vs VECTOR A/B, with a
// memory-level-parallelism (MLP) decomposition of the scalar side.
//
// The reach phase's claim is that one vpgatherdd advances a 16-lane tile where
// scalar needs 16 next-state reads — so vector is at most 16× faster, never
// slower. On real hardware the measured speedup is far below 16× (≈3.45× on a
// Skylake-X-class AVX-512 part). This probe isolates WHY by timing the SAME 16-
// path tile over the SAME chunk with the SAME cache-optimized table under four
// kernels that differ only in how much memory-level parallelism the scalar side
// is allowed to exploit:
//
//   vector  : one single-tile AVX-512 gather per char (16 lanes / gather)
//   scalar char-major : 16 lanes advanced per char → 16 INDEPENDENT loads/char,
//                       so the out-of-order core overlaps them (max scalar MLP)
//   scalar path-major : each path run to completion as its own dependent chain,
//                       chains run back-to-back (little cross-path overlap)
//   scalar serial     : ONE dependency chain of 16·L loads — each load's address
//                       depends on the previous load's value, so at most one load
//                       is ever in flight (ZERO MLP, latency-bound). Timing only.
//
// Why no special hardware / no -O0: out-of-order execution is a HARDWARE
// property — -O0 (or an in-order core with a non-blocking cache) still overlaps
// independent loads. The only portable way to force strictly-sequential memory
// access is a data dependency between loads, which the `serial` kernel injects.
// The scalar kernels also pin `vectorize(disable)` + a per-load compiler barrier
// so the compiler can't quietly turn the char-major loop back into a gather.
//
// Reading the result:
//   • speedup(vector / serial)      — the no-MLP ceiling. If THIS is well below
//     16×, the residual is the gather itself not being a unit-cost op.
//   • speedup(vector / char-major)  — the honest, fair number (scalar allowed all
//     the MLP a real core extracts).
//   • char-major vs serial gap      — how much the scalar pipelines, i.e. the
//     part of the 16×→measured shortfall that IS due to scalar MLP.
//
// Artificial workload: a multigap .*g0.*g1.* signature whose `.*` gap-states
// survive any text, so a full 16-path tile stays alive for the whole chunk (no
// decay / no lane compaction → pure gather-vs-loads). Build with -march=native
// on an AVX-512 host for the gather to engage; elsewhere the vector column falls
// back to scalar (≈1×, correctness still checked).
//
// Usage: compare_chunk [--reps N] [--len N] [--gaps N] [--csv path]
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"
#include "../src/ridfa_simd.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#if defined(__linux__)
#  include <linux/perf_event.h>
#  include <sys/ioctl.h>
#  include <sys/syscall.h>
#  include <unistd.h>
#  include <cstring>
#endif

static constexpr int TILE = ridfa_simd::VLEN;  // 16 lanes per tile

// ── Hardware-counter cross-check (Linux perf_event_open) ─────────────────────
// Counts a PERF_TYPE_HARDWARE event on THIS thread around a kernel's timed loop,
// so the probe can report a CPU-cycle-based speedup independent of the wall
// clock (rules out steady_clock / frequency-scaling artifacts). Degrades
// gracefully: if the syscall is unavailable or blocked (perf_event_paranoid),
// ok()==false and the counter cross-check is skipped with a hint.
#if defined(__linux__)
struct PerfCounter {
    int fd = -1;
    PerfCounter(std::uint32_t type, std::uint64_t config) {
        perf_event_attr attr{};
        attr.size           = sizeof(attr);
        attr.type           = type;
        attr.config         = config;
        attr.disabled       = 1;
        attr.exclude_kernel = 1;     // user-space only — matches the timed region
        attr.exclude_hv     = 1;
        fd = static_cast<int>(syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0));
    }
    ~PerfCounter() { if (fd >= 0) close(fd); }
    bool ok() const { return fd >= 0; }
    void start() { if (fd >= 0) { ioctl(fd, PERF_EVENT_IOC_RESET, 0); ioctl(fd, PERF_EVENT_IOC_ENABLE, 0); } }
    std::uint64_t stop() {
        if (fd < 0) return 0;
        ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
        std::uint64_t v = 0;
        if (read(fd, &v, sizeof(v)) != sizeof(v)) return 0;
        return v;
    }
};
#else
struct PerfCounter {
    PerfCounter(std::uint32_t, std::uint64_t) {}
    bool ok() const { return false; }
    void start() {}
    std::uint64_t stop() { return 0; }
};
#endif

// Disable auto-vectorization of the next loop (clang). On GCC the char-major
// kernel below additionally carries a function-level no-tree-vectorize attribute,
// which is the actually-reliable guarantee (the #pragma GCC novector form only
// exists since GCC 14).
#if defined(__clang__)
#  define NO_VEC _Pragma("clang loop vectorize(disable) interleave(disable)")
#else
#  define NO_VEC
#endif

// Deterministic pseudo-random chunk (LCG) over letters. Exact bytes are
// irrelevant — the gap-states survive everything — but a fixed stream keeps the
// A/B reproducible.
static std::string make_chunk(std::size_t len) {
    std::string s;
    s.resize(len);
    std::uint64_t x = 0x9E3779B97F4A7C15ull;
    for (std::size_t i = 0; i < len; ++i) {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        s[i] = static_cast<char>('a' + ((x >> 33) % 26));
    }
    return s;
}

// .*g0.*g1.*…  — each `.*` is a wildcard self-looping group-state whose
// speculative seed survives any text; distinct letters keep them Nerode-distinct.
static std::string make_regex(int gaps) {
    std::string r = ".*";
    for (int i = 0; i < gaps; ++i) { r += static_cast<char>('A' + (i % 26)); r += ".*"; }
    return r;
}

// Scalar char-major kernel — 16 INDEPENDENT scalar loads per char (the MLP path).
// Isolated into its own named, non-inlined symbol and pinned non-vectorizable so
// it can never become an auto-emitted gather: on GCC via a function-level
// no-tree-vectorize attribute (reliable on every GCC version), on clang via the
// NO_VEC loop pragma. Verify with:  objdump -d bin/compare_chunk |
// grep -A40 charmajor_kernel | grep -c gather   →   must be 0.
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline, optimize("no-tree-vectorize", "no-tree-slp-vectorize")))
#endif
static void charmajor_kernel(const std::uint16_t* T, int Ps, const char* chunk, int L,
                             const std::uint8_t* sym_class,
                             const std::uint32_t* start, std::uint32_t* out) {
    std::uint32_t st[ridfa_simd::VLEN];
    for (int p = 0; p < TILE; ++p) st[p] = start[p];
    for (int i = 0; i < L; ++i) {
        const std::uint16_t* base = T + static_cast<std::size_t>(
            sym_class[static_cast<unsigned char>(chunk[i])]) * Ps;
        NO_VEC
        for (int p = 0; p < TILE; ++p) st[p] = base[st[p]];
    }
    for (int p = 0; p < TILE; ++p) out[p] = st[p];
}

int main(int argc, char** argv) {
    std::size_t len  = 1000000;
    int         reps = 20;
    int         gaps = 20;
    std::string csv_arg;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&](const char* n) -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", n); std::exit(1); }
            return argv[++i];
        };
        if      (a == "--reps") reps = std::atoi(val("--reps").c_str());
        else if (a == "--len")  len  = static_cast<std::size_t>(std::atoll(val("--len").c_str()));
        else if (a == "--gaps") gaps = std::atoi(val("--gaps").c_str());
        else if (a == "--csv")  csv_arg = val("--csv");
        else { std::fprintf(stderr, "unknown arg: %s\n", a.c_str()); std::exit(1); }
    }

    // ── Build the artificial automaton + chunk ───────────────────────────────
    const std::string rex   = make_regex(gaps);
    NFA               nfa    = ThompsonBuilder(rex).build();
    RIDFA             ridfa  = build_ridfa(nfa);
    minimize_ridfa_initial(ridfa);
    const std::string chunk = make_chunk(len);
    const int         L     = static_cast<int>(chunk.size());

    // ── One 16-path tile of seeds that survive the whole chunk ───────────────
    std::vector<std::uint32_t> tile;
    for (int seed : ridfa.ib_min) {
        if (static_cast<int>(tile.size()) == TILE) break;
        if (ridfa_run_idx(ridfa, seed, chunk) != -1) tile.push_back(static_cast<std::uint32_t>(seed));
    }
    if (static_cast<int>(tile.size()) < TILE) {
        std::fprintf(stderr, "only %zu/%d seeds survive — raise --gaps to fill a tile\n",
                     tile.size(), TILE);
        return 1;
    }

    const std::uint16_t* T   = ridfa.trans_sink.data();
    const int            Ps  = ridfa.sink_stride;
    const std::uint32_t  SINK = static_cast<std::uint32_t>(ridfa.sink_idx);

    std::printf("RI-DFA single-chunk single-tile A/B  (scalar MLP decomposition vs vector gather)\n");
    std::printf("  regex : %.60s%s\n", rex.c_str(), rex.size() > 60 ? "…" : "");
    std::printf("  chunk : %d chars   |P|=%d   |I^Bmin|=%zu   tile=%d paths (all alive)\n",
                L, ridfa.size(), ridfa.ib_min.size(), TILE);
    std::printf("  vector: %s\n\n", ridfa_simd::available()
                ? ridfa_simd::target_name()
                : "NOT available on this CPU/build — vector column falls back to scalar (~1x)");

    std::vector<std::uint32_t> vout(TILE);

    // VECTOR — one single-tile gather per char over the chunk (lane compaction
    // bypassed: every lane alive → pure gather loop).
    auto run_vector = [&]() {
        if (ridfa_simd::available()) {
            // Call the G=1 template directly (not the dispatch switch) so the
            // binary contains exactly ONE gather site — the one below.
            ridfa_simd::gather_ilp<1>(T, Ps, tile.data(), /*tiles=*/1,
                                      chunk.data(), L, ridfa.sym_class.data(),
                                      /*reps=*/1, vout.data());
            return;
        }
        for (int p = 0; p < TILE; ++p) {                       // scalar fallback
            const int e = ridfa_run_idx(ridfa, static_cast<int>(tile[p]), chunk);
            vout[p] = (e < 0) ? SINK : static_cast<std::uint32_t>(e);
        }
    };

    // SCALAR char-major — 16 independent loads per char (max MLP). Correct result.
    // Delegates to the pinned-non-vectorizable charmajor_kernel (named symbol).
    std::vector<std::uint32_t> cmaj(TILE);
    auto run_charmajor = [&]() {
        charmajor_kernel(T, Ps, chunk.data(), L, ridfa.sym_class.data(), tile.data(), cmaj.data());
    };

    // SCALAR path-major — each path a dependent chain, chains run back-to-back.
    std::vector<int> pmaj(TILE);
    auto run_pathmajor = [&]() {
        for (int p = 0; p < TILE; ++p) pmaj[p] = ridfa_run_idx(ridfa, static_cast<int>(tile[p]), chunk);
    };

    // SCALAR serial — ONE dependency chain of 16·L loads (zero MLP). Timing only:
    // each load's address is the previous load's value, so ≤1 load is in flight.
    auto run_serial = [&]() -> std::uint64_t {
        std::uint32_t s = tile[0];
        for (int i = 0; i < L; ++i) {
            const std::uint16_t* base = T + static_cast<std::size_t>(
                ridfa.sym_class[static_cast<unsigned char>(chunk[i])]) * Ps;
            for (int p = 0; p < TILE; ++p) s = base[s];        // strict chain
        }
        return s;
    };

    // SCALAR 1-live-path — a single alive path over the chunk. One dependency
    // chain (cur depends on the previous char), so it is inherently latency-bound
    // with NO MLP, no tricks: it yields the pure per-path-step latency directly.
    // Pairs with the vector's 16-lane run for a path-steps/sec throughput ratio.
    int onepath_end = 0;
    auto run_onepath = [&]() {
        onepath_end = ridfa_run_idx(ridfa, static_cast<int>(tile[0]), chunk);
    };

    // ── Correctness: vector ≡ char-major ≡ path-major final states ───────────
    run_vector(); run_charmajor(); run_pathmajor();
    bool correct = true;
    for (int p = 0; p < TILE; ++p) {
        const int v = (vout[p] == SINK) ? -1 : static_cast<int>(vout[p]);
        const int c = (cmaj[p] == SINK) ? -1 : static_cast<int>(cmaj[p]);
        if (v != pmaj[p] || c != pmaj[p]) correct = false;
    }

    // ── Timing + HW counters ─────────────────────────────────────────────────
    // Each kernel is timed (wall clock) AND counted (CPU cycles + instructions)
    // over the same rep loop, so the cycle-based speedup can confirm the wall-
    // clock one independently.
#if defined(__linux__)
    PerfCounter pc_cyc(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES);
    PerfCounter pc_ins(PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS);
#else
    PerfCounter pc_cyc(0, 0), pc_ins(0, 0);
#endif
    const bool perf_ok = pc_cyc.ok();

    struct Sample { double ms; std::uint64_t cyc; std::uint64_t ins; };
    volatile std::uint64_t sink = 0;
    auto measure = [&](auto&& fn) -> Sample {
        fn();  // warm-up (and prime the cache)
        pc_ins.start();
        pc_cyc.start();
        const auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; ++r) fn();
        const auto t1 = std::chrono::steady_clock::now();
        const std::uint64_t cyc = pc_cyc.stop();
        const std::uint64_t ins = pc_ins.stop();
        const auto rr = static_cast<std::uint64_t>(reps);
        return { std::chrono::duration<double, std::milli>(t1 - t0).count() / reps, cyc / rr, ins / rr };
    };

    const Sample V = measure([&]() { run_vector();    for (auto x : vout) sink += x; });
    const Sample C = measure([&]() { run_charmajor(); for (auto x : cmaj) sink += x; });
    const Sample P = measure([&]() { run_pathmajor(); for (auto x : pmaj) sink += x; });
    const Sample S = measure([&]() { sink += run_serial(); });
    const Sample O = measure([&]() { run_onepath(); sink += static_cast<std::uint64_t>(onepath_end + 1); });
    if (sink == 0x7fffffffffffffffULL) std::fputc(0, stderr);

    const double v_ms = V.ms, c_ms = C.ms, p_ms = P.ms, s_ms = S.ms, o_ms = O.ms;

    // Every figure below is a speedup = a ratio of two kernels' path-step
    // throughputs (paths advanced one char per second). For two kernels A, B the
    // ratio A/B = (pathsA·msB)/(pathsB·msA); all kernels run 16 paths except the
    // 1-live-path baseline, which runs 1. So a line "A / B : Nx" reads "A's
    // throughput is N× B's".
    const double spd_vec_char   = v_ms > 0 ? c_ms / v_ms : 0.0;                   // vector / char-major
    const double spd_vec_path   = v_ms > 0 ? p_ms / v_ms : 0.0;                   // vector / path-major
    const double spd_vec_serial = v_ms > 0 ? s_ms / v_ms : 0.0;                   // vector / serial
    const double spd_vec_one    = v_ms > 0 ? static_cast<double>(TILE) * o_ms / v_ms : 0.0;  // vector / 1-path
    const double spd_char_one   = c_ms > 0 ? static_cast<double>(TILE) * o_ms / c_ms : 0.0;  // char-major / 1-path
    const double spd_char_ser   = c_ms > 0 ? s_ms / c_ms : 0.0;                   // char-major / serial (= MLP)

    std::printf("SPEEDUP   (line = numerator / denominator : throughput ratio)\n");
    std::printf("  kernels: ONE vector kernel = the AVX-512 gather; FOUR scalar kernels do the\n");
    std::printf("           same 16-path work, differing only in how much MLP they expose:\n");
    std::printf("           char-major (max MLP) > path-major ~ serial (no MLP) ~ 1 path.\n\n");
    std::printf("  %-41s : %6.2fx   %s\n", "vector: 16 lanes / 1 gather",          static_cast<double>(TILE), "theoretical maximum");
    std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar 1-live-path",   spd_vec_one,    "peak ceiling — scalar can't pipeline");
    std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar serial",        spd_vec_serial, "scalar fully serialized (0 MLP)");
    std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar path-major",    spd_vec_path,   "scalar per-path dependent chains");
    std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar char-major",    spd_vec_char,   "<-- real, fair: scalar uses MLP");
    std::printf("  %-41s : %6.2fx   %s\n", "scalar char-major / scalar serial",    spd_char_ser,   "MLP the scalar recovers");
    std::printf("  %-41s : %6.2fx   %s\n", "scalar char-major / scalar 1-live-path", spd_char_one, "fair scalar vs one latency-bound path");
    std::printf("  %-41s : %6s    %s\n",  "scalar char-major = path-major = vector", correct ? "MATCH" : "FAIL", "correctness");
    std::printf("\n");

    // ── Independent cross-check: same ratios from CPU cycles, not wall clock ──
    std::printf("HW COUNTERS  (perf CPU cycles — independent confirmation of the wall clock)\n");
    if (perf_ok) {
        auto cyc_ratio = [](std::uint64_t a, std::uint64_t b, int wa, int wb) {
            return b > 0 ? static_cast<double>(a) * wb / (static_cast<double>(b) * wa) : 0.0;
        };
        // Speedup of vector over kernel = (kernel cycles per path-step) / (vector …).
        std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar char-major",
                    cyc_ratio(C.cyc, V.cyc, TILE, TILE), "fair speedup (cf. wall-clock above)");
        std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar serial",
                    cyc_ratio(S.cyc, V.cyc, TILE, TILE), "peak ceiling");
        std::printf("  %-41s : %6.2fx   %s\n", "vector gather / scalar 1-live-path",
                    cyc_ratio(O.cyc, V.cyc, 1, TILE), "peak ceiling (1-path baseline)");
        std::printf("  %-41s : %6.2fx   %s\n", "scalar char-major / scalar serial",
                    cyc_ratio(S.cyc, C.cyc, TILE, TILE), "scalar MLP recovered");
        auto ipc = [](const Sample& x) { return x.cyc > 0 ? static_cast<double>(x.ins) / x.cyc : 0.0; };
        std::printf("  IPC: vector %.2f | char-major %.2f | serial %.2f   (higher char-major IPC = MLP at work)\n",
                    ipc(V), ipc(C), ipc(S));
    } else {
        std::printf("  unavailable on this host (non-Linux, or raise access:\n");
        std::printf("    sudo sysctl kernel.perf_event_paranoid=1).  Wall-clock figures above stand.\n");
    }
    std::printf("\n");

    if (!csv_arg.empty()) {
        std::ofstream csv(csv_arg);
        const double vec_char_cyc = V.cyc > 0 ? static_cast<double>(C.cyc) / V.cyc : 0.0;
        const double char_ser_cyc = C.cyc > 0 ? static_cast<double>(S.cyc) / C.cyc : 0.0;
        csv << "len,paths,vector_ms,charmajor_ms,pathmajor_ms,serial_ms,onepath_ms,"
               "vec_over_char,vec_over_path,vec_over_serial,vec_over_onepath,char_over_serial,"
               "vector_cyc,charmajor_cyc,serial_cyc,vec_over_char_cyc,char_over_serial_cyc,correct\n"
            << L << ',' << TILE << ',' << v_ms << ',' << c_ms << ',' << p_ms << ',' << s_ms << ','
            << o_ms << ',' << spd_vec_char << ',' << spd_vec_path << ',' << spd_vec_serial << ','
            << spd_vec_one << ',' << spd_char_ser << ','
            << V.cyc << ',' << C.cyc << ',' << S.cyc << ',' << vec_char_cyc << ',' << char_ser_cyc << ','
            << (correct ? "MATCH" : "FAIL") << '\n';
        std::printf("  wrote %s\n", csv_arg.c_str());
    }
    return correct ? 0 : 2;
}
