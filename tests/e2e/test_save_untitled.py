"""TM-02 regression tests: Ctrl+S must never quit the editor.

Covers both directions:
  - untitled buffer (io status NONE): Ctrl+S opens the save-as filename popup
    (user-approved feature, 2026-12-09 — superseding TM-02's notify-only
    behavior); cancelling it keeps the editor running with the buffer + its
    unsaved work intact and writes nothing to disk. The popup carries the
    original TM-02 "No file specified" explanation. BASE bug: raw printf into
    the alternate screen + EVENT_QUIT discarded ALL work, exit 0.
  - saved file: Ctrl+S still saves normally (regression guard; the saved-file
    path, including its CO-03 assert, is untouched by the TM-02 fix).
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


# Distinctive substring of the TM-02 explanation (wording differs from the
# BASE raw printf text on purpose, so the two assertions cannot collide). The
# save-as popup keeps this marker as its rationale line.
TM02_NOTIFY_MARKER = "No file specified"
# The BASE bug's raw printf text — must never appear again.
TM02_RAW_PRINTF_MARKER = "No specified file"
# Save-as popup title (user-approved feature that replaced the dead end).
SAVE_AS_MARKER = "Save As"


class TestCtrlSSave(unittest.TestCase):
    def test_untitled_buffer_ctrl_s_keeps_editor_and_work(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[])  # no file argument -> untitled buffer
            s.type_text("PRECIOUS_UNTITLED_WORK")
            s.send(Keys.CTRL_S, delay=0.4)

            self.assertIsNotNone(s.pid, "TM-02: Ctrl+S on an untitled buffer must not quit the editor")
            visible = strip_ansi(bytes(s.pty_output))
            self.assertIn(SAVE_AS_MARKER, visible,
                          "the approved save-as flow must offer a way to name the untitled buffer")
            self.assertIn(TM02_NOTIFY_MARKER, visible,
                          "the save-as popup must keep the TM-02 explanation instead of quitting")
            self.assertNotIn(TM02_RAW_PRINTF_MARKER, visible,
                             "the raw printf screen corruption must be gone")

            # Esc cancels the save-as: nothing on disk, work retained in the
            # buffer, editor alive.
            s.send(Keys.ESC, delay=0.3)
            self.assertIsNotNone(s.pid, "cancelling the save-as must keep the editor running")
            self.assertEqual(os.listdir(s.work_dir), [],
                             "a cancelled save-as must never write anything to disk")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["file_count"], 1)
            self.assertEqual(state["files"][0]["status"], "NONE", "buffer must still be untitled")
            self.assertTrue(state["files"][0]["edited"], "unsaved work must still be marked edited")
            self.assertIn("PRECIOUS_UNTITLED_WORK", state["files"][0]["content"])

    def test_saved_file_ctrl_s_still_saves(self):
        # Regression guard: the normal save path is unchanged (and still exits
        # cleanly afterwards); the CO-03 assert path stays byte-identical.
        with AlwideSession(clipboard_mode="fallback") as s:
            a = s.write_file("a.txt", "ALPHA")
            s.start(args=[a])
            s.type_text("UNSAVED_WORK")
            s.send(Keys.CTRL_S, delay=0.4)

            self.assertIsNotNone(s.pid, "Ctrl+S on a saved file must keep the editor running")
            self.assertIn("UNSAVED_WORK", s.read_file("a.txt"),
                          "Ctrl+S on a saved file must write the unsaved work to disk")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertFalse(state["files"][0]["edited"], "saved buffer must be unedited before quitting")


if __name__ == "__main__":
    unittest.main()
