"""TM-03 regression: a keystroke read before a background LSP dispatch must
not be silently dropped.

Pre-fix, main.c's loop read key K, then runBackgroundProcess dispatched a
pending LSP response SYNCHRONOUSLY; a goto answer with one location calls
jumpToLocation -> openNewFile, which sets refresh_local_vars even when the
file is ALREADY open (file_management.c sets the flag before the already-open
check). The loop then `continue`d, DISCARDING K — the keystroke was eaten
whenever a response landed in the same iteration as a keypress.

Deterministic discrimination via SIGSTOP/SIGCONT (no timing race):
  1. fake clangd answers textDocument/definition after a 1.0 s delay;
  2. the test waits for the request to reach the server, then SIGSTOPs the
     editor (idle 20 ms getch spin — the response cannot be dispatched);
  3. the server's answer arrives while the editor is frozen;
  4. the test writes 'z' 'z' 'z' into the PTY (tty-buffered), then SIGCONTs.
     On resume, getch returns the first 'z' and handleLspServers dispatches
     the pending goto response in the SAME iteration -> refresh_local_vars.
     Pre-fix: that 'z' is dropped (buffer gets 2 z's). Post-fix: all 3.
"""
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession

FAKE_CLANGD = r'''#!@@PYTHON@@
import json
import select
import sys
import time

LOG = @@LOG@@
DEFINITION_DELAY = 1.0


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
    sys.stdout.buffer.write(("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii") + body)
    sys.stdout.buffer.flush()


def main():
    log("SERVER START")
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        log("RECV method=%s id=%s" % (method, pid))
        if method == "initialize":
            send_packet({"jsonrpc": "2.0", "id": pid,
                         "result": {"capabilities": {"textDocumentSync": 1,
                                                     "positionEncoding": "utf-16"}}})
            log("INIT_RESULT")
        elif method == "textDocument/definition":
            uri = (pkt.get("params") or {}).get("textDocument", {}).get("uri")
            log("DEFINITION_REQUEST uri=%s" % uri)
            time.sleep(DEFINITION_DELAY)
            send_packet({"jsonrpc": "2.0", "id": pid,
                         "result": [{"uri": uri,
                                     "range": {"start": {"line": 0, "character": 0},
                                               "end": {"line": 0, "character": 0}}}]})
            log("DEFINITION_SENT")
        elif method == "exit":
            break
        elif pid is not None and method is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
    log("SERVER EXIT")


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, OSError):
        pass
'''


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    if session.pid is None:
        return False
    try:
        with open(f"/proc/{session.pid}/stat", "rb") as f:
            stat = f.read()
    except OSError:
        return False
    return stat.rsplit(b")", 1)[1].split()[0] != b"Z"


class TestTm03KeyNotDropped(unittest.TestCase):
    def test_keystroke_survives_lsp_refresh_dispatch(self):
        import sys

        with AlwideSession() as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_tm03.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(FAKE_CLANGD.replace("@@PYTHON@@", sys.executable).replace("@@LOG@@", repr(server_log_path)))
            os.chmod(server_path, 0o755)

            # No 'z' in the initial content; 10 rows so the click row exists.
            target = s.write_file("tm03_target.c", "int main(void) { return 0; }\n" * 10)
            s.start(args=[target], use_no_lsp=False)

            # Handshake done + editor idle.
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if "INIT_RESULT" in read_text(server_log_path) or not editor_alive(s):
                    break
                time.sleep(0.05)
            self.assertTrue(editor_alive(s), f"editor died early. log: {read_text(server_log_path)!r}")
            time.sleep(0.5)

            # Ctrl+left-button press+release inside the editor: detectComplex-
            # MouseEvents promotes the pair to BUTTON1_CLICKED, which is what
            # the goto branch tests (is_left_click) -> textDocument/definition.
            os.write(s.pty_fd, b"\x1b[<16;60;10M\x1b[<16;60;10m")
            deadline = time.monotonic() + 5.0
            while time.monotonic() < deadline:
                if "DEFINITION_REQUEST" in read_text(server_log_path) or not editor_alive(s):
                    break
                time.sleep(0.05)
            self.assertIn("DEFINITION_REQUEST", read_text(server_log_path),
                          "goto request never reached the fake server")

            # Freeze the editor; the answer arrives while it cannot dispatch.
            os.kill(s.pid, signal.SIGSTOP)
            time.sleep(1.3)  # fake sleeps 1.0 s after the request (seen above).
            # Keys land in the tty buffer, then resume: the first 'z' read and
            # the goto dispatch share one loop iteration.
            os.write(s.pty_fd, b"zzz")
            time.sleep(0.2)
            os.kill(s.pid, signal.SIGCONT)
            time.sleep(1.0)
            self.assertTrue(editor_alive(s), "editor died after SIGCONT")

            state = s.quit(save=False, expect_quit_popup=True)
            content = state["files"][0]["content"]
            self.assertEqual(content.count("z"), 3,
                             f"keystroke(s) dropped by the refresh_local_vars jump (TM-03): content={content!r}")


if __name__ == "__main__":
    unittest.main()
