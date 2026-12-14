"""LSP-16 regression: JSON-RPC string request ids must match/echo correctly.

JSON-RPC request ids are numbers OR strings (both spec-legal). Pre-fix,
`LSP_getPacketID` did `(unsigned long)cJSON_GetNumberValue(id_obj)` — the
vendored cJSON returns NaN for non-numbers and `(unsigned long)NaN` is
undefined behavior (0x8000000000000000 on x86-64). Every string id therefore
converted to garbage:

  1. a server answering `initialize` with the id echoed as a STRING never
     matched → the init loop spun until the LSP-02 read deadline marked the
     server dead (the session never starts);
  2. a server-originated REQUEST during the init loop (LSP-06 answer path)
     was answered with a numeric conversion of its string id — unmatchable;
  3. a server-originated REQUEST after init (handleServerRequest) was
     answered the same broken way;
  4. a RESPONSE whose id the server echoed as a string hit the orphan-drop
     path instead of matching its pending request context.

Post-fix (canonical decimal-string comparison on both sides — see
lspCanonicalIdString in lsp_client.c — plus verbatim id-item echo for
server-originated requests), all four paths succeed: the handshake completes,
both server-request echoes are verbatim, and the string-echoed hover/definition
responses match and dispatch.

The fake `clangd` drives all four sites in one session:
  - answers `initialize` with the numeric id as a STRING, after first
    originating a REQUEST with string id "alwide-lsp16-init-req";
  - after `initialized`, originates another REQUEST with string id
    "alwide-lsp16-post-init-req";
  - answers every hover with a string-echoed id + hover contents (marker
    rendered by the hover popup), and every definition with a string-echoed
    id + error result (avoids the empty-result goto cascade).

Assertions (fixed build): handshake marker, both echo markers, the hover
response dispatched (gui_resumeHoverInformation's unconditional "Last
position saved" log line + popup-rendered marker in the PTY stream), the
definition error dispatched ("ERROR RECEIVED"), and NO "dropped orphan
response" anywhere. On BASE the handshake never completes (assertion 1 fails
after the init loop's read deadline marks the server dead).
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

INIT_REQ_ID = "alwide-lsp16-init-req"
POST_REQ_ID = "alwide-lsp16-post-init-req"
HOVER_MARKER = "ALWIDE_LSP16_HOVER_OK_3n8v"
HOVER_DISPATCH_MARKER = "Last position saved"  # gui_resumeHoverInformation, unconditional
ORPHAN_MARKER = "dropped orphan response"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_string_request_ids.py (LSP-16).
# Exercises every string-id site:
#  - initialize: first originate a REQUEST with a STRING id (answered by the
#    init loop's LSP-06 path — the echo must be verbatim), then answer
#    initialize with the numeric id echoed as a STRING.
#  - initialized: originate a REQUEST with a STRING id (answered by
#    handleServerRequest — echo must be verbatim).
#  - hover: answer with a string-echoed id + contents (response matching).
#  - definition: answer with a string-echoed id + error result (response
#    matching; an error avoids the empty-result goto cascade).
import json
import os
import sys

LOG = @@LOG@@
INIT_REQ_ID = @@INIT_REQ_ID@@
POST_REQ_ID = @@POST_REQ_ID@@
HOVER_MARKER = @@HOVER_MARKER@@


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
        log("RECV: " + json.dumps(pkt)[:1000])
        if method == "initialize":
            # LSP-16 site 2: server-originated REQUEST with a STRING id during
            # the init loop — the client must echo the id verbatim.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "window/workDoneProgress/create",
                    "id": INIT_REQ_ID,
                    "params": {"token": "lsp16-init"},
                }
            )
            # LSP-16 site 1: initialize answered with the numeric id echoed as
            # a STRING — the init loop's match must succeed.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": str(pid),
                    "result": {
                        "capabilities": {"textDocumentSync": 1, "positionEncoding": "utf-16"}
                    },
                }
            )
            log("SENT_STRING_ECHO_INITIALIZE id=%s" % str(pid))
        elif method == "initialized":
            log("INITIALIZED_RECV")
            # LSP-16 site 3: server-originated REQUEST with a STRING id after
            # init — handleServerRequest must echo the id verbatim.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "window/workDoneProgress/create",
                    "id": POST_REQ_ID,
                    "params": {"token": "lsp16-post"},
                }
            )
        elif method is None and pid is not None:
            # A response to one of our server-originated requests: the id must
            # come back verbatim (string), not as a numeric conversion.
            if pid == INIT_REQ_ID:
                log("ECHO_INIT_OK")
            elif pid == POST_REQ_ID:
                log("ECHO_POST_OK")
            else:
                log("ECHO_UNEXPECTED id=%r" % (pid,))
        elif method == "textDocument/hover":
            # LSP-16 site 4: answer with a string-echoed id — the response
            # must match the pending hover context and dispatch.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": str(pid),
                    "result": {"contents": {"kind": "plaintext", "value": HOVER_MARKER}},
                }
            )
            log("SENT_HOVER_STRING_ID id=%s" % pid)
        elif method == "textDocument/definition":
            # String-echoed id + error result: matching proof without the
            # empty-result goto cascade (error responses also pop + dispatch).
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": str(pid),
                    "error": {"code": -32601, "message": "ALWIDE_LSP16_FAKE_DEFINITION"},
                }
            )
            log("SENT_DEFINITION_STRING_ERROR id=%s" % pid)
        elif method == "exit":
            break
        elif pid is not None:
            # Any other request: echo the id verbatim (works for both types).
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
        .replace("@@INIT_REQ_ID@@", repr(INIT_REQ_ID))
        .replace("@@POST_REQ_ID@@", repr(POST_REQ_ID))
        .replace("@@HOVER_MARKER@@", repr(HOVER_MARKER))
    )


# Ctrl+click (button 16 + ctrl) press+release at the same screen position,
# one write (LSP-09/LSP-15 harness note): the press fires a hover request, the
# CLICKED-promoted release fires definition + another hover. Row 4 / column 10
# lands on the file text (the test file has 6 lines of >= 30 chars).
CTRL_CLICK_PRESS_RELEASE = b"\x1b[<16;10;4M\x1b[<16;10;4m"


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


def send_checked(session: AlwideSession, data: bytes, delay: float = 0.05, what: str = "input"):
    if not editor_alive(session):
        raise AssertionError(f"editor died before sending {what}")
    try:
        session.send(data, delay=delay)
    except OSError:
        raise AssertionError(f"editor died while sending {what}")


class TestLspStringRequestIds(unittest.TestCase):
    def test_string_ids_match_and_echo_everywhere(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_string_ids.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            original = (
                "int main(void) {\n"
                "    return 0;\n"
                "}\n"
                "// LSP16 padding line alpha bravo charlie\n"
                "// LSP16 padding line delta echo foxtrot\n"
                "// LSP16 padding line golf hotel india\n"
            )
            target = s.write_file("stringids.c", original)
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: O_NONBLOCK PTY master.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) Handshake: the client sends `initialized` ONLY after matching
            #    the initialize response — here answered with a STRING-echoed
            #    id. Pre-fix the init loop never matched it and the LSP-02 read
            #    deadline marked the server dead (~10 s), so this marker never
            #    appears.
            deadline = time.monotonic() + 14.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "INITIALIZED_RECV" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "INITIALIZED_RECV",
                server_log,
                "fake LSP server never saw `initialized`: the string-echoed "
                "initialize answer never matched (LSP-16 init loop); "
                f"server log: {server_log!r}",
            )

            # 2) Init-loop server-request echo (LSP-06 path): verbatim string
            #    id. The answer rides during the handshake (around/before
            #    INITIALIZED_RECV), so a short grace suffices.
            deadline = time.monotonic() + 3.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "ECHO_INIT_OK" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "ECHO_INIT_OK",
                server_log,
                "the init loop did not echo the string id of its server-originated "
                f"request verbatim (LSP-16); server log: {server_log!r}",
            )

            # 3) Post-init server-request echo (handleServerRequest): verbatim.
            deadline = time.monotonic() + 8.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "ECHO_POST_OK" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "ECHO_POST_OK",
                server_log,
                "handleServerRequest did not echo the string id of the "
                f"post-init server request verbatim (LSP-16); server log: {server_log!r}",
            )

            # 4) Feature request with a string-echoed answer: one Ctrl+click
            #    (press -> hover; CLICKED-promoted release -> definition +
            #    hover). Wait for the hover answer to go out, then drain the
            #    PTY while the editor processes it.
            send_checked(s, CTRL_CLICK_PRESS_RELEASE, delay=0.3, what="Ctrl+click")
            deadline = time.monotonic() + 10.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "SENT_HOVER_STRING_ID" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "SENT_HOVER_STRING_ID",
                server_log,
                "the hover request never reached the fake server; "
                f"server log: {server_log!r}",
            )
            deadline = time.monotonic() + 8.0
            editor_log = ""
            while time.monotonic() < deadline:
                s._drain_pty(0.1)
                editor_log = read_text(editor_log_path)
                if HOVER_DISPATCH_MARKER in editor_log:
                    break

            self.assertTrue(editor_alive(s), "editor died processing string-id responses (LSP-16)")

            # 5) The string-echoed hover response MATCHED and dispatched:
            #    receiveHoverData ran (its gui_resumeHoverInformation prints
            #    HOVER_DISPATCH_MARKER unconditionally) and the popup rendered
            #    the hover contents. Pre-fix the response hit the orphan-drop
            #    path instead and neither marker appeared.
            editor_log = read_text(editor_log_path)
            pty_text = bytes(s.pty_output).decode("utf-8", "replace")
            self.assertIn(
                HOVER_DISPATCH_MARKER,
                editor_log,
                "the string-echoed hover response never dispatched "
                "(receiveHoverData never ran — LSP-16 orphan path?); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                HOVER_MARKER,
                pty_text,
                "the hover popup never rendered the string-echoed hover "
                f"contents; PTY tail: {pty_text[-2000:]!r}",
            )

            # 6) The string-echoed definition ERROR response also matched and
            #    dispatched (error branch), and NO orphan drop happened for
            #    any string-id response.
            self.assertIn(
                "ERROR RECEIVED",
                editor_log,
                "the string-echoed definition error response never dispatched; "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertNotIn(
                ORPHAN_MARKER,
                editor_log,
                "a string-id response was dropped as an orphan instead of "
                f"matching its request (LSP-16); editor log tail: {editor_log[-2000:]!r}",
            )

            # 7) Clean quit: exit 0, state dumped, document untouched
            #    (mouse-only interaction).
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], original)

            # 8) ASAN gate on the editor log as well (debug builds redirect
            #    stderr — and therefore any sanitizer report — into it). The
            #    (unsigned long)NaN conversion is gone from the fixed path.
            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
