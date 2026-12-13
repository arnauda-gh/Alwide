"""TM-08 regression: abnormal exit (SIGTERM) must restore the terminal.

Pre-fix, finalizeTerminal (the only place emitting the disable sequences)
runs ONLY on the normal exit path; setup.c ignored SIGPIPE and nothing
registered signal handlers or atexit. A SIGTERM/SIGABRT/segfault left the
host terminal in ncurses raw mode with all-motion mouse tracking, bracketed
paste, hidden cursor, alternate screen and kitty keyboard flags enabled —
every subsequent click/scroll emitted escape sequences into the shell until
`reset`/`stty sane`.

Discrimination: start the real editor in a PTY, wait for the init sequence,
send SIGTERM, wait for exit, then scrape the PTY output for the disable
markers. Pre-fix: NO disable sequences appear (test FAILS). Post-fix the
emergency handler writes them via write(2) before re-raising (the process
still dies by SIGTERM — abort/core semantics preserved).
"""
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession


class TestTm08SignalTerminalRestore(unittest.TestCase):
    def test_sigterm_emits_terminal_restore_sequences(self):
        with AlwideSession() as s:
            s.start()  # --no-lsp, untitled buffer; waits for ?2004h init.
            s._drain_pty(0.3)
            self.assertIsNotNone(s.pid, "editor died during startup")

            os.kill(s.pid, signal.SIGTERM)

            # Bounded wait for the process to die (the handler re-raises).
            deadline = time.monotonic() + 5.0
            status = None
            while time.monotonic() < deadline:
                s._drain_pty(0.05)
                if s.pid is not None:
                    wpid, st = os.waitpid(s.pid, os.WNOHANG)
                    if wpid == s.pid:
                        status = st
                        s.pid = None
                        break
            self.assertIsNotNone(status, "editor did not exit after SIGTERM")
            s._drain_pty(0.3)

            # The fatal semantics must be preserved: died BY SIGTERM.
            self.assertTrue(
                os.WIFSIGNALED(status) and os.WTERMSIG(status) == signal.SIGTERM,
                f"expected SIGTERM death, got status {status}",
            )

            out = bytes(s.pty_output)
            # Disable markers for everything gui_initNCurses enabled.
            self.assertIn(b"\x1b[?1003l", out, "all-motion mouse tracking not disabled after SIGTERM (TM-08)")
            self.assertIn(b"\x1b[?1006l", out, "SGR mouse mode not disabled after SIGTERM (TM-08)")
            self.assertIn(b"\x1b[?2004l", out, "bracketed paste not disabled after SIGTERM (TM-08)")
            self.assertIn(b"\x1b[?25h", out, "cursor not re-shown after SIGTERM (TM-08)")
            self.assertIn(b"\x1b[?1049l", out, "alternate screen not left after SIGTERM (TM-08)")
            self.assertIn(b"\x1b[0u", out, "kitty keyboard flags not reset after SIGTERM (TM-08)")


if __name__ == "__main__":
    unittest.main()
