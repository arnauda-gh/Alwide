"""LSP-02 regression: absolute deadline for LSP packet reads (UI freeze).

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) completes the initialize handshake, then answers `initialized` with a
PARTIAL publishDiagnostics packet: a valid header + the first body bytes,
then it trickles the remaining body bytes at 1 byte every 1.5 s — inside the
2 s per-read body poll window.

Pre-fix, those per-read poll timeouts reset on every successful read, so the
main (UI) thread stayed inside LSP_readPacket for hours: the event loop never
reached getch/repaint and the entire editor was frozen (catalog LSP-02).

With the absolute per-packet deadline (LSP_PACKET_READ_DEADLINE_MS = 10 s)
the read aborts at ~10 s, prints "LSP packet read deadline exceeded ..." to
stderr (debug builds redirect stderr to $XDG_STATE_HOME/alwide/alwide.log)
and marks the server dead via the existing machinery. The test then proves
the UI is alive again: the quit keypress is processed and the editor exits
cleanly (pre-fix the quit would time out on the frozen loop).
"""
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

DEADLINE_MARKER = "LSP packet read deadline exceeded"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_deadline.py (LSP-02 dynamic proof).
# - initialize: normal response (the handshake must complete).
# - initialized: send a PARTIAL publishDiagnostics packet (valid header +
#   first body chunk), then trickle the remaining body bytes 1 byte every
#   1.5 s — inside the client's 2 s per-read body poll window — until the
#   pipe dies.
# Pre-fix this freezes the client's main thread inside LSP_readPacket for
# hours; post-fix the client aborts at its 10 s absolute packet deadline.
import json
import os
import sys
import time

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
        pid = pkt.get("id")
        log("RECV: " + str(method))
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
        elif method == "initialized":
            # LSP-02 trigger: a valid packet header whose body is never
            # completed in time — 1 byte trickled every 1.5 s.
            params = {
                "uri": "file:///partial.c",
                "diagnostics": [
                    {
                        "range": {
                            "start": {"line": 0, "character": 0},
                            "end": {"line": 0, "character": 1},
                        },
                        "message": "x" * 40,
                        "severity": 1,
                    }
                ],
            }
            body = (
                '{"jsonrpc":"2.0","method":"textDocument/publishDiagnostics",'
                '"params":%s}' % json.dumps(params)
            ).encode("utf-8")
            out = sys.stdout.buffer
            out.write(("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii"))
            out.write(body[:24])
            out.flush()
            log("TRIGGERED partial diagnostics packet (%d body bytes)" % len(body))
            # Trickle the rest of the body forever (until the pipe dies).
            for i in range(24, len(body)):
                out.write(body[i : i + 1])
                out.flush()
                time.sleep(1.5)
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
    return FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe).replace("@@LOG@@", repr(log_path))


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


class TestLspDeadline(unittest.TestCase):
    def test_dribbling_server_hits_deadline_and_ui_stays_alive(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_deadline.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            target = s.write_file("deadline.c", "int main(void) { return 0; }\n")
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # 1) Wait for the handshake + the partial-packet injection. The
            #    main thread enters LSP_readPacket on the next dispatch and
            #    blocks in the body-read loop on the dribble.
            deadline = time.monotonic() + 20.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "TRIGGERED" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "TRIGGERED",
                server_log,
                "fake LSP server never completed the handshake / injected the "
                f"partial packet (server log: {server_log!r})",
            )

            # 2) The read must abort at the absolute deadline (~10 s) instead
            #    of staying blocked forever: the abort prints the marker to
            #    stderr -> alwide.log in debug builds.
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")
            deadline = time.monotonic() + 25.0
            editor_log = ""
            while time.monotonic() < deadline:
                editor_log = read_text(editor_log_path)
                if DEADLINE_MARKER in editor_log:
                    break
                time.sleep(0.1)
            self.assertIn(
                DEADLINE_MARKER,
                editor_log,
                "the dribbling packet never hit the absolute read deadline "
                "(LSP-02: per-read poll timeouts reset, so the UI thread "
                "stays frozen inside LSP_readPacket)",
            )

            # 3) Liveness proof: the event loop is alive again — the quit
            #    keypress is processed and the editor exits cleanly (pre-fix
            #    this would time out: the frozen loop never reaches getch).
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], "int main(void) { return 0; }\n")

            # 4) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
