"""CO-13 end-to-end discriminator: two rapid copies must each deliver their own content.

saveToClipBoard (src/utils/clipboard_manager.c) wrote every copy to the SAME
fixed runtime file (last_clip, O_TRUNC) and handed it to a FULLY DETACHED
double-forked grandchild that could outlive the call. Two rapid Ctrl+C copies:
the second save truncated/rewrote the file while the first detached helper was
still reading it -> the first helper fed a truncated/interleaved buffer (the
second copy's content) to the real clipboard.

Post-fix: helper mode uses a unique per-copy file (last_clip.<pid>.<seq>) that
the grandchild unlinks right after opening it (the open fd keeps the content
alive); the fallback mode (no helper, synchronous reader only) keeps the fixed
last_clip contract. Both helpers must deliver their OWN copy.
"""

import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestCO13RapidCopy(unittest.TestCase):
    def test_rapid_copies_deliver_their_own_content(self):
        s = AlwideSession(clipboard_mode="wayland_mock")
        try:
            out_dir = os.path.join(s.root_dir, "co13_out")
            os.makedirs(out_dir)

            # Slow wl-copy mock: sleeps while the next copy lands, then
            # snapshots stdin into a pid-unique file (== what the helper copied).
            mock_path = os.path.join(s.mock_bin_dir, "wl-copy")
            with open(mock_path, "w") as f:
                f.write("#!/bin/sh\nsleep 0.6\ncat > " + out_dir + "/out.$$\n")
            os.chmod(mock_path, 0o755)

            path = s.write_file("co13.txt", "AAAA\nBBBB\n")
            s.start(args=[path])

            s.send(Keys.HOME, delay=0.02)
            for _ in range(4):
                s.send(Keys.SHIFT_RIGHT, delay=0.01)
            s.send(Keys.CTRL_C, delay=0.05)  # copy 1 = AAAA
            s.send(Keys.DOWN, delay=0.02)
            s.send(Keys.HOME, delay=0.02)
            for _ in range(4):
                s.send(Keys.SHIFT_RIGHT, delay=0.01)
            s.send(Keys.CTRL_C, delay=0.05)  # copy 2 = BBBB (~0.15 s later)

            # Both delayed helpers snapshot their stdin within ~1 s.
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and len(os.listdir(out_dir)) < 2:
                time.sleep(0.05)

            outputs = sorted(
                open(os.path.join(out_dir, name), "rb").read()
                for name in os.listdir(out_dir)
            )
            # Pre-fix: both helpers read the same fixed last_clip file ->
            # [b'BBBB', b'BBBB'] (copy 2 truncated what copy 1's detached
            # grandchild was still reading).
            self.assertEqual(
                outputs,
                [b"AAAA", b"BBBB"],
                "each detached copy helper must deliver its own copy "
                "(pre-fix: the first helper fed the second copy's content)",
            )

            # Post-fix cleanliness pin: unique per-copy files self-unlink after
            # the grandchild opens them — no last_clip.* leftovers.
            clip_dir = os.path.join(s.runtime_home, "alwide", "clipboard")
            leftovers = [n for n in os.listdir(clip_dir) if n.startswith("last_clip.")]
            self.assertEqual(leftovers, [])

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], "AAAA\nBBBB\n")
        finally:
            s.cleanup()


if __name__ == "__main__":
    unittest.main()