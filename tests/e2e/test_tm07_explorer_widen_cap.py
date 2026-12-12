"""TM-07 regression: widening the explorer past the cap must keep the editor
visible — pre-fix, scroll-left/shift-scroll on the explorer added +1 column
per wheel event with NO upper bound; once few_width >= COLS the editor windows
(ftw/lnw, placed right of few_width) were created fully off-screen: the editor
became invisible (only the explorer showed). Terminal shrink below the explorer
width did the same (KEY_RESIZE never re-clamped few_width).

Fix under test: few.c clamp_few_width() caps every width-setting site at
COLS - FILE_EXPLORER_WIDTH_RESERVE (20); act_Resize re-clamps on shrink.

Discrimination: 60-column terminal (cap = COLS - 20 = 40, leaving a 20-col
editor). The file starts EMPTY so the typed runs (5 + 10 chars = 15 <= 20)
never horizontal-scroll: every keystroke repaints its own cell plus the
shifted tail. Pre-fix, Ctrl+E restores few_width=30 and 32 wheel-left events
push it to 62 >= COLS: the ftw/lnw are created fully off-screen and the typed
'M's NEVER reach the PTY stream (tail M-count == 0). Post-fix, few_width
clamps to 40 (on open AND per wheel): the editor stays on-screen and every
typed 'M' emits its cell (tail M-count >= 6). The status bar / explorer tree
contain no uppercase 'M', so the raw byte count is a clean visibility proxy.

See analysis/fixlog/REVIEW-TM-E3.md.
"""
import fcntl
import os
import unittest

from tests.e2e.harness import AlwideSession, Keys

WHEEL_LEFT = b"\x1b[<66;5;10M"  # SGR 66 = BUTTON6 (scroll-left) over the explorer pane
EDITOR_LOG_MARKERS = ("AddressSanitizer", "LeakSanitizer", "runtime error:")


def editor_alive(session: AlwideSession) -> bool:
    if session.pid is None:
        return False
    try:
        with open(f"/proc/{session.pid}/stat", "rb") as f:
            stat = f.read()
    except OSError:
        return False
    state = stat.rsplit(b")", 1)[1].split()[0]
    return state != b"Z"


class TestTm07ExplorerWidenCap(unittest.TestCase):
    def test_explorer_widen_keeps_editor_visible(self):
        with AlwideSession(rows=30, cols=60) as s:
            # EMPTY file: the typed runs (15 chars) fit the 20-col post-cap
            # editor without horizontal scrolling, so each keystroke's repaint
            # is deterministic (a scrolling line would make the M-count
            # layout-dependent — learned the hard way).
            target = s.write_file("tm07.c", "")
            s.start(args=[target], use_no_lsp=True)

            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # Sanity: typing reaches the visible editor before any widening.
            s.type_text("MMMMM", delay=0.15)
            s._drain_pty(0.6)
            prefix = bytes(s.pty_output)
            self.assertGreaterEqual(prefix.count(b"M"), 4, "typing never rendered pre-widen (sanity)")

            # Open the explorer (Ctrl+E -> saved width 30) and hammer the
            # widen path: 32 wheel-left events (+1 column each pre-fix ->
            # 62 >= COLS; post-fix clamped to the 40-column cap).
            s.send(b"\x05", delay=0.3)  # CTRL_E
            s._drain_pty(0.3)
            for _ in range(32):
                s.send(WHEEL_LEFT, delay=0.02)
            # Generous drain: each wheel re-creates FEW/OFW/EDW, so the input
            # queue can lag behind the sends; leftover frames would otherwise
            # interleave into the tail snapshot below.
            s._drain_pty(1.0)
            self.assertTrue(editor_alive(s), "editor died while widening the explorer")

            # Leave explorer focus (ESC) so typed keys reach the editor, then
            # type 10 M's and count them in the TAIL only.
            s.send(Keys.ESC, delay=0.2)
            s._drain_pty(0.3)
            offset = len(s.pty_output)
            s.type_text("MMMMMMMMMM", delay=0.15)
            # Drain long enough for every per-key repaint to land (one doupdate
            # per character, plus any residual queue lag from the wheel backlog).
            s._drain_pty(3.0)
            tail = bytes(s.pty_output)[offset:]
            self.assertGreaterEqual(
                tail.count(b"M"),
                6,
                "the editor went invisible after explorer widening (pre-fix: "
                f"few_width >= COLS pushed ftw off-screen; tail M-count = {tail.count(b'M')})",
            )

            # Clean quit (buffer edited -> unsaved-changes popup confirms).
            s.quit(save=False, expect_quit_popup=True)

            editor_log = ""
            if os.path.exists(editor_log_path):
                with open(editor_log_path, "r", encoding="utf-8", errors="replace") as f:
                    editor_log = f.read()
            for marker in EDITOR_LOG_MARKERS:
                self.assertNotIn(marker, editor_log, f"sanitizer output in {editor_log_path}")


if __name__ == "__main__":
    unittest.main()
