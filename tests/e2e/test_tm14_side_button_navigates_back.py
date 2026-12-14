"""TM-14 regression: side mouse button 8 (back) must navigate, not be eaten.

Pre-fix, ncurses (NCURSES_MOUSE_VERSION 2) does not define BUTTON8/9_PRESSED;
the key_management.h 64-bit fallbacks truncate to 0 in the 32-bit MEVENT
bstate, so a side-button press arrives with bstate == 0 (NO_EVENT_MOUSE):
handleClick's is_button8_pressed test is always false and the event falls
through the left-click logic as a no-op drag/move. The feature never worked
on this platform.

Fix: BUTTON8/9_PRESSED redefined to bits 29/24 (free in the 32-bit layout) +
the SGR parser gates buttons 8/9 to press events.

Discrimination: fake clangd answers a Ctrl+click goto with a location on row
5; the press click leaves the cursor on file row 2 (ftw starts at screen row
0), the goto answer jumps it to row 6 and records the pre-goto point. Then an
SGR button-128 press (button code 128 = base 128, no modifiers) is sent:
post-fix navigateBack restores the cursor to row 2. Pre-fix: bstate 0 -> no
navigation -> row 6 (FAIL). The goto answer rides the idle 20 ms dispatch
spin (no key pending), so the sequence is deterministic.
"""
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

FAKE_CLANGD = r'''#!@@PYTHON@@
import json
import sys


def log(msg):
    with open(LOG, "a") as f:
        f.write(msg + "\n")


LOG = @@LOG@@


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
    while True:
        pkt = read_packet()
        if pkt is None:
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        if method == "initialize":
            send_packet({"jsonrpc": "2.0", "id": pid,
                         "result": {"capabilities": {"textDocumentSync": 1,
                                                     "positionEncoding": "utf-16"}}})
            log("INIT_RESULT")
        elif method == "textDocument/definition":
            uri = (pkt.get("params") or {}).get("textDocument", {}).get("uri")
            log("DEFINITION_REQUEST")
            # Jump target: 0-based row 5 -> file row 6 (never the pre-goto row 1).
            send_packet({"jsonrpc": "2.0", "id": pid,
                         "result": [{"uri": uri,
                                     "range": {"start": {"line": 5, "character": 0},
                                               "end": {"line": 5, "character": 0}}}]})
            log("DEFINITION_SENT")
        elif method == "exit":
            break
        elif pid is not None and method is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})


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


class TestTm14SideButtonNavigate(unittest.TestCase):
    def test_button8_press_navigates_back(self):
        import sys

        with AlwideSession() as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_tm14.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(FAKE_CLANGD.replace("@@PYTHON@@", sys.executable).replace("@@LOG@@", repr(server_log_path)))
            os.chmod(server_path, 0o755)

            target = s.write_file("tm14_target.c", "int main(void) { return 0; }\n" * 10)
            s.start(args=[target], use_no_lsp=False)

            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if "INIT_RESULT" in read_text(server_log_path):
                    break
                time.sleep(0.05)
            time.sleep(0.25)

            # Ctrl+click (press+release -> BUTTON1_CLICKED, what the goto
            # branch tests) on FILE ROW 2 (ftw starts at screen row 0): the
            # press moves the cursor to row 2, the goto answer jumps it to
            # row 6 and pushNavigationPoint records the pre-goto (row 2).
            os.write(s.pty_fd, b"\x1b[<16;60;2M\x1b[<16;60;2m")
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline:
                if "DEFINITION_SENT" in read_text(server_log_path):
                    break
                time.sleep(0.05)
            self.assertIn("DEFINITION_SENT", read_text(server_log_path), "goto never answered")
            time.sleep(0.3)  # idle-spin dispatch of the response.

            # SGR button 128 (button 8) press, no modifiers.
            os.write(s.pty_fd, b"\x1b[<128;60;2M")
            time.sleep(0.3)

            state = s.quit(save=False)  # buffer never edited -> no quit popup.
            row = state["files"][0]["cursor"]["row"]
            # navigateBack must restore the PRE-GOTO row (2, where the press
            # click left the cursor); pre-fix the dead side button leaves the
            # goto target row 6.
            self.assertEqual(row, 2, f"side button 8 did not navigate back (TM-14): cursor row {row}")


if __name__ == "__main__":
    unittest.main()
