import os
import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestEditing(unittest.TestCase):
    def test_basic_typing_utf8_newline_and_cursor(self):
        with AlwideSession() as s:
            target = os.path.join(s.work_dir, "note.txt")
            s.start(args=[target])

            s.type_text("café 🚀")
            s.send(Keys.ENTER)
            s.type_text("line2x")
            s.send(Keys.BACKSPACE)

            state = s.quit(save=False, expect_quit_popup=True)
            f0 = state["files"][0]
            self.assertEqual(f0["content"], "café 🚀\nline2")
            self.assertEqual(f0["cursor"], {"row": 2, "col": 5})
            self.assertTrue(f0["edited"])
            self.assertFalse(os.path.exists(target))

    def test_selection_and_replace(self):
        with AlwideSession() as s:
            path = s.write_file("select.txt", "hello world\n")
            s.start(args=[path])

            for _ in range(5):
                s.send(Keys.SHIFT_RIGHT, delay=0.02)
            s.type_text("HI")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "HI world\n")
            self.assertEqual(s.read_file("select.txt"), "hello world\n")

    def test_undo_and_redo(self):
        with AlwideSession() as s:
            path = s.write_file("undo.txt", "base\n")
            s.start(args=[path])

            s.send(Keys.bracketed_paste(b"123"))
            s.send(Keys.CTRL_Z)
            state_after_undo = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state_after_undo["files"][0]["content"], "base\n")

        with AlwideSession() as s:
            path = s.write_file("redo.txt", "base\n")
            s.start(args=[path])

            s.send(Keys.bracketed_paste(b"123"))
            s.send(Keys.CTRL_Z)
            s.send(Keys.CTRL_Y)
            state_after_redo = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state_after_redo["files"][0]["content"], "123base\n")

    def test_save_and_clean_quit(self):
        with AlwideSession() as s:
            path = s.write_file("save.txt", "initial\n")
            s.start(args=[path])

            s.send(Keys.END)
            s.type_text("updated")
            s.send(Keys.CTRL_S, delay=0.08)

            # Because Ctrl+S saved the buffer, a single Ctrl+Q exits cleanly without quit popup.
            state = s.quit(expect_quit_popup=False)
            f0 = state["files"][0]
            self.assertFalse(f0["edited"])
            self.assertEqual(f0["content"], "initialupdated\n")
            self.assertEqual(s.read_file("save.txt"), "initialupdated\n")

    def test_quit_popup_discard_and_save(self):
        with AlwideSession() as s:
            path = s.write_file("discard.txt", "orig\n")
            s.start(args=[path])
            s.type_text("temp ")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "temp orig\n")
            self.assertTrue(state["files"][0]["edited"])
            self.assertEqual(s.read_file("discard.txt"), "orig\n")

        with AlwideSession() as s:
            path = s.write_file("save_on_quit.txt", "orig\n")
            s.start(args=[path])
            s.type_text("kept ")

            state = s.quit(save=True, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "kept orig\n")
            self.assertFalse(state["files"][0]["edited"])
            self.assertEqual(s.read_file("save_on_quit.txt"), "kept orig\n")

    def test_kitty_csi_u_select_all_and_delete(self):
        with AlwideSession() as s:
            path = s.write_file("kitty.txt", "abcdef\nsecond")
            s.start(args=[path])

            s.send(Keys.kitty_ctrl("a"))
            s.send(Keys.BACKSPACE)
            s.type_text("Z")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "Z")


if __name__ == "__main__":
    unittest.main()
