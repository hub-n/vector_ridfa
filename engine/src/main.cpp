#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <streambuf>
#include <string>
#include "config.hpp"
#include "nfa.hpp"
#include "simulate.hpp"
#include "powerset.hpp"
#include "ridfa.hpp"
#include "csdpa.hpp"
#include "ridfa_parallel.hpp"

// ---------------------------------------------------------------------------
// TeeStreambuf — mirrors every write to two underlying stream buffers.
// ---------------------------------------------------------------------------
class TeeStreambuf : public std::streambuf {
public:
    TeeStreambuf(std::streambuf* a, std::streambuf* b) : a_(a), b_(b) {}
protected:
    int overflow(int c) override {
        if (c == EOF) return EOF;
        if (a_->sputc(static_cast<char>(c)) == EOF) return EOF;
        return b_->sputc(static_cast<char>(c));
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
        a_->sputn(s, n);
        return b_->sputn(s, n);
    }
private:
    std::streambuf* a_;
    std::streambuf* b_;
};

// Replace the extension of a path, or append one if none exists.
static std::string replace_ext(const std::string& path, const std::string& ext) {
    std::filesystem::path p(path);
    return (p.parent_path() / p.stem()).string() + ext;
}

// Locate visualize_log.py: check next to the config, then walk up from the binary.
// Checks each candidate dir, then its viz/ subdir, then its parent (for bin/ layout).
static std::string find_script(const std::string& config_path, const std::string& exe_path) {
    namespace fs = std::filesystem;
    auto try_dir = [](fs::path base) -> std::string {
        // Direct neighbour
        fs::path p = base / "visualize_log.py";
        if (fs::exists(p)) return p.string();
        // viz/ subdir
        p = base / "viz" / "visualize_log.py";
        if (fs::exists(p)) return p.string();
        return "";
    };
    // 1. Next to config (most reliable — config is always in engine/)
    std::string p = try_dir(fs::path(config_path).parent_path());
    if (!p.empty()) return p;
    // 2. Next to binary, then one level up (handles binary in bin/)
    fs::path exe_dir = fs::path(exe_path).parent_path();
    p = try_dir(exe_dir);
    if (!p.empty()) return p;
    p = try_dir(exe_dir.parent_path());
    return p;
}

static void usage(const char* prog) {
    std::cerr
        << "Usage: " << prog << " [options] [config.ini]\n\n"
        << "Options (all can also be set in config.ini):\n"
        << "  --construction   build DFA + RI-DFA and log the construction (no matching)\n"
        << "  --dfa            serial DFA via powerset construction (BFS from q0)\n"
        << "  --csdpa-dfa      CSDPA with DFA chunk automata\n"
        << "  --csdpa-ridfa    CSDPA using RI-DFA chunk automata + interface-function join\n"
        << "  --chunks N       number of chunks\n"
        << "  --verbose        write full trace to log file\n"
        << "  --output FILE    log path (default: <config>.log)\n"
        << "  --visualize      generate HTML report after run\n"
        << "  --html FILE      HTML path (default: <config>.html)\n"
        << "  --help           show this message\n\n"
        << "Config keys: regex, text, mode, chunks, verbose, output, visualize, html\n"
        << "Exit codes: 0=ACCEPT  1=REJECT  2=error\n";
}

