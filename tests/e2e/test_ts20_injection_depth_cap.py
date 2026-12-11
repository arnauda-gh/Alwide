"""TS-20 regression: injection highlighting must have a recursion depth cap
(and the capture priority must not overflow uint16_t).

Defect (analysis/02_bugs.md TS-20, LOW):
  executeHighlightQuery <-> executeInjectionHighlightQuery (src/advanced/
  tree_sitter_highlighter.c) recurse with NO depth cap. A self-referential /
  cyclic user query -- injection.content covering the whole buffer with the
  SAME language -- re-parses the whole file at every level and recurses
  arbitrarily deep -> stack overflow. Additionally the capture priority
  `uint16_t priority = capture_index + injection_depth * 1000` wraps at
  depth >= 66 (66 000 > 65 535) -> attribute layering errors.

Fix (this change):
  MAX_INJECTION_DEPTH (8) cap at the top of executeInjectionHighlightQuery
  (deeper injections are skipped -- bundled chains are <= 2-3 deep, so the
  cap never bites legitimate content); the priority is computed in uint32_t
  and clamped to UINT16_MAX.

Scenario:
  the session's highlights-c.scm (harness copy -- TS-21 s6.3) is overwritten
  with the single cyclic pattern
      ((translation_unit) @injection.content (#set! injection.language "c"))
  (translation_unit is tree-sitter-c's root rule) and a small .c file is
  opened. The injected parse covers the whole buffer (included_range = the
  root node), so the injected tree matches the same pattern again -> pre-fix
  this recurses until the stack dies.

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  pre-fix: unbounded recursion -> ASAN stack-overflow -> non-zero exit
  (quit() raises). Post-fix: the cap stops at 8 nested injections, the
  session exits cleanly (exit 0, no sanitizer markers in alwide.log) and the
  file still round-trips through dump-state.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import read_alwide_log

CYCLIC_QUERY = '((translation_unit) @injection.content (#set! injection.language "c"))\n'

C_SRC = "int main(void) {\nreturn 0;\n}\n"


class TestTs20InjectionDepthCap(unittest.TestCase):
    def test_cyclic_injection_query_does_not_overflow_stack(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            query_path = os.path.join(s.alwide_config_dir, "queries", "highlights-c.scm")
            self.assertTrue(os.path.exists(query_path),
                            "precondition: harness must copy repo assets incl. the C query")
            with open(query_path, "w", encoding="utf-8") as f:
                f.write(CYCLIC_QUERY)

            s.write_file("ts20.c", C_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts20.c")])
            s._drain_pty(3.0)
            state = s.quit(timeout=30)  # pre-fix: stack-overflow -> non-zero exit -> raises

            self.assertEqual(state["file_count"], 1)
            self.assertEqual(state["files"][0]["content"], C_SRC)

            log = read_alwide_log(s)
            for marker in ("AddressSanitizer", "stack-overflow", "SEGV", "runtime error:"):
                self.assertNotIn(marker, log, f"sanitizer marker {marker!r} in alwide.log:\n{log[-3000:]}")


if __name__ == "__main__":
    unittest.main()