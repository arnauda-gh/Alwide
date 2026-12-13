"""TM-06 regression: the language popup must RENDER on a terminal too short
for it — pre-fix, newwin rejected the negative popup_y (LINES-1-24 < 0 when
LINES < 25), returned NULL, and gui_createToplevelPopup registered the node
anyway as visible + strong_focus: dispatchInputToTPW then routed EVERY key to
the phantom popup (nothing painted) — the app looked frozen, and Enter would
apply a language change to the current file.

Fix under test (src/terminal/windows/tpw.c): the anchor is clamped (y/x < 0 ->
0) before newwin, and a popup whose window is NULL is never registered.

Discrimination: 15-row terminal (popup_h = 22 languages + 2 = 24 > 15). The
popup title "[ Languages ]" is painted in one print call, so its presence in
the PTY stream is a robust scrape. Pre-fix: tpw == NULL -> nothing paints ->
FAIL. Post-fix: the clamped popup paints -> PASS; ESC closes it and typed
text reaches the editor (dump-state content check).

See analysis/fixlog/REVIEW-TM-E3.md.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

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


class TestTm06LanguagePopupSmallTerm(unittest.TestCase):
    def test_language_popup_renders_on_short_terminal(self):
        # 15 rows: popup_y = LINES - 1 - 24 = -10 (negative -> newwin NULL
        # pre-fix). The popup is oversized for the screen; ncurses tolerates
        # oversized windows (E1 handoff), so the clamped anchor paints.
        with AlwideSession(rows=15, cols=100) as s:
            target = s.write_file("tm06.c", "int main(void) {\n  return 0;\n}\n")
            s.start(args=[target], use_no_lsp=True)

            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # Open the language popup from the status bar (SGR row 15 = the
            # LINES-1 status row, col 20 past the " < " button).
            s.send(b"\x1b[<0;20;15M\x1b[<0;20;15m", delay=0.4)
            s._drain_pty(0.6)
            pty_text = bytes(s.pty_output).decode("utf-8", "replace")
            self.assertIn(
                "[ Languages ]",
                pty_text,
                "the language popup never rendered on the 15-row terminal "
                "(pre-fix: newwin(...,-10,...) -> NULL and the phantom node "
                "painted nothing while swallowing every key)",
            )
            self.assertTrue(editor_alive(s), "editor died with the language popup open")

            # The popup is real and closable: ESC dismisses it, then keys
            # reach the editor again (no frozen-input state).
            s.send(Keys.ESC, delay=0.3)
            s.type_text("xyz", delay=0.2)
            s._drain_pty(0.4)

            # Clean quit (buffer edited -> unsaved-changes popup confirms).
            state = s.quit(save=False, expect_quit_popup=True)
            content = state["files"][0].get("content", "")
            self.assertIn("xyz", content, f"typed text never reached the editor: {content!r}")

            # ASAN gate: debug builds redirect stderr into alwide.log.
            editor_log = ""
            if os.path.exists(editor_log_path):
                with open(editor_log_path, "r", encoding="utf-8", errors="replace") as f:
                    editor_log = f.read()
            for marker in EDITOR_LOG_MARKERS:
                self.assertNotIn(marker, editor_log, f"sanitizer output in {editor_log_path}")


if __name__ == "__main__":
    unittest.main()