int main(int argc, char* argv[]) {
    std::string         config_path = "config.ini";
    std::optional<Mode> mode_override;
    std::optional<int>  chunks_override;
    std::optional<bool> verbose_override;
    std::optional<bool> visualize_override;
    std::string         output_override;
    std::string         html_override;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if      (arg == "--construction")   mode_override = Mode::CONSTRUCTION;
        else if (arg == "--dfa")            mode_override = Mode::DFA;
        else if (arg == "--csdpa-dfa")      mode_override = Mode::CSDPA_DFA;
        else if (arg == "--csdpa-ridfa")    mode_override = Mode::PARALLEL_RIDFA;
        else if (arg == "--verbose")   verbose_override = true;
        else if (arg == "--visualize") visualize_override = true;
        else if (arg == "--chunks") {
            if (++i >= argc) { std::cerr << "--chunks requires a value\n"; return 2; }
            chunks_override = std::stoi(argv[i]);
        }
        else if (arg == "--output") {
            if (++i >= argc) { std::cerr << "--output requires a filename\n"; return 2; }
            output_override  = argv[i];
            verbose_override = true;
        }
        else if (arg == "--html") {
            if (++i >= argc) { std::cerr << "--html requires a filename\n"; return 2; }
            html_override      = argv[i];
            visualize_override = true;
        }
        else if (arg == "--help" || arg == "-h") { usage(argv[0]); return 0; }
        else config_path = arg;
    }

    Config cfg;
    try {
        cfg = Config::from_file(config_path);
    } catch (const std::exception& e) {
        std::cerr << "Error reading config: " << e.what() << "\n";
        return 2;
    }

    // CLI overrides
    if (mode_override)      cfg.mode       = *mode_override;
    if (chunks_override)    cfg.chunks     = *chunks_override;
    if (verbose_override)   cfg.verbose    = *verbose_override;
    if (visualize_override) cfg.visualize  = *visualize_override;
    if (!output_override.empty())  cfg.log_output = output_override;
    if (!html_override.empty())    cfg.html       = html_override;

    // visualize implies verbose
    if (cfg.visualize) cfg.verbose = true;

    NFA nfa;
    try {
        ThompsonBuilder builder(cfg.regex);
        nfa = builder.build();
    } catch (const std::exception& e) {
        std::cerr << "Error compiling regex \"" << cfg.regex << "\": " << e.what() << "\n";
        return 2;
    }

    // -----------------------------------------------------------------------
    // Set up log stream (tee stderr + file) when verbose is requested
    // -----------------------------------------------------------------------
    std::ofstream log_file;
    std::ostream* log_stream = nullptr;
    std::unique_ptr<TeeStreambuf> tee_buf;
    std::unique_ptr<std::ostream> tee_stream;
    std::string   log_path;

    // is_csdpa_visual: modes that visualize_log.py can render
    bool is_csdpa_visual = (cfg.mode == Mode::CSDPA_DFA || cfg.mode == Mode::PARALLEL_RIDFA);
    bool needs_log       = is_csdpa_visual || cfg.mode == Mode::CONSTRUCTION;

    if (cfg.verbose && needs_log) {
        log_path = cfg.log_output.empty() ? replace_ext(config_path, ".log") : cfg.log_output;

        log_file.open(log_path);
        if (!log_file) {
            std::cerr << "Error: cannot open log file \"" << log_path << "\"\n";
            return 2;
        }

        tee_buf    = std::make_unique<TeeStreambuf>(std::cerr.rdbuf(), log_file.rdbuf());
        tee_stream = std::make_unique<std::ostream>(tee_buf.get());
        log_stream = tee_stream.get();

        std::cerr << "[log -> " << log_path << "]\n";

        // Write the regex to the log so the visualizer can display it
        *log_stream << "regex  = " << cfg.regex << "\n";
    } else if (cfg.verbose && !needs_log) {
        std::cerr << "Note: --verbose applies to construction, csdpa-dfa, csdpa-ridfa.\n";
    }

    // -----------------------------------------------------------------------
    // Run
    // -----------------------------------------------------------------------
    bool accepted = false;

    switch (cfg.mode) {
        case Mode::CONSTRUCTION: {
            // No matching: log the NFA and build both automata with their
            // construction logs. viz/visualize_full_powerset.py consumes the
            // NFA section and derives the powerset/RI-DFA views itself.
            if (log_stream) log_nfa_transitions(nfa, *log_stream);
            DFA dfa = powerset_construction(nfa);
            if (log_stream)
                *log_stream << "\n[DFA] |Q| (powerset, reachable from q0): "
                            << dfa.size() << "\n";
            RIDFA ridfa = build_ridfa(nfa, log_stream);
            minimize_ridfa_initial(ridfa, log_stream);
            std::cout << "CONSTRUCTED\n";
            return 0;
        }

        case Mode::DFA: {
            DFA dfa = powerset_construction(nfa);
            accepted = dfa_accepts(dfa, cfg.text);
            break;
        }

        case Mode::CSDPA_DFA: {
            DFA dfa = powerset_construction(nfa);
            accepted = csdpa_dfa(nfa, dfa, cfg.text, cfg.chunks, log_stream);
            break;
        }

        case Mode::PARALLEL_RIDFA: {
            // Build RI-DFA, minimize its initial-state interface, then run.
            RIDFA ridfa = build_ridfa(nfa, log_stream);
            minimize_ridfa_initial(ridfa, log_stream);
            accepted = run_parallel_ridfa(nfa, ridfa, cfg.text, cfg.chunks, log_stream);
            break;
        }
    }

    std::cout << (accepted ? "ACCEPT" : "REJECT") << "\n";

    // -----------------------------------------------------------------------
    // Visualize
    // -----------------------------------------------------------------------
    if (cfg.visualize && is_csdpa_visual && !log_path.empty()) {  // ridfa excluded: visualizer not yet updated
        log_file.close(); // flush before reading

        std::string html_path = cfg.html.empty() ? replace_ext(config_path, ".html") : cfg.html;
        std::string script    = find_script(config_path, argv[0]);

        if (script.empty()) {
            std::cerr << "Warning: visualize_log.py not found next to config or binary\n";
        } else {
            std::string cmd = "python3 \"" + script + "\" \"" + log_path + "\" \"" + html_path + "\"";
            int rc = std::system(cmd.c_str());
            if (rc != 0)
                std::cerr << "Warning: visualizer exited with code " << rc << "\n";
        }
    }

    return accepted ? 0 : 1;
}
