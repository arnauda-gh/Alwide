import json
import os
import stat
import unittest

from tests.e2e.harness import AlwideSession


def fnv1a64_path_hash(path: str) -> str:
    """Mirror hashFileName() in src/utils/tools.c (64-bit FNV-1a over the absolute path)."""
    h = 14695981039346656037
    for b in os.fsencode(path):
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return str(h)


def make_settings(files, current_opened_file=0):
    return {
        "file_count": len(files),
        "current_opened_file": current_opened_file,
        "files": files,
        "showing_opened_file_window": False,
        "showing_file_explorer_window": False,
        "file_explorer_size": 0,
    }


class TestWorkspaceSettingsLocation(unittest.TestCase):
    def new_settings_dir(self, s):
        return os.path.join(s.state_home, "alwide", "workspace_settings")

    def legacy_settings_dir(self, s):
        return os.path.join(s.home_dir, ".config", "alwide", ".workspace_settings")

    def read_single_settings(self, directory):
        entries = os.listdir(directory)
        self.assertEqual(len(entries), 1)
        with open(os.path.join(directory, entries[0]), "r", encoding="utf-8") as f:
            return entries[0], json.load(f)

    def test_fresh_session_writes_settings_to_state_dir(self):
        with AlwideSession() as s:
            s.start(args=[s.work_dir])
            state = s.quit(expect_quit_popup=False)

            new_dir = self.new_settings_dir(s)
            self.assertTrue(os.path.isdir(new_dir))
            self.assertEqual(stat.S_IMODE(os.stat(new_dir).st_mode), 0o700)

            name, data = self.read_single_settings(new_dir)
            self.assertEqual(name, fnv1a64_path_hash(os.path.realpath(s.work_dir)))
            # Saved session mirrors the editor state at quit (a fresh dir launch auto-opens an
            # untitled buffer, so compare against the dump instead of hardcoding).
            # CO-11b: buffers with status NONE (untitled) are never persisted.
            expected = [fi["path"] for fi in state["files"] if fi["status"] != "NONE"]
            self.assertEqual(data["file_count"], len(expected))
            self.assertEqual(data["files"], expected)

            # The legacy location must not be created anymore.
            self.assertFalse(os.path.exists(self.legacy_settings_dir(s)))

    def test_session_restored_from_state_dir_and_rewritten_on_quit(self):
        with AlwideSession() as s:
            p1 = s.write_file("a.txt", "alpha")
            p2 = s.write_file("b.txt", "beta")

            new_dir = self.new_settings_dir(s)
            os.makedirs(new_dir, exist_ok=True)
            with open(os.path.join(new_dir, fnv1a64_path_hash(os.path.realpath(s.work_dir))), "w",
                      encoding="utf-8") as f:
                json.dump(make_settings([p1, p2]), f)

            s.start(args=[s.work_dir])
            state = s.quit(expect_quit_popup=False)

            # Tabs restored from the new location.
            self.assertEqual(state["file_count"], 2)
            self.assertEqual({os.path.basename(fi["path"]) for fi in state["files"]}, {"a.txt", "b.txt"})

            # Quit re-saved the settings to the new location; the legacy location stays untouched.
            name, data = self.read_single_settings(new_dir)
            self.assertEqual(data["file_count"], 2)
            self.assertEqual(sorted(data["files"]), sorted([p1, p2]))
            self.assertFalse(os.path.exists(self.legacy_settings_dir(s)))

    def test_legacy_settings_fallback_then_rewritten_to_state_dir(self):
        with AlwideSession() as s:
            p1 = s.write_file("a.txt", "alpha")
            p2 = s.write_file("b.txt", "beta")

            legacy_dir = self.legacy_settings_dir(s)
            os.makedirs(legacy_dir, exist_ok=True)
            with open(os.path.join(legacy_dir, fnv1a64_path_hash(os.path.realpath(s.work_dir))), "w",
                      encoding="utf-8") as f:
                json.dump(make_settings([p1, p2]), f)

            s.start(args=[s.work_dir])
            state = s.quit(expect_quit_popup=False)

            # Session carried forward from the legacy location.
            self.assertEqual(state["file_count"], 2)
            self.assertEqual({os.path.basename(fi["path"]) for fi in state["files"]}, {"a.txt", "b.txt"})

            # After the save, the new location holds the entry; legacy data is never deleted.
            name, data = self.read_single_settings(self.new_settings_dir(s))
            self.assertEqual(data["file_count"], 2)
            self.assertEqual(sorted(data["files"]), sorted([p1, p2]))
            self.assertTrue(os.path.isfile(os.path.join(legacy_dir, name)))


class TestWorkspaceSettingsHomeStateDir(unittest.TestCase):
    def test_home_local_state_used_when_xdg_state_home_unset(self):
        class HomeOnlySession(AlwideSession):
            def _build_env(self):
                env = super()._build_env()
                env.pop("XDG_STATE_HOME", None)
                return env

        with HomeOnlySession() as s:
            s.start(args=[s.work_dir])
            s.quit(expect_quit_popup=False)

            home_dir = os.path.join(s.home_dir, ".local", "state", "alwide", "workspace_settings")
            self.assertTrue(os.path.isdir(home_dir))
            self.assertEqual(stat.S_IMODE(os.stat(home_dir).st_mode), 0o700)
            self.assertEqual(len(os.listdir(home_dir)), 1)
            # And nothing landed under XDG_STATE_HOME.
            self.assertFalse(os.path.exists(os.path.join(s.state_home, "alwide", "workspace_settings")))


if __name__ == "__main__":
    unittest.main()
