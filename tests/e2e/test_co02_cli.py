"""CO-02 regression: CLI file-destroyer + missing --help.

Defect (analysis/02_bugs.md CO-02:459, MEDIUM, dynamically proven via
analysis/repro/scripts/repro_co02_dump_state.py): `al --dump-state notes.c`
consumed ANY next argument as the dump path, and dumpEditorStateToJson opens
O_WRONLY|O_CREAT|O_TRUNC -- the user's file was overwritten with JSON state at
exit (proven 32 -> 331 bytes). There was no --help (unknown flags became buffer
filenames -- Ctrl+S then created a file literally named `--help`), a bare
`--dump-state` at the end of argv silently no-oped, duplicate file args opened
two independent buffers, and directory args became silent empty buffers.

Fix (this change):
  - the space form '--dump-state <path>' keeps working (harness contract) but
    refuses an existing file that is not a previous alwide state dump;
    '--dump-state=<path>' is the explicit force form;
  - a dump path equal to a file opened as a buffer is refused (both forms);
  - bare '--dump-state' / empty '--dump-state=' -> usage error, exit 2;
  - '--help' prints usage and exits 0 before any terminal setup;
  - file args deduped by realpath; directory args ignored (with a warning)
    unless they are the sole argument (the setupWorkspace root feature).

DISCRIMINATION:
  test_help_prints_usage -- FAIL pre-fix (no --help: the flag becomes a buffer
    and the editor never prints usage / never exits 0 without a session),
    PASS post-fix.
  test_dump_state_space_form_refuses_existing_file -- FAIL pre-fix (notes.c
    truncated/JSON-overwritten, exit 0), PASS post-fix (exit 2, bytes intact).
  test_dump_state_form_cannot_target_open_buffer -- FAIL pre-fix (the =form
    dumped over the open buffer), PASS post-fix (exit 2, bytes intact).
  test_duplicate_file_args_open_one_buffer -- FAIL pre-fix (file_count 2),
    PASS post-fix (file_count 1).
  test_directory_arg_ignored_when_not_sole -- FAIL pre-fix (file_count 2),
    PASS post-fix (file_count 1, the directory dropped).

The standalone PTY runs handle BOTH outcomes: post-fix the process dies
immediately with the usage error (exit 2, no init sequence), pre-fix it runs a
full session that the runner quits with Ctrl+Q (exit 0 + the truncation).
"""

import fcntl
import os
import pty
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time
import unittest

from tests.e2e.harness import AlwideSession

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BIN = os.environ.get("ALWIDE_BIN", os.path.join(REPO_ROOT, "al"))

SANITIZER_MARKERS = ("AddressSanitizer", "LeakSanitizer", "ERROR: LeakSanitizer", "runtime error:")

NOTES_CONTENT = b"int original = 0;\n"


def _base_env(home):
    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_STATE_HOME"] = os.path.join(home, ".state")
    runtime = os.path.join(home, ".runtime")
    os.makedirs(runtime, mode=0o700, exist_ok=True)
    env["XDG_RUNTIME_DIR"] = runtime
    env["TERM"] = "xterm-256color"
    env["LANG"] = "C.UTF-8"
    env["LC_ALL"] = "C.UTF-8"
    env.pop("DISPLAY", None)
    env.pop("ALWIDE_ASSETS_PATH", None)
    return env


