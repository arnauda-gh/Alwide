"""CO-04 end-to-end discriminator: a stalled clipboard helper must not freeze the editor.

loadFromClipBoard (src/utils/clipboard_manager.c) polled the helper pipe with a
ZERO timeout and `continue`d while the child lived: with a stalled helper
(dead X server with `xclip -out`, Wayland compositor waiting for an owner with
`wl-paste -n`) the loop spun forever inside the key handler — no rendering, no
input, only an external SIGINT/SIGKILL recovered. poll/waitpid errors called
exit(-1).

Post-fix: poll has a real timeout, a stall (no data for ~2 s — the deadline
tracks PROGRESS so legitimate multi-MB pastes are not truncated) kills the
helper and the paste returns gracefully with whatever arrived; errors no
longer exit the process. The editor must stay fully responsive after a
stalled paste.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestCO04ClipboardStall(unittest.TestCase):
    def test_stalled_helper_deadline_returns_and_editor_stays_responsive(self):
        s = AlwideSession(clipboard_mode="wayland_mock")
        try:
            # Replace the mock wl-paste with a stalling helper: no output and
            # never exits (mimics wl-paste -n blocked until an owner responds).
            stall_path = os.path.join(s.mock_bin_dir, "wl-paste")
            with open(stall_path, "w") as f:
                f.write("#!/bin/sh\nexec sleep 120\n")
            os.chmod(stall_path, 0o755)

            path = s.write_file("co04.txt", "before")
            s.start(args=[path])

            # Post-fix: the paste stalls (no data), hits the ~2 s idle
            # deadline, kills the helper and returns. Pre-fix: the key handler
            # busy-spins forever and nothing below is ever processed (quit()
            # times out -> ERROR).
            s.send(Keys.CTRL_V, delay=4.0)

            s.type_text("RECOVERED", delay=0.3)  # editor must still read input
            s.send(Keys.CTRL_S, delay=0.5)
            state = s.quit(save=False, expect_quit_popup=False)

            disk = s.read_file("co04.txt")
            self.assertIn("RECOVERED", disk)
            self.assertEqual(state["files"][0]["content"], disk)

            # User ruling 2026-12-13: a stalled paste must NOTIFY (act_Paste
            # -> notifyUser LOG_WARNING); success stays silent. Pre-notification
            # builds stall silently (stderr-only), so this is the discriminator.
            # Debug-only gate: release redirects stderr to /dev/null (no
            # alwide.log) — the stall-recovery assertions above already ran and
            # cover release; only the notification check is debug-conditional.
            if s.debug_log_enabled:
                log_path = os.path.join(s.state_home, "alwide", "alwide.log")
                log_text = ""
                if os.path.exists(log_path):
                    with open(log_path, "r", encoding="utf-8", errors="replace") as f:
                        log_text = f.read()
                self.assertIn(
                    "Clipboard paste failed or stalled",
                    log_text,
                    "stalled paste must warn the user (no notification in alwide.log)",
                )
        finally:
            s.cleanup()


if __name__ == "__main__":
    unittest.main()