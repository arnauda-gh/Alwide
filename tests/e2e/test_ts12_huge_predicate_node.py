"""TS-12 regression: predicate node-content buffers must be heap-allocated,
not stack VLAs sized by an unbounded node length.

Defect (analysis/02_bugs.md TS-12, LOW):
  isStringEqualToNodeContent and isRegexMatchingToNodeContent
  (src/advanced/tree-sitter/tree_query.c) allocated
  `char content[content_length + 1]` -- a VLA sized by the CAPTURED NODE's
  byte span, which is unbounded (a multi-MB literal/identifier in view makes
  a multi-MB stack VLA per predicate evaluation; TS-20 injection recursion
  multiplies the depth). The default 8 MB stack overflows -> SIGSEGV.

Fix (this change):
  heap-allocate (malloc) with a NULL check -> predicate fails gracefully on
  OOM (same graceful-skip semantics as the other predicate guards); free
  before returning. Mirrors getNodeContent (tree_manager.c), which already
  heap-allocates node content.

Scenario:
  a C file `int <12M x 'A'>;` -- one 12 MB identifier token. The bundled
  `(identifier) @constant (#match? ...)` pattern matches it, so the predicate
  evaluates isRegexMatchingToNodeContent on a 12 MB node.
  Pre-fix: 12 MB stack VLA -> stack overflow (ASAN SEGV/stack-overflow ->
  non-zero exit; quit() raises). Post-fix: 12 MB malloc -> predicate
  evaluates, the session stays alive and exits cleanly.

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  pre-fix the session dies during the first highlight pass (quit() sees a
  non-zero exit / dead PTY); post-fix clean exit 0, file_count 1, and the
  dump-state content round-trips the fixture.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession

# 12 MB identifier: > the 8 MB default stack (ulimit -s 8192) -> the pre-fix
# VLA overflows; small enough to keep the fixture load + dump-state quick.
HUGE_IDENT = "A" * (12 * 1024 * 1024)
C_SRC = "int " + HUGE_IDENT + ";\n"


class TestTs12HugePredicateNode(unittest.TestCase):
    def test_multimegabyte_predicate_node_no_stack_overflow(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("ts12.c", C_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts12.c")])
            s._drain_pty(3.0)
            # The 12 MB fixture makes the quit-path state dump slow under ASAN
            # (~12 s measured); the default 5 s quit timeout is not enough.
            state = s.quit(timeout=60)  # pre-fix: stack-overflow -> non-zero exit -> raises

            self.assertEqual(state["file_count"], 1)
            # Sanity: the buffer was loaded intact (round-trip through dump-state).
            self.assertEqual(len(state["files"][0]["content"]), len(C_SRC))


if __name__ == "__main__":
    unittest.main()