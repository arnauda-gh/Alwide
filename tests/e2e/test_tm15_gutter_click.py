"""TM-15 regression: a gutter (line-number window) click must not move the
cursor — pre-fix, an lnw click without a diagnostic marker fell through to
handle_editor_cursor_action, and with x_click < 0 (the click is left of ftw)
getLineIdForScreenX mapped the cursor to the viewport's LEFT edge (cursor
jumped to column 0 of the clicked row).

Fix under test (src/terminal/click_handler.c): non-scroll events inside lnw are
consumed (wheel events still fall through so scrolling over the gutter keeps
working).

Discrimination: --no-lsp run (no markers possible), 12-line file, cursor
starts at (row 1, col 0); a press-only BUTTON1 event on the gutter at SGR
(col 1, row 10). Pre-fix: the cursor jumps to row 10 (dump-state shows it).
Post-fix: the click is consumed — dump-state cursor stays (1, 0).

See analysis/fixlog/REVIEW-TM-E3.md.
"""
import fcntl
import os
import unittest

from tests.e2e.harness import AlwideSession

GUTTER_CLICK_PRESS = b"\x1b[<0;1;10M"  # BUTTON1 press at x=0 (inside lnw), y=9


class TestTm15GutterClick(unittest.TestCase):
    def test_gutter_click_does_not_move_cursor(self):
        content = "".join(f"line{i}\n" for i in range(1, 13))  # 12 lines
        with AlwideSession(rows=30, cols=100) as s:
            target = s.write_file("tm15.c", content)
            s.start(args=[target], use_no_lsp=True)

            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            # Gutter click: x=0 is inside lnw (few_width=0, width = digits+1),
            # y=9 is the 10th row — beyond the file's visible cursor row.
            s.send(GUTTER_CLICK_PRESS, delay=0.4)
            s._drain_pty(0.3)

            # Unedited buffer -> direct quit; dump-state carries the cursor.
            state = s.quit(save=False, expect_quit_popup=False)
            cursor = state["files"][0]["cursor"]
            self.assertEqual(
                (cursor["row"], cursor["col"]),
                (1, 0),
                f"gutter click moved the cursor (pre-fix: x_click < 0 mapped to "
                f"the viewport left edge; got row={cursor['row']} col={cursor['col']})",
            )


if __name__ == "__main__":
    unittest.main()