def _run_cli(cwd, args, env, timeout=10.0):
    """Run the real binary in a PTY; return (exit_status, output_text).

    Post-fix usage errors die BEFORE the ncurses init sequence (no marker ever
    appears, no Ctrl+Q is sent). A normal session (pre-fix behavior for the
    dump forms under test) is quit with Ctrl+Q once the init marker appears.
    """
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(cwd)
        os.execvpe(BIN, [BIN] + args, env)

    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
    out = bytearray()
    exit_status = None
    quit_sent = False
    deadline = time.monotonic() + timeout

    def drain(duration):
        end = time.monotonic() + duration
        while time.monotonic() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(fd, 8192)
                    if not chunk:
                        return
                    out.extend(chunk)
                except OSError:
                    return

    while time.monotonic() < deadline:
        drain(0.05)
        if exit_status is None:
            wpid, status = os.waitpid(pid, os.WNOHANG)
            if wpid == pid:
                exit_status = os.waitstatus_to_exitcode(status)
        if exit_status is None and not quit_sent and b"\x1b[?2004h" in out:
            try:
                os.write(fd, b"\x11")  # Ctrl+Q
            except OSError:
                pass
            quit_sent = True
    if exit_status is None:
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        os.waitpid(pid, 0)
        exit_status = "timeout"
    drain(0.2)
    try:
        os.close(fd)
    except OSError:
        pass

    text = bytes(out).decode("utf-8", "replace")
    for marker in SANITIZER_MARKERS:
        if marker in text:
            raise AssertionError(f"Sanitizer output during CO-02 run:\n{text[-3000:]}")
    return exit_status, text


class TestCo02Cli(unittest.TestCase):
    def setUp(self):
        if not os.path.exists(BIN):
            self.skipTest(f"Alwide binary not found at {BIN}; run 'make' first.")
        self._tmp = tempfile.TemporaryDirectory(prefix="alwide_co02_")
        self.root = self._tmp.name
        self.home = os.path.join(self.root, "home")
        os.makedirs(self.home)
        self.cwd = os.path.join(self.root, "work")
        os.makedirs(self.cwd)

    def tearDown(self):
        self._tmp.cleanup()

    def _notes(self):
        path = os.path.join(self.cwd, "notes.c")
        with open(path, "wb") as f:
            f.write(NOTES_CONTENT)
        return path

    def test_help_prints_usage(self):
        # No PTY needed: --help must exit 0 before any terminal setup.
        env = _base_env(self.home)
        result = subprocess.run([BIN, "--help"], env=env, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, "al --help must exit 0")
        self.assertIn(b"Usage: al", result.stdout, "--help must print usage")
        self.assertIn(b"--dump-state", result.stdout)

    def test_dump_state_space_form_refuses_existing_file(self):
        notes = self._notes()
        env = _base_env(self.home)
        exit_status, _ = _run_cli(self.cwd, ["--no-lsp", "--dump-state", notes], env)
        self.assertEqual(exit_status, 2, "space-form --dump-state onto an existing non-dump file must be refused")
        with open(notes, "rb") as f:
            self.assertEqual(f.read(), NOTES_CONTENT, "notes.c must NOT be truncated/overwritten (the CO-02 repro)")

    def test_dump_state_form_cannot_target_open_buffer(self):
        notes = self._notes()
        env = _base_env(self.home)
        exit_status, _ = _run_cli(self.cwd, ["--no-lsp", f"--dump-state={notes}", notes], env)
        self.assertEqual(exit_status, 2, "--dump-state=<path> must not target a file opened as a buffer")
        with open(notes, "rb") as f:
            self.assertEqual(f.read(), NOTES_CONTENT, "the open buffer's file must NOT be overwritten by the dump")


class TestCo02CliHarness(unittest.TestCase):
    def test_duplicate_file_args_open_one_buffer(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("a.c", "int main(void) { return 0; }\n")
            s.start(args=["a.c", "a.c"])
            state = s.quit()
            self.assertEqual(
                state["file_count"], 1,
                "duplicate CLI file args must open ONE buffer (pre-fix: two independent buffers)",
            )
            self.assertTrue(state["files"][0]["path"].endswith("a.c"))

    def test_directory_arg_ignored_when_not_sole(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("a.c", "int main(void) { return 0; }\n")
            os.makedirs(os.path.join(s.work_dir, "subdir"))
            s.start(args=["a.c", "subdir"])
            state = s.quit()
            self.assertEqual(
                state["file_count"], 1,
                "a directory arg alongside files must be ignored (pre-fix: silent empty EXIST buffer)",
            )
            self.assertTrue(state["files"][0]["path"].endswith("a.c"))


if __name__ == "__main__":
    unittest.main()