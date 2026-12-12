"""TS-11 regression: @constant #match? predicates must use POSIX ERE digit
classes, and a regcomp failure must skip+warn instead of feeding regexec an
uninitialized regex_t.

Defect (analysis/02_bugs.md TS-11, LOW):
  (a) addRegexPatternToRegexMap (src/advanced/tree-sitter/tree_manager.c)
      ignored regcomp's return value: on failure the map slot keeps an
      UNINITIALIZED regex_t (realloc does not zero), getRegexForRegexId hands
      it back and tree_query.c's regexec runs on garbage = UB.
  (b) The bundled queries used `\\d` INSIDE bracket expressions
      (highlights-c.scm:4, highlights-cpp.scm:4, highlights-java.scm:60,
      highlights-javascript.scm:59). POSIX ERE has no `\\d`; glibc's regcomp
      ACCEPTS it with wrong semantics -- the backslash-d collapses to a
      LITERAL 'd' inside the class (probe: regcomp("^[A-Z][A-Z\\d_]*$")
      succeeds; regexec matches "FOOd" but NOT "FOO1"). So every bundled
      @constant pattern failed to match constants containing DIGITS and
      wrongly matched names containing a literal 'd'.

Fix (this change):
  - regcomp is compiled into a temp regex_t first; on failure the item is NOT
    added, a warning with regerror() text is printed to stderr (-> alwide.log)
    and addRegexPatternToRegexMap returns false; getOrCreateRegex propagates
    the failure and match() skips the predicate gracefully (the existing
    assert(exist == true) stays valid: it only runs after a SUCCESSFUL add).
  - the four bundled `\\d` classes become `0-9`.

DISCRIMINATION (both gates FAIL pre-fix, PASS post-fix):
  (i)  SEMANTICS: open a C file with `int FOO1;` and `int FOOd;` against the
       BUNDLED query. @constant carries the theme's "i" (italic) flag;
       @variable does not. Pre-fix (glibc `\\d` -> literal 'd'): FOO1 does
       NOT match @constant (no italic SGR before it) and FOOd DOES (italic
       before it) -- exactly inverted. Post-fix (`0-9`): FOO1 renders italic,
       FOOd does not.
  (ii) REGCOMP GUARD: overwrite the session's highlights-c.scm (the harness
       copy -- TS-21 s6.3) appending `((identifier) @type (#match? @type
       "["))`, an INVALID ERE. Pre-fix: regcomp fails silently -> regexec on
       an uninitialized regex_t (crash or silent garbage) and NO warning in
       alwide.log. Post-fix: a warning naming the pattern lands in alwide.log,
       the session exits cleanly, and the valid patterns still apply (FOO1
       still renders italic).
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import read_alwide_log

C_SRC = "int FOO1;\nint FOOd;\n"

# An SGR sequence whose parameter list contains exactly "3" (italics on
# xterm-256color: smul=\E[3m, often emitted standalone as \x1b[3m before the
# fg SGR). 38/39/23/30..37 must NOT match.
ITALIC_SGR = re.compile(rb"\x1b\[(?:[0-9]+;)*3(?:;[0-9]+)*m")

REGCOMP_WARN_MARKER = "invalid regex in query predicate"


def has_italic_before(out: bytes, token: bytes) -> bool:
    """True if an italic SGR appears immediately before the LAST occurrence
    of token (ncurses may interleave CSI runs between the SGR and the text)."""
    idx = out.rfind(token)
    if idx < 0:
        return False
    window = out[max(0, idx - 120):idx]
    return bool(ITALIC_SGR.search(window))


class TestTs11ConstantRegex(unittest.TestCase):
    def test_constant_digit_semantics(self):
        """Gate (i): FOO1 (digit) -> @constant italic; FOOd (literal 'd') ->
        NOT @constant. Pre-fix the two are exactly inverted."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("ts11.c", C_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts11.c")])
            s._drain_pty(2.0)
            state = s.quit()
            self.assertEqual(state["file_count"], 1)

            out = bytes(s.pty_output)
            self.assertTrue(
                has_italic_before(out, b"FOO1"),
                "FOO1 (contains a digit) did NOT render in the @constant style "
                "-- pre-fix glibc collapsed \\d in [A-Z\\d_] to a literal 'd', "
                "so the digit never matched.",
            )
            self.assertFalse(
                has_italic_before(out, b"FOOd"),
                "FOOd (literal 'd', no digit) DID render in the @constant "
                "style -- pre-fix glibc's \\d->'d' class wrongly matched it.",
            )

    def test_invalid_regex_skips_with_warning(self):
        """Gate (ii): an invalid #match? pattern must warn + skip gracefully,
        never reach regexec with an uninitialized regex_t, and must not break
        the valid patterns."""
        invalid_pattern = '\n((identifier) @type (#match? @type "["))\n'
        with AlwideSession(clipboard_mode="fallback") as s:
            query_path = os.path.join(s.alwide_config_dir, "queries", "highlights-c.scm")
            self.assertTrue(os.path.exists(query_path),
                            "precondition: harness must copy repo assets incl. the C query")
            with open(query_path, "r", encoding="utf-8") as f:
                original = f.read()
            with open(query_path, "w", encoding="utf-8") as f:
                f.write(original + invalid_pattern)

            s.write_file("ts11b.c", C_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts11b.c")])
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            s._drain_pty(2.0)
            state = s.quit()  # pre-fix: regexec on garbage -> crash/non-zero exit
            self.assertEqual(state["file_count"], 1)

            log = read_alwide_log(s)
            self.assertIn(
                REGCOMP_WARN_MARKER,
                log,
                "invalid regex must produce a warning in alwide.log "
                "(pre-fix: regcomp return ignored -> silent UB path):\n"
                + log[-2000:],
            )
            self.assertIn("[", log, "warning must quote the offending pattern")

            # The valid patterns still apply: FOO1 keeps its @constant italic.
            out = bytes(s.pty_output)
            self.assertTrue(
                has_italic_before(out, b"FOO1"),
                "the invalid pattern must not disable the valid @constant pattern",
            )


if __name__ == "__main__":
    unittest.main()