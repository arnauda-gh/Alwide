"""LSP-19 regression: proper answers to server-originated requests.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) exercises the server->client request path in BOTH windows:

  Phase A (during `initialize`, before the initialize result is sent):
    1. an UNKNOWN request (`window/fooBarBaz`)      -> must get error -32601;
    2. `window/showMessageRequest`                 -> must get result: null;
    3. `client/registerCapability`                 -> must get result: null;
    4. `client/unregisterCapability`               -> must get result: null;
    5. a `$/progress` NOTIFICATION (no id)         -> nothing to answer; the
       client must simply not choke on it.

  Phase B (right after `initialized`, the main dispatcher path):
    6. the unknown request again                   -> must get error -32601;
    7. `window/showMessageRequest` again           -> must get result: null;
    8. a `$/progress` notification again.

Pre-fix (BASE), unknown requests were answered with `result: null` — a
success the editor never performed — in both windows (init stop-gap and
dispatcher), and the ack methods were only distinguished post-LSP-06 during
init. The test asserts the exact answer shapes via the fake server's log, so
it FAILS on BASE (no -32601 ever observed) and PASSES on the fix.

Every wait is bounded by select() deadlines so the fake server can never
block forever if the client misbehaves; the PTY master is O_NONBLOCK and
liveness is checked before writes (crash-safe harness pattern).
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

# Phase A requests fired DURING the initialize window.
INIT_REQUESTS = [
    (919001, "window/fooBarBaz", {"x": 1}),            # unknown -> -32601
    (919002, "window/showMessageRequest", {"message": "init pick"}),
    (919003, "client/registerCapability", {"registrations": []}),
    (919004, "client/unregisterCapability", {"id": "reg-1"}),
]
# Phase B requests fired AFTER `initialized` (dispatcher path).
POST_REQUESTS = [
    (919005, "window/fooBarBaz", {"x": 2}),           # unknown -> -32601
    (919006, "window/showMessageRequest", {"message": "post pick"}),
]

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_server_requests.py (LSP-19).
import json
import os
import select
import sys
import time

LOG = @@LOG@@
INIT_REQUESTS = @@INIT_REQUESTS@@
POST_REQUESTS = @@POST_REQUESTS@@
ANSWER_WAIT = 8.0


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


def wait_for_answer(expected_id, phase):
    """Wait (bounded) for the client's answer to `expected_id` and record its
    shape. Skips packets not addressed to us (the client may interleave its
    own feature requests/responses)."""
    deadline = time.monotonic() + ANSWER_WAIT
    while time.monotonic() < deadline:
        readable, _, _ = select.select([sys.stdin], [], [], 0.1)
        if not readable:
            continue
        resp = read_packet()
        if resp is None:
            log("ANSWER %s %d EOF" % (phase, expected_id))
            return
        if resp.get("id") != expected_id or "method" in resp:
            continue
        err = resp.get("error")
        if isinstance(err, dict) and err.get("code") == -32601:
            log("ANSWER %s %d ERROR_-32601" % (phase, expected_id))
        elif "result" in resp and resp["result"] is None:
            log("ANSWER %s %d RESULT_NULL" % (phase, expected_id))
        else:
            log("ANSWER %s %d UNEXPECTED %s" % (phase, expected_id, json.dumps(resp)))
        return
    log("ANSWER %s %d WAIT_TIMEOUT" % (phase, expected_id))


def send_progress():
    # $/progress is a NOTIFICATION: no id, nothing to answer.
    send_packet(
        {
            "jsonrpc": "2.0",
            "method": "$/progress",
            "params": {"token": "t1", "value": {"kind": "begin"}},
        }
    )


def main():
    log("SERVER START pid=%d" % os.getpid())
    phase_b_done = False
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        log("RECV: %s" % method)

        if method == "initialize":
            # Phase A: server-originated requests DURING the init window — a
            # chatty server may await each answer before the handshake ends.
            for rid, rmethod, rparams in INIT_REQUESTS:
                send_packet(
                    {"jsonrpc": "2.0", "id": rid, "method": rmethod, "params": rparams}
                )
                log("SENT_INIT_REQUEST %d %s" % (rid, rmethod))
                wait_for_answer(rid, "INIT")
            send_progress()
            log("SENT_INIT_PROGRESS")
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {
                        "capabilities": {
                            "textDocumentSync": 1,
                            "positionEncoding": "utf-16",
                        }
                    },
                }
            )
            log("SENT_INIT_RESULT")
        elif method == "initialized" and not phase_b_done:
            phase_b_done = True
            # Phase B: same shapes AFTER the handshake (dispatcher path).
            for rid, rmethod, rparams in POST_REQUESTS:
                send_packet(
                    {"jsonrpc": "2.0", "id": rid, "method": rmethod, "params": rparams}
                )
                log("SENT_POST_REQUEST %d %s" % (rid, rmethod))
                wait_for_answer(rid, "POST")
            send_progress()
            log("SENT_POST_PROGRESS")
        elif method == "exit":
            break
        elif pid is not None and method is not None:
            # Answer the client's own feature requests minimally.
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # Notifications from the client: nothing to do.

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
        .replace("@@INIT_REQUESTS@@", repr(INIT_REQUESTS))
        .replace("@@POST_REQUESTS@@", repr(POST_REQUESTS))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie."""
    if session.pid is None:
        return False
    try:
        with open(f"/proc/{session.pid}/stat", "rb") as f:
            stat = f.read()
    except OSError:
        return False
    state = stat.rsplit(b")", 1)[1].split()[0]
    return state != b"Z"


