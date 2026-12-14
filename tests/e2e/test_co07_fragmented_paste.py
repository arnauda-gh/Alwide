"""CO-07 regression: bracketed paste must survive >100 ms fragmentation and
warn loudly when the 4 MB cap truncates it.

Pre-fix, act_BracketedPaste (editor_actions.c) aborted its drain on a 100 ms
idle gap (timeout(100) + break on ERR). A paste split by more than 100 ms
(large paste over SSH, flow control, busy multiplexer) left the residual
bytes in the tty queue, where the NORMAL pipeline decoded them: a 0x13 byte
becomes Ctrl+S (a command), exactly the pastejacking class the bracketed-paste
stripping was added to stop. Proven by
analysis/repro/scripts/repro_tm13_co07_fragmentation.py.

Fix: the drain continues until the \\033[201~ end marker or a progress-reset
stall deadline (2 s idle, mirrors CO-04's clipboard stall deadline); truncation
at the 4 MB cap and a missing end marker notify the user instead of passing
silently; a paste while the file explorer is focused notifies instead of
dropping silently.

Discrimination:
- Fragmented paste (350 ms gap, second fragment starts with 0x13): pre-fix the
  residual Ctrl+S hits the untitled buffer's save-as flow, the quit sequence
  desynchronizes (ERROR/timeout) and the buffer keeps only the first fragment;
  post-fix the whole paste is consumed as text: content == FIRST_FRAGMENTSECOND.
- 4 MB + 64 KB paste: pre-fix truncates SILENTLY (no marker in alwide.log);
  post-fix the cap still applies (4194303 bytes = the appendPasteByte bound)
  and alwide.log carries the truncation warning.
"""
import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

# appendPasteByte bound: appends while len + 1 < MAX, so the largest paste is
# MAX - 1 bytes (MAX = 4 * 1024 * 1024).
MAX_PASTE_BYTES = 4 * 1024 * 1024
MAX_CONTENT = MAX_PASTE_BYTES - 1


class TestCo07FragmentedPaste(unittest.TestCase):
    def test_fragmented_paste_is_not_executed_as_commands(self):
        with AlwideSession() as s:
            # Untitled buffer: a stray Ctrl+S (0x13) would run the save-as flow.
            s.start([])
            os.write(s.pty_fd, b"\x1b[200~FIRST_FRAGMENT")
            time.sleep(0.35)  # > 100 ms idle gap: pre-fix aborts the drain here
            os.write(s.pty_fd, b"\x13SECOND\x1b[201~")
            time.sleep(0.5)
            # Post-fix the buffer is edited -> the quit popup needs confirming.
            # Pre-fix the save-as popup desynchronizes the quit -> TimeoutError.
            state = s.quit(save=False, expect_quit_popup=True, timeout=10.0)
            content = state["files"][0]["content"]
            self.assertEqual(
                content,
                "FIRST_FRAGMENTSECOND",
                "fragmented paste was not consumed atomically as text "
                f"(pre-fix: residual 0x13 executed as Ctrl+S; got {content!r})",
            )

    def test_truncated_paste_warns(self):
        with AlwideSession() as s:
            target = s.write_file("co07_big.txt", "")
            s.start(args=[target], use_no_lsp=True)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            payload = b"A" * (MAX_PASTE_BYTES + 65536)
            os.write(s.pty_fd, b"\x1b[200~")
            for i in range(0, len(payload), 262144):
                os.write(s.pty_fd, payload[i : i + 262144])
            os.write(s.pty_fd, b"\x1b[201~")
            time.sleep(1.0)
            # The 4 MB insert blocks the loop for a while; give quit room.
            state = s.quit(save=False, expect_quit_popup=True, timeout=90.0)
            content = state["files"][0]["content"]
            self.assertEqual(
                len(content),
                MAX_CONTENT,
                f"paste content length {len(content)} != cap bound {MAX_CONTENT}",
            )
            log_path = os.path.join(s.state_home, "alwide", "alwide.log")
            log_text = ""
            if os.path.exists(log_path):
                with open(log_path, "r", encoding="utf-8", errors="replace") as f:
                    log_text = f.read()
            self.assertIn(
                "paste truncated",
                log_text,
                "pre-fix: the 4 MB cap truncated the paste SILENTLY "
                "(no truncation warning in alwide.log)",
            )


if __name__ == "__main__":
    unittest.main()
