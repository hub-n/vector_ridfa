package pbsp;

import java.io.*;
import java.nio.file.*;
import java.util.*;

/**
 * BenchAbsoluteTime — extends the Java RI-DFA benchmark with absolute times.
 *
 * Replicates the bigdata benchmark (ReParTest meDfaVsDfa bigdata bench) and
 * outputs, for every (thread-count × text-length) cell:
 *   - the speedup ratio  time_DFA / time_RI-DFA   (same as current Java output)
 *   - the absolute wall-clock time for RI-DFA  [ms]
 *   - the absolute wall-clock time for DFA      [ms]
 *
 * Improvements over the original measureBenchPpopp:
 *   - automata compiled once before the loops (not per cell)
 *   - minimum of REP_MEA runs reported (not mean)
 *   - measurement order alternates per cell to cancel cache-warming bias
 *
 * Compile (from engine/javatools):
 *   javac -cp ../artifact/repar.jar BenchAbsoluteTime.java -d out
 *
 * Run:
 *   java -cp ../artifact/repar.jar:out pbsp.BenchAbsoluteTime
 *   java -cp ../artifact/repar.jar:out pbsp.BenchAbsoluteTime [reps]
 */
public class BenchAbsoluteTime {

    // ── Benchmark parameters — set from config.ini at startup ─────────────────
    private static String REGEX;
    private static String PIECE;
    private static final int    MAX_LEN      = 13_107_200;
    private static final int[]  LENGTHS      = {409_600, 819_200, 1_638_400,
                                                 3_276_800, 6_553_600, 13_107_200};
    private static final int    CORE_STEP    = 8;
    private static final int    CORE_STEPS   = 9;   // sweeps: 2, 10, 18, ..., 66
    private static final int    FIXED_THREADS = 58;

    // ── Output (stdout + file) ────────────────────────────────────────────────
    private static PrintStream out;

    // ── config.ini reader ─────────────────────────────────────────────────────
    private static String readIniValue(String key) {
        try (BufferedReader br = new BufferedReader(new FileReader("config.ini"))) {
            String line;
            while ((line = br.readLine()) != null) {
                int hash = line.indexOf('#');
                if (hash >= 0) line = line.substring(0, hash);
                int eq = line.indexOf('=');
                if (eq < 0) continue;
                if (!line.substring(0, eq).trim().equals(key)) continue;
                return line.substring(eq + 1).trim();
            }
        } catch (IOException ignored) {}
        return "";
    }

    // ── Alphabet extraction from regex string ─────────────────────────────────
    private static char[] extractAlphabet(String regex) {
        Set<Character> s = new LinkedHashSet<>();
        boolean inBracket = false;
        for (int i = 0; i < regex.length(); i++) {
            char c = regex.charAt(i);
            if (c == '\\') { if (++i < regex.length()) s.add(regex.charAt(i)); continue; }
            if (c == '[')  { inBracket = true;  continue; }
            if (c == ']')  { inBracket = false; continue; }
            if (c == '-' && inBracket && i > 0 && i + 1 < regex.length()) {
                char from = regex.charAt(i - 1);
                char to   = regex.charAt(i + 1);
                for (char x = from; x <= to; x++) s.add(x);
                continue;
            }
            if ("()*+?|^${}".indexOf(c) < 0) s.add(c);
        }
        char[] a = new char[s.size()]; int i = 0;
        for (char c : s) a[i++] = c;
        return a;
    }

    // ── Find shortest string accepted by `regex` that is also repeatable ──────
    private static String findShortestRepeatableMatch(String regex) {
        try {
            ReParallel re = new ReParallel();
            if (!re.compile(regex, ReParallel.NFA)) return null;

            char[] alpha = extractAlphabet(regex);
            if (alpha.length == 0) return null;

            // BFS through strings by increasing length (capped at depth 10 / 20 000 nodes)
            Queue<String> q = new ArrayDeque<>();
            q.add("");
            int tries = 0;
            final int MAX_TRIES = 20_000;
            final int MAX_DEPTH = 10;

            while (!q.isEmpty() && tries < MAX_TRIES) {
                String cur = q.poll();
                tries++;
                for (char c : alpha) {
                    String next = cur + c;
                    if (re.matchSeq(next)) {
                        if (re.matchSeq(next + next)) return next;
                    }
                    if (next.length() < MAX_DEPTH) q.add(next);
                }
            }
        } catch (Exception ignored) {}
        return null;
    }

