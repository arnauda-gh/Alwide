"""TS-16 regression: comment toggle must be half-open at the selection end and
must not run isspace on signed chars.

Defect (analysis/02_bugs.md TS-16:552, LOW):
  `ilj_toggleComments` (src/advanced/intelligence/comments.c) ran both row
  loops to `end_row` unconditionally, so a multi-line selection ENDING at
  column 0 of line N (selecting nothing on line N) commented/uncommented
  line N entirely. Separately, `isspace(line->ch[i].t[0])` (:71, :128) passed
  a SIGNED char — UB for bytes >= 0x80 (DM-15 class; the repo casts correctly
  at io_manager.c:136).

Fix (this change):
  - `toggle_end_row`: skip `end_row` when the end column is 0 and the
    selection spans more than one line (half-open end, both loops);
  - `isspace((unsigned char)...)` at both sites.

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  test 1 (the gate): 3-line lua file, selection (1,0)->(3,0) via 2x
  SHIFT_DOWN, then Ctrl+_ (byte \\x1f -> K_SPECIAL(K_MOD_CTRL, '_') ->
  act_ToggleComment). Pre-fix: ALL THREE lines get the '--' prefix.
  Post-fix: only lines 1-2 (line 3 contributes nothing to the selection).
  test 2 (regression guard): same shape with a non-ASCII first line ('cafe'
  with e-acute) — verifies the toggle path with bytes >= 0x80 behaves. NOTE:
  the isspace cast itself is NOT pre-fix-discriminating on glibc (the ctype
  table answers 'not space' for negative indices in every locale in practice);
  it is a standard-conformance UB fix, and this test guards the path.

The buffer is edited by the toggle, so quit() runs with expect_quit_popup
(discard). Content is asserted EXACTLY from the --dump-state JSON.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession, Keys

# Ctrl+_ -> byte 0x1f -> K_SPECIAL(K_MOD_CTRL, '_') -> act_ToggleComment
# (key_management.c:195-201, editor_input.c:430-431). Lua comments.line = "--".
CTRL_UNDERSCORE = b"\x1f"

LUA_THREE_LINES = "line one\nline two\nline three\n"
# Expected post-fix: lines 1-2 commented, line 3 (selection end at col 0) untouched.
EXPECTED_HALF_OPEN = "--line one\n--line two\nline three\n"
# What the pre-fix loop produced (line 3 commented too).
PRE_FIX_OVER_COMMENT = "--line one\n--line two\n--line three\n"

LUA_UNICODE = "caf\u00e9 one\nline two\n"
EXPECTED_UNICODE_HALF_OPEN = "--caf\u00e9 one\nline two\n"


class TestTs16CommentToggle(unittest.TestCase):
    def _toggle_with_selection(self, src: str, shift_downs: int) -> str:
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("ts16.lua", src)
            s.start(args=[os.path.join(s.work_dir, "ts16.lua")])
            s._drain_pty(1.0)

            # Cursor starts at (1,0); each SHIFT_DOWN anchors then extends the
            # selection one line down (act_SelectDown).
            for _ in range(shift_downs):
                s.send(Keys.SHIFT_DOWN, delay=0.1)

            s.send(CTRL_UNDERSCORE, delay=0.4)
            s._drain_pty(0.4)

            state = s.quit(expect_quit_popup=True)
            return state["files"][0]["content"]

    def test_selection_ending_at_col_zero_leaves_trailing_line_untouched(self):
        content = self._toggle_with_selection(LUA_THREE_LINES, shift_downs=2)
        self.assertEqual(
            content,
            EXPECTED_HALF_OPEN,
            "selection (1,0)->(3,0) must comment only lines 1-2; pre-fix the "
            f"loop ran to end_row and produced {PRE_FIX_OVER_COMMENT!r}",
        )

    def test_nonascii_line_toggles_with_half_open_end(self):
        content = self._toggle_with_selection(LUA_UNICODE, shift_downs=1)
        self.assertEqual(
            content,
            EXPECTED_UNICODE_HALF_OPEN,
            "selection (1,0)->(2,0) over a non-ASCII line must comment only "
            "line 1 (and the >= 0x80 bytes must not misclassify the line)",
        )


if __name__ == "__main__":
    unittest.main()