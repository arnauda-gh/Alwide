"""Save-as flow regression tests (user-approved feature, 2026-12-09).

The feature supersedes the TM-02/TM-05/DM-01 dead-end deferrals: an untitled
buffer (io status NONE) now gets a filename-input popup instead of a refusal,
wired into all three dead-end paths (Ctrl+S, quit-popup save, close-popup
save). These are NEW-feature tests — there is no BASE build to discriminate
against (the feature did not exist before this change).

Covered:
  - Ctrl+S on untitled: popup with the TM-02 explanation -> typed name ->
    file on disk with the buffer content, status EXIST, subsequent Ctrl+S
    saves normally with no popup (CO-03 assert path).
  - Cancel (Esc): nothing on disk, buffer + work intact, editor alive.
  - Quit-popup "Save and quit" on an edited untitled buffer: save-as first,
    then the quit continues and the editor exits with the file on disk.
  - Save failure (read-only target dir): clear error notification, editor
    alive, buffer reverted to a safe untitled state, work intact.
  - Overwrite policy: saving over an existing file is allowed (the user
    typed the name explicitly) — documented design decision.
"""

import json
import os
import re
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys


def strip_ansi(data: bytes) -> str:
    text = data.decode("utf-8", "replace")
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    text = re.sub(r"\x1b[()][0-9A-Za-z]", "", text)
    text = text.replace("\x1b", "")
    return text


SAVE_AS_MARKER = "Save As"
# TM-02 explanation kept inside the popup (marker preserved on purpose).
UNTITLED_EXPLANATION_MARKER = "No file specified"
SAVE_OK_MARKER = "File saved successfully"
SAVE_FAILED_MARKER = "Failed to save file"


