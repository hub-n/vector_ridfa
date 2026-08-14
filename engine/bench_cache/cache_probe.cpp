// ─────────────────────────────────────────────────────────────────────────────
// cache_probe.cpp — single-threaded A/B probe for the RI-DFA transition-table
// memory layout. Isolates ONLY the transition lookup so a cache profiler
// (perf) can attribute misses to one source line.
//
// Compile three ways (see run_cache_probe.sh):
//   -DPROBE_ROWMAJOR_I32      row-major int32         nxt = trans[cur*256 + c]
//   -DPROBE_SYMBOL_I16_FULL   symbol-major int16, 256 nxt = smfull[c*P + cur]
//   -DPROBE_SYMBOL_I16        symbol-major int16, compressed alphabet  (default)
//                             nxt = trans_sm[sym_class[c]*P + cur]
//
// FULL vs (compressed) SYMBOL isolates the alphabet-compression win: identical
// layout and element width, differing ONLY in column count (256 byte values vs
// n_classes = |Σ|+1 symbol classes). The compressed table is built by
// build_ridfa(); the full one is reconstructed here from ridfa.trans.
//
// Build with -g -O2 so perf can map D1/LL misses to the HOT LINE below.
//
// The two layouts run the identical workload and accumulate the identical
// checksum — if the checksums differ, the transpose is wrong. So this doubles
// as a correctness cross-check of the symbol-major transpose.
//
// Args:  k  chunklen  reps
//   k         state-explosion exponent: regex [ab]*a[ab]{k} → ~2^(k+1) states
//   chunklen  characters per chunk run (one pass per speculative path)
//   reps      outer repetitions (amortise build cost for perf)
// ─────────────────────────────────────────────────────────────────────────────

#include "../src/nfa.hpp"
#include "../src/ridfa.hpp"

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

// Regex [ab]*a[ab]{k}: classic subset-construction blowup, ~2^(k+1) states.
static std::string explosion_regex(int k) {
    std::string r = "[ab]*a";
    for (int i = 0; i < k; ++i) r += "[ab]";
    return r;
}

static std::string read_file(const std::string& path, bool strip_eol) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open file: %s\n", path.c_str()); std::exit(1); }
    std::ostringstream ss; ss << f.rdbuf();
    std::string s = ss.str();
    if (strip_eol) while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

int main(int argc, char** argv) {
    // Positional: [k] [chunklen] [reps]. Optional: --regex <file> --input <file>.
    // With --regex the synthetic [ab]*a[ab]{k} is replaced by the real-world
    // signature, wrapped as .*(R).* (the only meaningful real-world mode); --input
    // supplies the scanned bytes (capped to chunklen). Synthetic mode stays bare.
    int k = 11, chunklen = (1 << 20), reps = 10, pos = 0;
    std::string regex_file, input_file;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if      (a == "--regex" && i + 1 < argc) regex_file = argv[++i];
        else if (a == "--input" && i + 1 < argc) input_file = argv[++i];
        else if (pos == 0) { k        = std::atoi(a.c_str()); ++pos; }
        else if (pos == 1) { chunklen = std::atoi(a.c_str()); ++pos; }
        else if (pos == 2) { reps     = std::atoi(a.c_str()); ++pos; }
    }
    const bool real = !regex_file.empty();

    const std::string rex = real ? (".*(" + read_file(regex_file, true) + ").*")
                                  : explosion_regex(k);
    NFA   nfa   = ThompsonBuilder(rex).build();
    RIDFA ridfa = build_ridfa(nfa);
    minimize_ridfa_initial(ridfa);

    const int P = ridfa.size();

    // Unique I^Bmin start indices — these are the speculative paths a chunk runs.
    const std::vector<int>& starts = ridfa.ib_min;

    std::string chunk;
    if (real) {
        // Real input bytes, capped to chunklen (no early death under the .* self-loop).
        chunk = read_file(input_file, false);
        if (static_cast<int>(chunk.size()) > chunklen) chunk.resize(static_cast<std::size_t>(chunklen));
        else chunklen = static_cast<int>(chunk.size());
    } else {
        // Deterministic random a/b chunk (fixed seed → reproducible miss counts).
        std::mt19937 rng(0xC0FFEE);
        chunk.assign(static_cast<std::size_t>(chunklen), 'a');
        for (auto& ch : chunk) ch = (rng() & 1u) ? 'a' : 'b';
    }

    const int C = ridfa.n_classes;  // compressed column count = |Σ|+1 (or 256 if wildcard)
    const std::string label = real ? regex_file
                                    : ("[ab]*a[ab]{" + std::to_string(k) + "}");
    std::printf("regex %s   |P|=%d   |Sigma|=%zu   n_classes=%d   paths=%zu   chunk=%d   reps=%d\n",
                label.c_str(), P, ridfa.sigma.size(), C, starts.size(), chunklen, reps);
    std::printf("table sizes:  row int32 = %zu KB   sym-full int16 = %zu KB   sym-compressed int16 = %zu KB\n",
                (static_cast<std::size_t>(P) * 256 * sizeof(int))           >> 10,
                (static_cast<std::size_t>(P) * 256 * sizeof(std::uint16_t)) >> 10,
                (static_cast<std::size_t>(P) * C   * sizeof(std::uint16_t)) >> 10);

