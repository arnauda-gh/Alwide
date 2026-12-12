import fcntl
import json
import os
import pty
import select
import shutil
import signal
import stat
import struct
import sys
import tempfile
import termios
import time


REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_ALWIDE_BIN = os.environ.get("ALWIDE_BIN", os.path.join(REPO_ROOT, "al"))


class Keys:
    """Terminal byte sequences accepted by Alwide's input pipeline."""

    CTRL_A = b"\x01"
    CTRL_C = b"\x03"
    CTRL_D = b"\x04"
    CTRL_F = b"\x06"
    CTRL_Q = b"\x11"
    CTRL_S = b"\x13"
    CTRL_V = b"\x16"
    CTRL_W = b"\x17"
    CTRL_X = b"\x18"
    CTRL_Y = b"\x19"
    CTRL_Z = b"\x1a"

    ENTER = b"\r"
    TAB = b"\t"
    BACKSPACE = b"\x7f"
    DELETE = b"\x1b[3~"
    ESC = b"\x1b"

    UP = b"\x1b[A"
    DOWN = b"\x1b[B"
    RIGHT = b"\x1b[C"
    LEFT = b"\x1b[D"
    HOME = b"\x1b[H"
    END = b"\x1b[F"

    SHIFT_UP = b"\x1b[1;2A"
    SHIFT_DOWN = b"\x1b[1;2B"
    SHIFT_RIGHT = b"\x1b[1;2C"
    SHIFT_LEFT = b"\x1b[1;2D"

    @staticmethod
    def kitty_ctrl(ch: str) -> bytes:
        return f"\x1b[{ord(ch)};5u".encode("ascii")

    @staticmethod
    def kitty_ctrl_shift(ch: str) -> bytes:
        return f"\x1b[{ord(ch)};6u".encode("ascii")

    @staticmethod
    def bracketed_paste(data: bytes) -> bytes:
        return b"\x1b[200~" + data + b"\x1b[201~"


