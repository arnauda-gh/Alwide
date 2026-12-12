"""LSP-01 regression: orphan/duplicate server responses are dropped gracefully.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) completes the initialize handshake, then — right after `initialized` —
sends a RESPONSE packet whose id matches NO pending request (id 999999; real
request ids start at 1 and increment one at a time):

  {"jsonrpc": "2.0", "id": 999999, "result": null}

That is the orphan-response shape a misbehaving server produces (a late
duplicate answer to an already-consumed request id lands on the exact same
path): `LSP_popResponseContext` finds no matching request context.

Pre-fix, `responseDispatcher` asserted on that failure (debug/ASAN build:
SIGABRT — one bogus packet kills the editor), and in release builds it kept
dispatching through a stack-garbage `LSP_ResponseContext` (strcmp over
uninitialized bytes: segfault or misroute).

Post-fix the context is zero-initialized and the orphan is dropped gracefully
with a DEBUG log line ("dropped orphan response") BEFORE any dispatch on it.
The test proves liveness by having the server send a `window/logMessage`
notification carrying a unique marker right AFTER the orphan: the dispatch
loop must survive the drop and still process it (marker in the editor log),
the editor must quit cleanly with exit code 0, and no sanitizer output may
appear. Pre-fix (debug) the editor aborts on the orphan, so neither the drop
marker nor the logMessage marker ever shows up.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

MARKER = "ALWIDE_LSP01_ORPHAN_SURVIVED_7qz2"
DROP_MARKER = "dropped orphan response"
ORPHAN_ID = 999999

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_orphan_response.py (LSP-01 dynamic
# proof).
# - initialize: normal response (the handshake must complete).
# - initialized: inject an orphan response (an id no request ever used), then
#   a valid window/logMessage notification carrying the test marker.
# Pre-fix the client debug build aborts on the orphan (assert on the failed
# response-context pop); post-fix it drops the orphan and lives.
import json
import os
import sys
import time

LOG = @@LOG@@
MARKER = @@MARKER@@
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
                }
            )
        elif method == "initialized" and not injected:
            # LSP-01 trigger: a response with an id no request ever used —
            # LSP_popResponseContext finds no matching request context.
            send_packet({"jsonrpc": "2.0", "id": ORPHAN_ID, "result": None})
            # Valid packet right after the orphan: if the orphan is dropped
            # gracefully, the dispatch loop survives and must still process
            # this one (its marker proves liveness).
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "window/logMessage",
                    "params": {"type": 3, "message": MARKER},
                }
            )
            injected = True
            log("INJECTED ORPHAN response id=%d + logMessage" % ORPHAN_ID)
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


def build_fake_server(python_exe: str, log_path: str, marker: str, orphan_id: int) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(marker))
        .replace("@@ORPHAN_ID@@", repr(orphan_id))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Pre-fix, the debug build SIGABRTs on the orphan response; once the child
    is dead, writing to the PTY master can block forever (observed), so
    liveness must be checked before every send instead of relying on the
    write itself to fail.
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


class TestLspOrphanResponse(unittest.TestCase):
    def test_orphan_response_is_dropped_and_editor_stays_alive(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_orphan.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER, ORPHAN_ID))
            os.chmod(server_path, 0o755)

            target = s.write_file("orphan.c", "int main(void) { return 0; }\n")
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: if the editor dies
            # between the liveness check below and the actual write, a
            # non-blocking PTY master raises BlockingIOError instead of
            # hanging the test forever.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            # 1) The handshake must complete and the orphan response must be
            #    injected right after `initialized`.
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if "INJECTED ORPHAN" in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                "INJECTED ORPHAN",
                server_log,
                "fake LSP server never completed the handshake / injected the "
                f"orphan response (server log: {server_log!r})",
            )

            # 2) The orphan must be dropped GRACEFULLY (release-path safety):
            #    the drop is logged to stderr (debug builds redirect it to
            #    alwide.log) and the dispatch loop keeps running — proven by
            #    the logMessage marker sent right AFTER the orphan showing up
            #    in the editor log. Pre-fix (debug build) the editor aborted
            #    on the orphan response here, so neither marker ever appears.
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")
            deadline = time.monotonic() + 15.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break  # editor died on the orphan response (pre-fix abort)
                try:
                    s.send(Keys.RIGHT, delay=0.15)
                except OSError:
                    break  # editor process gone (e.g. abort on the orphan)
                editor_log = read_text(editor_log_path)
                if DROP_MARKER in editor_log and MARKER in editor_log:
                    break
            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)

            self.assertIn(
                DROP_MARKER,
                editor_log,
                "the orphan response was never dropped gracefully (LSP-01); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                MARKER,
                editor_log,
                "the dispatch loop died on the orphan response: the logMessage "
                "sent right after it was never processed (LSP-01)",
            )

            # 3) Clean quit: the editor is still alive, exits 0, and the file
            #    is untouched (cursor keys only).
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