#if defined(PROBE_ROWMAJOR_I32)
    const char* layout = "ROW-MAJOR int32";
    const int*  trans  = ridfa.trans.data();
#elif defined(PROBE_SYMBOL_I16_FULL)
    // Reconstruct the pre-compression full 256-wide symbol-major table.
    const char* layout = "SYMBOL-MAJOR int16 (full 256)";
    std::vector<std::uint16_t> smfull(static_cast<std::size_t>(256) * P, RIDFA::DEAD);
    for (int i = 0; i < P; ++i)
        for (int c = 0; c < 256; ++c) {
            const int nxt = ridfa.trans[static_cast<std::size_t>(i) * 256 + c];
            if (nxt >= 0)
                smfull[static_cast<std::size_t>(c) * P + i] =
                    static_cast<std::uint16_t>(nxt);
        }
    const std::uint16_t* sm = smfull.data();
#else
    const char*          layout = "SYMBOL-MAJOR int16 (compressed)";
    const std::uint16_t* sm     = ridfa.trans_sm.data();
#endif

    unsigned long long checksum = 0;
    long long          ntrans   = 0;
    const auto         t0       = std::chrono::steady_clock::now();

    for (int r = 0; r < reps; ++r) {
        for (const int s : starts) {
            int i = 0;
#if defined(PROBE_ROWMAJOR_I32)
            int cur = s;
            for (; i < chunklen; ++i) {
                const int nxt = trans[cur * 256 + (unsigned char)chunk[i]];  // HOT LINE
                if (nxt < 0) { cur = -1; ++i; break; }
                cur = nxt;
            }
            const int final_state = cur;
#elif defined(PROBE_SYMBOL_I16_FULL)
            unsigned cur = (unsigned)s;
            for (; i < chunklen; ++i) {
                const unsigned nxt = sm[(std::size_t)(unsigned char)chunk[i] * P + cur];  // HOT LINE
                if (nxt == RIDFA::DEAD) { cur = (unsigned)-1; ++i; break; }
                cur = nxt;
            }
            const int final_state = (cur == (unsigned)-1) ? -1 : (int)cur;
#else
            unsigned cur = (unsigned)s;
            for (; i < chunklen; ++i) {
                const std::size_t col = ridfa.sym_class[(unsigned char)chunk[i]];
                const unsigned nxt = sm[col * P + cur];  // HOT LINE
                if (nxt == RIDFA::DEAD) { cur = (unsigned)-1; ++i; break; }
                cur = nxt;
            }
            const int final_state = (cur == (unsigned)-1) ? -1 : (int)cur;
#endif
            checksum += (unsigned)(final_state + 1);
            ntrans   += i;
        }
    }

    const auto   t1 = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    std::printf("layout=%-20s  transitions=%lld  ns/transition=%.4f  checksum=%llu\n",
                layout, ntrans, ns / (double)ntrans, checksum);
    return 0;
}
