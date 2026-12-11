"""DM-16 end-to-end discriminator: corrupted .file_history entry on open.

getLastFilePosition (src/io-management/viewport_history.c) used an unchecked
fscanf and fetchSavedCursorPosition asserted on the parsed values: a
truncated/corrupted history entry (crash during write, disk full) aborted
debug builds on open of the affected file, and release fed garbage row/column
into moduloLineIdentifierR (the same unvalidated-column primitive as DM-05)
plus garbage viewport coords.

The history file lives at $HOME/.config/alwide/.file_history/<FNV-1a-64 of the
absolute path>. These tests seed a corrupted entry before launch:

  scenario A ("0 -5 1 1"): row 0 + negative column.
    pre-fix : assert(loaded_row >= 1) SIGABRT during startup.
    post-fix: clamped -> clean open, cursor (1,0).
  scenario B ("2" only, truncated): pre-fix leaves the column uninitialized;
    post-fix falls back to (1,0) deterministically.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession


def fnv1a64(path: str) -> int:
    """Mirror of hashFileName() (src/utils/tools.c): 64-bit FNV-1a."""
    h = 14695981039346656037
    for b in path.encode("utf-8"):
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


class TestDM16FileHistoryCorrupt(unittest.TestCase):
    def _seed_history(self, s: AlwideSession, rel_path: str, content: str) -> str:
        abs_path = s.write_file(rel_path, "placeholder")
        hist_dir = os.path.join(s.home_dir, ".config", "alwide", ".file_history")
        os.makedirs(hist_dir, exist_ok=True)
        hist_path = os.path.join(hist_dir, str(fnv1a64(os.path.realpath(abs_path))))
        with open(hist_path, "w", encoding="utf-8") as f:
            f.write(content)
        # Real content under the corrupted history entry.
        return abs_path

    def test_row0_negative_column_entry_opens_clean(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            path = self._seed_history(s, "dm16.txt", "0 -5 1 1\n")
            # Replace the placeholder with the real content.
            with open(path, "w", encoding="utf-8") as f:
                f.write("alpha\nbeta\n")

            # Pre-fix: AlwideSession.start raises RuntimeError (premature
            # exit / SIGABRT on the corrupted entry).
            s.start(args=[path])
            state = s.quit(save=False, expect_quit_popup=False)

            self.assertEqual(state["files"][0]["cursor"]["row"], 1)
            self.assertEqual(state["files"][0]["cursor"]["col"], 0)
            self.assertTrue(state["files"][0]["content"].startswith("alpha"))

    def test_truncated_entry_falls_back_to_origin(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            # Two lines so pre-fix row 2 is a real row (the assert on the
            # uninitialized column / wrong row is deterministic).
            path = self._seed_history(s, "dm16b.txt", "2")
            with open(path, "w", encoding="utf-8") as f:
                f.write("solo\nsecond\n")

            s.start(args=[path])
            state = s.quit(save=False, expect_quit_popup=False)

            self.assertEqual(state["files"][0]["cursor"]["row"], 1)
            self.assertEqual(state["files"][0]["cursor"]["col"], 0)
            self.assertTrue(state["files"][0]["content"].startswith("solo"))


if __name__ == "__main__":
    unittest.main()