    // ── Entry point ───────────────────────────────────────────────────────────
    public static void main(String[] args) throws Exception {
        // Force decimal point (not comma) regardless of system locale
        java.util.Locale.setDefault(java.util.Locale.ROOT);
        int repMea = (args.length > 0) ? Integer.parseInt(args[0]) : 3;

        // "default" as second arg forces the hardcoded ((hfj)z)* baseline,
        // regardless of config.ini — used by run-bench-compare.
        boolean forceDefault = (args.length > 1 && "default".equals(args[1]));

        String cfgRegex = forceDefault ? "" : readIniValue("bench_regex");
        String cfgPiece = forceDefault ? "" : readIniValue("bench_text_piece");

        if (cfgRegex.isEmpty()) {
            REGEX = "((hfj)z)*";
            PIECE = "hfjz";
        } else {
            REGEX = cfgRegex;
            if (!cfgPiece.isEmpty()) {
                PIECE = cfgPiece;
            } else {
                PIECE = findShortestRepeatableMatch(REGEX);
                if (PIECE == null) {
                    System.err.println("ERROR: could not auto-generate a text piece for regex: " + REGEX);
                    System.err.println("       Set bench_text_piece in config.ini.");
                    System.exit(1);
                }
                System.err.println("  auto-generated bench_text_piece: \"" + PIECE + "\"");
            }
        }

        // Dual output: stdout + engine/out/java_bench_abs.txt
        Files.createDirectories(Paths.get("out"));
        FileOutputStream fos = new FileOutputStream("out/java_bench_abs.txt");
        out = new PrintStream(new TeeOutputStream(System.out, fos), /*autoFlush=*/true);

        // Build longest text in memory, then slice
        StringBuilder sb = new StringBuilder(MAX_LEN);
        while (sb.length() < MAX_LEN) sb.append(PIECE);
        String fullText = sb.toString();
        String[] texts = new String[LENGTHS.length];
        for (int i = 0; i < LENGTHS.length; i++)
            texts[i] = fullText.substring(0, LENGTHS[i]);

        // Compile automata ONCE (original benchmark recompiles per cell — wasteful)
        ReParallel reRidfa = new ReParallel();
        ReParallel reDfa   = new ReParallel();
        if (!reRidfa.compile(REGEX, ReParallel.MIN_ME_DFA)) { err("RIDFA compile error"); return; }
        if (!reDfa.compile(REGEX,   ReParallel.DFA))        { err("DFA compile error");   return; }

        // Sanity / warm-up: both engines must agree on the first text
        for (String t : texts) {
            if (reRidfa.recPar(t, 2) != reDfa.recPar(t, 2)) {
                err("ERROR: RIDFA and DFA disagree on '" + t.substring(0, 20) + "...'");
                return;
            }
        }

        // Banner
        out.println("RI-DFA vs DFA Java Benchmark — Speedup + Absolute Times");
        out.println("  regex:   " + REGEX);
        out.println("  text:    '" + PIECE + "' repeated to " + LENGTHS.length + " lengths");
        out.printf ("  threads: 2..%d step %d, then fixed %d%n",
                    2 + (CORE_STEPS - 1) * CORE_STEP, CORE_STEP, FIXED_THREADS);
        out.printf ("  reps:    %d  (minimum across reps is reported)%n", repMea);
        out.println("  note:    automata compiled once; measurement order alternates per cell");
        out.println();

        // ── Two sweeps: increasing threads, then fixed ────────────────────────
        runSweep("bigdata", texts, reRidfa, reDfa, CORE_STEPS, CORE_STEP, 2,             repMea);
        runSweep("bigdata", texts, reRidfa, reDfa, 1,           1,         FIXED_THREADS, repMea);

        out.println();
        out.println("done.");
        fos.close();
        System.err.println("→ out/java_bench_abs.txt");
    }

