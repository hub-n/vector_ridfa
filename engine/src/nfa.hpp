#pragma once
#include <vector>
#include <set>
#include <unordered_map>
#include <string>
#include <stdexcept>
#include <optional>

// ---------------------------------------------------------------------------
// NFA representation
// ---------------------------------------------------------------------------
// Each state has labelled transitions (on a character) and epsilon transitions.
// State IDs are dense integers allocated by the NFA itself.

static constexpr int EPSILON = -1; // sentinel for epsilon transitions

struct State {
    int id;
    // transitions[c] -> list of target state ids  (c == EPSILON for ε-moves)
    std::unordered_map<int, std::vector<int>> trans;
    bool is_accept = false;
};

struct NFA {
    std::vector<State> states;
    int start = -1;   // single start state (Thompson guarantees this)
    int accept = -1;  // single accept state (Thompson guarantees this)

    int new_state() {
        int id = static_cast<int>(states.size());
        states.push_back({id, {}, false});
        return id;
    }

    void add_transition(int from, int c, int to) {
        states[from].trans[c].push_back(to);
    }
};

// ---------------------------------------------------------------------------
// Thompson NFA fragment: a (start, accept) pair inside a shared NFA
// ---------------------------------------------------------------------------
struct Fragment {
    int start;
    int accept;
};

// ---------------------------------------------------------------------------
// Regex parser / Thompson NFA builder
//
// Supported syntax (standard precedence: * > concat > |):
//   literal chars, '.' (any char), '\' escape,
//   '|' (alternation), '*' (Kleene star), '+' (one-or-more), '?' (optional),
//   '(' ')' (grouping), character classes '[...]' and '[^...]'
// ---------------------------------------------------------------------------
class ThompsonBuilder {
public:
    explicit ThompsonBuilder(const std::string& regex)
        : src_(regex), pos_(0) {}

    NFA build() {
        nfa_ = NFA{};
        auto frag = parse_alternation();
        nfa_.start  = frag.start;
        nfa_.accept = frag.accept;
        nfa_.states[frag.accept].is_accept = true;
        if (pos_ != static_cast<int>(src_.size()))
            throw std::runtime_error("Unexpected character in regex at position " + std::to_string(pos_));
        return std::move(nfa_);
    }

private:
    std::string src_;
    int pos_;
    NFA nfa_;

    // -----------------------------------------------------------------------
    // Recursive-descent grammar:
    //   alternation  ::= concat ('|' concat)*
    //   concat       ::= quantified+
    //   quantified   ::= atom ('*' | '+' | '?')*
    //   atom         ::= literal | '.' | '[' class ']' | '(' alternation ')'
    // -----------------------------------------------------------------------

    Fragment parse_alternation() {
        auto left = parse_concat();
        while (pos_ < (int)src_.size() && src_[pos_] == '|') {
            ++pos_;
            auto right = parse_concat();
            left = make_union(left, right);
        }
        return left;
    }

    Fragment parse_concat() {
        auto acc = parse_quantified();
        // Concatenate while next token can start an atom
        while (pos_ < (int)src_.size() && can_start_atom()) {
            auto next = parse_quantified();
            acc = make_concat(acc, next);
        }
        return acc;
    }

    bool can_start_atom() const {
        if (pos_ >= (int)src_.size()) return false;
        char c = src_[pos_];
        return c != ')' && c != '|' && c != '*' && c != '+' && c != '?';
    }

    Fragment parse_quantified() {
        auto f = parse_atom();
        while (pos_ < (int)src_.size()) {
            char c = src_[pos_];
            if      (c == '*') { ++pos_; f = make_star(f); }
            else if (c == '+') { ++pos_; f = make_plus(f); }
            else if (c == '?') { ++pos_; f = make_optional(f); }
            else break;
        }
        return f;
    }

    Fragment parse_atom() {
        if (pos_ >= (int)src_.size())
            throw std::runtime_error("Unexpected end of regex");

        char c = src_[pos_];

        if (c == '(') {
            ++pos_;
            auto f = parse_alternation();
            if (pos_ >= (int)src_.size() || src_[pos_] != ')')
                throw std::runtime_error("Missing closing ')'");
            ++pos_;
            return f;
        }

        if (c == '[') {
            return parse_char_class();
        }

        if (c == '\\') {
            ++pos_;
            if (pos_ >= (int)src_.size())
                throw std::runtime_error("Trailing backslash in regex");
            char escaped = src_[pos_++];
            return make_literal(escape_char(escaped));
        }

        if (c == '.') {
            ++pos_;
            return make_any();
        }

        ++pos_;
        return make_literal(static_cast<unsigned char>(c));
    }

