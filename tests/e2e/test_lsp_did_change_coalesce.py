"""LSP-07 regression: pending didChange coalescing while the server initializes.

Opening a file while a language server takes minutes to initialize used to
queue one full-text textDocument/didChange per keystroke (unbounded pending
queue -> OOM on big buffers), then flush every stale snapshot back-to-back
when init completed (server CPU flood).

The fake `clangd` (written into the harness mock bin dir, prepended to PATH)
delays its `initialize` response by INIT_DELAY seconds. The test waits until
the server has received `initialize`, then types TYPE_CHARS characters inside
that window: every keystroke fires onStateChangeLSP -> LSP_notifyLspFileDidChange
-> the emitter's !is_init_done full-text branch -> the pending queue.

Post-fix, pending didChange notifications are coalesced per document URI: the
TYPE_CHARS queued changes collapse into a single entry (the latest full text),
so the post-handshake flush delivers ONE didChange. Pre-fix, all TYPE_CHARS
arrive back-to-back after the handshake.

Assertions: the server observed >= 1 and <= MAX_DID_CHANGES_ACCEPTABLE
didChange notifications for TYPE_CHARS keystrokes typed during initialization
(the coalescing proof; fails deterministically on BASE with TYPE_CHARS), the
typed text is in the dumped buffer, clean quit (exit 0), and no sanitizer
output in the PTY stream or alwide.log.

The queue CAP (LSP_MAX_PENDING_PACKETS, refuse-new overflow with an "LSP-07"
log marker) is not reachable from this scenario — it needs 64+ distinct queued
packets — and is proven by the C harness analysis/repro/work/lsp07/ instead.
"""
import fcntl
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

# Characters typed during the delayed-init window (one didChange each pre-fix).
TYPE_TEXT = "LSP07ABCDEFGHIJKLMNOPQRST"  # exactly 25 characters
TYPE_CHARS = len(TYPE_TEXT)
# The fake server holds `initialize` for this long: the whole typing burst
# (~0.6 s) must land inside this window, with >= 2 s of margin.
INIT_DELAY = 3.5
# Post-fix exactly 1 coalesced didChange is expected; the small tolerance
# absorbs any startup-time change. BASE delivers TYPE_CHARS (25) -> fails.
MAX_DID_CHANGES_ACCEPTABLE = 4

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_did_change_coalesce.py (LSP-07).
# It delays its `initialize` response by INIT_DELAY seconds so the test can
# type during the window in which the client queues full-text didChange
# notifications, then counts how many didChange notifications actually reach
# it: pre-fix one per keystroke, post-fix one coalesced entry per URI.
import json
import os
import sys
import time

LOG = @@LOG@@
INIT_DELAY = @@INIT_DELAY@@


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
    did_changes = 0
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        log("RECV: " + str(method))
        if method == "initialize":
            # LSP-07 window: while this sleep runs, every keystroke queues a
            # full-text didChange (pre-fix) or supersedes the pending one
            # (post-fix). The keepalive log messages keep the pipe warm: a
            # real server that is silent past the client's 1 s per-read poll
            # timeout gets marked dead mid-init (LSP-02 deadline behavior)
            # and later edits would never be queued at all.
            log("INIT_WAIT_START")
            wait_deadline = time.monotonic() + INIT_DELAY
            while time.monotonic() < wait_deadline:
                send_packet(
                    {
                        "jsonrpc": "2.0",
                        "method": "window/logMessage",
                        "params": {"type": 3, "message": "LSP07 warming up"},
                    }
                )
                time.sleep(0.4)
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
        elif method == "textDocument/didChange":
            did_changes += 1
            log("RECV_DID_CHANGE total=%d" % did_changes)
        elif method == "textDocument/completion":
            # Typing fires completion requests too; empty list keeps them inert.
            send_packet({"jsonrpc": "2.0", "id": pid, "result": []})
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # Other notifications (didOpen, ...): logged only.
    log("SERVER EXIT did_changes=%d" % did_changes)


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
        .replace("@@INIT_DELAY@@", repr(INIT_DELAY))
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


def send_checked(session: AlwideSession, data: bytes, delay: float, what: str):
    if not editor_alive(session):
        raise AssertionError(f"editor died before sending {what}")
    try:
        session.send(data, delay=delay)
    except OSError:
        raise AssertionError(f"editor died while sending {what}")


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, confirming the discard popup if one appears.

    The buffer was edited by typing, so a quit popup is likely. Every send is
    liveness-checked; reaps the child, enforces exit code 0 + no sanitizer
    output in the PTY stream, and returns the parsed --dump-state JSON.
    """
    for _ in range(2):
        if not editor_alive(session):
            break
        try:
            session.send(Keys.CTRL_Q, delay=0.4)
        except OSError:
            break  # editor process gone between the check and the write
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
        import json

        return json.load(f)


class TestLspDidChangeCoalesce(unittest.TestCase):
    def test_pending_did_change_coalesced_during_init(self):
        import sys

        original_content = "int main(void) { return 0; }\n"

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_coalesce.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            target = s.write_file("lsp07_coalesce.c", original_content)
            s.start(args=[target], use_no_lsp=False)

            # Belt-and-braces against a blocking PTY write after a crash.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            # Synchronization point: the server received `initialize` and is
            # now inside its INIT_DELAY sleep; the client's init thread is
            # blocked on the response, so edits made from here on go through
            # the pending-queue path (the LSP-07 trigger).
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "INIT_WAIT_START" in server_log or not editor_alive(s):
                    break
                time.sleep(0.05)
            self.assertIn(
                "INIT_WAIT_START",
                server_log,
                f"fake server never reached the delayed-initialize window (server log: {server_log!r})",
            )
            self.assertTrue(editor_alive(s), "editor died before the typing burst")

            # Type during the delayed-init window (one didChange per character
            # pre-fix; all supersede one pending entry post-fix).
            for ch in TYPE_TEXT:
                send_checked(s, ch.encode("utf-8"), delay=0.02, what=f"the keystroke {ch!r}")

            # Wait for the handshake to complete, then grace for the flush.
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline and editor_alive(s):
                if "SENT_INIT_RESULT" in read_text(server_log_path):
                    break
                time.sleep(0.05)
            time.sleep(1.5)

            self.assertTrue(editor_alive(s), "editor died after the init handshake / flush")

            server_log = read_text(server_log_path)
            did_change_count = server_log.count("RECV_DID_CHANGE")
            self.assertGreaterEqual(
                did_change_count,
                1,
                f"the server never received any didChange for the typed edits "
                f"(post-init synchronization lost?). Server log: {server_log!r}",
            )
            self.assertLessEqual(
                did_change_count,
                MAX_DID_CHANGES_ACCEPTABLE,
                f"LSP-07: pending didChange notifications were NOT coalesced: "
                f"{did_change_count} arrived for {TYPE_CHARS} keystrokes typed during "
                f"initialization (expected <= {MAX_DID_CHANGES_ACCEPTABLE}, one coalesced "
                f"full-text snapshot per URI). Server log: {server_log!r}",
            )

            # Clean quit (discard popup tolerated) and buffer sanity: the typed
            # text really was inserted, so the coalesced snapshot carried it.
            state = quit_discarding(s)
            entry = None
            for f in state.get("files", []):
                if f.get("path", "").endswith("lsp07_coalesce.c"):
                    entry = f
                    break
            self.assertIsNotNone(entry, "lsp07_coalesce.c missing from the dumped state")
            self.assertIn(
                TYPE_TEXT,
                entry["content"],
                f"typed text missing from the buffer (content: {entry['content']!r})",
            )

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
