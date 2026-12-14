"""LSP-13 regression: two same-position TextEdits must apply deterministically.

A fake `clangd` (placed in the harness mock bin dir, prepended to PATH)
completes the initialize handshake, then answers textDocument/formatting
(Ctrl+R) with TWO TextEdits sharing the same start position (0,0) but with
different end positions — the shape refactors emit:

  1. EDIT_REPLACE: (0,0)-(0,5) -> "5A"   (replaces "alpha")
  2. EDIT_INSERT:  (0,0)-(0,0) -> "BB"   (pure insert at (0,0))

Pre-fix, `compareTextEdit` returned 1 for equal start positions (it never
returned 0): qsort got an inconsistent comparator (undefined behavior) and
`applyTextEditsArray` — which applies bottom-to-top relying on the order —
could apply the two edits in either order. With the wire order below, the
pre-fix build applies INSERT first, then REPLACE deletes the ORIGINAL
(0,0)-(0,5) range, which by then covers "BBalp": the result is the corrupted
"5Aha beta" instead of the canonical "BB5A beta".

Post-fix the comparator returns 0 only for fully equal edits and breaks
same-start ties with a stable secondary key (end position, descending like
the rest of the bottom-to-top order): REPLACE (end col 5) sorts before
INSERT (end col 0), the applied order is canonical for ANY wire order, and
the final content is deterministically "BB5A beta\n".
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession

MARKER = "ALWIDE_LSP13_SAMEPOS_EDITS_7q4x"
CTRL_R = b"\x12"  # format trigger (askFormatting)

ORIGINAL_CONTENT = "alpha beta\n"
# Canonical final content after the fix (REPLACE before INSERT):
#   "alpha beta" -> replace (0,0)-(0,5) -> "5A beta" -> insert "BB" at (0,0)
#   -> "BB5A beta"
EXPECTED_CONTENT = "BB5A beta\n"

# Wire order: REPLACE first, INSERT second. (Pre-fix qsort swaps this pair —
# the C harness analysis/repro/work/lsp13/ records the exact orders; the
# post-fix comparator sorts by end position, so REPLACE stays first.)
EDIT_REPLACE = {
    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 5}},
    "newText": "5A",
}
EDIT_INSERT = {
    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}},
    "newText": "BB",
}

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_same_position_edits.py (LSP-13).
# - initialize: normal response (the handshake must complete).
# - textDocument/formatting: TWO TextEdits at the same start position
#   (REPLACE (0,0)-(0,5) "5A", then INSERT (0,0)-(0,0) "BB"), followed by a
#   window/logMessage MARKER notification sent right after the edit set: if
#   the edits were applied, the dispatch loop survived and must process it.
import json
import os
import sys

LOG = @@LOG@@
MARKER = @@MARKER@@
EDIT_REPLACE = @@EDIT_REPLACE@@
EDIT_INSERT = @@EDIT_INSERT@@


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
            if not formatting_done:
                send_packet(
                    {"jsonrpc": "2.0", "id": pid, "result": [EDIT_REPLACE, EDIT_INSERT]}
                )
                send_packet(
                    {
                        "jsonrpc": "2.0",
                        "method": "window/logMessage",
                        "params": {"type": 3, "message": MARKER},
                    }
                )
                formatting_done = True
                log("INJECTED FORMATTING SAME-POS")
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


def build_fake_server(python_exe: str, log_path: str, marker: str) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(marker))
        .replace("@@EDIT_REPLACE@@", repr(EDIT_REPLACE))
        .replace("@@EDIT_INSERT@@", repr(EDIT_INSERT))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Liveness must be checked before every send: once the child is dead,
    writing to the PTY master can block forever (observed on this machine).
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

    The buffer is modified by the formatting edits, so the quit popup shows.
    Reaps the child, enforces exit code 0 + no sanitizer output in the PTY
    stream, and returns the parsed --dump-state JSON (in-memory contents).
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


class TestLspSamePositionEdits(unittest.TestCase):
    def test_same_position_textedits_apply_deterministically(self):
        import sys

        with AlwideSession() as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_samepos.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER))
            os.chmod(server_path, 0o755)

            target = s.write_file("samepos.c", ORIGINAL_CONTENT)
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write after a death.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) The handshake must complete.
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if '"initialized"' in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                '"initialized"',
                server_log,
                "fake LSP server never completed the initialize handshake "
                f"(server log: {server_log!r})",
            )

            # 2) Ctrl+R asks for formatting; the fake server answers with the
            #    two same-position TextEdits + the MARKER logMessage. Wait
            #    until the injection happened and the marker came back.
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                try:
                    s.send(CTRL_R, delay=0.2)
                except OSError:
                    break
                server_log = read_text(server_log_path)
                editor_log = read_text(editor_log_path)
                if "INJECTED FORMATTING SAME-POS" in server_log and MARKER in editor_log:
                    break

            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            server_log = read_text(server_log_path)
            editor_log = read_text(editor_log_path)
            time.sleep(0.15)  # grace: let the edit set be applied

            # 3) The formatting request fired and the dispatch loop survived
            #    the edit set (MARKER processed after the response).
            self.assertIn(
                "INJECTED FORMATTING SAME-POS",
                server_log,
                "formatting with same-position edits never injected "
                f"(server log: {server_log!r})",
            )
            self.assertIn(
                MARKER,
                editor_log,
                "the MARKER logMessage sent right after the same-position "
                "edit set was never processed; editor log tail: "
                f"{editor_log[-2000:]!r}",
            )

            # 4) Quit (discard popup tolerated) and read the in-memory dump.
            state = quit_discarding(s)

            # 5) The deterministic final content: the fixed comparator sorts
            #    by (start, end) bottom-to-top, so REPLACE (end col 5) is
            #    applied before INSERT (end col 0) regardless of wire order:
            #    "alpha beta" -> "5A beta" -> "BB5A beta". Pre-fix, the wire
            #    order [REPLACE, INSERT] gets qsort-swapped into [INSERT,
            #    REPLACE] (comparator returns 1 for equals — UB), INSERT runs
            #    first, and REPLACE then deletes the ORIGINAL (0,0)-(0,5)
            #    range, which now covers "BBalp": corrupted "5Aha beta".
            entry = file_entry(state, "samepos.c")
            self.assertIsNotNone(entry, "samepos.c missing from the dumped state")
            self.assertEqual(
                entry["content"],
                EXPECTED_CONTENT,
                "LSP-13: the same-position TextEdits did not apply in the "
                "canonical deterministic order (compareTextEdit must return 0 "
                f"for equal positions; content: {entry['content']!r})",
            )

            # 6) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
