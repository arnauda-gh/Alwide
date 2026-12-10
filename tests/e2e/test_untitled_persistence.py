"""CO-11b regression: untitled buffers must never be persisted (user report 2026-12-09).

Defect: quitting the editor with an untitled buffer (io status NONE, sentinel
path "untitled" from io_manager.c setupFile) persisted that sentinel into the
workspace settings (pre-relocation: ~/.config/alwide/.workspace_settings/<hash>;
since R6: <state>/alwide/workspace_settings/<hash>). The next
session restored it as a phantom file buffer (setupFile resolves "untitled"
against the CWD -> DONT_EXIST ./untitled), and a later Ctrl+S created a real
file named "untitled" in the project directory.

Fix (this change):
  - write side: getWorkspaceSettingsForCurrentDir skips status==NONE buffers;
  - read side: JSONToWorkspaceSettings defensively skips literal "untitled"
    entries (files array + nav stacks) so OLD state files upgrade cleanly;
  - restore of an empty file list falls through to the normal startup path
    (setupOpenedFiles creates one fresh untitled buffer).

These tests DISCRIMINATE against BASE (pre-fix): BASE persists the sentinel
(gate i fails), restores the phantom buffer (gate ii fails), and Ctrl+S on the
phantom creates ./untitled (gate iii fails); the crafted-old-state probe
(gate iv) also restores the phantom on BASE.

Two-session PTY flows (session 2 relaunches inside the same isolated HOME so
the persisted workspace state carries over).
"""

import json
import os
import unittest

from tests.e2e.harness import AlwideSession, Keys

LEGACY_SETTINGS_DIR = os.path.join(".config", "alwide", ".workspace_settings")


def fnv1a64_path_hash(path: str) -> str:
    """Mirror hashFileName() in src/utils/tools.c (64-bit FNV-1a over the absolute path)."""
    h = 14695981039346656037
    for b in os.fsencode(path):
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return str(h)


def settings_files(s) -> list:
    """Workspace settings files written for this session's HOME (one per dir).

    Post-R6-relocation the write side stores under the alwide state dir
    (<state_home>/alwide/workspace_settings), alongside state_control.
    """
    d = os.path.join(s.state_home, "alwide", "workspace_settings")
    if not os.path.isdir(d):
        return []
    return [os.path.join(d, name) for name in sorted(os.listdir(d)) if os.path.isfile(os.path.join(d, name))]


def read_settings(s) -> dict:
    files = settings_files(s)
    assert len(files) == 1, f"expected exactly one workspace settings file, got {files}"
    with open(files[0], "r", encoding="utf-8") as f:
        return json.load(f)


def untitled_on_disk(s) -> str:
    path = os.path.join(s.work_dir, "untitled")
    return path if os.path.exists(path) else None


class TestUntitledPersistence(unittest.TestCase):
    def test_untitled_buffer_is_never_persisted(self):
        """Gate (i): quit with an untitled buffer -> no 'untitled' in persisted state."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[s.work_dir])
            state = s.quit()  # unedited -> single Ctrl+Q quits directly

            # Sanity: the session really did run with an untitled buffer.
            self.assertEqual(state["files"][0]["status"], "NONE")

            # The persisted workspace state must not contain the phantom sentinel.
            settings = read_settings(s)
            self.assertNotIn("untitled", settings.get("files", []))
            self.assertEqual(settings.get("file_count", 0), 0)

    def test_relaunch_restores_no_phantom_untitled_buffer(self):
        """Gate (ii): relaunch -> fresh untitled from the startup path, not the phantom."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[s.work_dir])
            s.quit()

            # Session 2: same HOME/work dir -> the persisted state is loaded.
            s.pty_output.clear()
            s.start(args=[s.work_dir])
            state = s.quit()

            # No phantom file was ever created on disk.
            self.assertIsNone(untitled_on_disk(s), "a phantom ./untitled file must not exist")

            # Exactly one buffer, and it is the FRESH untitled buffer from the
            # normal startup path (NONE + sentinel path). BASE restores the
            # persisted entry as a DONT_EXIST phantom pointing at ./untitled.
            self.assertEqual(len(state["files"]), 1)
            self.assertEqual(state["files"][0]["status"], "NONE",
                             "relaunch must not restore a phantom buffer for 'untitled'")
            self.assertEqual(state["files"][0]["path"], "untitled")

    def test_ctrl_s_after_relaunch_does_not_create_untitled_file(self):
        """Gate (iii): Ctrl+S after relaunch must not create a real 'untitled' file."""
        with AlwideSession(clipboard_mode="fallback") as s:
            # Session 1 establishes the persisted workspace state.
            s.start(args=[s.work_dir])
            s.quit()

            # Session 2: Ctrl+S. Fixed build: fresh untitled -> save-as popup,
            # nothing on disk. BASE: phantom DONT_EXIST ./untitled -> the
            # regular save body writes a real file named "untitled".
            s.pty_output.clear()
            s.start(args=[s.work_dir])
            s.send(Keys.CTRL_S, delay=0.4)
            self.assertIsNone(untitled_on_disk(s),
                              "Ctrl+S after relaunch must not create a file named 'untitled'")

            s.send(Keys.ESC, delay=0.3)  # cancel the save-as popup (fixed build)
            s.quit()
            self.assertIsNone(untitled_on_disk(s))

    def test_upgrade_path_crafted_untitled_entry_is_skipped(self):
        """Gate (iv): an OLD-version state file (legacy location) containing 'untitled' upgrades cleanly."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start(args=[s.work_dir])
            s.quit()

            # Hand-craft exactly what the pre-fix build persists for a lone
            # untitled buffer (path_abs sentinel "untitled", no absolute path),
            # planted at the LEGACY location — where pre-relocation builds wrote.
            hname = fnv1a64_path_hash(os.path.realpath(s.work_dir))
            legacy_dir = os.path.join(s.home_dir, *LEGACY_SETTINGS_DIR.split(os.sep))
            os.makedirs(legacy_dir, exist_ok=True)
            old_state = {
                "file_count": 1,
                "current_opened_file": 0,
                "files": ["untitled"],
                "showing_opened_file_window": False,
                "showing_file_explorer_window": False,
                "file_explorer_size": 30,
                "nav_back": [],
                "nav_forward": [],
            }
            with open(os.path.join(legacy_dir, hname), "w", encoding="utf-8") as f:
                json.dump(old_state, f)

            # Session 1's quit wrote a clean entry to the new location; remove it
            # so the legacy fallback is actually consulted on relaunch.
            new_entry = os.path.join(s.state_home, "alwide", "workspace_settings", hname)
            if os.path.exists(new_entry):
                os.remove(new_entry)

            s.pty_output.clear()
            s.start(args=[s.work_dir])
            state = s.quit()

            # The loader skips the legacy phantom entry: a fresh untitled
            # buffer comes from the startup path instead (NONE, not DONT_EXIST).
            self.assertIsNone(untitled_on_disk(s))
            self.assertEqual(len(state["files"]), 1)
            self.assertEqual(state["files"][0]["status"], "NONE")
            self.assertEqual(state["files"][0]["path"], "untitled")

            # The re-write on exit lands at the NEW location and stays clean
            # (no sentinel re-persisted); the legacy file is never deleted.
            self.assertTrue(os.path.isfile(new_entry),
                            "legacy fallback must re-save to the new location on exit")
            self.assertNotIn("untitled", read_settings(s).get("files", []))
            self.assertTrue(os.path.isfile(os.path.join(legacy_dir, hname)))


if __name__ == "__main__":
    unittest.main()