def wait_for_exit(s, timeout: float = 5.0) -> int:
    """Drain the PTY and wait for the editor to exit on its own (quit path)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        s._drain_pty(0.04)
        wpid, status = os.waitpid(s.pid, os.WNOHANG)
        if wpid == s.pid:
            s.pid = None
            return os.waitstatus_to_exitcode(status)
    os.kill(s.pid, signal.SIGKILL)
    os.waitpid(s.pid, 0)
    s.pid = None
    raise TimeoutError(
        f"Editor did not exit after save-as confirm. Recent output:\n"
        f"{s.pty_output[-2000:].decode('utf-8', 'replace')}"
    )


def check_clean_exit(s, exit_code: int) -> None:
    output_text = s.pty_output.decode("utf-8", "replace")
    for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "ERROR: LeakSanitizer", "runtime error:"):
        assert sanitizer_marker not in output_text, f"Sanitizer error: {output_text[-3000:]}"
    assert exit_code == 0, f"Editor exited with code {exit_code}: {output_text[-2000:]}"


def load_dump_state(s) -> dict:
    with open(s.state_json_path, "r", encoding="utf-8") as f:
        return json.load(f)


class TestSaveAsFlow(unittest.TestCase):
    def test_ctrl_s_untitled_save_as_writes_file_and_saves_normally_after(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[])  # no file argument -> untitled buffer
            s.type_text("HELLO_SAVE_AS")
            mark = len(s.pty_output)
            s.send(Keys.CTRL_S, delay=0.4)

            self.assertIsNotNone(s.pid, "Ctrl+S on an untitled buffer must not quit the editor")
            visible = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertIn(SAVE_AS_MARKER, visible, "Ctrl+S must offer the save-as filename popup")
            self.assertIn(UNTITLED_EXPLANATION_MARKER, visible,
                          "the popup must carry the TM-02 explanation (No file specified)")

            # Type a filename and confirm.
            s.type_text("saved_name.txt", delay=0.1)
            mark = len(s.pty_output)
            s.send(Keys.ENTER, delay=0.6)

            self.assertTrue(os.path.exists(os.path.join(s.work_dir, "saved_name.txt")),
                            "save-as must create the typed file in the editor CWD")
            self.assertEqual(s.read_file("saved_name.txt"), "HELLO_SAVE_AS",
                             "the file must contain the buffer content")
            self.assertIn(SAVE_OK_MARKER, strip_ansi(bytes(s.pty_output)[mark:]),
                          "a successful save-as must notify success")
            self.assertIsNotNone(s.pid, "the editor must stay alive after save-as")

            # Subsequent Ctrl+S on the now-EXIST buffer saves normally: no popup.
            mark = len(s.pty_output)
            s.type_text("_MORE")
            s.send(Keys.CTRL_S, delay=0.4)
            visible = strip_ansi(bytes(s.pty_output)[mark:])
            self.assertNotIn(SAVE_AS_MARKER, visible,
                             "a saved buffer must not reopen the save-as popup")
            self.assertEqual(s.read_file("saved_name.txt"), "HELLO_SAVE_AS_MORE",
                             "the normal Ctrl+S save body must keep working after save-as")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["file_count"], 1)
            self.assertEqual(state["files"][0]["status"], "EXIST", "buffer status must be EXIST after save-as")
            self.assertTrue(state["files"][0]["path"].endswith("saved_name.txt"))
            self.assertFalse(state["files"][0]["edited"], "a saved buffer must be unedited before quitting")

    def test_ctrl_s_untitled_cancel_keeps_work_and_disk_empty(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[])
            s.type_text("PRECIOUS_UNTITLED_WORK")
            s.send(Keys.CTRL_S, delay=0.4)
            self.assertIn(SAVE_AS_MARKER, strip_ansi(bytes(s.pty_output)))

            # Esc cancels: popup closes, nothing on disk, editor alive.
            s.send(Keys.ESC, delay=0.3)
            self.assertIsNotNone(s.pid, "cancel must keep the editor alive")
            self.assertEqual(os.listdir(s.work_dir), [], "cancel must never write anything to disk")

            state = s.quit(save=False, expect_quit_popup=True)
            self.assertEqual(state["file_count"], 1)
            self.assertEqual(state["files"][0]["status"], "NONE", "a cancelled save-as must leave the buffer untitled")
            self.assertTrue(state["files"][0]["edited"], "the unsaved work must still be marked edited")
            self.assertIn("PRECIOUS_UNTITLED_WORK", state["files"][0]["content"],
                          "the work must survive a cancelled save-as")

    def test_quit_popup_save_as_then_quit_continues(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[])
            s.type_text("QUIT_VIA_SAVE_AS")
            s.send(Keys.CTRL_Q, delay=0.4)  # any_edited -> quit popup
            self.assertIn("Save and quit", strip_ansi(bytes(s.pty_output)),
                          "quit popup must open on an edited untitled buffer")

            # "Save and quit" on an untitled buffer: save-as popup instead of refusal.
            s.send(Keys.CTRL_S, delay=0.4)
            self.assertIsNotNone(s.pid, "the quit must wait for the save-as, not exit or dead-end")
            self.assertIn(SAVE_AS_MARKER, strip_ansi(bytes(s.pty_output)),
                          "the quit popup must offer the save-as flow for the untitled buffer")

            s.type_text("quit_named.txt", delay=0.1)
            s.send(Keys.ENTER, delay=0.8)  # confirm -> save -> quit continues

            exit_code = wait_for_exit(s)
            check_clean_exit(s, exit_code)
            self.assertEqual(s.read_file("quit_named.txt"), "QUIT_VIA_SAVE_AS",
                             "the save-as file must hit disk before the quit continues")
            state = load_dump_state(s)
            self.assertEqual(state["file_count"], 1)
            self.assertEqual(state["files"][0]["status"], "EXIST")
            self.assertTrue(state["files"][0]["path"].endswith("quit_named.txt"))
            self.assertFalse(state["files"][0]["edited"], "the buffer must be saved before quitting")

    def test_save_as_failure_readonly_dir_keeps_editor_and_work(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            ro_dir = os.path.join(s.work_dir, "readonly_dir")
            os.makedirs(ro_dir, exist_ok=True)
            os.chmod(ro_dir, 0o555)
            try:
                s.start(args=[])
                s.type_text("PRECIOUS_FAILURE_WORK")
                s.send(Keys.CTRL_S, delay=0.4)
                self.assertIn(SAVE_AS_MARKER, strip_ansi(bytes(s.pty_output)))

                # A path inside a read-only directory cannot be written.
                s.type_text("readonly_dir/nope.txt", delay=0.1)
                mark = len(s.pty_output)
                s.send(Keys.ENTER, delay=0.6)

                self.assertIsNotNone(s.pid, "a failed save-as must keep the editor alive")
                visible = strip_ansi(bytes(s.pty_output)[mark:])
                self.assertIn(SAVE_FAILED_MARKER, visible,
                              "the save failure must be notified to the user")
                self.assertFalse(os.path.exists(os.path.join(ro_dir, "nope.txt")),
                                 "the failed save must not create the target file")
                self.assertEqual(os.listdir(s.work_dir), ["readonly_dir"],
                                 "nothing else may be written to disk")

                # Cancel with Ctrl+Q (deterministic even while the failure
                # notification is on screen): buffer stays, editor alive.
                s.send(Keys.CTRL_Q, delay=0.3)
                self.assertIsNotNone(s.pid)

                state = s.quit(save=False, expect_quit_popup=True)
                self.assertEqual(state["files"][0]["status"], "NONE",
                                 "a failed save-as must revert the buffer to the untitled state")
                self.assertIn("PRECIOUS_FAILURE_WORK", state["files"][0]["content"],
                              "the work must survive the failed save-as and the cancel")
            finally:
                os.chmod(ro_dir, 0o755)

    def test_save_as_over_existing_file_is_allowed(self):
        # Documented overwrite policy: the user typed the name explicitly in a
        # dedicated save-as dialog, so overwriting an existing file is allowed.
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("existing.txt", "OLD_CONTENT")
            s.start(args=[])
            s.type_text("NEW_WORK")
            s.send(Keys.CTRL_S, delay=0.4)
            self.assertIn(SAVE_AS_MARKER, strip_ansi(bytes(s.pty_output)))

            s.type_text("existing.txt", delay=0.1)
            s.send(Keys.ENTER, delay=0.6)

            self.assertIsNotNone(s.pid)
            self.assertEqual(s.read_file("existing.txt"), "NEW_WORK",
                             "save-as over an existing file must replace its content")

            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["status"], "EXIST")
            self.assertTrue(state["files"][0]["path"].endswith("existing.txt"))


if __name__ == "__main__":
    unittest.main()