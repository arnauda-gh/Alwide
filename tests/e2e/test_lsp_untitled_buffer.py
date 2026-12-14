"""LSP-18 regression: an untitled buffer must never engage LSP.

Catalog trigger: assign an LSP language to an untitled buffer via the
language popup (click the status bar, then click the language row).

Pre-fix, `setLspDatas` engaged LSP for untitled buffers
(`FILE_STATUS NONE`, `path_abs == "untitled"` from io_manager.c
`setupFile`) and the popup sent `didOpen` with the URI `file://untitled`.
Diagnostics the server echoes back for that URI fail `decodeFileURI`'s
leading-'/' requirement, so `getIndexFileContainerForUri` returns -1 and
the notification dispatcher silently drops them ("Couldn't find the file
for the current packet.").

Post-fix (design B — disable LSP until a real path exists), `setLspDatas`
declines LSP for FILE_STATUS NONE buffers: no server lookup/spawn, no
didOpen, no requests, no computed payload — every LSP feature no-ops for
the buffer. The language popup logs an "LSP-18" marker when an LSP
language is assigned to an untitled buffer. The silent-drop symptom is
gone because nothing is ever requested.

Test 1 (the catalog trigger): start with no file arguments (one untitled
buffer), click the status bar -> language popup, click the "C" row.
Asserts:
  - the "LSP-18" marker is logged,
  - the fake server never receives a didOpen for "untitled" (it is not
    even spawned),
  - no "Couldn't find the file" drop marker in the editor log,
  - clean quit (exit 0), no sanitizer output.
On BASE this test FAILS: no LSP-18 marker, didOpen(file://untitled) is
sent, and the drop marker lands in the editor log.

Test 2 (regression guard): start with a saved .c file. The fake server
completes the handshake, receives didOpen for the real path and
publishes diagnostics for it. Asserts:
  - didOpen for the saved file is received and diagnostics are published,
  - no "Couldn't find the file" drop marker (the URI resolved and the
    diagnostics were stored into the buffer's computed data),
  - no spurious "LSP-18" gate marker (the gate does not misfire on real
    files),
  - clean quit (exit 0), no sanitizer output.
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

MARKER = "ALWIDE_LSP18_DIAG_MARKER_7kq2"
# Evidence the fixed popup logs when it declines LSP for an untitled buffer.
UNTITLED_MARKER = "Untitled buffer has no file path"
# The pre-fix silent-drop evidence (lsp_notification_dispatcher.c): a
# notification whose URI cannot be decoded/matched never reaches a buffer.
DROP_MARKER = "Couldn't find the file for the current packet."

# Status bar: last screen row (LINES-1 = 29 zero-based -> SGR y=30), starting
# at x=0 (file explorer hidden by default -> few_width == 0). The " < " button
# occupies the first few columns; x=20 (SGR, 1-based) is safely past it and
# inside the bar -> opens the language popup.
STATUS_BAR_CLICK_PRESS_RELEASE = b"\x1b[<0;20;30M\x1b[<0;20;30m"
# Language popup: 22 languages -> height 24, popup_y = LINES-1-24 = 5,
# popup_x = COLS-25 = 75. The "C" row (index 0) is window row 1 -> screen row
# 6 zero-based -> SGR y=7; the list text starts at window column 2 -> SGR x=85
# is inside the popup window.
LANGUAGE_C_CLICK_PRESS_RELEASE = b"\x1b[<0;85;7M\x1b[<0;85;7m"

C_CONTENT = "int main(void) {\n  return 0;\n}\n"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_untitled_buffer.py (LSP-18).
# - initialize: normal response (the handshake must complete).
# - textDocument/didOpen: logs the URI, then immediately publishes one
#   diagnostic echoing that same URI (exactly what a real server does).
# Pre-fix, an untitled buffer produced didOpen(file://untitled) and the
# editor dropped the echoed diagnostics (decode failure -> "Couldn't find
# the file"). Post-fix, no request is ever made for an untitled buffer, so
# this server is never even spawned in the untitled scenario.
import json
import os
import sys

LOG = @@LOG@@
MARKER = @@MARKER@@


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
        pid = pkt.get("id")
        log("RECV: " + json.dumps(pkt)[:2000])
        if method == "initialize":
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {
                        "capabilities": {"textDocumentSync": 1, "positionEncoding": "utf-16"}
                    },
                }
            )
        elif method == "textDocument/didOpen":
            uri = (pkt.get("params") or {}).get("textDocument", {}).get("uri")
            log("DIDOPEN_URI: %s" % uri)
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/publishDiagnostics",
                    "params": {
                        "uri": uri,
                        "diagnostics": [
                            {
                                "range": {
                                    "start": {"line": 0, "character": 0},
                                    "end": {"line": 0, "character": 1},
                                },
                                "message": MARKER,
                                "severity": 1,
                            }
                        ],
                    },
                }
            )
            log("DIAG_PUBLISHED: %s" % uri)
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # other notifications (didChange, ...): logged only
    log("SERVER EXIT")


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, OSError):
        pass  # client gone: pipe closed mid-write
'''


def build_fake_server(python_exe: str, log_path: str) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(MARKER))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Once the child is dead, writing to the PTY master can block forever
    (LSP-01 hazard note), so liveness must be checked before every send
    instead of relying on the write itself to fail.
    """
    if session.pid is None:
        return False
    try:
        with open(f"/proc/{session.pid}/stat", "rb") as f:
            stat = f.read()
    except OSError:
        return False
    # State is field 3, after the comm field which may contain spaces/parens.
    state = stat.rsplit(b")", 1)[1].split()[0]
    return state != b"Z"


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, confirming the discard popup if one appears.

    Tolerates both worlds (notification popups from LSP-18/LSP-08 markers,
    edited-buffer popups). Every send is liveness-checked and the PTY master
    is O_NONBLOCK. Reaps the child, enforces exit code 0 + no sanitizer
    output in the PTY stream (same gates as harness.quit), and returns the
    parsed --dump-state JSON.
    """
    for _ in range(2):
        if not editor_alive(session):
            break
        try:
            session.send(Keys.CTRL_Q, delay=0.4)
        except OSError:
            break  # editor process gone between the check and the write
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


def make_nonblocking(session: AlwideSession):
    flags = fcntl.fcntl(session.pty_fd, fcntl.F_GETFL)
    fcntl.fcntl(session.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)


class TestLspUntitledBuffer(unittest.TestCase):
    def test_untitled_buffer_never_engages_lsp(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_untitled.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # No file arguments -> a single untitled buffer (FILE_STATUS
            # NONE, path_abs == "untitled"). LSP is enabled in this session;
            # the catalog trigger assigns C to the untitled buffer via the
            # language popup.
            s.start(args=[], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            make_nonblocking(s)

            # 1) Open the language popup: click the status bar (last row,
            #    past the " < " button).
            if not editor_alive(s):
                self.fail("editor died before the status-bar click")
            try:
                s.send(STATUS_BAR_CLICK_PRESS_RELEASE, delay=0.3)
            except OSError:
                self.fail("editor died while sending the status-bar click")

            # 2) Click the "C" row (index 0) of the popup.
            if not editor_alive(s):
                self.fail("editor died before the language-row click")
            try:
                s.send(LANGUAGE_C_CLICK_PRESS_RELEASE, delay=0.3)
            except OSError:
                self.fail("editor died while sending the language-row click")

            # 3) Give the (fixed) editor a bounded window to log the LSP-18
            #    marker; on BASE the server spawns, didOpen goes out and the
            #    echoed diagnostics get dropped instead.
            deadline = time.monotonic() + 10.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                editor_log = read_text(editor_log_path)
                if UNTITLED_MARKER in editor_log:
                    break
                time.sleep(0.1)
            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)
            time.sleep(0.25)  # grace: let any late dispatch land before quitting

            # 4) Quit (notification/discard popups tolerated) — also enforces
            #    exit code 0 and no sanitizer output.
            quit_discarding(s)

            # 5) The fixed build declined LSP for the untitled buffer and
            #    told the user (greppable marker).
            self.assertIn(
                UNTITLED_MARKER,
                editor_log,
                "the language popup never logged the LSP-18 untitled-buffer "
                f"marker; editor log tail: {editor_log[-2000:]!r}",
            )

            # 6) No request was ever made for the untitled buffer: the fake
            #    server was not even spawned (no didOpen, no diagnostics echo
            #    to drop). On BASE this log carries DIDOPEN_URI:
            #    file://untitled.
            self.assertNotIn(
                "untitled",
                server_log,
                "LSP-18: an 'untitled' URI reached the fake LSP server "
                f"(server log: {server_log!r})",
            )

            # 7) No silent-drop evidence: the pre-fix dispatcher logged
            #    "Couldn't find the file..." for the undecodable
            #    file://untitled diagnostics.
            self.assertNotIn(
                DROP_MARKER,
                editor_log,
                "LSP-18: the notification dispatcher dropped diagnostics "
                "for an untitled-buffer URI "
                f"(editor log tail: {editor_log[-2000:]!r})",
            )

            # 8) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )

    def test_saved_file_diagnostics_still_flow(self):
        import sys

        with AlwideSession() as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_saved.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            c_path = s.write_file("real_lsp18.c", C_CONTENT)
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # Regression guard: a regular saved file's LSP flow is unchanged
            # by the untitled-buffer gate — handshake, didOpen, and the
            # server's echoed diagnostics all resolve to the buffer.
            s.start(args=[c_path], use_no_lsp=False)
            make_nonblocking(s)

            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if '"initialized"' in server_log and "DIAG_PUBLISHED" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                '"initialized"',
                server_log,
                "fake LSP server never completed the initialize handshake "
                f"(server log: {server_log!r})",
            )
            self.assertIn(
                "DIDOPEN_URI: file://",
                server_log,
                f"the saved file was never opened on the server (server log: {server_log!r})",
            )
            self.assertTrue(
                any("real_lsp18.c" in line for line in server_log.splitlines() if line.startswith("DIDOPEN_URI")),
                f"didOpen never targeted real_lsp18.c (server log: {server_log!r})",
            )
            self.assertIn(
                "DIAG_PUBLISHED",
                server_log,
                f"the server never published diagnostics (server log: {server_log!r})",
            )
            time.sleep(0.8)  # grace: let the client dispatch the diagnostics

            quit_discarding(s)

            editor_log = read_text(editor_log_path)

            # The diagnostics URI resolved to the buffer: no drop marker.
            self.assertNotIn(
                DROP_MARKER,
                editor_log,
                "LSP-18 regression: the saved file's diagnostics were dropped "
                f"(editor log tail: {editor_log[-2000:]!r})",
            )
            # The untitled gate must not misfire on a real file.
            self.assertNotIn(
                UNTITLED_MARKER,
                editor_log,
                "LSP-18 regression: the untitled-buffer gate misfired on a "
                f"saved file (editor log tail: {editor_log[-2000:]!r})",
            )
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
