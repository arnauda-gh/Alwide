"""LSP-11 regression: oversized server signature strings must not crash the editor.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) completes the initialize handshake, then answers
`textDocument/signatureHelp` (triggered by typing '(') with a result whose
signature label / documentation / parameter documentation are all >= 4 KB —
the malformed-server shape of LSP-11:

  signatures[0].label              ~5 KB  (strncpy into char[4092])
  signatures[0].documentation      ~5 KB  (strncpy into char[4092])
  signatures[0].parameters[0].documentation {"value": ~5 KB}

Pre-fix, the client copied those with strncpy(dst, src, MESSAGE_LENGTH - 1)
(4091 into char[4092]) — no NUL guarantee — and the consumers then ran
unbounded scans over the unterminated buffers (strlen(sig->label) in
lsp_signature_help.c:38, strchr :67, popup printing): information leak of
adjacent heap into the popup, or a crash depending on heap layout.

This test is a SURVIVAL + NO-SANITIZER-OUTPUT regression guard: the
unterminated-buffer reads are UB that often survives on a given heap layout
(on this machine the unbounded scans stop at in-allocation zero bytes), so
the test does not rely on a pre-fix crash. The BASE-fail discrimination
evidence lives in the parse-level C harness (analysis/repro/work/lsp11/,
gitignored): against the pre-fix object it reports non-terminated buffers and
consumer over-reads (strlen = 8183 vs cap 4092); against the fixed object
every buffer is NUL-terminated within bounds and all scans stay in bounds.

Post-fix the client truncates with snprintf(dst, sizeof(dst), "%s", src):
the editor stays alive, the popup renders the truncated label, a
window/logMessage sent right after the oversized response is still processed
(liveness proof), the editor quits cleanly with exit code 0, and no sanitizer
output appears.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

MARKER = "ALWIDE_LSP11_OVERSIZED_SIG_SURVIVED_9k2m"

# >= 4091 chars per field (MESSAGE_LENGTH = 4092): pre-fix strncpy leaves the
# destination buffers non-NUL-terminated; post-fix snprintf truncates cleanly.
# Lines are kept <= ~60 chars so the popup frame calculation stays sane (the
# oversized-string crash class is LSP-11; popup sizing is TM-01, out of scope).
_FAKE_SERVER_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_oversized_signature.py (LSP-11).
# - initialize: normal response (the handshake must complete).
# - textDocument/signatureHelp: a result with >= 4 KB signature label,
#   documentation and parameter documentation (the LSP-11 trigger shape).
#   Followed by a window/logMessage notification carrying the test marker as
#   a liveness proof that the dispatch loop survived the oversized response.
import json
import os
import sys

LOG = @@LOG@@
MARKER = @@MARKER@@

LABEL = "void probe(" + ("x" * 60 + "\n") * 80      # ~4971 chars
DOC = ("d" * 40 + "\n") * 130                        # ~5330 chars
PDOC = ("p" * 40 + "\n") * 130                      # ~5330 chars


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
    injected = 0
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        log("RECV: " + json.dumps(pkt)[:200])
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
        elif method == "textDocument/signatureHelp":
            # LSP-11 trigger: >= 4 KB signature label / docs. The label carries
            # a '(' and the parameter label "probe" so the popup's strchr and
            # strstr highlight paths also run on the parsed buffers.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {
                        "activeSignature": 0,
                        "activeParameter": 0,
                        "signatures": [
                            {
                                "label": LABEL,
                                "documentation": DOC,
                                "parameters": [
                                    {"label": "probe", "documentation": {"value": PDOC}}
                                ],
                                "activeParameter": 0,
                            }
                        ],
                    },
                }
            )
            # Liveness proof: sent right AFTER the oversized response — if the
            # dispatch loop survived parsing it, the marker reaches the editor.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "window/logMessage",
                    "params": {"type": 3, "message": MARKER},
                }
            )
            injected += 1
            log("INJECTED SIGNATURE HELP OVERSIZED (count=%d)" % injected)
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
    return _FAKE_SERVER_TEMPLATE.replace("@@PYTHON@@", python_exe).replace(
        "@@LOG@@", repr(log_path)
    ).replace("@@MARKER@@", repr(marker))


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    If the editor dies, writing to the PTY master can block forever
    (observed on this machine), so liveness must be checked before every send
    instead of relying on the write itself to fail (LSP-01 hazard note).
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


class TestLspOversizedSignature(unittest.TestCase):
    def test_oversized_signature_strings_do_not_crash(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_oversized.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER))
            os.chmod(server_path, 0o755)

            target = s.write_file(
                "oversized.c", "int main(void) {\n  return 0;\n}\n"
            )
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

            # 2) Typing '(' asks for signature help; the fake server answers
            #    with the oversized result plus the MARKER logMessage.
            #    Pre-fix the response parsed into non-NUL-terminated buffers
            #    and the consumers (strlen/strchr/popup printing) ran unbounded
            #    scans over them — UB that may survive on this heap layout, so
            #    the guard here is survival + liveness + no sanitizer output.
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break  # editor died on the oversized signature response
                try:
                    s.type_text("f(", delay=0.2)
                except OSError:
                    break  # editor process gone
                server_log = read_text(server_log_path)
                editor_log = read_text(editor_log_path)
                if "INJECTED SIGNATURE HELP OVERSIZED" in server_log and MARKER in editor_log:
                    break
                time.sleep(0.1)

            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)

            # 3) The trigger must have fired and the oversized response
            #    injected (the server injects independently of the editor's
            #    fate).
            self.assertIn(
                "INJECTED SIGNATURE HELP OVERSIZED",
                server_log,
                "signatureHelp with oversized strings never injected "
                f"(server log: {server_log!r})",
            )

            # 4) The dispatch loop survived the oversized response: the
            #    logMessage sent right AFTER it was still processed.
            self.assertIn(
                MARKER,
                editor_log,
                "the dispatch loop died on the oversized signature response "
                "(LSP-11 unterminated-buffer read); editor log tail: "
                f"{editor_log[-2000:]!r}",
            )
            self.assertTrue(editor_alive(s), "editor died processing the oversized signatureHelp")

            # 5) Clean quit: the editor is still alive and exits 0 (the harness
            #    also scans the PTY output for sanitizer markers). The buffer
            #    carries the typed "f(", so the unsaved-changes popup appears
            #    and the second CTRL_Q confirms quit-without-saving.
            s.quit(save=False, expect_quit_popup=True)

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