    // ── Sweep ─────────────────────────────────────────────────────────────────
    private static void runSweep(String bench, String[] texts,
                                  ReParallel reRidfa, ReParallel reDfa,
                                  int nrsteps, int nrincr, int startstep,
                                  int repMea) throws Exception {
        final int ntexts = texts.length;
        long[][] tmRi  = new long[ntexts][nrsteps];
        long[][] tmDfa = new long[ntexts][nrsteps];

        out.printf("%n%n--------------- %s -----------------%n", bench);
        if (nrsteps > 1) {
            out.printf("%n%s recognizion using increasing threads from %d step %d nrincr to %d%n",
                       bench, startstep, nrincr, startstep + nrsteps * nrincr);
        } else {
            out.printf("%n%s recognizion using %d threads%n", bench, startstep);
        }
        out.println();

        // Measure — alternate order per cell to cancel cache-warming bias
        for (int j = 0; j < ntexts; j++) {
            for (int nrs = 0, i = startstep; nrs < nrsteps; nrs++, i += nrincr) {
                if ((j + nrs) % 2 == 0) {
                    tmRi[j][nrs]  = measureMin(reRidfa, texts[j], i, repMea);
                    tmDfa[j][nrs] = measureMin(reDfa,   texts[j], i, repMea);
                } else {
                    tmDfa[j][nrs] = measureMin(reDfa,   texts[j], i, repMea);
                    tmRi[j][nrs]  = measureMin(reRidfa, texts[j], i, repMea);
                }
            }
        }

        // ── Table: speedup [threads][lengths] ─────────────────────────────────
        out.printf("%s time speedup of RI-DFA vs DFA (time DFA / time RI-DFA) [n. of threads][text length]%n", bench);
        printHeader(texts);
        for (int nrs = 0, i = startstep; nrs < nrsteps; nrs++, i += nrincr) {
            out.printf("%5d", i);
            for (int j = 0; j < ntexts; j++)
                out.printf("%8.2f", (double) tmDfa[j][nrs] / tmRi[j][nrs]);
            out.println();
        }

        // ── Table: speedup [lengths][threads] ─────────────────────────────────
        out.printf("%s time speedup of RI-DFA vs DFA (time DFA / time RI-DFA) [text length][n. of threads]%n", bench);
        printThreadHeader(startstep, nrincr, nrsteps);
        for (int j = 0; j < ntexts; j++) {
            out.printf("%8s", labelLength(texts[j].length()));
            for (int nrs = 0; nrs < nrsteps; nrs++)
                out.printf("%8.2f", (double) tmDfa[j][nrs] / tmRi[j][nrs]);
            out.println();
        }
        out.printf("nr of recognizions %d%n", ntexts * nrsteps * 2);
        out.println();

        // ── Table: absolute RI-DFA time [ms] [threads][lengths] ───────────────
        out.printf("%s absolute time RI-DFA [ms] [n. of threads][text length]%n", bench);
        printHeader(texts);
        for (int nrs = 0, i = startstep; nrs < nrsteps; nrs++, i += nrincr) {
            out.printf("%5d", i);
            for (int j = 0; j < ntexts; j++)
                out.printf("%8.1f", tmRi[j][nrs] / 1e6);
            out.println();
        }

        // ── Table: absolute DFA time [ms] [threads][lengths] ──────────────────
        out.printf("%s absolute time DFA [ms] [n. of threads][text length]%n", bench);
        printHeader(texts);
        for (int nrs = 0, i = startstep; nrs < nrsteps; nrs++, i += nrincr) {
            out.printf("%5d", i);
            for (int j = 0; j < ntexts; j++)
                out.printf("%8.1f", tmDfa[j][nrs] / 1e6);
            out.println();
        }
        out.println();
    }

    // ── Timing: one untimed warm-up, then minimum of repMea timed runs ────────
    private static long measureMin(ReParallel re, String text,
                                    int nthreads, int repMea) throws Exception {
        re.recPar(text, nthreads);   // warm-up (untimed)
        long best = Long.MAX_VALUE;
        for (int k = 0; k < repMea; k++) {
            long t1 = System.nanoTime();
            re.recPar(text, nthreads);
            long t2 = System.nanoTime();
            best = Math.min(best, t2 - t1);
        }
        return best;
    }

    // ── Formatting helpers ────────────────────────────────────────────────────
    private static void printHeader(String[] texts) {
        out.printf("%5s", "");
        for (String t : texts) out.printf("%8s", labelLength(t.length()));
        out.println();
    }

    private static void printThreadHeader(int start, int incr, int steps) {
        out.printf("%8s", "");
        for (int nrs = 0, i = start; nrs < steps; nrs++, i += incr)
            out.printf("%8d", i);
        out.println();
    }

    private static String labelLength(int len) {
        if (len >= 1_000_000) return String.format("%.0fM", len / 1e6);
        if (len >= 1_000)     return String.format("%.0fK", len / 1e3);
        return String.valueOf(len);
    }

    private static void err(String msg) { System.err.println(msg); }

    // ── TeeOutputStream ───────────────────────────────────────────────────────
    private static class TeeOutputStream extends OutputStream {
        private final OutputStream a, b;
        TeeOutputStream(OutputStream a, OutputStream b) { this.a = a; this.b = b; }
        @Override public void write(int c)                        throws IOException { a.write(c); b.write(c); }
        @Override public void write(byte[] buf, int off, int len) throws IOException { a.write(buf, off, len); b.write(buf, off, len); }
        @Override public void flush()  throws IOException { a.flush();  b.flush();  }
        @Override public void close()  throws IOException { a.close();  b.close();  }
    }
}
