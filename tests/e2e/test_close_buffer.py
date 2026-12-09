"""DM-01 regression tests: Ctrl+W must never silently destroy edited buffers.

Covers both directions:
  - edited buffer: Ctrl+W shows the close confirmation popup; the buffer only
    goes away after an explicit save (work hits disk) or discard choice.
  - unedited buffer: closes instantly with no popup (regression guard).
"""

import re
import unittest

from tests.e2e.harness import AlwideSession, Keys


def strip_ansi(data: bytes) -> str:
    text = data.decode("utf-8", "replace")
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    text = re.sub(r"\x1b[()][0-9A-Za-z]", "", text)
    text = text.replace("\x1b", "")
    return text


# Unique to the DM-01 close confirmation popup (the quit popup says "Save and quit").
CLOSE_POPUP_MARKER = "Discard and close"


class TestCloseBufferPopup(unittest.TestCase):
    def _open_two_files(self, s):
        a = s.write_file("a.txt", "ALPHA")
        b = s.write_file("b.txt", "BETA")
        s.start(args=[a, b])  # active buffer = a.txt (index 0)
        return a, b

    def test_edited_buffer_prompts_and_cancel_keeps_it(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            self._open_two_files(s)
            s.type_text("UNSAVED_WORK")
            s.send(Keys.CTRL_W, delay=0.4)

            visible = strip_ansi(bytes(s.pty_output))
            self.assertIsNotNone(s.pid, "editor must stay alive after Ctrl+W on an edited buffer")
            self.assertIn(CLOSE_POPUP_MARKER, visible,
                          "DM-01: Ctrl+W on an edited buffer must show the close confirmation popup")
            self.assertIn("Save and close", visible)

            # 'q' cancels: the buffer stays open with its unsaved changes.
            s.send(b"q", delay=0.2)
            mark = len(s.pty_output)
            s.send(Keys.CTRL_W, delay=0.4)
            visible_after_recall = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertIn(CLOSE_POPUP_MARKER, visible_after_recall,
                          "cancel must keep the edited buffer open (prompt re-appears)")

            # Discard closes it; the unsaved work must never reach disk.
            s.send(b"d", delay=0.2)
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertTrue(state["files"][0]["path"].endswith("b.txt"))
            self.assertEqual(s.read_file("a.txt"), "ALPHA", "discarded work must never be written")
            self.assertFalse(any("UNSAVED_WORK" in (f.get("content") or "") for f in state["files"]))

    def test_edited_buffer_discard_closes_without_saving(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            self._open_two_files(s)
            s.type_text("UNSAVED_WORK")
            s.send(Keys.CTRL_W, delay=0.4)
            self.assertIn(CLOSE_POPUP_MARKER, strip_ansi(bytes(s.pty_output)))

            s.send(b"d", delay=0.2)
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertTrue(state["files"][0]["path"].endswith("b.txt"))
            self.assertEqual(s.read_file("a.txt"), "ALPHA")
            self.assertEqual(s.read_file("b.txt"), "BETA")

    def test_edited_buffer_save_then_close(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            self._open_two_files(s)
            s.type_text("UNSAVED_WORK")
            s.send(Keys.CTRL_W, delay=0.4)
            self.assertIn(CLOSE_POPUP_MARKER, strip_ansi(bytes(s.pty_output)))

            s.send(Keys.CTRL_S, delay=0.4)
            self.assertIn("UNSAVED_WORK", s.read_file("a.txt"),
                          "Save and close must write the unsaved work to disk")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertFalse(state["files"][0]["edited"])

    def test_unedited_buffer_closes_without_prompt(self):
        # Regression guard: unedited buffers must close instantly, as before.
        with AlwideSession(clipboard_mode="fallback") as s:
            self._open_two_files(s)
            mark = len(s.pty_output)
            s.send(Keys.CTRL_W, delay=0.4)
            visible_after = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertNotIn(CLOSE_POPUP_MARKER, visible_after,
                             "unedited buffers must close instantly with no popup")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertTrue(state["files"][0]["path"].endswith("b.txt"))

    def test_sole_edited_buffer_is_not_closed(self):
        # The sole buffer can never be closed (closeFile invariant); no prompt either.
        with AlwideSession(clipboard_mode="fallback") as s:
            solo = s.write_file("solo.txt", "ALPHA")
            s.start(args=[solo])
            s.type_text("UNSAVED_WORK")
            mark = len(s.pty_output)
            s.send(Keys.CTRL_W, delay=0.4)
            visible_after = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertNotIn(CLOSE_POPUP_MARKER, visible_after)
            self.assertIsNotNone(s.pid)

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["file_count"], 1)
            self.assertTrue(state["files"][0]["edited"])
            self.assertIn("UNSAVED_WORK", state["files"][0]["content"])
            self.assertEqual(s.read_file("solo.txt"), "ALPHA")


if __name__ == "__main__":
    unittest.main()
