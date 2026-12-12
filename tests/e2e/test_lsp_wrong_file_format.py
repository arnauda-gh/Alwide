"""LSP-03 regression: a formatting response must never be applied through the
ACTIVE file's context when its request targeted a different file.

Scenario (the catalog trigger): request formatting of file A (Ctrl+R), then
immediately switch to file B before the response lands. The dispatcher resolves
the response's target file by the request-context name (A), but
ModuleContext.cursor / ModuleContext.payload_state_change belong to whatever
file is ACTIVE when the response is dispatched (B — buildModuleContext binds
them to files[current_file_index]).

Pre-fix, `receiveFormattingData` -> `applyTextEditsArray` then:
  - clamps A's absolute ranges inside B's buffer (the marker text overwrites
    B's content — silent cross-file corruption),
  - records the actions in A's undo history (poisoning it: A shows up as
    "edited" with undo actions describing B's lines),
  - fires didChange for the wrong URI (B, not A).

Post-fix, `responseDispatcher` refuses the application when the target file is
not the active one and logs a drop marker ("target file is not the active
file"). This test proves:
  - A's formatting response is dropped (drop marker in alwide.log),
  - B's buffer stays byte-identical (no cross-file corruption),
  - A's buffer stays byte-identical (the response is dropped, not applied),
  - no file is marked edited (undo histories are not poisoned),
  - no didChange carrying the marker is sent to the server (no wrong-URI
    didChange),
  - the dispatch loop survives (a window/logMessage sent right AFTER the
    formatting response is still processed — liveness proof),
  - clean quit (exit 0) and no sanitizer output.

On BASE the marker lands in B's buffer and A's history is poisoned, so the
content/edited/drop-marker assertions all fail with the corruption evidence.
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

MARKER = "ALWIDE_LSP03_DISPATCH_ALIVE_9x4t"
# The text a malicious/buggy server puts in the whole-document formatting edit.
EVIL_TEXT = "ALWIDE_LSP03_EVIL_FORMAT_MARKER\n"
# Evidence the fixed client logged when it dropped the wrong-file response
# (stderr -> alwide.log in debug builds).
DROP_MARKER = "target file is not the active file"
CTRL_R = b"\x12"  # format trigger (askFormatting, editor_input.c)
# Ctrl+Shift+Up (H_KEY_CTRL_MAJ_UP): previous/next file tab. Modifier 6 =
# Shift+Ctrl in the CSI encoding (same sequence as the LSP-03 repro script).
TAB_NEXT = b"\x1b[1;6A"
FORMAT_DELAY = 0.8  # server-side delay so the tab switch lands first

A_CONTENT = "AAA_LINE\n"
B_CONTENT = "BBB_LINE\n"

# Whole-document replacement edit (same shape as the catalog repro).
EVIL_EDIT = {
    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 1000, "character": 1000}},
    "newText": EVIL_TEXT,
}

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_wrong_file_format.py (LSP-03 dynamic
# proof).
# - initialize: normal response (the handshake must complete).
# - textDocument/formatting: logs the requested URI, sleeps FORMAT_DELAY
#   seconds (so the editor can switch tabs first), then answers with a
#   whole-document replacement edit and follows it with a window/logMessage
#   notification carrying the test marker (liveness proof sent right after the
#   response).
# Pre-fix the editor applies the edit to the ACTIVE file's buffer (the wrong
# file) through the request-target file's undo history; post-fix it drops the
# response because the target file is not the active one.
import json
import os
import sys
import time

LOG = @@LOG@@
MARKER = @@MARKER@@
EVIL_EDIT = @@EVIL_EDIT@@
FORMAT_DELAY = @@FORMAT_DELAY@@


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
    formatting_done = False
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
        elif method == "textDocument/formatting":
            uri = (pkt.get("params") or {}).get("textDocument", {}).get("uri")
            log("FORMAT_REQUEST_URI: %s" % uri)
            time.sleep(FORMAT_DELAY)
            send_packet({"jsonrpc": "2.0", "id": pid, "result": [EVIL_EDIT]})
            log("FORMAT_RESPONSE_SENT id=%s" % pid)
            if not formatting_done:
                send_packet(
                    {
                        "jsonrpc": "2.0",
                        "method": "window/logMessage",
                        "params": {"type": 3, "message": MARKER},
                    }
                )
                formatting_done = True
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # notifications (didOpen, ...): logged only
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
        .replace("@@EVIL_EDIT@@", repr(EVIL_EDIT))
        .replace("@@FORMAT_DELAY@@", repr(FORMAT_DELAY))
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

    Tolerates both worlds: fixed build (nothing edited -> the first Ctrl+Q
    quits immediately) and BASE (the poisoned undo history marks file A as
    edited -> the quit popup appears -> a second Ctrl+Q discards). Every send
    is liveness-checked and the PTY master is O_NONBLOCK. Reaps the child,
    enforces exit code 0 + no sanitizer output in the PTY stream (same gates
    as harness.quit), and returns the parsed --dump-state JSON.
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


def file_content_by_suffix(state: dict, suffix: str):
    for f in state.get("files", []):
        if f.get("path", "").endswith(suffix):
            return f
    return None


class TestLspWrongFileFormat(unittest.TestCase):
    def test_formatting_response_not_applied_to_wrong_file(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_wrongfile.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            a_path = s.write_file("a_lsp03.c", A_CONTENT)
            b_path = s.write_file("b_lsp03.c", B_CONTENT)
            s.start(args=[a_path, b_path], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: if the editor dies
            # between a liveness check and the actual write, a non-blocking
            # PTY master raises BlockingIOError instead of hanging the test.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) Handshake: initialize response processed, both tabs opened
            #    (didOpen x2), `initialized` sent — the client marks the server
            #    ready right after sending `initialized`.
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if '"initialized"' in server_log and server_log.count("textDocument/didOpen") >= 2:
                    break
                time.sleep(0.05)
            self.assertIn(
                '"initialized"',
                server_log,
                "fake LSP server never completed the initialize handshake "
                f"(server log: {server_log!r})",
            )
            self.assertGreaterEqual(
                server_log.count("textDocument/didOpen"),
                2,
                f"both file tabs were never opened on the server (server log: {server_log!r})",
            )
            time.sleep(0.15)  # grace: let the client flip is_init_done

            # 2) LSP-03 trigger: Ctrl+R formats the ACTIVE file (a_lsp03.c,
            #    index 0), then immediately switch to b_lsp03.c (index 1). The
            #    fake server answers 0.8 s later — the response lands while
            #    b_lsp03.c is active.
            if not editor_alive(s):
                self.fail("editor died before the formatting trigger")
            try:
                s.send(CTRL_R, delay=0.05)
                s.send(TAB_NEXT, delay=0.05)
            except OSError:
                self.fail("editor died while sending the formatting trigger")

            # 3) Wait for the response to be sent and processed: the drop
            #    marker (fixed build) + the liveness marker must show up in
            #    the editor log. On BASE the drop marker never appears (the
            #    loop runs to the deadline and the corruption assertions below
            #    fail with the evidence).
            deadline = time.monotonic() + 12.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break  # editor died (should not happen on either build)
                server_log = read_text(server_log_path)
                editor_log = read_text(editor_log_path)
                if (
                    DROP_MARKER in editor_log
                    and MARKER in editor_log
                    and "FORMAT_RESPONSE_SENT" in server_log
                ):
                    break
                time.sleep(0.1)
            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)
            time.sleep(0.25)  # grace: let any late dispatch land before quitting

            # 4) Quit (discard popup tolerated) and read the in-memory dump.
            state = quit_discarding(s)

            # 5) The formatting request must have targeted file A.
            format_uris = [l for l in server_log.splitlines() if l.startswith("FORMAT_REQUEST_URI")]
            self.assertTrue(
                any("a_lsp03.c" in l for l in format_uris),
                f"formatting was never requested for a_lsp03.c (server log: {server_log!r})",
            )

            # 6) No cross-file corruption: B's buffer is untouched. On BASE the
            #    edit for A lands here (the catalog's dynamic proof).
            b_file = file_content_by_suffix(state, "b_lsp03.c")
            self.assertIsNotNone(b_file, "b_lsp03.c missing from the dumped state")
            self.assertEqual(
                b_file["content"],
                B_CONTENT,
                "LSP-03 cross-file corruption: the formatting response for "
                f"a_lsp03.c landed in b_lsp03.c's buffer (got {b_file['content']!r})",
            )

            # 7) A's buffer is untouched too: the wrong-file response is
            #    dropped, not applied (it can be re-triggered on A itself).
            a_file = file_content_by_suffix(state, "a_lsp03.c")
            self.assertIsNotNone(a_file, "a_lsp03.c missing from the dumped state")
            self.assertEqual(
                a_file["content"],
                A_CONTENT,
                f"a_lsp03.c buffer changed unexpectedly (got {a_file['content']!r})",
            )

            # 8) No poisoned undo history: neither file may be marked edited.
            #    On BASE the delete/insert actions of the wrong-file application
            #    are recorded in a_lsp03.c's history, marking it edited.
            for f in state.get("files", []):
                self.assertFalse(
                    f["edited"],
                    f"LSP-03 undo-history poisoning: {f['path']} is marked edited "
                    "after a dropped wrong-file formatting response",
                )

            # 9) The tab switch must have happened (the scenario is only valid
            #    if the response landed while B was active).
            self.assertEqual(
                state.get("active_file_index"),
                1,
                f"the tab switch never happened (active_file_index={state.get('active_file_index')})",
            )

            # 10) The fixed client logged the drop (documented refuse semantics).
            self.assertIn(
                DROP_MARKER,
                editor_log,
                "the wrong-file formatting response was never dropped (LSP-03); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )

            # 11) Liveness: the logMessage sent right AFTER the formatting
            #     response was still processed (the drop does not kill the
            #     dispatch loop).
            self.assertIn(
                MARKER,
                editor_log,
                "the dispatch loop died around the formatting response: the "
                "logMessage sent right after it was never processed (LSP-03)",
            )

            # 12) No wrong-URI didChange: the server must never receive a
            #     didChange carrying the marker text (pre-fix the corrupted
            #     application fires didChange for B instead of A).
            for line in server_log.splitlines():
                if "didChange" in line:
                    self.assertNotIn(
                        EVIL_TEXT.rstrip("\n"),
                        line,
                        "LSP-03 wrong-URI didChange: a didChange carrying the "
                        f"marker text was sent to the server: {line[:500]!r}",
                    )

            # 13) ASAN gate: debug builds redirect the editor's stderr (and
            #     therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()