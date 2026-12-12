"""LSP-10 regression: server TextEdits lacking "newText" must not crash the editor.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) completes the initialize handshake, then answers two request types with
the catalog's malformed payload shape — a TextEdit carrying only a "range"
(the {"range": ...} placeholder seen in the wild with broken servers):

  1. textDocument/completion -> items[].additionalTextEdits = [{"range": ...}]
     (no "newText")
  2. textDocument/formatting -> [ {"range": ...} ]  (no "newText")

Pre-fix, BOTH responses reach `LSP_getTextEditFromJSON` ->
`LSP_getTextEditOf` -> `strdup(NULL)`: glibc dereferences the NULL pointer,
the process dies with SIGSEGV — one malformed packet kills the editor.

Post-fix the malformed edits parse into a skip marker (new_text == NULL) and
are skipped at application time (no empty-replacement deletion, no write at
(0,0)): the editor stays alive, the document is untouched, a window/logMessage
sent right after the formatting response is still processed (liveness proof),
the editor quits cleanly with exit code 0, and no sanitizer output appears.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

MARKER = "ALWIDE_LSP10_NULL_NEWTEXT_SURVIVED_4w8r"
# Skip-semantics evidence: the fixed client logs every malformed edit it drops
# (stderr -> alwide.log in debug builds).
SKIP_MARKER = "Malformed TextEdit from server"
CTRL_R = b"\x12"  # format trigger (askFormatting)

# The catalog's malformed shape: a TextEdit with a range but no "newText".
MALFORMED_EDIT = {
    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 4}},
}

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_null_newtext.py (LSP-10 dynamic
# proof).
# - initialize: normal response (the handshake must complete).
# - textDocument/completion: one item whose additionalTextEdits carry a
#   TextEdit WITHOUT "newText" ({"range": ...} placeholder).
# - textDocument/formatting: an edit array with the same placeholder shape,
#   followed by a window/logMessage notification carrying the test marker.
# Pre-fix the client SIGSEGVs in strdup(NULL) while parsing either response;
# post-fix it skips the malformed edits and lives.
import json
import os
import sys

LOG = @@LOG@@
MARKER = @@MARKER@@
MALFORMED_EDIT = @@MALFORMED_EDIT@@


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
    completions = 0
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
        elif method == "textDocument/completion":
            # LSP-10 trigger 1: additionalTextEdits without "newText".
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {
                        "isIncomplete": False,
                        "items": [
                            {
                                "label": "nullnewtext_probe",
                                "kind": 1,
                                "additionalTextEdits": [MALFORMED_EDIT],
                            }
                        ],
                    },
                }
            )
            completions += 1
            log("INJECTED COMPLETION NULL-NEWTEXT (count=%d)" % completions)
        elif method == "textDocument/formatting":
            # LSP-10 trigger 2: formatting edit without "newText", then a
            # valid notification: if the malformed edit is handled, the
            # dispatch loop survives and must still process this marker.
            send_packet({"jsonrpc": "2.0", "id": pid, "result": [MALFORMED_EDIT]})
            if not formatting_done:
                send_packet(
                    {
                        "jsonrpc": "2.0",
                        "method": "window/logMessage",
                        "params": {"type": 3, "message": MARKER},
                    }
                )
                formatting_done = True
                log("INJECTED FORMATTING NULL-NEWTEXT + logMessage")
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


def build_fake_server(python_exe: str, log_path: str, marker: str, malformed_edit: dict) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(marker))
        .replace("@@MALFORMED_EDIT@@", repr(malformed_edit))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Pre-fix, the debug/ASAN build dies with SIGSEGV on the first malformed
    TextEdit; once the child is dead, writing to the PTY master can block
    forever (observed on this machine), so liveness must be checked before
    every send instead of relying on the write itself to fail.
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


class TestLspNullNewtext(unittest.TestCase):
    def test_textedit_without_newtext_does_not_crash(self):
        import sys

        original_content = "int main(void) { return 0; }\n"

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_nullnewtext.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER, MALFORMED_EDIT))
            os.chmod(server_path, 0o755)

            target = s.write_file("nullnewtext.c", original_content)
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: if the editor dies
            # between the liveness check below and the actual write, a
            # non-blocking PTY master raises BlockingIOError instead of
            # hanging the test forever.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) The handshake must complete (the client sends `initialized`
            #    only after receiving the initialize response).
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

            # 2) Phase A — completion: every RIGHT re-asks completion; the
            #    fake server answers with additionalTextEdits lacking
            #    "newText". Pre-fix the first response SIGSEGVs the editor in
            #    strdup(NULL) during LSP_getCompletionItemFromJSON.
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break  # editor died on the malformed completion response
                try:
                    s.send(Keys.RIGHT, delay=0.15)
                except OSError:
                    break  # editor process gone
                server_log = read_text(server_log_path)
                editor_log = read_text(editor_log_path)
                if "INJECTED COMPLETION NULL-NEWTEXT" in server_log and SKIP_MARKER in editor_log:
                    break

            # 3) Phase B — formatting: Ctrl+R asks for formatting; the fake
            #    server answers with the same placeholder edit and follows it
            #    with the MARKER logMessage. Pre-fix this response also
            #    SIGSEGVs (receiveFormattingData -> strdup(NULL)).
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
                if "INJECTED FORMATTING NULL-NEWTEXT" in server_log and MARKER in editor_log:
                    break

            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)

            # 4) The completion trigger must have fired (the server injects
            #    independently of the editor's fate — pre-fix it injects and
            #    then the editor dies on the response).
            self.assertIn(
                "INJECTED COMPLETION NULL-NEWTEXT",
                server_log,
                "completion with null-newText additionalTextEdits never injected "
                f"(server log: {server_log!r})",
            )

            # 5) ... and handled per the documented skip semantics: the client
            #    logged the malformed edits it dropped, and the dispatch loop
            #    survived them (the logMessage sent right AFTER the malformed
            #    formatting response was still processed). Pre-fix the editor
            #    was dead by then, so neither marker appears — the editor log
            #    tail in the failure messages carries the ASAN SEGV report of
            #    the strdup(NULL) crash instead.
            self.assertIn(
                SKIP_MARKER,
                editor_log,
                "the malformed TextEdit was never skipped (LSP-10); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                MARKER,
                editor_log,
                "the dispatch loop died on a malformed TextEdit: the logMessage "
                "sent right after the formatting response was never processed "
                "(LSP-10 strdup(NULL) crash)",
            )

            # 6) The formatting trigger fired too (pre-fix the editor is dead
            #    before this point, so this never shows up in the server log).
            self.assertIn(
                "INJECTED FORMATTING NULL-NEWTEXT",
                server_log,
                f"formatting with null-newText edit never injected "
                f"(server log: {server_log!r})",
            )

            # 7) Clean quit: the editor is still alive, exits 0, and the file
            #    is untouched — the skip semantics must not apply an empty
            #    replacement (which would delete the range) nor write at (0,0).
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], original_content)

            # 8) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()