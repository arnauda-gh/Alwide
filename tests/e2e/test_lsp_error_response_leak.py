"""LSP-15 regression: errored hover/goto responses must not leak the popped
context payload.

A fake `clangd` (mock bin dir, prepended to PATH) completes the initialize
handshake, injects one ORPHAN error response (id no request ever used — the
LSP-01 drop path, nothing to free there), then answers every
`textDocument/hover` and `textDocument/definition` REQUEST with a JSON-RPC
error response:

  {"jsonrpc": "2.0", "id": <pid>, "error": {"code": -32999, "message": ...}}

Each such response makes `responseDispatcher` pop a request context that
CARRIES A PAYLOAD (hover: `LSP_Position*`, goto: `GotoContext*` — both
malloc'd at request time) and return early without consuming it. Pre-fix
(LSP-15) the payload pointer was simply dropped on those early returns:
bounded per request, unbounded over time — LSAN-at-exit reports direct leaks
of `LSP_Position`/`GotoContext` on BASE. Post-fix the dispatcher frees
`context.payload` before each early return (file-not-found / server-error /
unknown-method); LSAN-at-exit is clean and the editor exits 0.

The test drives three Ctrl+clicks spaced >2*TIME_BETWEEN_EVENT apart (each
click: the press fires a hover request; the CLICKED-promoted release fires a
definition request AND another hover — see CTRL_CLICK_PRESS_RELEASE note),
waits until the fake server confirms all the error responses went out, then
quits cleanly. The orphan error response rides the LSP-01 drop path
(payload-free by construction: the pop failed, the zero-initialized context
is never touched).

Note on the unknown-method branch: it is defense-in-depth today — every
method string pushed into a response context (all 8 LSP_addResponseContext
call sites) is handled by the dispatch chain, so no wire-reachable response
can reach that branch; its `free` is verified statically (free(NULL) is safe
for the payload-less methods that could ever land there). The dynamically
proven leak surface is the hover/goto error paths asserted here.
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession

ORPHAN_ID = 999999
CLICKS = 3

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_error_response_leak.py (LSP-15).
# - initialize: normal handshake response.
# - initialized: inject one orphan ERROR response (id no request ever used;
#   the orphan drop path must stay graceful), then answer every
#   textDocument/hover and textDocument/definition request with an error
#   response — each pops a payload-carrying context (LSP_Position* /
#   GotoContext*) which pre-fix leaked on the dispatcher's early return.
import json
import os
import sys

LOG = @@LOG@@
ORPHAN_ID = @@ORPHAN_ID@@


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


def send_error(pid, what):
    send_packet(
        {
            "jsonrpc": "2.0",
            "id": pid,
            "error": {"code": -32999, "message": "ALWIDE_LSP15_FAKE_ERROR (%s)" % what},
        }
    )
    log("SENT_ERROR_RESPONSE id=%s method=%s" % (pid, what))


def main():
    log("SERVER START pid=%d" % os.getpid())
    sent_orphan = False
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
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
        elif method == "initialized" and not sent_orphan:
            send_error(ORPHAN_ID, "orphan")
            sent_orphan = True
            log("INJECTED_ORPHAN_ERROR")
        elif method == "textDocument/hover" or method == "textDocument/definition":
            # Payload-carrying requests: error answers exercise the LSP-15
            # early-return paths (hover LSP_Position*, goto GotoContext*).
            send_error(pid, method)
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
        .replace("@@ORPHAN_ID@@", repr(ORPHAN_ID))
    )


# Ctrl+click (button 16 + ctrl) press+release at the same screen position,
# one write (LSP-09 harness note). The mouse pipeline (kitty_protocol.c SGR
# parse + key_management.c detectComplexMouseEvents) yields two events per
# physical click: the bare press fires a hover request, and the release —
# promoted to BUTTON1_CLICKED when it lands within TIME_BETWEEN_EVENT (200 ms)
# of the press at the same position — fires goto (definition) AND another
# hover (click_handler.c handle_editor_content_interaction). Consecutive
# clicks must be spaced >= 2*TIME_BETWEEN_EVENT (400 ms) apart, otherwise the
# next release is promoted to DOUBLE_CLICKED and goto is gated out.
CTRL_CLICK_PRESS_RELEASE = b"\x1b[<16;95;5M\x1b[<16;95;5m"
CLICK_SPACING = 0.9  # s, > 2*TIME_BETWEEN_EVENT (400 ms) + margin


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


def wait_for(predicate, timeout: float, interval: float = 0.05) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return False


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, confirming the discard popup if one appears.

    Every send is liveness-checked and the PTY master is O_NONBLOCK. Reaps
    the child, enforces exit code 0 + no sanitizer output in the PTY stream,
    and returns the parsed --dump-state JSON. LSAN runs at exit: on BASE the
    leaked hover/goto payloads turn this into a non-zero exit / sanitizer
    report (the LSP-15 discrimination proof).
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


class TestLspErrorResponseLeak(unittest.TestCase):
    def test_errored_hover_goto_responses_leave_no_leaks(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_leak.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            original = "int main(void) { return 0; }\n"
            target = s.write_file("leak.c", original)
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: O_NONBLOCK PTY master.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) Handshake must complete and the orphan error response must be
            #    injected (the orphan drop path: pop fails → nothing to free).
            ok = wait_for(lambda: "INJECTED_ORPHAN_ERROR" in read_text(server_log_path), timeout=15.0)
            self.assertTrue(
                ok,
                "fake LSP server never completed the handshake / injected the "
                f"orphan error response (server log: {read_text(server_log_path)!r})",
            )
            time.sleep(0.15)  # grace: let the client flip is_init_done

            # 2) Three Ctrl+clicks: each fires hover (press event) and
            #    definition + hover (CLICKED-promoted release); the server
            #    answers every one with an error response. Clicks are spaced
            #    CLICK_SPACING apart so each release promotes to a single
            #    CLICK (a DOUBLE_CLICKED gates goto out — see note above).
            #    Wait until CLICKS definition error responses are out.
            last_click = 0.0
            for i in range(1, CLICKS + 1):
                gap = CLICK_SPACING - (time.monotonic() - last_click)
                if gap > 0:
                    time.sleep(gap)
                send_checked(s, CTRL_CLICK_PRESS_RELEASE, delay=0.3, what=f"Ctrl+click #{i}")
                last_click = time.monotonic()
                ok = wait_for(
                    lambda: read_text(server_log_path).count("method=textDocument/definition") >= i,
                    timeout=10.0,
                )
                self.assertTrue(
                    ok,
                    f"definition request #{i} never reached the fake server "
                    f"(server log: {read_text(server_log_path)!r})",
                )
            # Every click also fired hover request(s) — wait for at least one
            # hover error answer per click before judging counts below.
            ok = wait_for(
                lambda: read_text(server_log_path).count("method=textDocument/hover") >= CLICKS,
                timeout=10.0,
            )
            self.assertTrue(
                ok,
                f"hover requests never reached the fake server "
                f"(server log: {read_text(server_log_path)!r})",
            )

            # 3) The editor survived every errored response and logged them
            #    (the error branch's fprintf(stderr) lands in alwide.log via
            #    the debug-build stderr redirection). One ERROR RECEIVED line
            #    per errored hover/goto response: exactly the number of error
            #    responses the server sent (hover + definition; the orphan was
            #    dropped on the LSP-01 path before the error check).
            server_log = read_text(server_log_path)
            expected_errors = server_log.count("SENT_ERROR_RESPONSE") - 1  # minus the orphan
            deadline = time.monotonic() + 10.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                editor_log = read_text(editor_log_path)
                if editor_log.count("ERROR RECEIVED") >= expected_errors:
                    break
                time.sleep(0.05)
            editor_log = read_text(editor_log_path)
            self.assertTrue(
                editor_alive(s),
                "editor died while processing errored LSP responses (LSP-15)",
            )
            self.assertEqual(
                editor_log.count("ERROR RECEIVED"),
                expected_errors,
                "expected one ERROR RECEIVED line per errored hover/goto response "
                f"(LSP-15); log tail: {editor_log[-2000:]!r}",
            )

            # 4) Clean quit: exit 0, no sanitizer output in the PTY stream
            #    (LSAN-at-exit — on BASE this fails on the leaked
            #    LSP_Position*/GotoContext payloads), file untouched.
            state = quit_discarding(s)
            self.assertEqual(state["files"][0]["content"], original)

            # 5) ASAN gate on the editor log as well (debug builds redirect
            #    stderr — and therefore any sanitizer report — into it).
            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )

            # 6) Server-side accounting: exactly CLICKS definition error
            #    answers (one CLICKED goto per click) + at least CLICKS hover
            #    error answers + the one orphan error response.
            server_log = read_text(server_log_path)
            self.assertEqual(
                server_log.count("method=textDocument/definition"),
                CLICKS,
                f"unexpected definition error-response count (server log: {server_log!r})",
            )
            self.assertGreaterEqual(
                server_log.count("method=textDocument/hover"),
                CLICKS,
                f"unexpected hover error-response count (server log: {server_log!r})",
            )


if __name__ == "__main__":
    unittest.main()