#pragma once
#include "ridfa.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "hwy/highway.h"   // google/highway portable SIMD (vendored headers,
#include "hwy/targets.h"   // static dispatch — no libhwy needed)

// ─────────────────────────────────────────────────────────────────────────────
// ridfa_simd — portable multi-tile gather kernel for the RI-DFA reach phase,
// written against google/highway (static dispatch: the target is fixed by the
// compile flags, e.g. -march=native → AVX3_ZEN4 on Zen 4, AVX2 on Haswell).
//
// Shared by the engine (run_parallel_ridfa → reach_ridfa) and the bench_cache
// gather spike, so there is one copy of the kernel. Unlike the previous
// intrinsics version this compiles on EVERY target (Highway emulates gather
// lane-by-lane where the ISA lacks it), so there is no #ifdef guard around the
// kernel any more; available() gates use instead: it is true only when the
// compiled target has NATIVE hardware gather (x86 AVX2/AVX-512) and the CPU
// supports it — on emulated-gather targets the scalar engine is faster, so the
// reach phase falls back to it exactly as before.
//
// The kernel puts the many speculative paths of a chunk into vector lanes
// (VLEN per tile — 16 on AVX-512, 8 on AVX2) and resolves their δ(state,char)
// lookups with one branchless, sink-guarded gather per character, interleaving
// G independent tiles to hide gather latency (G = G_DEFAULT; see the spike's
// saturation curve). It emits the full λ mapping (start→end state, SINK=dead)
// the join phase consumes — validated against ridfa_run_idx in the spike.
//
// The uint16 table trick: trans_sink holds 16-bit entries (twice the states
// per cache line), but no ISA has a 16-bit gather. GatherOffset takes *byte*
// offsets (x86: vpgatherdd with scale 1), so each lane loads the dword at
// byte offset 2·state and masks it to 16 bits — the same access pattern as
// the old _mm512_i32gather_epi32(idx, base, /*scale=*/2), at the cost of one
// extra Add per step. The dword over-read past the last table entry lands in
// build_sink_symbol_major's guard slack.
// ─────────────────────────────────────────────────────────────────────────────
namespace ridfa_simd {

namespace hn = hwy::HWY_NAMESPACE;

// One tile = one full native vector of u32 state indices.
using DTile = hn::ScalableTag<std::uint32_t>;
using VTile = hn::Vec<DTile>;

// Lanes per tile for the compiled target (compile-time constant here; on the
// scalable targets this project doesn't build for — SVE/RVV — it is only an
// upper bound and the Vec arrays below would not compile anyway).
constexpr int VLEN             = static_cast<int>(hn::MaxLanes(DTile()));
// Interleaved tiles per group — sized to the gather-throughput knee (~G = L/T),
// keyed to the register file so it stays on the plateau without spilling:
//   AVX-512 (32 zmm, VLEN 16): G=8 — ~94% of the ILP sweep's peak throughput,
//     safely within registers (the sweep runs G=16 with no spill).
//   AVX2    (16 ymm, VLEN 8):  G=4 — the conservative knee that fits 16 ymm.
// The knee is µarch-specific (gather latency/throughput ratio); the curve is flat
// past it, so one value per register class lands near-optimal. Not a hard cap:
// gather_ilp/gather_phase interleave a shorter tail when tiles < G_DEFAULT, so
// small-tile workloads keep full ILP regardless of this value. Confirm the AVX2
// branch on-box (make run-gather-spike SPIKE_SWEEP_TILES=96); it is inferred.
constexpr int G_DEFAULT        = (VLEN >= 16) ? 8 : 4;
constexpr int COMPACT_INTERVAL = 64;   // chars between lane-compaction passes

// True iff the compiled Highway target has native hardware gather AND this CPU
// supports it. Native gather exists on x86 AVX2 and up (Highway target values
// are ordered best-first, so <= means "at least as capable"); everywhere else
// Highway would emulate the gather lane-by-lane, which loses to the scalar
// engine — so those builds report unavailable and the reach phase stays scalar.
inline bool available() {
#if HWY_ARCH_X86_64 && (HWY_TARGET <= HWY_AVX3)
    // HWY_AVX3* targets assume the full Skylake-X set, not just AVX512F.
    return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") &&
           __builtin_cpu_supports("avx512dq") && __builtin_cpu_supports("avx512vl") &&
           __builtin_cpu_supports("avx512cd");
#elif HWY_ARCH_X86_64 && (HWY_TARGET <= HWY_AVX2)
    return __builtin_cpu_supports("avx2");
#else
    return false;
#endif
}

// Human-readable name of the compiled vector target (for bench headers).
inline const char* target_name() { return hwy::TargetName(HWY_TARGET); }

// Runtime toggle.  -1 = auto (use SIMD iff available), 0 = forced scalar,
// 1 = forced on (still only engages when available()). Initialised from the
// RIDFA_SIMD environment variable (0/1) on first use; set_mode() overrides it,
// which lets a single process A/B both paths.
inline int& mode() {
    static int m = [] {
        const char* e = std::getenv("RIDFA_SIMD");
        return e ? (std::atoi(e) ? 1 : 0) : -1;
    }();
    return m;
}
inline void set_mode(int m) { mode() = m; }

// Whether the reach phase should take the SIMD path right now.
inline bool use_simd() {
    if (mode() == 0) return false;   // forced scalar
    return available();              // auto / forced-on: iff built + supported
}
inline const char* active_label() { return use_simd() ? "SIMD" : "scalar"; }

// One δ step for a whole tile: dword gather at byte offsets 2·state from the
// uint16 column, masked down to the 16-bit next-state. base need not be dword-
// aligned (gather has no alignment requirement; the emulated path copies bytes).
//
// On x86 the ×2 must not cost a vector Add: the step is a pure latency chain
// (state → gather → next state), so one extra ALU op per character measurably
// slows the G=1/low-tile shapes (~5-10% in the spike). Highway has no scale-2
// gather, but its raw-vector escape hatch lets the x86 targets fold the ×2 into
// the gather instruction's scale — the exact vpgatherdd the old intrinsics
// kernel emitted. Every other target takes the portable GatherOffset path.
inline VTile delta_step(DTile d, VTile st, const std::uint16_t* base, VTile m16) {
#if HWY_ARCH_X86_64 && (HWY_TARGET <= HWY_AVX3)
    (void)d;
    return hn::And(VTile{_mm512_i32gather_epi32(
                       st.raw, reinterpret_cast<const int*>(base), 2)},
                   m16);
#elif HWY_ARCH_X86_64 && (HWY_TARGET <= HWY_AVX2)
    (void)d;
    return hn::And(VTile{_mm256_i32gather_epi32(
                       reinterpret_cast<const int*>(base), st.raw, 2)},
                   m16);
#else
    const hn::RebindToSigned<DTile> di;
    const auto  off = hn::BitCast(di, hn::Add(st, st));   // byte offsets = 2·state
    const VTile raw = hn::GatherOffset(
        d, reinterpret_cast<const std::uint32_t*>(base), off);
    return hn::And(raw, m16);
#endif
}

// ── Register-resident tile group ─────────────────────────────────────────────
// A group of G tile-states held as std::tuple members (G separate SSA subobjects
// the compiler keeps in vector registers) rather than an addressable VTile[G]
// array, so the G independent gather chains never round-trip the stack. (The
// emitted group loop is clean either way here — GCC 11 keeps a VTile[G] in
// registers too — but the tuple form makes register-residency explicit and
// removes any dependence on the compiler's scalar-replacement heuristic.)
namespace detail {

// index -> VTile, so std::tuple<VTileT<g>...> is G copies of VTile.
template <std::size_t> using VTileT = VTile;

template <int G, std::size_t... g>
inline auto load_group_impl(DTile d, const std::uint32_t* src, int base_tile,
                            std::index_sequence<g...>) {
    return std::tuple<VTileT<g>...>{
        hn::LoadU(d, &src[(base_tile + static_cast<int>(g)) * VLEN])... };
}

template <class Tup, std::size_t... g>
inline void store_group_impl(DTile d, const Tup& st, std::uint32_t* dst,
                             int base_tile, std::index_sequence<g...>) {
    (hn::StoreU(std::get<g>(st), d, &dst[(base_tile + static_cast<int>(g)) * VLEN]), ...);
}

}  // namespace detail

// Load G consecutive tiles starting at base_tile into a register-resident group.
template <int G>
inline auto load_group(DTile d, const std::uint32_t* src, int base_tile) {
    return detail::load_group_impl<G>(d, src, base_tile, std::make_index_sequence<G>{});
}

// Advance every tile in the group by one character (G independent δ chains).
template <class Tup>
inline void step_group(DTile d, Tup& st, const std::uint16_t* base, VTile m16) {
    std::apply([&](auto&... s) { ((s = delta_step(d, s, base, m16)), ...); }, st);
}

// Store the group back to G consecutive tiles starting at base_tile.
template <class Tup>
inline void store_group(DTile d, const Tup& st, std::uint32_t* dst, int base_tile) {
    detail::store_group_impl(d, st, dst, base_tile,
                             std::make_index_sequence<std::tuple_size<Tup>::value>{});
}

// Advance exactly N register-resident tiles (base_tile .. base_tile+N) over
// chunk[i0, i1): load N states from src[], step each character, store to dst[].
// N is compile-time so the states stay in registers. src may alias dst (the
// whole group is loaded before any store), which is how gather_phase runs
// in place. This is the single "process a group of N interleaved tiles" body
// shared by the full-G groups and the tail below.
template <int N>
inline void run_tile_group(DTile d, VTile m16,
                           const std::uint16_t* col, int Ps,
                           const std::uint32_t* src, std::uint32_t* dst,
                           int base_tile, const char* chunk, int i0, int i1,
                           const std::uint8_t* sym_class) {
    auto st = load_group<N>(d, src, base_tile);
    for (int i = i0; i < i1; ++i) {
        const std::size_t cls = sym_class[static_cast<unsigned char>(chunk[i])];
        const std::uint16_t* base = col + cls * Ps;
        step_group(d, st, base, m16);
    }
    store_group(d, st, dst, base_tile);
}

// Dispatch a tail of r leftover tiles (0 <= r <= Hi) to a compile-time-width
// interleaved group. This is the fix for the "G > tiles ⇒ everything serial"
// cliff: a partial group of r < G tiles used to run one tile at a time
// (latency-bound = the G=1 rate), so any workload with tiles not a multiple of
// G — including the common tiles < G case — lost all ILP on the leftovers.
// Now the r tail tiles are interleaved r-wide. Instantiates run_tile_group<Hi..1>
// (bounded by G <= 16); r == 0 matches nothing and falls through to a no-op.
template <int Hi>
inline void run_tail(int r, DTile d, VTile m16,
                     const std::uint16_t* col, int Ps,
                     const std::uint32_t* src, std::uint32_t* dst,
                     int base_tile, const char* chunk, int i0, int i1,
                     const std::uint8_t* sym_class) {
    if (r == Hi) {
        run_tile_group<Hi>(d, m16, col, Ps, src, dst, base_tile,
                           chunk, i0, i1, sym_class);
        return;
    }
    if constexpr (Hi > 1)
        run_tail<Hi - 1>(r, d, m16, col, Ps, src, dst, base_tile,
                         chunk, i0, i1, sym_class);
}

// G independent tiles interleaved in G vectors, char-synchronised. Processes
// all `tiles` tiles (floor(tiles/G) groups of G, then a single r-wide group for
// the r = tiles mod G leftover tiles) over the chunk `reps` times, writing each
// path's final state to out[] (out[i] = SINK for a dead path). Pure compute —
// caller times it if needed.
template <int G>
inline void gather_ilp(const std::uint16_t* col, int Ps,
                       const std::uint32_t* starts, int tiles,
                       const char* chunk, int L,
                       const std::uint8_t* sym_class, int reps,
                       std::uint32_t* out) {
    const DTile d;
    const VTile M16 = hn::Set(d, 0xFFFFu);
    for (int r = 0; r < reps; ++r) {
        int tg = 0;
        for (; tg + G <= tiles; tg += G)                   // full groups of G tiles
            run_tile_group<G>(d, M16, col, Ps, starts, out, tg, chunk, 0, L, sym_class);
        if constexpr (G > 1)                               // leftover tiles, interleaved
            run_tail<G - 1>(tiles - tg, d, M16, col, Ps, starts, out, tg,
                            chunk, 0, L, sym_class);
    }
}

// Runtime → compile-time-G dispatch (each G fully unrolled, states in registers).
inline void gather_ilp_dispatch(int G, const std::uint16_t* col, int Ps,
                                const std::uint32_t* starts, int tiles,
                                const char* chunk, int L,
                                const std::uint8_t* sym_class, int reps,
                                std::uint32_t* out) {
#define RIDFA_ILP_CASE(N) case N: gather_ilp<N>(col,Ps,starts,tiles,chunk,L,sym_class,reps,out); break;
    switch (G) {
        RIDFA_ILP_CASE(1) RIDFA_ILP_CASE(2) RIDFA_ILP_CASE(3) RIDFA_ILP_CASE(4)
        RIDFA_ILP_CASE(5) RIDFA_ILP_CASE(6) RIDFA_ILP_CASE(8) RIDFA_ILP_CASE(12)
        RIDFA_ILP_CASE(16)
        default: gather_ilp<G_DEFAULT>(col,Ps,starts,tiles,chunk,L,sym_class,reps,out); break;
    }
#undef RIDFA_ILP_CASE
}

// ── Lane compaction + path merging ───────────────────────────────────────────
// The branchless kernel above grinds dead lanes (parked at SINK) to the end of
// the chunk. On real text most speculative paths die within a few characters, so
// that is mostly wasted work (the scalar engine early-exits instead). Lane
// compaction restores early termination at the *set* level: run the active lanes
// for a short phase, drop the ones that hit SINK, pack the survivors densely,
// and continue with fewer tiles — so dead lanes cost at most one phase, not the
// whole chunk.
//
// The same phase boundary also merges CONVERGING paths: the RI-DFA is
// deterministic, so two paths that occupy the same state at the same input
// position have identical futures — and once equal they stay equal, so a check
// every `interval` characters catches every convergence (with at most one phase
// of duplicated work). Each phase keeps one representative lane per distinct
// state and records the dropped duplicates in a `parent` forest (path id →
// representative path id); the final resolution walks each path to its root and
// copies the root's end state (SINK included: if the representative later dies,
// every path merged into it is dead too). Under .*R.* wrapping most speculative
// seeds collapse into the same "searching" state early, so the active-lane count
// drops from |I^Bmin| toward a handful regardless of how paths die.

// gather_phase — advance `tiles` register-resident tiles over chunk[lo, hi),
// G-interleaved, reading and writing the in/out state[] array (state stays in
// registers across the phase; touched in memory only at the phase boundaries).
template <int G>
inline void gather_phase(const std::uint16_t* col, int Ps,
                         std::uint32_t* state, int tiles,
                         const char* chunk, int lo, int hi,
                         const std::uint8_t* sym_class) {
    const DTile d;
    const VTile M16 = hn::Set(d, 0xFFFFu);
    int tg = 0;
    for (; tg + G <= tiles; tg += G)                    // full groups of G tiles
        run_tile_group<G>(d, M16, col, Ps, state, state, tg, chunk, lo, hi, sym_class);
    if constexpr (G > 1)                                // leftover tiles, interleaved
        run_tail<G - 1>(tiles - tg, d, M16, col, Ps, state, state, tg,
                        chunk, lo, hi, sym_class);
}

inline void gather_phase_dispatch(int G, const std::uint16_t* col, int Ps,
                                  std::uint32_t* state, int tiles,
                                  const char* chunk, int lo, int hi,
                                  const std::uint8_t* sym_class) {
#define RIDFA_PHASE_CASE(N) case N: gather_phase<N>(col,Ps,state,tiles,chunk,lo,hi,sym_class); break;
    switch (G) {
        RIDFA_PHASE_CASE(1) RIDFA_PHASE_CASE(2) RIDFA_PHASE_CASE(3) RIDFA_PHASE_CASE(4)
        RIDFA_PHASE_CASE(5) RIDFA_PHASE_CASE(6) RIDFA_PHASE_CASE(8) RIDFA_PHASE_CASE(12)
        RIDFA_PHASE_CASE(16)
        default: gather_phase<G_DEFAULT>(col,Ps,state,tiles,chunk,lo,hi,sym_class); break;
    }
#undef RIDFA_PHASE_CASE
}

// compact_lanes — pack the surviving lanes (state != SINK) of state[]/pid[] to
// the front, one CompressStore per tile (vpcompressd on AVX-512; a shuffle-table
// pair on AVX2). Returns the survivor count. n must be a multiple of VLEN; a
// store may pad up to a full vector past the survivors, which is safe because
// the write cursor never passes the read cursor and both arrays are n long.
inline int compact_lanes(std::uint32_t* state, std::uint32_t* pid, int n,
                         std::uint32_t SINK) {
    const DTile d;
    const VTile sinkv = hn::Set(d, SINK);
    int w = 0;
    for (int i = 0; i < n; i += VLEN) {
        const VTile sv    = hn::LoadU(d, &state[i]);
        const VTile pv    = hn::LoadU(d, &pid[i]);
        const auto  alive = hn::Ne(sv, sinkv);
        const int   kept  = static_cast<int>(hn::CompressStore(sv, alive, d, &state[w]));
        hn::CompressStore(pv, alive, d, &pid[w]);
        w += kept;
    }
    return w;
}

// gather_ilp_compact — run V paths over the whole chunk with periodic lane
// compaction and convergence merging, emitting out[V] (final state per path;
// SINK = dead). This is the engine's production reach kernel.
inline void gather_ilp_compact(const std::uint16_t* col, int Ps, int sink,
                               const std::uint32_t* starts, int V,
                               const char* chunk, int L,
                               const std::uint8_t* sym_class,
                               std::uint32_t* out, int interval) {
    const std::uint32_t SINK = static_cast<std::uint32_t>(sink);
    for (int i = 0; i < V; ++i) out[i] = SINK;     // dead by default; survivors overwrite
    if (V == 0 || L == 0) { for (int i = 0; i < V; ++i) out[i] = static_cast<std::uint32_t>(starts[i]); return; }

    // Active lanes: parallel state[] / pid[] arrays, padded to a tile multiple.
    const int cap = ((V + VLEN - 1) / VLEN) * VLEN;
    std::vector<std::uint32_t> state(cap), pid(cap);
    for (int i = 0; i < V;   ++i) { state[i] = starts[i]; pid[i] = static_cast<std::uint32_t>(i); }
    for (int i = V; i < cap; ++i) { state[i] = SINK;      pid[i] = 0; }  // padding: dead

    // Merge forest: parent[p] = representative path id p was merged into
    // (self = still its own lane). rep_pid[s] = lane pid holding state s during
    // one dedupe pass, -1 outside it (touched entries are reset after each pass).
    std::vector<std::uint32_t> parent(static_cast<std::size_t>(V));
    for (int i = 0; i < V; ++i) parent[i] = static_cast<std::uint32_t>(i);
    std::vector<std::int32_t> rep_pid(static_cast<std::size_t>(Ps), -1);

    int n = cap, pos = 0;
    while (pos < L && n > 0) {
        const int hi = (pos + interval < L) ? pos + interval : L;
        gather_phase_dispatch(G_DEFAULT, col, Ps, state.data(), n / VLEN,
                              chunk, pos, hi, sym_class);
        pos = hi;
        // Compact: keep survivors, then merge lanes that converged to the same
        // state (identical futures — one representative lane carries them on).
        const int w = compact_lanes(state.data(), pid.data(), n, SINK);
        int w2 = 0;
        for (int i = 0; i < w; ++i) {
            const std::uint32_t s = state[i];
            const std::int32_t  r = rep_pid[s];
            if (r >= 0) { parent[pid[i]] = static_cast<std::uint32_t>(r); continue; }
            rep_pid[s] = static_cast<std::int32_t>(pid[i]);
            state[w2] = s; pid[w2] = pid[i]; ++w2;
        }
        for (int j = 0; j < w2; ++j) rep_pid[state[j]] = -1;
        // Repad the tail with SINK up to a tile multiple.
        const int wpad = ((w2 + VLEN - 1) / VLEN) * VLEN;
        for (int i = w2; i < wpad; ++i) { state[i] = SINK; pid[i] = 0; }
        n = wpad;
    }
    for (int i = 0; i < n; ++i)
        if (state[i] != SINK) out[pid[i]] = state[i];   // surviving lanes' final states
    // Merged paths inherit their representative's outcome: walk each path to its
    // forest root (roots' out[] entries are already final — end state or SINK).
    for (int v = 0; v < V; ++v) {
        std::uint32_t r = static_cast<std::uint32_t>(v);
        while (parent[r] != r) r = parent[r];
        out[v] = out[r];
    }
}

// reach_ridfa_simd — vectorised reach phase for one chunk. Returns the same
// start_idx → end_idx map (end = -1 if dead) as the scalar reach_ridfa, computed
// with the gather kernel over the unique I^Bmin entry states.
inline std::unordered_map<int, int>
reach_ridfa_simd(const RIDFA& ridfa, const std::string& chunk) {
    // Precomputed unique I^Bmin entry indices (same set the scalar path uses).
    const std::vector<int>& real = ridfa.ib_min;

    std::unordered_map<int, int> mapping;
    const int V = static_cast<int>(real.size());
    if (V == 0) return mapping;

    // out[i] = final state of path real[i] (SINK = dead). Each compaction phase
    // drops dead paths and merges converged ones, so neither grinds to the
    // chunk's end.
    std::vector<std::uint32_t> starts(real.begin(), real.end());
    std::vector<std::uint32_t> out(static_cast<std::size_t>(V));
    gather_ilp_compact(ridfa.trans_sink.data(), ridfa.sink_stride, ridfa.sink_idx,
                       starts.data(), V, chunk.data(), static_cast<int>(chunk.size()),
                       ridfa.sym_class.data(), out.data(), COMPACT_INTERVAL);

    mapping.reserve(static_cast<std::size_t>(V));
    for (int i = 0; i < V; ++i) {
        const int end = (out[i] == static_cast<std::uint32_t>(ridfa.sink_idx))
                            ? -1 : static_cast<int>(out[i]);
        mapping[real[i]] = end;
    }
    return mapping;
}

}  // namespace ridfa_simd
