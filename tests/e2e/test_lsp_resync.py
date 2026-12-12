"""LSP-05 regression: packet-stream resynchronization after malformed headers.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) speaks JDT-style JSON-RPC:

  1. the `initialize` response puts `Content-Type` BEFORE `Content-Length`
     and splits header/body across multiple write() calls — the old header
     parser hard-assumed a first-15-bytes `strcmp` on "Content-Length:" and
     died on short reads;
  2. right after the client answers `initialized`, the server injects a
     garbage header block ("GARBAGE\\r\\n\\r\\n", split across two writes)
     followed by a perfectly valid `window/logMessage` notification.

The editor's LSP dispatcher must resync past the garbage and still parse the
logMessage packet: LSP_readPacketAsJSON() prints "Server log : <message>" to
stderr, which debug builds redirect to $XDG_STATE_HOME/alwide/alwide.log.
The test pumps the dispatch loop with harmless cursor keys and asserts the
unique marker shows up there (and that no sanitizer fired).
"""
import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

MARKER = "ALWIDE_LSP05_RESYNC_MARKER_9f3k"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_resync.py (LSP-05 dynamic proof).
# - initialize response: JDT-style header order (Content-Type first), split
#   across multiple write() calls with delays (short-read stress).
# - after receiving `initialized`: inject a garbage header block, then a
#   valid window/logMessage notification carrying the test marker.
import json
import os
import sys
import time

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


def send_packet(obj, jdt_style=False, split=False):
    body = json.dumps(obj).encode("utf-8")
    out = sys.stdout.buffer
    if jdt_style:
        out.write(b"Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n")
        out.flush()
        time.sleep(0.02)
    out.write(("Content-Length: %d\r\n" % len(body)).encode("ascii"))
    out.flush()
    if split:
        time.sleep(0.02)
        out.write(b"\r\n")
        out.flush()
        time.sleep(0.02)
        half = len(body) // 2
        out.write(body[:half])
        out.flush()
        time.sleep(0.02)
        out.write(body[half:])
    else:
        out.write(b"\r\n")
        out.write(body)
    out.flush()


def main():
    log("SERVER START pid=%d" % os.getpid())
    injected = False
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
                },
                jdt_style=True,
                split=True,
            )
        elif method == "initialized" and not injected:
            # LSP-05 trigger: garbage header block (multi-write), then a
            # perfectly valid packet that must still be parsed.
            out = sys.stdout.buffer
            out.write(b"GAR")
            out.flush()
            time.sleep(0.05)
            out.write(b"BAGE\r\n\r\n")
            out.flush()
            time.sleep(0.05)
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "window/logMessage",
                    "params": {"type": 3, "message": MARKER},
                }
            )
            injected = True
            log("INJECTED GARBAGE + logMessage")
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # notifications (didOpen, ...): logged only
    log("SERVER EXIT")


if __name__ == "__main__":
    main()
'''


def build_fake_server(python_exe: str, log_path: str, marker: str) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(marker))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


class TestLspResync(unittest.TestCase):
    def test_stream_resyncs_after_garbage_headers(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER))
            os.chmod(server_path, 0o755)

            target = s.write_file("resync.c", "int main(void) { return 0; }\n")
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # 1) The JDT-style initialize response must be parsed (old code
            #    failed the first-15-bytes strcmp and never answered). The
            #    server only injects the garbage AFTER receiving `initialized`,
            #    so reaching INJECTED proves the handshake survived.
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "INJECTED GARBAGE" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "INJECTED GARBAGE",
                server_log,
                "fake LSP server never completed the JDT-style initialize handshake "
                f"(server log: {server_log!r})",
            )
            self.assertIn('"initialize"', server_log)

            # 2) Pump the dispatcher loop with harmless cursor keys; the first
            #    pump resyncs past the garbage header block, the next parses
            #    the logMessage packet and prints it to stderr (alwide.log).
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")
            deadline = time.monotonic() + 10.0
            editor_log = ""
            while time.monotonic() < deadline:
                s.send(Keys.RIGHT, delay=0.15)
                editor_log = read_text(editor_log_path)
                if MARKER in editor_log:
                    break

            self.assertIn(
                MARKER,
                editor_log,
                "the valid packet following the garbage header block was never "
                "parsed (LSP-05 stream desynchronization)",
            )

            # 3) Clean quit; the file must be untouched (cursor keys only).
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