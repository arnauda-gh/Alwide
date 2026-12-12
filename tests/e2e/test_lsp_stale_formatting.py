"""LSP-04 regression: late formatting responses must never overwrite newer text.

Scenario (the catalog trigger, three phases, one session):

Phase 1 — staleness guard (Ctrl+R + typing during latency):
  Request formatting of a_lsp04.c (Ctrl+R). The fake formatter answers 1.5 s
  later (far beyond any reasonable latency) with a whole-document replacement.
  While the response is in flight, the user types "TYPED_DURING_LATENCY".
  Pre-fix, the response is applied on arrival over the typed text with no
  revision check anywhere (the typed edits are silently discarded — the
  catalog's data-loss path). Post-fix, the per-file edit counter bumped by
  every mutation no longer matches the snapshot taken at request time, so
  receiveFormattingData drops the response ("dropped stale formatting edits")
  and the typed text survives.

Phase 2 — de-duplication (Ctrl+R mashing):
  Switch to b_lsp04.c and press Ctrl+R five times while the first request is
  in flight. Pre-fix, all five requests are sent and five whole-document edit
  sets stack. Post-fix, askFormatting de-duplicates per file: exactly one
  request reaches the server and exactly one edit set is applied.

Phase 3 — Ctrl+S wait timeout (save-before-formatting-lands):
  Switch to c_lsp04.c and press Ctrl+S. The formatter needs 1.5 s, the save
  budget is 200 ms: pre-fix the unformatted buffer is saved and stamped, then
  the late response is applied over whatever the buffer holds by then.
  Post-fix, waitForLspResponse unregisters the pending request context on
  timeout, so the late response hits the orphan-drop path (LSP-01) instead:
  the saved state stays consistent with the buffer and the dump proves the
  late edit never landed.

Assertions: typed text intact / no stale marker in a's buffer (phase 1),
b's buffer holds exactly one formatted edit set (phase 2), c's buffer and
disk content are the pre-save state with the file no longer edited (phase 3),
the server saw exactly 3 formatting requests (1 + 1 + 1, not 1 + 5 + 1), the
three LSP-04 drop markers are in alwide.log, clean quit (exit 0), and no
sanitizer output.

On BASE phase 1 already fails deterministically: the stale whole-document
edit lands in a_lsp04.c and overwrites the typed text (the dump carries the
evidence), and the request-count / drop-marker assertions fail with it.
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

# The text a slow formatter puts in its whole-document replacement edit.
EVIL_STALE_TEXT = "ALWIDE_LSP04_EVIL_STALE\n"  # phase 1 target (a_lsp04.c)
FORMAT_ONCE_TEXT = "ALWIDE_LSP04_FORMAT_ONCE\n"  # phase 2 target (b_lsp04.c)
LATE_EVIL_TEXT = "ALWIDE_LSP04_LATE_EVIL\n"  # phase 3 target (c_lsp04.c)
TYPED_MARKER = "TYPED_DURING_LATENCY"

# Drop markers the fixed client logs (stderr -> alwide.log in debug builds).
STALE_DROP_MARKER = "dropped stale formatting edits"
TIMEOUT_DROP_MARKER = "pending formatting request context(s)"
ORPHAN_DROP_MARKER = "dropped orphan response"  # LSP-01 path, composed here

CTRL_R = b"\x12"  # format trigger (askFormatting, editor_input.c)
CTRL_S = Keys.CTRL_S  # save trigger (formatting wait + save)
# Ctrl+Shift+Up (H_KEY_CTRL_MAJ_UP): next file tab (same encoding as LSP-03).
TAB_NEXT = b"\x1b[1;6A"
FORMAT_DELAY = 1.5  # server-side delay: far beyond the 200 ms Ctrl+S budget

A_CONTENT = "ORIGINAL_LINE\n"
B_CONTENT = "B_ORIGINAL_LINE\n"
C_CONTENT = "C_ORIGINAL_LINE\n"

# Whole-document replacement edit (same shape as the catalog repro / LSP-03).
def whole_doc_edit(new_text):
    return {
        "range": {"start": {"line": 0, "character": 0}, "end": {"line": 1000, "character": 1000}},
        "newText": new_text,
    }


FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_stale_formatting.py (LSP-04 dynamic
# proof).
# - initialize: normal response (the handshake must complete).
# - textDocument/completion: empty result (the test types characters, which
#   fire completion requests; they must not interfere or crash).
# - textDocument/formatting: logs the requested URI, sleeps FORMAT_DELAY
#   seconds (slow formatter), then answers with a whole-document replacement
#   edit whose text depends on the target file:
#     a_lsp04.c -> EVIL_STALE_TEXT (phase 1: stale overwrite attempt)
#     b_lsp04.c -> FORMAT_ONCE_TEXT (phase 2: the one edit set that may apply)
#     c_lsp04.c -> LATE_EVIL_TEXT (phase 3: lands after the Ctrl+S timeout)
# Pre-fix every response is applied on arrival over whatever the buffer holds
# (typed edits lost, stacked edit sets, post-save overwrite); post-fix stale
# responses are dropped, repeated Ctrl+R is de-duplicated, and the response
# that lands after the Ctrl+S wait timeout is dropped as an orphan.
import json
import os
import sys
import time

LOG = @@LOG@@
FORMAT_DELAY = @@FORMAT_DELAY@@
RESPONSE_TEXT_BY_SUFFIX = {
    "a_lsp04.c": @@EVIL_STALE_TEXT@@,
    "b_lsp04.c": @@FORMAT_ONCE_TEXT@@,
    "c_lsp04.c": @@LATE_EVIL_TEXT@@,
}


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


def response_text_for(uri):
    for suffix, text in RESPONSE_TEXT_BY_SUFFIX.items():
        if uri and uri.endswith(suffix):
            return text
    return @@EVIL_STALE_TEXT@@


def main():
    log("SERVER START pid=%d" % os.getpid())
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
        elif method == "textDocument/completion":
            send_packet({"jsonrpc": "2.0", "id": pid, "result": []})
        elif method == "textDocument/formatting":
            uri = (pkt.get("params") or {}).get("textDocument", {}).get("uri")
            log("FORMAT_REQUEST_URI: %s" % uri)
            time.sleep(FORMAT_DELAY)
            send_packet(
                {"jsonrpc": "2.0", "id": pid, "result": [whole_doc_edit_placeholder]}
            )
            log("FORMAT_RESPONSE_SENT id=%s uri=%s" % (pid, uri))
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # notifications (didOpen, didChange, ...): logged only
    log("SERVER EXIT")


def whole_doc_edit(new_text):
    return {
        "range": {"start": {"line": 0, "character": 0}, "end": {"line": 1000, "character": 1000}},
        "newText": new_text,
    }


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
        .replace("@@EVIL_STALE_TEXT@@", repr(EVIL_STALE_TEXT))
        .replace("@@FORMAT_ONCE_TEXT@@", repr(FORMAT_ONCE_TEXT))
        .replace("@@LATE_EVIL_TEXT@@", repr(LATE_EVIL_TEXT))
        .replace("@@FORMAT_DELAY@@", repr(FORMAT_DELAY))
        .replace("whole_doc_edit_placeholder", "whole_doc_edit(response_text_for(uri))")
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Once the child is dead, writing to the PTY master can block forever
    (LSP-01 hazard note), so liveness must be checked before every send
    instead of relying on the write itself to fail.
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


def send_checked(session: AlwideSession, data: bytes, delay: float = 0.05, what: str = "input"):
    if not editor_alive(session):
        raise AssertionError(f"editor died before sending {what}")
    try:
        session.send(data, delay=delay)
    except OSError:
        raise AssertionError(f"editor died while sending {what}")


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, confirming the discard popup if one appears.

    Tolerates both worlds: fixed build (a_lsp04.c edited by typing -> popup;
    c_lsp04.c saved and untouched afterwards) and BASE (several files marked
    edited by the stale applications). Every send is liveness-checked and the
    PTY master is O_NONBLOCK. Reaps the child, enforces exit code 0 + no
    sanitizer output in the PTY stream, and returns the parsed --dump-state
    JSON.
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
        return json.load(f)


def file_entry(state: dict, suffix: str):
    for f in state.get("files", []):
        if f.get("path", "").endswith(suffix):
            return f
    return None


def response_sent_for(server_log: str, suffix: str) -> bool:
    """True once the fake server logged a formatting RESPONSE for that file."""
    return any(
        line.startswith("FORMAT_RESPONSE_SENT") and suffix in line for line in server_log.splitlines()
    )


class TestLspStaleFormatting(unittest.TestCase):
    def test_stale_formatting_discarded_and_deduped(self):
        import sys

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_stale.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path))
            os.chmod(server_path, 0o755)

            a_path = s.write_file("a_lsp04.c", A_CONTENT)
            b_path = s.write_file("b_lsp04.c", B_CONTENT)
            c_path = s.write_file("c_lsp04.c", C_CONTENT)
            s.start(args=[a_path, b_path, c_path], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: if the editor dies
            # between a liveness check and the actual write, a non-blocking
            # PTY master raises BlockingIOError instead of hanging the test.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) Handshake: initialize response processed, all three tabs
            #    opened (didOpen x3), `initialized` sent — the client marks
            #    the server ready right after sending `initialized`.
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if '"initialized"' in server_log and server_log.count("textDocument/didOpen") >= 3:
                    break
                time.sleep(0.05)
            self.assertIn(
                '"initialized"',
                server_log,
                "fake LSP server never completed the initialize handshake "
                f"(server log: {server_log!r})",
            )
            self.assertGreaterEqual(
                server_log.count("textDocument/didOpen"),
                3,
                f"the three file tabs were never opened on the server (server log: {server_log!r})",
            )
            time.sleep(0.15)  # grace: let the client flip is_init_done

            # 2) Phase 1 — staleness guard: Ctrl+R on a_lsp04.c (the active
            #    file), then TYPE while the slow response is in flight. The
            #    fake formatter answers 1.5 s later with a whole-document
            #    replacement; post-fix the response must be discarded because
            #    the buffer changed after the request.
            send_checked(s, CTRL_R, what="the phase-1 Ctrl+R")
            send_checked(s, TYPED_MARKER.encode("utf-8"), delay=0.3, what="the latency typing")

            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                server_log = read_text(server_log_path)
                if response_sent_for(server_log, "a_lsp04.c"):
                    break
                time.sleep(0.05)
            # The fixed client drops the stale response (marker in the log);
            # on BASE this marker never appears and the content assertions
            # below fail with the overwrite evidence.
            deadline = time.monotonic() + 10.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                editor_log = read_text(editor_log_path)
                if STALE_DROP_MARKER in editor_log:
                    break
                time.sleep(0.05)
            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land
            editor_log = read_text(editor_log_path)
            time.sleep(0.25)  # grace: let queued completions/didChange drain

            # 3) Phase 2 — de-duplication: switch to b_lsp04.c and mash
            #    Ctrl+R five times while the first request is in flight.
            send_checked(s, TAB_NEXT, what="the tab switch to b_lsp04.c")
            time.sleep(0.15)  # grace: let the tab switch settle
            for _ in range(5):
                send_checked(s, CTRL_R, delay=0.02, what="a phase-2 Ctrl+R mash")
            server_log = read_text(server_log_path)
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                server_log = read_text(server_log_path)
                if response_sent_for(server_log, "b_lsp04.c"):
                    break
                time.sleep(0.05)
            time.sleep(0.4)  # grace: let the one edit set be applied

            # 4) Phase 3 — Ctrl+S wait timeout: switch to c_lsp04.c and save.
            #    The formatter needs 1.5 s, the wait budget is 200 ms: the
            #    fixed client unregisters the pending request context on
            #    timeout, so the late response is dropped as an orphan and
            #    the saved state stays consistent. Pre-fix the late response
            #    is applied over the saved buffer.
            send_checked(s, TAB_NEXT, what="the tab switch to c_lsp04.c")
            time.sleep(0.15)
            send_checked(s, CTRL_S, what="the phase-3 Ctrl+S")
            time.sleep(0.5)  # 200 ms wait budget + the save itself
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                server_log = read_text(server_log_path)
                if response_sent_for(server_log, "c_lsp04.c"):
                    break
                time.sleep(0.05)
            # Both fixed-build markers must show up: the timeout drop and the
            # orphan drop it composes with (LSP-01). On BASE neither appears.
            deadline = time.monotonic() + 10.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                editor_log = read_text(editor_log_path)
                if TIMEOUT_DROP_MARKER in editor_log and ORPHAN_DROP_MARKER in editor_log:
                    break
                time.sleep(0.05)
            if not editor_alive(s):
                time.sleep(0.2)
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)
            time.sleep(0.25)  # grace: let any late dispatch land before quitting

            # 5) Quit (discard popup tolerated) and read the in-memory dump.
            state = quit_discarding(s)

            # 6) Phase 1 evidence: the typed text survived; the stale
            #    whole-document edit never landed. On BASE this is the
            #    catalog's data-loss proof (a_lsp04.c == EVIL_STALE_TEXT).
            a_file = file_entry(state, "a_lsp04.c")
            self.assertIsNotNone(a_file, "a_lsp04.c missing from the dumped state")
            self.assertIn(
                TYPED_MARKER,
                a_file["content"],
                "LSP-04 data loss: the typed text typed during the formatting "
                f"latency was overwritten (a_lsp04.c content: {a_file['content']!r})",
            )
            self.assertNotIn(
                EVIL_STALE_TEXT.rstrip("\n"),
                a_file["content"],
                f"LSP-04 stale formatting overwrite: the stale whole-document edit "
                f"landed in a_lsp04.c (content: {a_file['content']!r})",
            )

            # 7) Phase 2 evidence: exactly one formatted edit set in b's
            #    buffer (the mashing was de-duplicated client-side).
            b_file = file_entry(state, "b_lsp04.c")
            self.assertIsNotNone(b_file, "b_lsp04.c missing from the dumped state")
            self.assertEqual(
                b_file["content"],
                FORMAT_ONCE_TEXT,
                "LSP-04 de-duplication: expected exactly one formatting edit "
                f"set applied to b_lsp04.c (got {b_file['content']!r})",
            )

            # 8) Phase 3 evidence: c's buffer is the pre-save state (the late
            #    response was dropped, not applied) and the file is not
            #    marked edited after the successful save.
            c_file = file_entry(state, "c_lsp04.c")
            self.assertIsNotNone(c_file, "c_lsp04.c missing from the dumped state")
            self.assertEqual(
                c_file["content"],
                C_CONTENT,
                "LSP-04 Ctrl+S timeout: the late formatting response was applied "
                f"over the saved buffer (c_lsp04.c content: {c_file['content']!r})",
            )
            self.assertFalse(
                c_file["edited"],
                "LSP-04 Ctrl+S timeout: c_lsp04.c is marked edited after the save "
                "(a late formatting response touched it)",
            )

            # 9) De-duplication proof from the server side: exactly three
            #    formatting requests reached the server (phase 1: 1, phase 2:
            #    1 despite the five presses, phase 3: 1). On BASE the mashing
            #    stacks five requests (7 total).
            format_uris = [l for l in server_log.splitlines() if l.startswith("FORMAT_REQUEST_URI")]
            self.assertEqual(
                len(format_uris),
                3,
                f"LSP-04 de-duplication: expected 3 formatting requests total, "
                f"got {len(format_uris)}: {format_uris!r}",
            )
            b_requests = [l for l in format_uris if "b_lsp04.c" in l]
            self.assertEqual(
                len(b_requests),
                1,
                f"LSP-04 de-duplication: the five Ctrl+R presses stacked "
                f"{len(b_requests)} requests for b_lsp04.c: {b_requests!r}",
            )

            # 10) The fixed client logged all three LSP-04 drops: the stale
            #     response (phase 1), the timeout context drop (phase 3) and
            #     the orphan drop it composes with (phase 3).
            self.assertIn(
                STALE_DROP_MARKER,
                editor_log,
                "the stale formatting response was never dropped (LSP-04 phase 1); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                TIMEOUT_DROP_MARKER,
                editor_log,
                "the pending formatting context was never dropped on the Ctrl+S "
                f"wait timeout (LSP-04 phase 3); editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                ORPHAN_DROP_MARKER,
                editor_log,
                "the late response after the timed-out save never hit the "
                f"orphan-drop path (LSP-04 phase 3); editor log tail: {editor_log[-2000:]!r}",
            )

            # 11) Disk evidence: the phase-3 save wrote the pre-response
            #     state of c_lsp04.c, and nothing else touched the disk.
            self.assertEqual(
                s.read_file("c_lsp04.c"),
                C_CONTENT,
                "the disk content of c_lsp04.c diverged from the saved state",
            )
            self.assertEqual(s.read_file("a_lsp04.c"), A_CONTENT, "a_lsp04.c was unexpectedly saved")
            self.assertEqual(s.read_file("b_lsp04.c"), B_CONTENT, "b_lsp04.c was unexpectedly saved")

            # 12) ASAN gate: debug builds redirect the editor's stderr (and
            #     therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()