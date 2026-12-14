"""TS-21 regression: valueless #set! must load+apply; bundled predicate spam gone.

Defect (analysis/02_bugs.md TS-21:381-387, MEDIUM, Rev. 6 re-verification
CONFIRMED -- analysis/fixlog/ANALYSIS-batchD-reverification.md TS-21 section,
probes analysis/repro/batchd/t21_query_steps.c + transcripts_t21_pty.txt):
  The query interpreter rejects predicate forms the bundled queries use:
    - valueless `#set! property` (tree-sitter convention: a truthy boolean
      flag). The vendored parser encodes the bare symbol as a String step, so
      the layout is [set!, property, Done]; the second value check in
      tree_query.c (#set! branch, ~:172-174) sees Done and returns false ->
      the ENTIRE match is rejected. Bundled victim: the tagged-template
      pattern `#set! injection.combined` / `#set! injection.include-children`.
    - `#offset!` is entirely unsupported -> tree_query.c falls through to
      `fprintf(stderr, "Unsupported predicates : '%s'.")` + false, once per
      match per render frame (PTY probe: 3 lines over 3 frames on an .hbs-
      tagged file) -> log spam + dead hbs injection. Bundled victim: the
      hbs pattern `(#offset! @glimmer 0 1 0 -1)`.
  Fix (this change): valueless #set! stores a boolean property and accepts
  the match; the dead #offset!/tagged-template patterns are dropped from
  assets/queries/highlights-javascript.scm (audit: they were the only ones
  in any bundled query).

DISCRIMINATION (two gates, both FAIL pre-fix, both PASS post-fix):
  (i)  VALUELESS #set! LOADS AND APPLIES: a custom query fixture (the fix
       drops the only bundled valueless-#set! patterns, so the test supplies
       its own .scm by overwriting the session's copied query file) pairs
       `(regex) @keyword` with `(#set! ts21.boolean_flag)`. Pre-fix the
       interpreter rejects the match at runtime -> the regex renders UNCOLORED
       (no 38;5 SGR run before it). Post-fix the match is accepted ->
       @keyword palette color (slot 26 in a JS-only session).
  (ii) NO PER-MATCH SPAM: opening a .js file with html`...`/hbs`...` tagged
       templates against the BUNDLED query. Pre-fix the hbs #offset! pattern
       rejects every match with one "Unsupported predicates" line per match
       per frame in alwide.log (stderr redirect). Post-fix the dead patterns
       are gone -> ZERO such lines.
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import CSI_RUN, read_alwide_log, strip_ansi

# --- gate (i) fixtures --------------------------------------------------------

# Custom query exercising the valueless #set! form through the real highlight
# path (executeHighlightQuery -> TSQueryCursorNextMatchWithPredicates). The
# predicate MUST sit inside the pattern's parentheses (double-paren form, as
# in the bundled queries): a top-level (#set! ...) compiles as a SEPARATE
# predicate-only pattern and leaves the capture pattern predicate-less (its
# matches then bypass predicate evaluation entirely). The bare symbol
# `ts21.boolean_flag` parses as a String step followed by Done -- exactly the
# layout pre-fix rejected. @keyword maps to a 256-color slot via the global
# palette counters (see KEYWORD_FG note below).
CUSTOM_JS_QUERY = """\
; TS-21 gate (i): valueless `#set!` acts as a truthy boolean flag.
((regex) @keyword
  (#set! ts21.boolean_flag))
"""

GATE_I_JS = "const re = /ZZQQT/;\n"

# --- gate (ii) fixture --------------------------------------------------------

# Tagged templates matching BOTH dead bundled patterns: the valueless-#set!
# tagged-template pattern (silent rejection pre-fix) and the hbs #offset!
# pattern (one "Unsupported predicates" stderr line per match per frame).
GATE_II_JS = 'const a = html`<b>${x}</b>`;\nconst b = hbs`<App/>`;\n'

# 256-color foreground SGR for the theme's @keyword group. Slot numbers come
# from GLOBAL color_index/color_pair counters consumed per theme group in
# initColorsForTheme (highlight.c) -- they depend on how many parsers were
# loaded before this container. This session opens ONLY gate_i.js, so the JS
# container is the FIRST (and only) parser: @keyword (4th theme group) gets
# base slot 20 + 2*3 = 26. (The TS-02 test pins 54 because its session loads
# the Lua theme first and C second.) Pre-fix the regex renders with NO 38;5
# run at all (match rejected -> default attribute), so this stays discriminating.
KEYWORD_FG = rb"\x1b\[38;5;26m"


class TestTs21SetPredicate(unittest.TestCase):
    def test_valueless_set_predicate_match_loads_and_applies(self):
        """Gate (i): valueless #set! pattern must not reject the match."""
        with AlwideSession(clipboard_mode="fallback") as s:
            # Asset injection: the harness copies the repo assets (including
            # assets/config, whose default_path is ~/.config/alwide) into the
            # session home, and that config wins over ALWIDE_ASSETS_PATH. So
            # overwrite the COPIED JS query with the custom fixture; theme and
            # languages-features.json stay stock, and the editor loads the
            # fixture from ~/.config/alwide/queries on first .js open.
            with open(os.path.join(s.alwide_config_dir, "queries", "highlights-javascript.scm"), "w", encoding="utf-8") as f:
                f.write(CUSTOM_JS_QUERY)

            s.write_file("gate_i.js", GATE_I_JS)
            s.start(args=[os.path.join(s.work_dir, "gate_i.js")])
            s._drain_pty(2.0)
            state = s.quit()

            self.assertEqual(state["file_count"], 1)
            self.assertIn("ZZQQT", state["files"][0]["content"])

            log = read_alwide_log(s)
            # The custom query must have LOADED (a load failure would also
            # leave the regex uncolored -- keep that mode out of this gate).
            self.assertNotIn("Unable to load queries", log)
            self.assertNotIn("Unsupported predicates", log)

            out = bytes(s.pty_output)
            self.assertIn(b"ZZQQT", strip_ansi(out), "fixture line never rendered")

            # Post-fix: the valueless-#set! pattern is accepted, so the whole
            # regex node is captured as @keyword -> its theme fg run right
            # before the token (slot 26: see KEYWORD_FG note). Pre-fix the
            # match is rejected at runtime and the regex renders in the
            # default (uncolored) attribute -> no 38;5 run before it.
            self.assertIsNotNone(
                re.search(KEYWORD_FG + CSI_RUN + rb"/ZZQQT/", out),
                "valueless #set! match was not applied: /ZZQQT/ never rendered "
                "in the @keyword color (pre-fix: tree_query.c #set! branch "
                "rejects the match when the value step is Done)",
            )

    def test_no_unsupported_predicate_spam_with_bundled_assets(self):
        """Gate (ii): bundled queries must not emit 'Unsupported predicates'."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("gate_ii.js", GATE_II_JS)
            s.start(args=[os.path.join(s.work_dir, "gate_ii.js")])
            # Several render frames: the pre-fix #offset! rejection fires once
            # per match per frame (PTY probe: 3 lines over 3 frames).
            s._drain_pty(2.5)
            state = s.quit()

            self.assertEqual(state["file_count"], 1)

            log = read_alwide_log(s)
            spam = [line for line in log.splitlines() if "Unsupported predicates" in line]
            self.assertEqual(
                spam,
                [],
                f"{len(spam)} 'Unsupported predicates' line(s) with the bundled "
                f"JS query (pre-fix: one per #offset! match per render frame, "
                f"e.g. 'Unsupported predicates : 'offset!'.'):\n" + "\n".join(spam[:5]),
            )

            # Sanity: the file itself rendered (pre-fix it rendered too -- the
            # gate is the log, not the screen).
            text = strip_ansi(bytes(s.pty_output))
            self.assertIn(b"App", text)


if __name__ == "__main__":
    unittest.main()