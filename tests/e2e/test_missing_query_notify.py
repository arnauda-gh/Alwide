"""TS-06 regression: a missing/unreadable query asset must notify the user.

Defect (analysis/02_bugs.md TS-06 + Rev. 6 re-verification):
  loadQueries (src/advanced/tree-sitter/tree_manager.c) declared an
  UNINITIALIZED `long length` and passed the loadFullFile() result straight to
  ts_query_new(). loadFullFile (src/utils/tools.c) returns NULL WITHOUT setting
  *length on any failure path. Rev. 6: in the debug build the garbage length is
  deterministically 0 -> ts_query_new(NULL, 0) succeeds as a VALID EMPTY QUERY:
  no crash, NO notification, highlighting silently lost (the SEGV variant with
  garbage != 0 is latent on other builds). The graceful-notify path
  (tree_manager.c:179-185) only fired for query PARSE errors.

Fix (this change):
  - `length = 0` init at declaration;
  - `if (source == NULL) return NULL;` guard BEFORE ts_query_new;
  - the missing-file case now reaches the existing graceful-failure branch,
    which notifies the user via notifyUser() (stderr -> alwide.log + popup),
    the same user-visible path proven for parse errors;
  - error_offset/error_type initialized so that branch's printQueryLoadError()
    never reads uninitialized locals on this new path.

Scenario (isolated assets tree, pattern analysis/repro/batchd/assets_t06):
  the harness copies repo assets/ into ~/.config/alwide and the bundled config
  points default_path at ~/.config/alwide; these tests REMOVE
  queries/highlights-python.scm from that tree, then open a .py file. The
  python parser loads at startup (setupOpenedFiles -> setupFileContainer ->
  setFileHighlightDatas -> getParserForLanguage -> loadNewParser -> loadQueries).

DISCRIMINATION: pre-fix the missing query yields a silent empty query — the
editor stays alive but alwide.log carries NO "Unable to load queries"
notification (tests fail). Post-fix the notify fires (tests pass).
"""

import os
import unittest

from tests.e2e.harness import AlwideSession, Keys


NOTIFY_MARKER = "Unable to load queries from file"


def read_alwide_log(s) -> str:
    # notifyUser() writes to stderr; debug builds redirect stderr to
    # $XDG_STATE_HOME/alwide/alwide.log (setup.c setupProgramEnvironnemnt).
    path = os.path.join(s.state_home, "alwide", "alwide.log")
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


class TestMissingQueryNotify(unittest.TestCase):
    def _open_python_without_query(self, s):
        """Remove the python query asset from the session's config assets tree."""
        query_path = os.path.join(s.alwide_config_dir, "queries", "highlights-python.scm")
        self.assertTrue(os.path.exists(query_path),
                        "precondition: harness must copy repo assets incl. the python query")
        os.remove(query_path)
        self.assertFalse(os.path.exists(query_path))
        s.write_file("t.py", "def foo():\n    return bar\n")
        s.start(args=[os.path.join(s.work_dir, "t.py")])
        if not s.debug_log_enabled:
            self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

    def test_missing_query_file_notifies_user(self):
        """Gate (i): missing query asset -> user notification + clean exit."""
        with AlwideSession(clipboard_mode="fallback") as s:
            self._open_python_without_query(s)
            s._drain_pty(1.0)  # let the first frames render

            log = read_alwide_log(s)
            self.assertIn(NOTIFY_MARKER, log,
                          "missing query asset must notify the user; log had no "
                          f"{NOTIFY_MARKER!r} line (pre-fix: silent empty query)")
            # The notification must point at the missing asset (proves the
            # session's config tree is the one actually consulted).
            self.assertIn("highlights-python.scm", log)

            # Editor stays responsive (cursor movement is processed) and the
            # process exits cleanly — quit() asserts exit code 0 and scans the
            # PTY output for sanitizer errors (ASAN build).
            s.send(Keys.DOWN, delay=0.2)
            s.send(Keys.UP, delay=0.2)
            s.quit()

    def test_missing_query_file_keeps_editor_functional(self):
        """Gate (ii): graceful degradation — no python highlighting, but the
        editor keeps working: input is processed (typed text lands in the
        dumped buffer state) and the quit is clean."""
        with AlwideSession(clipboard_mode="fallback") as s:
            self._open_python_without_query(s)
            s._drain_pty(1.0)

            # Type into the t.py buffer even though its highlighting is off.
            marker = "TS06_STILL_FUNCTIONAL"
            s.send(Keys.END, delay=0.1)
            s.type_text(marker, delay=0.3)

            log = read_alwide_log(s)
            self.assertIn(NOTIFY_MARKER, log,
                          "notification must fire even while the editor keeps running")

            # Edited buffer -> quit popup; CTRL_Q twice = discard and quit.
            state = s.quit(expect_quit_popup=True, save=False)
            self.assertEqual(state["file_count"], 1)
            # Responsiveness proof: the typed text is in the in-memory buffer
            # at dump time (quit() dumped state before teardown).
            self.assertIn(marker, state["files"][0]["content"],
                          "typed input must be processed while highlighting is disabled")


if __name__ == "__main__":
    unittest.main()
