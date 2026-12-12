"""TM-01 regression: a wrapped signature label is clipped at the popup bottom,
the render path stays alive, and the popup actually renders.

A fake `clangd` (harness mock bin dir, prepended to PATH) answers
`textDocument/signatureHelp` (triggered by typing '(' in a C file) with a
single-line ~3 KB signature label whose '(' sits at offset 1, plus a short
documentation. The label wraps to ~80 rows at the popup width, far beyond the
popup's ~10 rows.

The label is printed through printToWindow, which pre-fix mapped the
max_line_number == 0 sentinel to INT_MAX and never checked wmove's return:
once the soft-wrap rows passed the window bottom, wmove failed SILENTLY, the
cursor stayed stuck, and ncurses kept writing the (server-controlled) string
at the stuck cursor until the string ended — an unbounded render pass that
overwrote the popup's bottom-right corner cell.

MECHANISM NOTE (honest discrimination scope): on this machine's ncurses 6.6
the stuck-cursor writes do NOT overflow the window buffer — ncurses clips the
cursor at the bottom-right corner of a non-scrolling window (verified with a
headless C probe feeding 3000 chars into a 15x60 window: all 900 cells in
bounds, ASAN clean, post-call cursor pinned at the corner). The catalog's
heap-overflow extent is therefore NOT reproducible end-to-end here, and this
test is a SURVIVAL + RENDER-COVERAGE regression guard, not a crash gate. The
semantic discriminator (max <= 0 prints nothing, true-count clip,
wmove-failure abort) lives in tests/c/test_tm01_print_bounds.c, which fails
pre-fix and passes post-fix; see analysis/fixlog/REVIEW-TM-E1.md.

This test guards: the popup opens at all on a narrow terminal (the label's
'(' at offset 1 keeps popup_x >= -2 so the popup's newwin begx stays
on-screen), the label render path executes (PTY stream carries the label's
'x' run), the dispatch loop survives it (logMessage liveness marker), the
editor quits cleanly with exit code 0, and no sanitizer output appears.

Note: popup HEIGHT geometry (sizing the popup from content measured at the
FINAL clamped width so the label is not clipped in the first place, and the
newwin negative-begx rejection that silently drops the popup when the paren
anchor sits far left) is TM-18 / cluster E5's scope.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession

MARKER = "ALWIDE_TM01_SIG_SPILL_SURVIVED_q7x4"

# Single-line label, no '\n': ~3000 chars -> wraps to ~80 rows at the clamped
# popup width (narrow terminal), far beyond the popup's few rows. The '(' sits
# at offset 1 so popup_x = paren_screen_x - 2 >= -2 and the popup's newwin
# begx stays on-screen (a far-left '(' makes begx negative and ncurses 6.6
# silently drops the popup — TM-18/E5 geometry, not this test's subject).
# Stays under the 4091-char client copy cap (LSP-11/batch A) so this isolates
# TM-01.
_LABEL_EXPR = "'f(' + 'x' * 2996 + ')'"
_DOC_EXPR = "'TM01DOC' + 'y' * 200"

_FAKE_SERVER_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_tm01_signature_popup_spill.py (TM-01).
# - initialize: normal response (the handshake must complete).
# - textDocument/signatureHelp: a result with a ~3 KB SINGLE-LINE label and a
#   documentation (the no-highlight printToWindow(max=0) trigger path plus the
#   docs path whose remaining-row count goes negative when the label fills the
#   popup). Followed by a window/logMessage notification carrying the test
#   marker as a liveness proof that the popup render survived.
import json
import os
import sys

LOG = @@LOG@@
MARKER = @@MARKER@@

LABEL = @@LABEL@@
DOC = @@DOC@@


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
    injected = 0
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        log("RECV: " + json.dumps(pkt)[:200])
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
        elif method == "textDocument/signatureHelp":
            # TM-01 trigger: single-line oversized label + docs, no parameters
            # -> gui_printSignatureHelpPopup takes the no-highlight path and
            # calls printToWindow with max_line_number == 0 (pre-fix INT_MAX).
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {
                        "activeSignature": 0,
                        "activeParameter": 0,
                        "signatures": [{"label": LABEL, "documentation": DOC}],
                    },
                }
            )
            # Liveness proof: sent right AFTER the trigger response — if the
            # popup render survived the wrapped label, the marker reaches the
            # editor.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "method": "window/logMessage",
                    "params": {"type": 3, "message": MARKER},
                }
            )
            injected += 1
            log("INJECTED SIGNATURE HELP WRAPPED LABEL (count=%d)" % injected)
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


def build_fake_server(python_exe: str, log_path: str, marker: str) -> str:
    return (
        _FAKE_SERVER_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(marker))
        .replace("@@LABEL@@", _LABEL_EXPR)
        .replace("@@DOC@@", _DOC_EXPR)
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    If the editor dies, writing to the PTY master can block forever
    (observed on this machine), so liveness must be checked before every send
    instead of relying on the write itself to fail (LSP-01 hazard note).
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


class TestTm01SignaturePopupSpill(unittest.TestCase):
    def test_wrapped_signature_label_is_clipped_not_spilled(self):
        import sys

        # NARROW terminal: the popup is clamped to a few rows while the
        # single-line label wraps to ~80 rows — the TM-01 spill geometry.
        with AlwideSession(rows=12, cols=40) as s:
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_tm01.log")
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER))
            os.chmod(server_path, 0o755)

            target = s.write_file("tm01.c", "int main(void) {\n  return 0;\n}\n")
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: if the editor dies
            # between the liveness check below and the actual write, a
            # non-blocking PTY master raises BlockingIOError instead of
            # hanging the test forever.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) The handshake must complete (the client sends `initialized`
            #    only after receiving the initialize response).
            deadline = time.monotonic() + 15.0
            server_log = ""
            while time.monotonic() < deadline:
                server_log = read_text(server_log_path)
                if '"initialized"' in server_log:
                    break
                time.sleep(0.05)
            self.assertIn(
                '"initialized"',
                server_log,
                "fake LSP server never completed the initialize handshake "
                f"(server log: {server_log!r})",
            )

            # 2) Typing '(' asks for signature help; the fake server answers
            #    with the single-line oversized label plus the MARKER
            #    logMessage. The guard is survival + liveness + render
            #    coverage + no sanitizer output (see the module docstring for
            #    why this is not a crash gate on ncurses 6.6).
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break  # editor died rendering the wrapped label
                try:
                    s.type_text("f(", delay=0.2)
                except OSError:
                    break  # editor process gone
                server_log = read_text(server_log_path)
                editor_log = read_text(editor_log_path)
                if "INJECTED SIGNATURE HELP WRAPPED LABEL" in server_log and MARKER in editor_log:
                    break
                time.sleep(0.1)

            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)

            # 3) The trigger must have fired and the response injected (the
            #    server injects independently of the editor's fate).
            self.assertIn(
                "INJECTED SIGNATURE HELP WRAPPED LABEL",
                server_log,
                "signatureHelp with the wrapped label never injected "
                f"(server log: {server_log!r})",
            )

            # 4) The popup render survived: the logMessage sent right AFTER
            #    the signatureHelp response was still processed.
            self.assertIn(
                MARKER,
                editor_log,
                "the editor died rendering the wrapped signature label "
                "(TM-01 stuck-cursor spill past the popup bottom); editor "
                f"log tail: {editor_log[-2000:]!r}",
            )
            self.assertTrue(editor_alive(s), "editor died processing the wrapped signatureHelp")

            # 4b) Render coverage: let any pending redraw land, then require
            #    the PTY stream to carry a run of the label's 'x' chars —
            #    proof the popup was drawn and printToWindow executed. This
            #    fails if the popup geometry regresses and newwin silently
            #    drops the popup (which is how the narrow-terminal shape
            #    initially hid this path; TM-18/E5 owns the geometry).
            s._drain_pty(1.0)
            pty_text = bytes(s.pty_output).decode("utf-8", "replace")
            longest_x_run = 0
            run = 0
            for c in pty_text:
                if c == "x":
                    run += 1
                    longest_x_run = max(longest_x_run, run)
                else:
                    run = 0
            self.assertGreaterEqual(
                longest_x_run,
                8,
                "the signature popup never rendered the wrapped label "
                f"(longest x-run in PTY stream: {longest_x_run}); popup "
                "geometry regression? (TM-18/E5)",
            )

            # 5) Clean quit: the editor is still alive and exits 0 (the harness
            #    also scans the PTY output for sanitizer markers). The buffer
            #    carries the typed "f(", so the unsaved-changes popup appears
            #    and the second CTRL_Q confirms quit-without-saving.
            s.quit(save=False, expect_quit_popup=True)

            # 6) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()