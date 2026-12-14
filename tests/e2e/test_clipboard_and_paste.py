import os
import stat
import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestClipboardAndPaste(unittest.TestCase):
    def test_ctrl_c_ctrl_v_wayland_mock(self):
        with AlwideSession(clipboard_mode="wayland_mock") as s:
            path = s.write_file("clip.txt", "alpha\nbeta")
            s.start(args=[path])

            for _ in range(5):
                s.send(Keys.SHIFT_RIGHT, delay=0.02)
            s.send(Keys.CTRL_C, delay=0.05)

            copied = s.wait_for_mock_clipboard(b"alpha")
            self.assertEqual(copied, b"alpha")

            s.send(Keys.DOWN)
            s.send(Keys.END)
            s.send(Keys.ENTER)
            s.send(Keys.CTRL_V, delay=0.08)

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "alpha\nbeta\nalpha")

    def test_ctrl_x_ctrl_v_wayland_mock(self):
        with AlwideSession(clipboard_mode="wayland_mock") as s:
            path = s.write_file("cut.txt", "cut_me keep")
            s.start(args=[path])

            for _ in range(7):
                s.send(Keys.SHIFT_RIGHT, delay=0.02)
            s.send(Keys.CTRL_X, delay=0.05)

            copied = s.wait_for_mock_clipboard(b"cut_me ")
            self.assertEqual(copied, b"cut_me ")

            s.send(Keys.END)
            s.send(Keys.CTRL_V, delay=0.08)

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "keepcut_me ")

    def test_ctrl_c_ctrl_v_kitty_csi_u(self):
        with AlwideSession(clipboard_mode="wayland_mock") as s:
            path = s.write_file("kitty_clip.txt", "hello world")
            s.start(args=[path])

            for _ in range(5):
                s.send(Keys.SHIFT_RIGHT, delay=0.02)
            s.send(Keys.kitty_ctrl("c"), delay=0.05)

            self.assertEqual(s.wait_for_mock_clipboard(b"hello"), b"hello")

            s.send(Keys.END)
            s.type_text(" ")
            s.send(Keys.kitty_ctrl("v"), delay=0.08)

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "hello world hello")

    def test_clipboard_fallback_without_external_tools(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            path = s.write_file("fallback.txt", "fallback_ok")
            s.start(args=[path])

            s.send(Keys.CTRL_A)
            s.send(Keys.CTRL_C, delay=0.05)
            s.send(Keys.END)
            s.send(Keys.ENTER)
            s.send(Keys.CTRL_V, delay=0.06)

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "fallback_ok\nfallback_ok")

            last_clip = os.path.join(s.runtime_home, "alwide", "clipboard", "last_clip")
            self.assertTrue(os.path.exists(last_clip))
            mode = stat.S_IMODE(os.stat(last_clip).st_mode)
            self.assertEqual(mode, 0o600)

    def test_bracketed_paste_anti_pastejacking(self):
        with AlwideSession() as s:
            path = s.write_file("paste.txt", "start:")
            s.start(args=[path])

            s.send(Keys.END)
            # Inject Ctrl+Q (0x11), Ctrl+S (0x13), and Ctrl+C (0x03) inside bracketed paste.
            # Control bytes must be stripped rather than triggering quit/save/copy.
            s.send(Keys.bracketed_paste(b"A\x11\x13\x03B\nC"), delay=0.08)

            # Verify editor stayed alive and disk file was NOT saved by injected 0x13.
            self.assertIsNotNone(s.pid)
            pid_check, _ = os.waitpid(s.pid, os.WNOHANG)
            self.assertEqual(pid_check, 0)
            self.assertEqual(s.read_file("paste.txt"), "start:")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["files"][0]["content"], "start:AB\nC")


if __name__ == "__main__":
    unittest.main()
