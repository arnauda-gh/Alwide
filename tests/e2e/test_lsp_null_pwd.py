"""LSP-17 regression: launching with $PWD unset must not crash the LSP init thread.

Pre-fix, sendInit passed `getenv("PWD")` (with no workspace settings) straight
into LSP_initializeServer -> buildInitPacket -> getLocalURI: realpath(NULL)
fails and the fallback `strncpy(abs_path, NULL, ...)` segfaults the init
thread at the first LSP launch — reachable for service/PTY launchers
(`env -u PWD al file.c`).

Fixed policy: SKIP the LSP launch when the workspace path is NULL (a "/"
fallback would confine server-originated targets to the whole filesystem via
LSP-09's workspace-root confinement). The editor stays fully usable, an
"LSP-17:" marker is logged once per session, and no server is spawned.

Assertions (fixed build): the editor starts and stays alive, the LSP-17 skip
marker lands in alwide.log, the fake server is never spawned, no sanitizer
output, clean quit (exit 0), and the dumped state still carries the buffer.

On BASE: the init thread segfaults (ASAN report in alwide.log, process
aborts); the fake clangd IS spawned (spawn precedes the crash) and never
receives `initialize`. The liveness/marker/no-server assertions fail with
that evidence.
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession

# Marker the fixed build logs (stderr -> alwide.log in debug builds) when the
# NULL-workspace-path skip fires.
LSP17_MARKER = "No workspace path"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_null_pwd.py (LSP-17 dynamic proof).
# Logs every received packet and answers `initialize` normally. On the fixed
# build this server must NEVER be spawned (the launch is skipped); on BASE it
# is spawned and the client crashes before sending anything.
import json
import os
import sys

LOG = @@LOG@@


def log(msg):
    with open(LOG, "a") as f:
        f.write(msg + "\n")


def read_packet():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            try:
                content_length = int(line.split(b":", 1)[1].strip())
            except ValueError:
                content_length = None
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if len(body) < content_length:
        return None
    try:
        return json.loads(body.decode("utf-8", "replace"))
    except Exception:
        return None


def send_packet(obj):
    body = json.dumps(obj).encode("utf-8")
    out = sys.stdout.buffer
    out.write(("Content-Length: %d\r\n" % len(body)).encode("ascii"))
    out.write(b"\r\n")
    out.write(body)
    out.flush()


def main():
    log("SERVER START pid=%d" % os.getpid())
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        log("RECV: " + json.dumps(pkt)[:2000])
        if method == "initialize":
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pkt.get("id"),
                    "result": {"capabilities": {"textDocumentSync": 1, "positionEncoding": "utf-16"}},
                }
            )
            log("INITIALIZED_RECV")
        elif method == "exit":
            break
        # notifications (didOpen, ...): logged only
    log("SERVER EXIT")


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, OSError):
        pass  # client gone: pipe closed mid-write
'''


class NoPwdSession(AlwideSession):
    """AlwideSession with PWD removed from the editor's environment.

    LSP-17 trigger: service/PTY launchers (and `env -u PWD`) run the editor
    without $PWD. The base harness inherits the runner's PWD, so strip it
    explicitly — the editor then has no workspace settings (a single file
    argument) and $PWD is its only workspace-path source.
    """

    def _build_env(self):
        env = super()._build_env()
        env.pop("PWD", None)
        return env


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Once the child is dead, writing to the PTY master can block forever
    (LSP-01 hazard note), so liveness must be checked before every send.
    """
    if session.pid is None:
        return False
    try:
        with open(f"/proc/{session.pid}/stat", "rb") as f:
            stat = f.read()
    except OSError:
        return False
    state = stat.rsplit(b")", 1)[1].split()[0]
    return state != b"Z"


