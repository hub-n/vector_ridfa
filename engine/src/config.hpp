#pragma once
#include <string>
#include <stdexcept>
#include <fstream>
#include <sstream>

// Reads a flat INI-style config file with lines of the form:
//   key = value   (whitespace around '=' is stripped; '#' lines are comments)
// Throws std::runtime_error on file-not-found or missing required keys.
// construction  : build DFA + RI-DFA and log the construction (no matching);
//                 consumed by viz/visualize_full_powerset.py (make construction)
// dfa           : serial DFA scan (powerset construction, BFS from q0)
// csdpa-dfa     : classic CSDPA with DFA chunk automata (parallel baseline)
// csdpa-ridfa   : CSDPA using RI-DFA chunk automata + interface function join
enum class Mode { CONSTRUCTION, DFA, CSDPA_DFA, PARALLEL_RIDFA };

struct Config {
    std::string regex;
    std::string text;
    Mode        mode       = Mode::PARALLEL_RIDFA;  // construction | dfa | csdpa-dfa | csdpa-ridfa
    int         chunks     = 4;          // number of chunks (csdpa modes)
    bool        verbose    = false;      // write full trace to log
    std::string log_output = "";         // log path (empty = <config>.log)
    bool        visualize  = false;      // generate HTML after run
    std::string html       = "";         // HTML path (empty = <config>.html)

    static Config from_file(const std::string& path) {
        std::ifstream f(path);
        if (!f) throw std::runtime_error("Cannot open config file: " + path);

        Config cfg;
        std::string line;
        while (std::getline(f, line)) {
            // strip comments
            auto hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);

            auto eq = line.find('=');
            if (eq == std::string::npos) continue;

            auto trim = [](std::string s) {
                size_t a = s.find_first_not_of(" \t\r\n");
                size_t b = s.find_last_not_of(" \t\r\n");
                return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
            };

            std::string key = trim(line.substr(0, eq));
            std::string val = trim(line.substr(eq + 1));

            auto is_true = [](const std::string& v) {
                return v == "true" || v == "1" || v == "yes";
            };

            if      (key == "regex")     cfg.regex      = val;
            else if (key == "text")      cfg.text       = val;
            else if (key == "mode") {
                if      (val == "construction") cfg.mode = Mode::CONSTRUCTION;
                else if (val == "dfa")          cfg.mode = Mode::DFA;
                else if (val == "csdpa-dfa")    cfg.mode = Mode::CSDPA_DFA;
                else if (val == "csdpa-ridfa")  cfg.mode = Mode::PARALLEL_RIDFA;
                else throw std::runtime_error(
                    "Unknown mode \"" + val + "\": expected construction, dfa, "
                    "csdpa-dfa, or csdpa-ridfa");
            }
            else if (key == "chunks")    {
                cfg.chunks = std::stoi(val);
                if (cfg.chunks < 1) throw std::runtime_error("chunks must be >= 1");
            }
            else if (key == "verbose")   cfg.verbose    = is_true(val);
            else if (key == "output")    cfg.log_output = val;
            else if (key == "visualize") cfg.visualize  = is_true(val);
            else if (key == "html")      cfg.html       = val;
        }

        if (cfg.regex.empty()) throw std::runtime_error("Config missing required key: regex");
        // text may legitimately be empty (empty string match)
        return cfg;
    }
};
