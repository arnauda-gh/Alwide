"""TM-04 regression: folder delete/rename in the explorer must sync open buffers.

Pre-fix, execute_delete_action synced ONLY single files (syncFileDeleted) and
the rename flow ONLY single files (syncFileRenamed). Deleting or renaming a
folder rebuilt the explorer tree from disk, but open FileContainers for files
INSIDE the folder survived with stale EXIST paths:

- DELETE: the stale buffer is resurrected as a ghost file by the next save as
  soon as a directory at that path exists again (saveFile stages the temp file
  in dirname(path_abs) and renames it — io_manager.c). The LSP didClose is
  never sent and the dead path is persisted by the workspace restore.
- RENAME: the buffer keeps the OLD path (forking the tree on the next save).

Fix under test (src/terminal/windows/popups/few_action_popup.c):
syncFilesDeletedUnderFolder / syncFilesRenamedUnderFolder — per-buffer
semantics mirroring the single-file helpers (close-with-didClose when >1
buffer, DONT_EXIST marker for the last buffer, prefix rewrite on rename).

Discrimination (both e2e): open b.py + f/a.py (a.py CURRENT), drive the
explorer context popup (Ctrl+E, click f/, 'x', arrows, Enter) to delete/rename
f/, then inspect the ghost (recreate f/ + Ctrl+S) / dump-state paths.
Pre-fix: ghost f/a.py appears + dump keeps the stale path -> FAIL.
Post-fix: buffer closed / path rewritten -> PASS.

NOTE: the explorer root comes from the PWD environment variable
(editor_init.c setupFileExplorer) and the harness child chdirs to work_dir
WITHOUT updating PWD — the test overrides PWD for the session (harness.py is
never modified).
"""
import fcntl
import os
import unittest

from tests.e2e.harness import AlwideSession, Keys

CTRL_E = b"\x05"
CTRL_S = Keys.CTRL_S
# Press-only left click at screen (x=5, y=1): inside the explorer (width 30),
# selects tree line 2 (line 1 = pwd root, then subfolders, then subfiles).
FEW_CLICK = b"\x1b[<0;6;2M"
# Focus restore for the save step: handleClick routes by focus_w, which the
# press-only FEW click leaves set to `few` (cleanup only runs on release/
# clicked events, click_handler.c:164), so a lone editor click would be
# routed to the explorer. press -> release (focus_w reset) -> press (routes to
# the editor, sets PANEL_EDITOR) does NOT switch the current buffer — the
# stale a.py must stay current for the ghost vector. The third press uses
# DIFFERENT coordinates on purpose: detectComplexMouseEvents promotes a press
# to CLICKED (dropping PRESSED, which the focus gate requires) when it lands
# on the last press coordinates within TIME_BETWEEN_EVENT.
EDITOR_FOCUS = b"\x1b[<0;61;6M" + b"\x1b[<0;61;6m" + b"\x1b[<0;62;7M"


def _open_session_with_explorer(s: AlwideSession):
    """Start the session and focus the explorer with the f/ folder selected."""
    s.send(CTRL_E, delay=0.3)  # open the explorer window
    s.send(FEW_CLICK, delay=0.3)  # focus explorer + select line 2 (f/)
    s.send(b"x", delay=0.3)  # context popup on the selected folder


class TestTm04FolderBufferSync(unittest.TestCase):
    def test_folder_delete_does_not_resurrect_buffers(self):
        with AlwideSession(rows=30, cols=100) as s:
            b_path = s.write_file("b.py", "print('b')\n")
            a_path = s.write_file(os.path.join("f", "a.py"), "print('a')\n")

            saved_pwd = os.environ.get("PWD")
            os.environ["PWD"] = s.work_dir
            try:
                # argv order matters: setupOpenedFiles keeps current_file_index
                # at 0, so a.py (inside f/) must be files[0] — the CURRENT
                # buffer — for the ghost vector to be exercised.
                s.start(args=[a_path, b_path], use_no_lsp=True)
                flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
                fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

                _open_session_with_explorer(s)
                s.send(Keys.DOWN * 3, delay=0.2)  # context menu -> Delete
                s.send(Keys.ENTER, delay=0.3)  # open the confirm popup
                s.send(b"y", delay=0.5)  # execute_delete_action on f/
                s.send(EDITOR_FOCUS, delay=0.5)  # focus the editor, a.py stays current

                # Recreate the directory: the ghost vector. Pre-fix the stale
                # EXIST buffer saves straight into it; post-fix the buffer was
                # closed by the prefix sync, so nothing can resurrect.
                os.makedirs(os.path.join(s.work_dir, "f"), exist_ok=True)
                s.send(CTRL_S, delay=0.5)  # save the current buffer

                state = s.quit(save=False, expect_quit_popup=False)
            finally:
                if saved_pwd is None:
                    os.environ.pop("PWD", None)
                else:
                    os.environ["PWD"] = saved_pwd

            ghost = os.path.join(s.work_dir, "f", "a.py")
            self.assertFalse(
                os.path.exists(ghost),
                "folder delete left a stale buffer: Ctrl+S resurrected the "
                f"deleted file as a ghost ({ghost!r} exists pre-fix)",
            )
            paths = [f["path"] for f in state["files"]]
            self.assertEqual(
                state["file_count"],
                1,
                f"stale buffer survived the folder delete (files={paths})",
            )
            self.assertTrue(paths[0].endswith("b.py"), f"unexpected surviving buffer: {paths}")

    def test_folder_rename_syncs_buffer_paths(self):
        with AlwideSession(rows=30, cols=100) as s:
            b_path = s.write_file("b.py", "print('b')\n")
            a_path = s.write_file(os.path.join("f", "a.py"), "print('a')\n")

            saved_pwd = os.environ.get("PWD")
            os.environ["PWD"] = s.work_dir
            try:
                # a.py (inside f/) first: files[0] is the current buffer.
                s.start(args=[a_path, b_path], use_no_lsp=True)
                flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
                fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

                _open_session_with_explorer(s)
                s.send(Keys.DOWN * 2, delay=0.2)  # context menu -> Rename
                s.send(Keys.ENTER, delay=0.3)  # open the input popup (prefilled "f")
                s.send(Keys.BACKSPACE, delay=0.2)  # clear the prefilled name
                s.type_text("g", delay=0.2)
                s.send(Keys.ENTER, delay=0.5)  # execute_input_action: rename f -> g
                s.send(EDITOR_FOCUS, delay=0.3)  # focus the editor (symmetry; not load-bearing)

                state = s.quit(save=False, expect_quit_popup=False)
            finally:
                if saved_pwd is None:
                    os.environ.pop("PWD", None)
                else:
                    os.environ["PWD"] = saved_pwd

            self.assertTrue(
                os.path.isdir(os.path.join(s.work_dir, "g")),
                "the rename itself never ran (sanity)",
            )
            self.assertFalse(
                os.path.exists(os.path.join(s.work_dir, "f")),
                "the old folder survived the rename (sanity)",
            )
            paths = [f["path"] for f in state["files"]]
            self.assertTrue(
                any(p.endswith(os.path.join("g", "a.py")) for p in paths),
                f"folder rename did not sync the buffer prefix (paths={paths}; "
                "pre-fix the buffer keeps f/a.py)",
            )
            self.assertFalse(
                any(p.endswith(os.path.join("f", "a.py")) for p in paths),
                f"stale pre-rename path left in the buffers (paths={paths})",
            )


if __name__ == "__main__":
    unittest.main()