def wait_for(predicate, timeout: float, interval: float = 0.05) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return False


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, confirming the discard popup if one appears.

    Every send is liveness-checked and the PTY master is O_NONBLOCK. Reaps the
    child, enforces exit code 0 + no sanitizer output in the PTY stream, and
    returns the parsed --dump-state JSON.
    """
    for _ in range(2):
        if not editor_alive(session):
            break
        try:
            session.send(b"\x11", delay=0.4)  # Ctrl+Q
        except OSError:
            break
    deadline = time.monotonic() + timeout
    exit_status = None
    while time.monotonic() < deadline:
        if session.pid is None:
            break
        session._drain_pty(0.05)
        wpid, status = os.waitpid(session.pid, os.WNOHANG)
        if wpid == session.pid:
            exit_status = status
            session.pid = None
            break
    if session.pid is not None:
        os.kill(session.pid, signal.SIGKILL)
        os.waitpid(session.pid, 0)
        session.pid = None
        raise TimeoutError(
            "Timed out waiting for Alwide to exit. Recent output:\n"
            f"{session.pty_output[-2000:].decode('utf-8', 'replace')}"
        )

    session._drain_pty(0.05)
    exit_code = os.waitstatus_to_exitcode(exit_status)
    output_text = session.pty_output.decode("utf-8", "replace")
    for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "ERROR: LeakSanitizer", "runtime error:"):
        if sanitizer_marker in output_text:
            raise AssertionError(f"Sanitizer error detected during Alwide run:\n{output_text[-3000:]}")
    if exit_code != 0:
        raise AssertionError(
            f"Alwide exited with non-zero code {exit_code}. Output:\n{output_text[-2000:]}"
        )
    if not os.path.exists(session.state_json_path):
        raise AssertionError(f"Expected dump state JSON at {session.state_json_path}, but file was not created.")
    with open(session.state_json_path, "r", encoding="utf-8") as f:
        return json.load(f)


def file_entry(state: dict, suffix: str):
    for f in state.get("files", []):
        if f.get("path", "").endswith(suffix):
            return f
    return None


class TestLspNullPwd(unittest.TestCase):
    def test_null_pwd_skips_lsp_without_crash(self):
        import sys

        with NoPwdSession() as s:
            target = s.write_file("target.c", "int main(void) { return 0; }\n")

            # Fake clangd in the mock bin dir (prepended to PATH by the base
            # harness) — the LSP configured for .c files, exactly like the
            # confinement/crash-recovery tests.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_null_pwd.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(
                    FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", sys.executable)
                    .replace("@@LOG@@", repr(server_log_path))
                )
            os.chmod(server_path, 0o755)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            try:
                s.start(args=[target], use_no_lsp=False)
            except RuntimeError as e:
                # BASE: the init thread may crash during startup (ASAN abort).
                # Surface the log evidence (the ASAN SEGV report lands in
                # alwide.log) instead of a bare startup error.
                raise AssertionError(
                    f"editor died during startup (LSP-17 crash on BASE?): {e}\n"
                    f"alwide.log tail:\n{read_text(editor_log_path)[-3000:]}"
                )

            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: O_NONBLOCK PTY master.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            # 1) The editor must stay alive AND log the LSP-17 skip decision.
            #    On BASE the init thread segfaults within ~1 s of startup
            #    (ASAN abort): neither liveness nor the marker survives —
            #    this assertion fails there with the catalog evidence.
            ok = wait_for(
                lambda: editor_alive(s) and LSP17_MARKER in read_text(editor_log_path),
                timeout=5.0,
            )
            editor_log = read_text(editor_log_path)
            self.assertTrue(
                ok,
                "LSP-17: editor did not survive the NULL-PWD session with the skip marker "
                f"(alive={editor_alive(s)}, marker present={LSP17_MARKER in editor_log}).\n"
                f"alwide.log tail:\n{editor_log[-3000:]}\n"
                f"PTY tail:\n{s.pty_output[-2000:].decode('utf-8', 'replace')}\n"
                f"fake server log present: {os.path.exists(server_log_path)}",
            )

            # 2) Skip policy: no server was spawned at all. On BASE the fake
            #    clangd IS spawned (spawn precedes the init-thread crash) and
            #    its log exists — this assertion fails there with the evidence.
            self.assertFalse(
                os.path.exists(server_log_path),
                "LSP-17: an LSP server was spawned despite the NULL workspace path "
                f"(server log: {read_text(server_log_path)!r})",
            )

            # 3) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    read_text(editor_log_path),
                    f"sanitizer output detected in {editor_log_path}",
                )

            # 4) The editor is fully functional: clean quit (exit 0) and the
            #    buffer opened from the CLI is still there.
            state = quit_discarding(s)
            self.assertIsNotNone(
                file_entry(state, "target.c"),
                "target.c missing from the dumped state",
            )


if __name__ == "__main__":
    unittest.main()