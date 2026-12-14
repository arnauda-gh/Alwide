"""DM-05 end-to-end discriminator: tampered restored undo descriptor.

The state file authenticates only by filename hash + mtime. Phase 1 types
'abc' (three INSERT actions), Ctrl+S writes the state file, quit. Phase 2
tamper: the restored frame's (last, 'y'-marked) action's cur column becomes
999999 — the mtime line is kept and the workspace file is untouched, so the
history loads. One Ctrl+Z coalesces all three inserts (typed < 300 ms apart)
and the tampered action is undone FIRST.

Pre-fix : doReverseAction -> moduloLineIdentifierR trusts the column and walks
          off the line chain -> assert(line->next != NULL) SIGABRT (debug/ASAN)
          -> the editor dies on Ctrl+Z.
Post-fix: load-time sanity checks drop unambiguously-invalid descriptors and
          replay clamps out-of-range columns into the live line -> the editor
          survives, applies a bounded (misapplied but safe) undo, exits 0, and
          the workspace file on disk is untouched.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestDM05StateDescriptors(unittest.TestCase):
    def test_tampered_restored_undo_descriptor_does_not_crash(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            path = s.write_file("dm05.txt", "original\n")

            # Phase 1: create the state file (edit + save + clean quit).
            s.start(args=[path])
            s.type_text("abc", delay=0.02)
            s.send(Keys.CTRL_S, delay=0.5)
            s.quit(save=False, expect_quit_popup=False)

            state_dir = os.path.join(s.state_home, "alwide", "state_control")
            self.assertTrue(os.path.isdir(state_dir), "state_control dir was not created by Ctrl+S")
            state_files = os.listdir(state_dir)
            self.assertEqual(len(state_files), 1, f"expected exactly one state file, got {state_files}")
            state_path = os.path.join(state_dir, state_files[0])

            with open(state_path, "r", encoding="utf-8") as f:
                lines = f.read().split("\n")

            # Layout: line 0 = mtime; per INSERT action: "n|y i <time>",
            # "<row> <col> <byte_start>", "<row2> <col2> <byte_end2>".
            # The 'y' line marks the restored frame (the last action).
            y_indices = [i for i, line in enumerate(lines) if line.startswith("y ")]
            self.assertEqual(len(y_indices), 1, f"expected one 'y'-marked action, got {y_indices}")
            coord_idx = y_indices[0] + 1
            fields = lines[coord_idx].split(" ")
            self.assertEqual(len(fields), 3, f"unexpected coordinate line layout: {lines[coord_idx]!r}")
            fields[1] = "999999"  # tamper the column; keep row/byte_start
            lines[coord_idx] = " ".join(fields)
            with open(state_path, "w", encoding="utf-8") as f:
                f.write("\n".join(lines))

            # Phase 2: reopen (mtime gate passes — file untouched), Ctrl+Z.
            s.start(args=[path])
            s.send(Keys.CTRL_Z, delay=0.6)

            # quit() asserts exit code 0 + no sanitizer markers. Pre-fix the
            # editor is already dead here (SIGABRT on the tampered column).
            # The buffer is edited by the (misapplied) undo, so the quit popup
            # appears: discard (save=False).
            state = s.quit(save=False, expect_quit_popup=True)

            # The tampered undo must never touch the workspace file.
            disk = s.read_file("dm05.txt", binary=True)
            self.assertEqual(disk, b"abcoriginal\n", f"tampered undo modified the disk file: {disk!r}")
            self.assertIsInstance(state["files"][0]["content"], str)


if __name__ == "__main__":
    unittest.main()