    // Parse '[...]' or '[^...]' and build a union of literal fragments
    Fragment parse_char_class() {
        ++pos_; // consume '['
        bool negate = false;
        if (pos_ < (int)src_.size() && src_[pos_] == '^') { negate = true; ++pos_; }

        std::set<int> chars;
        while (pos_ < (int)src_.size() && src_[pos_] != ']') {
            unsigned char a;
            if (src_[pos_] == '\\') {
                ++pos_;
                if (pos_ >= (int)src_.size()) throw std::runtime_error("Trailing \\ in char class");
                a = static_cast<unsigned char>(escape_char(src_[pos_++]));
            } else {
                a = static_cast<unsigned char>(src_[pos_++]);
            }
            // range a-b
            if (pos_ + 1 < (int)src_.size() && src_[pos_] == '-' && src_[pos_+1] != ']') {
                ++pos_; // consume '-'
                unsigned char b;
                if (src_[pos_] == '\\') {
                    ++pos_;
                    b = static_cast<unsigned char>(escape_char(src_[pos_++]));
                } else {
                    b = static_cast<unsigned char>(src_[pos_++]);
                }
                for (unsigned char x = a; x <= b; ++x) chars.insert(x);
            } else {
                chars.insert(a);
            }
        }
        if (pos_ >= (int)src_.size()) throw std::runtime_error("Missing closing ']'");
        ++pos_; // consume ']'

        if (negate) {
            std::set<int> all;
            for (int i = 1; i <= 255; ++i) all.insert(i);
            for (int ch : chars) all.erase(ch);
            chars = all;
        }

        if (chars.empty())
            throw std::runtime_error("Empty character class");

        auto it = chars.begin();
        Fragment f = make_literal(*it++);
        for (; it != chars.end(); ++it)
            f = make_union(f, make_literal(*it));
        return f;
    }

    static char escape_char(char c) {
        switch (c) {
            case 'n': return '\n';
            case 't': return '\t';
            case 'r': return '\r';
            default:  return c; // literal \\, \(, \), etc.
        }
    }

    // -----------------------------------------------------------------------
    // Thompson construction primitives
    // -----------------------------------------------------------------------

    // Single literal character
    Fragment make_literal(int ch) {
        int s = nfa_.new_state();
        int a = nfa_.new_state();
        nfa_.add_transition(s, ch, a);
        return {s, a};
    }

    // Any character '.' — represented as a special wildcard -2
    Fragment make_any() {
        int s = nfa_.new_state();
        int a = nfa_.new_state();
        nfa_.add_transition(s, -2 /* WILDCARD */, a);
        return {s, a};
    }

    // Concatenation: frag1 → frag2
    Fragment make_concat(Fragment f1, Fragment f2) {
        nfa_.add_transition(f1.accept, EPSILON, f2.start);
        return {f1.start, f2.accept};
    }

    // Union: new_start --ε--> f1.start | f2.start, f1.accept | f2.accept --ε--> new_accept
    Fragment make_union(Fragment f1, Fragment f2) {
        int s = nfa_.new_state();
        int a = nfa_.new_state();
        nfa_.add_transition(s, EPSILON, f1.start);
        nfa_.add_transition(s, EPSILON, f2.start);
        nfa_.add_transition(f1.accept, EPSILON, a);
        nfa_.add_transition(f2.accept, EPSILON, a);
        return {s, a};
    }

    // Kleene star: loop + bypass
    Fragment make_star(Fragment f) {
        int s = nfa_.new_state();
        int a = nfa_.new_state();
        nfa_.add_transition(s, EPSILON, f.start);
        nfa_.add_transition(s, EPSILON, a);         // zero repetitions
        nfa_.add_transition(f.accept, EPSILON, f.start); // loop
        nfa_.add_transition(f.accept, EPSILON, a);
        return {s, a};
    }

    // One-or-more: f+ = f·f*
    Fragment make_plus(Fragment f) {
        return make_concat(f, make_star(f));
    }

    // Optional: f? = (f|ε)
    Fragment make_optional(Fragment f) {
        int s = nfa_.new_state();
        int a = nfa_.new_state();
        nfa_.add_transition(s, EPSILON, f.start);
        nfa_.add_transition(s, EPSILON, a);
        nfa_.add_transition(f.accept, EPSILON, a);
        return {s, a};
    }
};
