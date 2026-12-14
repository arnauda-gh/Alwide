"""TM-05 regression tests: the quit popup's "Save and quit" must honor save
failures and never silently discard edited untitled buffers.

Covers all three directions:
  - edited untitled buffer: "Save and quit" opens the save-as filename popup
    (user-approved feature, 2026-12-09 — superseding TM-05's dead-end
    refusal); cancelling it aborts the quit with a notification and keeps the
    buffer open and edited (the work can never be silently discarded).
  - unsaveable on-disk file (read-only directory + 0444 file): a failed save
    ABORTS the quit; the editor stays alive, disk untouched, failure notified.
  - happy path: all saves succeed -> clean quit (regression guard).
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession, Keys


def strip_ansi(data: bytes) -> str:
    text = data.decode("utf-8", "replace")
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    text = re.sub(r"\x1b[()][0-9A-Za-z]", "", text)
    text = text.replace("\x1b", "")
    return text


# Unique to the quit popup ("Save and close" belongs to DM-01's close popup).
QUIT_POPUP_MARKER = "Save and quit"
# TM-05 notification markers (greppable, unique to the quit-popup paths).
TM05_UNTITLED_MARKER = "quit aborted"
TM05_SAVE_FAILED_MARKER = "Failed to save file"
# Save-as popup title (user-approved feature that replaced the dead end).
SAVE_AS_MARKER = "Save As"


def process_alive(s) -> bool:
    """True iff the editor child is still running; reaps it if it exited."""
    if s.pid is None:
        return False
    try:
        wpid, _ = os.waitpid(s.pid, os.WNOHANG)
    except ChildProcessError:
        return False
    if wpid == s.pid:
        s.pid = None  # reaped; harness cleanup tolerates an already-reaped pid
    return wpid == 0


class TestQuitPopupSave(unittest.TestCase):
    def test_untitled_save_and_quit_offers_save_as(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[])  # untitled buffer
            s.type_text("PRECIOUS_UNTITLED_WORK")
            s.send(Keys.CTRL_Q, delay=0.4)  # any_edited (incl. NONE status) -> quit popup

            visible = strip_ansi(bytes(s.pty_output))
            self.assertIn(QUIT_POPUP_MARKER, visible, "quit popup must open on an edited untitled buffer")

            mark = len(s.pty_output)
            s.send(Keys.CTRL_S, delay=0.4)  # "Save and quit"
            self.assertTrue(process_alive(s),
                            "TM-05: 'Save and quit' with an edited untitled buffer must never silently "
                            "discard the work")
            visible = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertIn(SAVE_AS_MARKER, visible,
                          "the approved save-as flow must offer a way to name the untitled buffer")

            # Esc cancels the save-as: the quit aborts with the TM-05
            # notification and the work stays in the buffer.
            mark = len(s.pty_output)
            s.send(Keys.ESC, delay=0.3)
            self.assertTrue(process_alive(s), "cancelling the save-as must keep the editor alive")
            visible = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertIn(TM05_UNTITLED_MARKER, visible,
                          "the aborted quit must notify the user why it stopped")
            self.assertEqual(os.listdir(s.work_dir), [],
                             "a cancelled save-as must never write anything to disk")

            # The popup reopens on the next Ctrl+Q (buffer still edited), and the
            # work is intact: quit without saving and inspect the dump state.
            mark = len(s.pty_output)
            s.send(Keys.CTRL_Q, delay=0.4)
            self.assertIn(QUIT_POPUP_MARKER, strip_ansi(bytes(s.pty_output)[mark:]),
                          "the quit popup must reopen while the untitled buffer is still edited")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertEqual(state["files"][0]["status"], "NONE", "buffer must still be untitled")
            self.assertTrue(state["files"][0]["edited"], "unsaved work must still be marked edited")
            self.assertIn("PRECIOUS_UNTITLED_WORK", state["files"][0]["content"],
                          "the untitled work must survive the aborted quit")
            self.assertEqual(os.listdir(s.work_dir), [],
                             "an aborted quit must never write anything to disk")

    def test_unsaveable_file_save_and_quit_aborted(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            a = s.write_file("a.txt", "ALPHA")
            s.start(args=[a])
            s.type_text("UNSAVED_WORK")

            # Make the save impossible: read-only directory (mkstemp in the target
            # dir fails) + 0444 file (the in-place O_WRONLY fallback fails too).
            os.chmod(a, 0o444)
            os.chmod(s.work_dir, 0o555)
            try:
                s.send(Keys.CTRL_Q, delay=0.4)  # edited -> quit popup
                self.assertIn(QUIT_POPUP_MARKER, strip_ansi(bytes(s.pty_output)))

                mark = len(s.pty_output)
                s.send(Keys.CTRL_S, delay=0.4)  # "Save and quit" -> save fails
                self.assertTrue(process_alive(s),
                                "TM-05: a failed save must ABORT the quit, not exit with the work lost")
                visible = strip_ansi(bytes(s.pty_output)[mark:])
                self.assertIn(TM05_SAVE_FAILED_MARKER, visible,
                              "the save failure must be notified to the user")
                self.assertEqual(s.read_file("a.txt"), "ALPHA",
                                 "the failed save must leave the file untouched")
            finally:
                os.chmod(s.work_dir, 0o755)
                os.chmod(a, 0o644)

            # Buffer still edited; the popup reopens on the next Ctrl+Q, quit
            # without saving and check the dump.
            mark = len(s.pty_output)
            s.send(Keys.CTRL_Q, delay=0.4)
            self.assertIn(QUIT_POPUP_MARKER, strip_ansi(bytes(s.pty_output)[mark:]),
                          "the quit popup must reopen while the buffer is still edited")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertTrue(state["files"][0]["edited"], "the aborted save must keep the buffer edited")
            self.assertIn("UNSAVED_WORK", state["files"][0]["content"],
                          "no data loss: the work is still in the buffer after the aborted quit")
            self.assertEqual(s.read_file("a.txt"), "ALPHA", "disk content unchanged throughout")

    def test_happy_path_save_and_quit(self):
        # Regression guard: when every save succeeds, "Save and quit" still quits.
        with AlwideSession(clipboard_mode="fallback") as s:
            a = s.write_file("a.txt", "ALPHA")
            s.start(args=[a])
            s.type_text("UNSAVED_WORK")

            state = s.quit(save=True, expect_quit_popup=True)
            self.assertIn(QUIT_POPUP_MARKER, strip_ansi(bytes(s.pty_output)),
                          "quit popup must have been shown before saving")
            self.assertIn("UNSAVED_WORK", s.read_file("a.txt"),
                          "'Save and quit' must write the work to disk before quitting")
            self.assertEqual(state["file_count"], 1)
            self.assertFalse(state["files"][0]["edited"], "buffer must be saved before quitting")


if __name__ == "__main__":
    unittest.main()
