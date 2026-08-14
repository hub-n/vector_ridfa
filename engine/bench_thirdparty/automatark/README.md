# bench_thirdparty/automatark/

Patterns drawn from [Automatark](https://github.com/lorisdanto/automatark), a
benchmark collection of automata and regular expressions curated by Loris
D'Antoni. Unlike ANMLZoo / AutomataZoo, Automatark ships regexes only — there
are no input corpora — so these patterns are **construction-only**: they extend
the automaton-size report (the `tab:construction` table in the report) and are
not part of the timed benchmark sweeps.

All references below are to the `regex/` directory of the Automatark
repository (master branch). Every pattern is size-reported in the engine's
search-wrapped `.*(R).*` form, like the timed suite patterns. PCRE constructs
the engine's parser lacks are translated as in the other suites: `\xHH` hex
escapes → the literal byte, `\d` → `[0-9]`, `\w` → `[A-Za-z0-9_]`,
`\s` → `[ \t\r\n]`, `{m,n}` counted repetition → explicit expansion, and
anchors / inline flags / lazy quantifiers are dropped (the `.*` wrapping
defines the substring-search semantics).

Sizes below are for the wrapped form: Thompson NFA |Q_N|, powerset DFA |A|,
minimal DFA |A_min|, RI-DFA group-states |P|, reduced interface |I^Bmin|.

## snort_ua_malware/ — unbounded negated-class gap

`snort_ua_malware.regex` is line 1 of `regex/snort-clean.re`:
`/^User-Agent\x3A[^\r\n]*malware/miH`, a Snort HTTP-header signature —
literal prefix, an unbounded `[^\r\n]*` same-line gap, literal suffix.
Translated: `User-Agent:[^\r\n]*malware`.
Sizes: |Q_N|=1056, |A|=563, |A_min|=19, |P|=1883, |I^Bmin|=528.
(The engine's parser builds character classes as unions of literals, so the
253-byte negated class dominates |Q_N| — and with it |I^B|.)

## snort_install_mac/ — bounded counted repetition

`snort_install_mac.regex` is line 8 of `regex/snort-clean.re`:
`/\/install\.asp\?mac=[A-F\d]{12}\x26mode/Ui`, a spyware-checkin URL
signature with a 12-digit hex MAC field. `[A-F\d]{12}` is expanded to twelve
`[A-F0-9]` copies: `/install\.asp\?mac=[A-F0-9]×12&mode`. Unlike the
bounded-**gap** `snort_modem` (AutomataZoo), the counted class here follows a
long literal anchor, so the wrapped minimal DFA stays small (35 states).
Sizes: |Q_N|=796, |A|=431, |A_min|=35, |P|=1225, |I^Bmin|=399.

## regexlib_img_src/ — case-insensitive HTML tag matcher

`regexlib_img_src.regex` is line 19 of `regex/regexlib-clean.re`:
`<[ \t]*[iI][mM][gG][ \t]*[sS][rR][cC][ \t]*=[ \t]*['"]([^'"]+)`, a RegExLib
pattern extracting `<img src=` attributes (case-insensitivity spelled out as
two-letter classes). Translated by dropping the capture group's parentheses:
`<[ \t]*[iI][mM][gG][ \t]*[sS][rR][cC][ \t]*=[ \t]*['"][^'"]+`.
Sizes: |Q_N|=1098, |A|=578, |A_min|=11, |P|=1927, |I^Bmin|=549.

## regexlib_ipv4/ — dotted-quad numeric pattern

`regexlib_ipv4.regex` is line 23 of `regex/regexlib-clean.re`:
`\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}`, the classic (permissive) IPv4
dotted-quad matcher. `{1,3}` is expanded with optionals:
`[0-9][0-9]?[0-9]?\.` × 4.
Sizes: |Q_N|=486, |A|=209, |A_min|=12, |P|=743, |I^Bmin|=204.

## becchi_dotstar/ — DPI composite with wildcard gaps

`becchi_dotstar.regex` is line 3 of `regex/Becchi/dotstar0.3.conf_300-0.re`
(the Becchi et al. deep-packet-inspection workload generator's 30%-dotstar
set):
`AdTools\sdownloadfile\x2eorg\w+com\x3E[^\n\r]*as\x2Estarware\x2EcomOS\x2FSSKCstech\x2Eweb-nexus\x2Enet`.
Translated:
`AdTools[ \t\r\n]downloadfile\.org[A-Za-z0-9_]+com>[^\n\r]*as\.starware\.comOS/SSKCstech\.web-nexus\.net` —
long literal runs joined by `\w+` and `[^\n\r]*` gaps, the largest automaton
in the size report.
Sizes: |Q_N|=1422, |A|=985, |A_min|=85, |P|=2742, |I^Bmin|=711.

## becchi_exact/ — literal exact-match signature

`becchi_exact.regex` is line 2 of `regex/Becchi/exact-math.conf_300-0.re`
(the same generator's exact-match set):
`1\-extreme\x2Ebizasdbiz\x2Ebizfrom\x7croogoo\x7cCurrentiOpus`. A pure
literal string once the hex escapes are decoded (`\x7c` = `|`, kept escaped):
`1-extreme\.bizasdbiz\.bizfrom\|roogoo\|CurrentiOpus`.
Sizes: |Q_N|=102, |A|=97, |A_min|=48, |P|=197, |I^Bmin|=52.
