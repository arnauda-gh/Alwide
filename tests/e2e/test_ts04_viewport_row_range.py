"""TS-04 regression: the highlight query-cursor viewport range must cover the
LAST visible row; multi-byte-heavy last-row tokens must not be filtered.

Defect (analysis/02_bugs.md TS-04, LOW):
  TS_highlightCurrentFile (src/advanced/tree-sitter/tree_sitter_highlighter.c)
  built the query-cursor point range with `end.row = screen_y + height - 2`.
  tree-sitter point ranges are HALF-OPEN [start, end) (a capture is skipped
  when `point_gte(node_start_point, end_point)` -- vendored query.c:4585-4592),
  and screen_y is the 1-based absolute row of the top visible line (edw.c:286;
  moveScreenToMatchCursor clamps to >= 1). With the status bar toggled OFF
  (Ctrl+B -> act_ToggleSidebar -> gui_switchSBW), the ftw (height = LINES)
  shows rows [screen_y-1, screen_y+height-2] in 0-based tree-sitter
  coordinates -- so the pre-fix end.row stopped exactly AT the last visible
  row instead of one past it: every capture starting on that row was filtered
  once its start point reached (end.row, screen_x + width). The range's
  columns are SCREEN (character) columns while tree-sitter point columns are
  BYTE offsets, so a last-visible-row line carrying a few multi-byte
  characters before a token pushes the token's BYTE column past end.column ->
  the query filters it -> the token renders unhighlighted (pure-ASCII lines
  stay masked by the over-wide end.column = screen_x + width).

Fix (this change):
  end.row = screen_y + height - 1 (half-open: covers through the last visible
  row in both status-bar states; with the bar ON the extra row is the one
  hidden behind it -- harmless). With half-open row coverage every covered
  node has start.row < end.row, so the lexicographic point comparison
  short-circuits on the row and end.column can no longer filter any visible
  token (documented at the fix site).

Scenario:
  30-row terminal (harness default), ofw disabled at start (ofw_height == 0)
  -> ftw height = 30. Ctrl+B hides the status bar -> file lines 1..30 are all
  visible; line 30 is the LAST visible row. The fixture has 29 EMPTY lines,
  then line 30:
      /* <16 x e-acute> <58 x 'x'> */ int foo1;
  foo1 starts at character column 85 (visible: right edge is column ~95-97
  for ftw widths 97/99) but at BYTE column 101 (the 16 e-acute chars add 16
  bytes). Pre-fix the range end is (29, screen_x + width) with width 97/99 ->
  101 >= 98/100 -> the @variable capture of foo1 is filtered ->
  no theme SGR before foo1. Post-fix end.row = 30 admits row 29 -> foo1
  renders in the @variable color slot 38;5;42 (single-parser session; TS-22
  slot formula 20 + 2*11). The token is deliberately LOWERCASE: it matches
  only the generic (identifier) @variable pattern and never the @constant
  pattern, so this assertion does not depend on TS-11's digit-class fix or
  on @constant's slot/merge semantics (when both captures match, the higher
  capture-index priority wins and renders @constant's own slot 44 -- that
  coupling made an earlier FOO1 variant fail in the full suite).

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  after Ctrl+B, the window before the LAST occurrence of b"foo1" in the PTY
  stream carries a 38;5;42 foreground SGR post-fix; pre-fix the capture is
  filtered and the token renders unhighlighted (no 38;5;42 in the window; the
  `int` keyword nearby carries 38;5;26, which does not satisfy the assert).
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import strip_ansi

# Ctrl+B -> K_SPECIAL(K_MOD_CTRL, 'b') -> act_ToggleSidebar (editor_input.c:477)
# -> gui_switchSBW: hides the status bar so ftw row 29 (file line 30) becomes
# the LAST VISIBLE row -- the row the pre-fix end.row stopped AT.
CTRL_B = b"\x02"

# @variable = 0-based theme group 11 -> color_index 20 + 2*11 = 42 (TS-22
# pinned formula). The fixture token is lowercase so ONLY @variable matches
# (see docstring: @constant would win the merge at slot 44).
THEME_FG_RE = re.compile(rb"38;5;42m")

# 29 empty lines, then the multi-byte-padded LAST visible line.
# Line 30 layout (char cols): /*=0-2, 16x'e-acute'=3-18, 58x'x'=19-76,
# ' */'=77-79, ' '=80, 'int'=81-83, ' '=84, 'foo1'=85-88.
# Byte cols: the 16 e-acute chars add 16 bytes -> foo1 starts at BYTE col 101
# (>= screen_x + width for width 97 -> 98 and 99 -> 100: filtered pre-fix).
FIXTURE = "\n" * 29 + "/* " + "é" * 16 + "x" * 58 + " */ int foo1;\n"


class TestTs04ViewportRowRange(unittest.TestCase):
    def test_last_visible_row_multibyte_token_highlighted(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("ts04.c", FIXTURE)
            s.start(args=[os.path.join(s.work_dir, "ts04.c")])
            s._drain_pty(1.5)

            # Hide the status bar: file line 30 becomes the last visible row.
            s.send(CTRL_B, delay=1.5)

            state = s.quit()  # asserts exit 0 + sanitizer scan (ASAN build)
            self.assertEqual(state["file_count"], 1)

            out = bytes(s.pty_output)
            text = strip_ansi(out)
            self.assertIn(b"foo1", text, "fixture line must render")

            # The token on the LAST visible row must carry a theme color.
            idx = out.rfind(b"foo1")
            self.assertGreaterEqual(idx, 0, "foo1 never rendered")
            window = out[max(0, idx - 200):idx]
            self.assertTrue(
                THEME_FG_RE.search(window),
                "foo1 on the last visible row rendered WITHOUT a theme color -- "
                "pre-fix end.row = screen_y + height - 2 stops AT the last "
                "visible row and the char-based end.column filters the "
                "multi-byte-pushed capture (byte col 101 >= screen_x + width).\n"
                f"Window tail: {window[-200:]!r}",
            )


if __name__ == "__main__":
    unittest.main()