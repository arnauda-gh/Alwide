"""TS-22 regression: bundled highlights-go.scm must load; go captures apply.

Defect (analysis/02_bugs.md TS-22:562, LOW, batch-D re-verification
analysis/fixlog/ANALYSIS-batchD-reverification.md:320-333, probe
analysis/repro/batchd/tgo_query.c + transcripts_tgo.txt):
  `assets/queries/highlights-go.scm:6-8` referenced the `@function.builtin`
  capture ONLY inside the `#match?` predicate — it was never registered as a
  pattern capture. tree-sitter's `ts_query_new` resolves predicate captures
  through the lookup-only symbol table (query.c:909-922) and rejects the WHOLE
  query with TSQueryErrorCapture at offset 136 (line 8) -> tree_manager.c:190-195
  fires the graceful notify branch ("Unable to load queries from file ...") +
  printQueryLoadError ("ERROR : Query Capture Error") -> ALL go highlighting
  dead (the go parser consumed no theme color indices at all — see the t08
  transcript: `go:0`).
  Fix (this change): register the capture in the pattern itself —
  `(call_expression function: (identifier) @function.builtin (#match? ...))`
  (the standard tree-sitter form), so the capture exists in the query's
  capture table and the query compiles.

DISCRIMINATION (both gates FAIL pre-fix, PASS post-fix):
  (i)  QUERY LOADS: opening a .go file against the BUNDLED query. Pre-fix the
       log carries "Unable to load queries from file" + "Query Capture Error"
       + "Syntax error at 136 byte_offset" (probe-verified); post-fix zero.
  (ii) CAPTURES APPLY: the `func` keyword token renders in the @keyword theme
       color (38;5;26) and the call identifier `mysite` renders in the
       @variable color (38;5;42) — slots per the single-parser formula
       color_index 20 + 2*group_idx (TS-21 pinned @keyword=26 the same way).
       Pre-fix the query failed to load -> the file renders with NO 38;5 runs
       at all (probe-verified).
  NOTE (priority + theme gap, documented — probe-verified): the bundled theme
  (assets/theme) has NO `function.builtin` group, and the generic
  `(identifier) @variable` pattern (capture index 4) OUTRANKS the
  call/function-declaration `@function` patterns (capture index 0) in
  tphd_mergeAttributes (highlight.c:105-108, higher capture-index priority
  wins) — so identifier call names render in the @variable color, and the
  @function.builtin capture (no theme group; graceful skip in
  saveCaptureToHighlightDescriptor, tree_sitter_highlighter.c:39-43) is
  visually inert. Both are pre-existing engine/theme behaviors (the lua asset
  has the same @function.builtin shape); adding the theme group / priority
  fix belongs to the TS-07/08/09 theme-cluster agent. This gate therefore
  tests query-load + capture-application via the keyword/variable slots, per
  the fix directive's fallback clause.
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import CSI_RUN, read_alwide_log, strip_ansi

GO_SRC = """package main

import "fmt"

func main() {
\tx := append(s, 1)
\ty := mysite(2)
\tfmt.Println(x, y)
}
"""

# Theme slots (single-parser session; color_index = 20 + 2*group_idx, the
# same formula TS-21 pinned for @keyword=26): @keyword = group 3 -> 26,
# @variable = group 11 -> 42. Probe-verified: `func` renders 26, `mysite`
# renders 42 (the generic `(identifier) @variable` capture index 4 outranks
# the `@function` capture index 0 — see docstring NOTE).
KEYWORD_FG = rb"\x1b\[38;5;26m"
VARIABLE_FG = rb"\x1b\[38;5;42m"


class TestTs22GoQueryLoad(unittest.TestCase):
    def test_go_query_loads_and_captures_apply(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("ts22.go", GO_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts22.go")])
            s._drain_pty(2.5)
            state = s.quit()

            self.assertEqual(state["file_count"], 1)
            self.assertIn("mysite", state["files"][0]["content"])

            log = read_alwide_log(s)
            # Gate (i): the bundled go query must load. Pre-fix: TSQueryErrorCapture
            # at offset 136 -> notify branch + printQueryLoadError lines here.
            self.assertNotIn(
                "Unable to load queries",
                log,
                "bundled highlights-go.scm failed to load (pre-fix: unregistered "
                "@function.builtin capture -> TSQueryErrorCapture at offset 136)",
            )
            self.assertNotIn("Query Capture Error", log)
            self.assertNotIn("byte_offset", log)

            out = bytes(s.pty_output)
            text = strip_ansi(out)
            self.assertIn(b"mysite", text, "fixture never rendered")

            # Gate (ii): captures apply — the `func` keyword renders in the
            # @keyword color and the call identifier `mysite` in the @variable
            # color. Pre-fix: no 38;5 run anywhere in the file area (query
            # dead -> zero captures -> zero theme colors). A few literal
            # chars (e.g. the bg SGR `\x1b[100m` + a leading `; ` or gutter
            # residue) may sit between the fg SGR and the token.
            for fg, token, why in (
                (KEYWORD_FG, b"func", "keyword capture"),
                (VARIABLE_FG, b"mysite", "identifier capture"),
            ):
                self.assertIsNotNone(
                    re.search(fg + CSI_RUN + rb"[ -~]{0,6}" + re.escape(token), out),
                    f"{token.decode()!r} never rendered in its theme color "
                    f"({why}; pre-fix: the whole go query failed ts_query_new)",
                )


if __name__ == "__main__":
    unittest.main()
