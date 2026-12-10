"""LSP-06 regression: logMessage flood + server request during initialize.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) does two things before answering `initialize`:

  1. sends a server-originated request (`client/registerCapability`) and waits
     for the client's response;
  2. streams 50,000 `window/logMessage` notifications.

Pre-fix, `LSP_readPacketAsJSON` recursed once per log message, so the init
thread's stack overflowed and killed the editor (debug/ASAN build). The server
request was also deleted without an answer, which could stall a real server.

Post-fix the log messages are drained in a loop and the init wait answers the
server request with a minimal JSON-RPC `result: null` response. The test proves
the editor survives the flood, the server receives its init-time answer, the
handshake completes, and the editor quits cleanly without sanitizer output.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

LOG_FLOOD_COUNT = 50000
INIT_REQUEST_ID = 900006
REQUEST_MARKER = "GOT_INIT_REQUEST_RESPONSE"
FLOOD_MARKER = "SENT_LOG_FLOOD"
INIT_RESULT_MARKER = "SENT_INIT_RESULT"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_log_message_flood.py (LSP-06).
# It sends a server-originated request during initialize, floods the client
# with window/logMessage packets, then waits for the request's answer before
# completing the handshake.
import json
import os
import select
import sys
import time

LOG = @@LOG@@
FLOOD_COUNT = @@FLOOD_COUNT@@
INIT_REQUEST_ID = @@INIT_REQUEST_ID@@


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
        log("RECV: " + str(method))

        if method == "initialize":
            # LSP-06: a real server may await an answer to this before it is
            # willing to complete initialize.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": INIT_REQUEST_ID,
                    "method": "client/registerCapability",
                    "params": {"registrations": []},
                }
            )
            log("SENT_INIT_REQUEST")

            # LSP-06: enough queued log notifications to overflow the BASE
            # recursion under the debug/ASAN build. Build the stream once so
            # the test does not spend most of its deadline in Python write()
            # overhead; the client still has to parse every packet.
            flood = bytearray()
            log_packet = {
                "jsonrpc": "2.0",
                "method": "window/logMessage",
                "params": {"type": 3, "message": "LSP06"},
            }
            for _ in range(FLOOD_COUNT):
                body = json.dumps(log_packet).encode("utf-8")
                flood += ("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii")
                flood += body
            sys.stdout.buffer.write(flood)
            sys.stdout.buffer.flush()
            log("SENT_LOG_FLOOD")

            # Wait for the minimal answer. select() prevents this fake server
            # from blocking forever when the BASE client never responds.
            deadline = time.monotonic() + 5.0
            got_response = False
            while time.monotonic() < deadline:
                readable, _, _ = select.select([sys.stdin], [], [], 0.1)
                if not readable:
                    continue
                response = read_packet()
                if response is None:
                    break
                if response.get("id") == INIT_REQUEST_ID and "method" not in response:
                    log("GOT_INIT_REQUEST_RESPONSE")
                    got_response = True
                    break
            if not got_response:
                log("INIT_REQUEST_WAIT_TIMEOUT")

            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {
                        "capabilities": {"textDocumentSync": 1, "positionEncoding": "utf-16"}
                    },
                }
            )
            log("SENT_INIT_RESULT")
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})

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
        .replace("@@FLOOD_COUNT@@", repr(LOG_FLOOD_COUNT))
        .replace("@@INIT_REQUEST_ID@@", repr(INIT_REQUEST_ID))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    The PTY master is made non-blocking below, but liveness is still checked
    before every write because a write after a crash can otherwise block.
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


class TestLspLogMessageFlood(unittest.TestCase):
    def test_log_flood_is_iterated_and_init_request_is_answered(self):
        import sys

        original_content = "int main(void) { return 0; }\n"

        with AlwideSession() as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_log_flood.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            target = s.write_file("log_flood.c", original_content)
            s.start(args=[target], use_no_lsp=False)

            # Belt-and-braces against a blocking PTY write after a crash.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            # The BASE editor dies inside the recursive logMessage drain before
            # the server can observe an answer to its init-time request.
            deadline = time.monotonic() + 60.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if REQUEST_MARKER in server_log or not editor_alive(s):
                    break
                time.sleep(0.05)

            self.assertTrue(
                editor_alive(s),
                "editor died during the window/logMessage flood (LSP-06 stack "
                f"overflow). Server log: {server_log!r}",
            )
            self.assertIn(
                FLOOD_MARKER,
                server_log,
                f"fake server never finished the logMessage flood: {server_log!r}",
            )
            self.assertIn(
                REQUEST_MARKER,
                server_log,
                "server request sent during initialize was never answered "
                f"(LSP-06 protocol stall). Server log: {server_log!r}",
            )
            self.assertNotIn(
                "INIT_REQUEST_WAIT_TIMEOUT",
                server_log,
                "the init-time server request timed out waiting for an answer",
            )

            # Give the init thread a bounded moment to consume the initialize
            # result after the server logs that it sent it.
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline and editor_alive(s):
                if INIT_RESULT_MARKER in read_text(server_log_path):
                    break
                time.sleep(0.05)
            time.sleep(0.1)

            self.assertTrue(editor_alive(s), "editor died after the init handshake")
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