class AlwideSession:
    """Isolated PTY harness running the real Alwide binary."""

    def __init__(
        self,
        clipboard_mode: str = "wayland_mock",
        rows: int = 30,
        cols: int = 100,
        binary_path: str = DEFAULT_ALWIDE_BIN,
    ):
        self.clipboard_mode = clipboard_mode
        self.rows = rows
        self.cols = cols
        self.binary_path = binary_path

        self._tmpdir_obj = tempfile.TemporaryDirectory(prefix="alwide_e2e_")
        self.root_dir = self._tmpdir_obj.name
        self.home_dir = os.path.join(self.root_dir, "home")
        self.config_home = os.path.join(self.home_dir, ".config")
        self.alwide_config_dir = os.path.join(self.config_home, "alwide")
        self.state_home = os.path.join(self.root_dir, "state")
        self.runtime_home = os.path.join(self.root_dir, "runtime")
        self.work_dir = os.path.join(self.root_dir, "work")
        self.mock_bin_dir = os.path.join(self.root_dir, "mock_bin")
        self.empty_bin_dir = os.path.join(self.root_dir, "empty_bin")
        self.state_json_path = os.path.join(self.root_dir, "dump_state.json")
        self.mock_clipboard_path = os.path.join(self.root_dir, "mock_clipboard.bin")
        self.sigterm_marker_path = os.path.join(self.root_dir, "wl_copy_sigterm")

        os.makedirs(self.home_dir, exist_ok=True)
        os.makedirs(self.config_home, exist_ok=True)
        os.makedirs(self.state_home, exist_ok=True)
        os.makedirs(self.runtime_home, mode=0o700, exist_ok=True)
        os.makedirs(self.work_dir, exist_ok=True)
        os.makedirs(self.mock_bin_dir, exist_ok=True)
        os.makedirs(self.empty_bin_dir, exist_ok=True)

        assets_src = os.path.join(REPO_ROOT, "assets")
        if os.path.isdir(assets_src):
            shutil.copytree(assets_src, self.alwide_config_dir, dirs_exist_ok=True)
        else:
            os.makedirs(self.alwide_config_dir, exist_ok=True)

        self.assets_dir = assets_src if os.path.isdir(assets_src) else self.alwide_config_dir
        self._setup_clipboard_environment()

        self.pid = None
        self.pty_fd = None
        self.pty_output = bytearray()
        self.debug_log_enabled = False
        self._closed = False

    def _setup_clipboard_environment(self):
        if self.clipboard_mode == "wayland_mock":
            wl_copy_path = os.path.join(self.mock_bin_dir, "wl-copy")
            wl_paste_path = os.path.join(self.mock_bin_dir, "wl-paste")

            wl_copy_code = f"""#!{sys.executable}
import os
import signal
import sys
import time

MARKER = {self.sigterm_marker_path!r}
CLIP_FILE = {self.mock_clipboard_path!r}

def on_sigterm(signum, frame):
    with open(MARKER, "w") as mf:
        mf.write("SIGTERM\\n")
    os._exit(143)

signal.signal(signal.SIGTERM, on_sigterm)
# Delay intentionally outlives Alwide's intermediate fork child to catch PR_SET_PDEATHSIG bugs.
time.sleep(0.06)
data = sys.stdin.buffer.read()
tmp_path = CLIP_FILE + ".tmp"
with open(tmp_path, "wb") as f:
    f.write(data)
os.replace(tmp_path, CLIP_FILE)
"""
            wl_paste_code = f"""#!{sys.executable}
import os
import sys

CLIP_FILE = {self.mock_clipboard_path!r}
if os.path.exists(CLIP_FILE):
    with open(CLIP_FILE, "rb") as f:
        sys.stdout.buffer.write(f.read())
"""
            with open(wl_copy_path, "w", encoding="utf-8") as f:
                f.write(wl_copy_code)
            with open(wl_paste_path, "w", encoding="utf-8") as f:
                f.write(wl_paste_code)
            os.chmod(wl_copy_path, 0o755)
            os.chmod(wl_paste_path, 0o755)

    def _build_env(self) -> dict:
        env = os.environ.copy()
        env["HOME"] = self.home_dir
        env["XDG_CONFIG_HOME"] = self.config_home
        env["XDG_STATE_HOME"] = self.state_home
        env["XDG_RUNTIME_DIR"] = self.runtime_home
        env["ALWIDE_ASSETS_PATH"] = self.assets_dir
        env["TERM"] = "xterm-256color"
        env["LANG"] = "C.UTF-8"
        env["LC_ALL"] = "C.UTF-8"
        env.pop("DISPLAY", None)

        if self.clipboard_mode == "wayland_mock":
            env["WAYLAND_DISPLAY"] = "alwide-test-wayland"
            env["PATH"] = self.mock_bin_dir + os.pathsep + env.get("PATH", "")
        elif self.clipboard_mode == "fallback":
            env.pop("WAYLAND_DISPLAY", None)
            env["PATH"] = self.empty_bin_dir
        else:
            raise ValueError(f"Unsupported clipboard_mode: {self.clipboard_mode}")

        return env

    def write_file(self, rel_path: str, content) -> str:
        abs_path = os.path.join(self.work_dir, rel_path)
        os.makedirs(os.path.dirname(abs_path), exist_ok=True)
        if isinstance(content, bytes):
            with open(abs_path, "wb") as f:
                f.write(content)
        else:
            with open(abs_path, "w", encoding="utf-8") as f:
                f.write(content)
        return abs_path

    def read_file(self, rel_path: str, binary: bool = False):
        abs_path = os.path.join(self.work_dir, rel_path)
        if binary:
            with open(abs_path, "rb") as f:
                return f.read()
        with open(abs_path, "r", encoding="utf-8") as f:
            return f.read()

    def start(self, args=None, use_no_lsp: bool = True, startup_timeout: float = 5.0):
        if not os.path.exists(self.binary_path):
            raise FileNotFoundError(f"Alwide binary not found at {self.binary_path}. Build it first with 'make al'.")

        argv = [self.binary_path]
        if use_no_lsp:
            argv.append("--no-lsp")
        argv.extend(["--dump-state", self.state_json_path])
        if args:
            argv.extend(args)

        env = self._build_env()
        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(self.work_dir)
            os.execvpe(self.binary_path, argv, env)

        self.pid = pid
        self.pty_fd = fd
        fcntl.ioctl(self.pty_fd, termios.TIOCSWINSZ, struct.pack("HHHH", self.rows, self.cols, 0, 0))

        # Wait until ncurses & bracketed paste init sequence are emitted.
        deadline = time.monotonic() + startup_timeout
        while time.monotonic() < deadline:
            self._drain_pty(0.05)
            if b"\x1b[?2004h" in self.pty_output:
                break
            wpid, status = os.waitpid(self.pid, os.WNOHANG)
            if wpid == self.pid:
                code = os.waitstatus_to_exitcode(status)
                self.pid = None
                raise RuntimeError(
                    f"Alwide exited prematurely during startup (code={code}). Output:\n"
                    f"{self.pty_output.decode('utf-8', 'replace')}"
                )
        else:
            raise TimeoutError("Timed out waiting for Alwide terminal initialization sequence.")

        # CO-09a/c: debug builds create alwide.log at startup (stderr redirect);
        # release builds (stderr -> /dev/null, no sanitizer runtime) never do.
        # Tests asserting on log CONTENT are debug-build-only diagnostics: they
        # check this flag and skip on release binaries instead of failing on
        # the absent file.
        self.debug_log_enabled = os.path.exists(
            os.path.join(self.state_home, "alwide", "alwide.log")
        )

        self._drain_pty(0.05)
        return self

    def _drain_pty(self, duration: float):
        end = time.monotonic() + duration
        while True:
            remaining = end - time.monotonic()
            if remaining <= 0:
                break
            r, _, _ = select.select([self.pty_fd], [], [], min(remaining, 0.05))
            if not r:
                continue
            try:
                chunk = os.read(self.pty_fd, 8192)
                if not chunk:
                    break
                self.pty_output.extend(chunk)
            except OSError:
                break

    def send(self, data: bytes, delay: float = 0.04):
        if self.pty_fd is None:
            raise RuntimeError("Session not started.")
        os.write(self.pty_fd, data)
        if delay > 0:
            self._drain_pty(delay)

    def type_text(self, text: str, delay: float = 0.04):
        self.send(text.encode("utf-8"), delay=delay)

    def wait_for_mock_clipboard(self, expected: bytes = None, timeout: float = 2.0) -> bytes:
        deadline = time.monotonic() + timeout
        last_data = None
        while time.monotonic() < deadline:
            if os.path.exists(self.sigterm_marker_path):
                raise AssertionError("Mock wl-copy received SIGTERM right after spawn (double-fork/PR_SET_PDEATHSIG bug).")
            if os.path.exists(self.mock_clipboard_path):
                with open(self.mock_clipboard_path, "rb") as f:
                    last_data = f.read()
                if expected is None or last_data == expected:
                    return last_data
            time.sleep(0.02)

        if os.path.exists(self.sigterm_marker_path):
            raise AssertionError("Mock wl-copy received SIGTERM right after spawn (double-fork/PR_SET_PDEATHSIG bug).")
        raise AssertionError(f"Timed out waiting for mock clipboard {expected!r}; got {last_data!r}")

    def quit(self, save: bool = False, expect_quit_popup: bool = False, timeout: float = 5.0) -> dict:
        if self.pid is None:
            raise RuntimeError("Process is not running.")

        self.send(Keys.CTRL_Q, delay=0.06 if expect_quit_popup else 0.02)
        if expect_quit_popup:
            self.send(Keys.CTRL_S if save else Keys.CTRL_Q, delay=0.02)

        deadline = time.monotonic() + timeout
        exit_status = None
        while time.monotonic() < deadline:
            self._drain_pty(0.04)
            wpid, status = os.waitpid(self.pid, os.WNOHANG)
            if wpid == self.pid:
                exit_status = status
                self.pid = None
                break
        else:
            os.kill(self.pid, signal.SIGKILL)
            os.waitpid(self.pid, 0)
            self.pid = None
            raise TimeoutError(
                f"Timed out waiting for Alwide to exit. Recent output:\n"
                f"{self.pty_output[-2000:].decode('utf-8', 'replace')}"
            )

        self._drain_pty(0.02)
        exit_code = os.waitstatus_to_exitcode(exit_status)
        output_text = self.pty_output.decode("utf-8", "replace")
        for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "ERROR: LeakSanitizer", "runtime error:"):
            if sanitizer_marker in output_text:
                raise AssertionError(f"Sanitizer error detected during Alwide run:\n{output_text[-3000:]}")

        # CO-09a: debug builds redirect stderr to $XDG_STATE_HOME/alwide/alwide.log
        # (src/environnement/setup.c), so ASan/LSan/UBSan reports NEVER reach the
        # PTY text above -- scan the log file too. Release builds redirect stderr
        # to /dev/null and link no sanitizer runtime: no log file exists and the
        # scan is skipped (nothing is producible to scan). "SUMMARY: " catches the
        # ASan/LSan report footers; src never emits it on normal paths.
        log_path = os.path.join(self.state_home, "alwide", "alwide.log")
        if os.path.exists(log_path):
            with open(log_path, "r", encoding="utf-8", errors="replace") as f:
                log_text = f.read()
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:", "SUMMARY: "):
                if sanitizer_marker in log_text:
                    raise AssertionError(
                        f"Sanitizer error detected in alwide.log during Alwide run:\n{log_text[-3000:]}"
                    )

        if exit_code != 0:
            raise AssertionError(f"Alwide exited with non-zero code {exit_code}. Output:\n{output_text[-2000:]}")

        if not os.path.exists(self.state_json_path):
            raise AssertionError(f"Expected dump state JSON at {self.state_json_path}, but file was not created.")

        with open(self.state_json_path, "r", encoding="utf-8") as f:
            return json.load(f)

    def cleanup(self):
        if self._closed:
            return
        self._closed = True
        if self.pid is not None:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            try:
                os.waitpid(self.pid, 0)
            except ChildProcessError:
                pass
            self.pid = None
        if self.pty_fd is not None:
            try:
                os.close(self.pty_fd)
            except OSError:
                pass
            self.pty_fd = None
        self._tmpdir_obj.cleanup()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_val, exc_tb):
        self.cleanup()