class TestLspServerRequests(unittest.TestCase):
    def test_server_requests_get_proper_answers_in_both_windows(self):
        import sys

        original_content = "int main(void) { return 0; }\n"

        with AlwideSession() as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_log_requests.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            target = s.write_file("server_requests.c", original_content)
            s.start(args=[target], use_no_lsp=False)

            # Belt-and-braces against a blocking PTY write after a crash.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            # Wait for the fake server to finish both phases (bounded; every
            # inner wait already has its own deadline).
            deadline = time.monotonic() + 60.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "SENT_POST_PROGRESS" in server_log or not editor_alive(s):
                    break
                time.sleep(0.05)

            self.assertTrue(editor_alive(s), f"editor died. Server log: {server_log!r}")
            self.assertIn(
                "SENT_INIT_RESULT",
                server_log,
                f"handshake never completed. Server log: {server_log!r}",
            )
            self.assertNotIn(
                "WAIT_TIMEOUT",
                server_log,
                "a server-originated request was never answered in time "
                f"(LSP-19 protocol stall). Server log: {server_log!r}",
            )

            expected_markers = [
                # Phase A (during initialize).
                "ANSWER INIT 919001 ERROR_-32601",   # unknown request -> -32601
                "ANSWER INIT 919002 RESULT_NULL",    # showMessageRequest ack
                "ANSWER INIT 919003 RESULT_NULL",    # registerCapability ack
                "ANSWER INIT 919004 RESULT_NULL",    # unregisterCapability ack
                # Phase B (post-init dispatcher path).
                "ANSWER POST 919005 ERROR_-32601",   # unknown request -> -32601
                "ANSWER POST 919006 RESULT_NULL",    # showMessageRequest ack
            ]
            for marker in expected_markers:
                self.assertIn(
                    marker,
                    server_log,
                    f"missing expected answer shape {marker!r} (LSP-19). "
                    f"Server log: {server_log!r}",
                )
            self.assertNotIn(
                "UNEXPECTED",
                server_log,
                f"client answered a server request with an unexpected shape. "
                f"Server log: {server_log!r}",
            )
            self.assertIn("SENT_INIT_PROGRESS", server_log)
            self.assertIn("SENT_POST_PROGRESS", server_log)

            # $/progress is a notification: the editor must survive it and
            # keep serving — prove the handshake/quit still work afterwards.
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], original_content)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")
            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
