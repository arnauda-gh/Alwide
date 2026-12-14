"""LSP-12 regression: completion items using the mainstream top-level "detail"
field (gopls/rust-analyzer/pyright style) must parse and render safely.

A fake `clangd` (placed in the harness mock bin dir, which is prepended to
PATH) completes the initialize handshake, then answers every
`textDocument/completion` with a CompletionList whose items use the shapes
mainstream servers actually emit:

  1. top-level "detail" WITHOUT any "labelDetails" sub-object (gopls /
     rust-analyzer / pyright item details);
  2. top-level "detail" PLUS a "labelDetails.description" longer than 200
     chars (the char[MESSAGE_LENGTH] field that pre-fix was copied with
     METHOD_MAX_LENGTH = 200, gratuitously truncating it).

Pre-fix, the second "fill if present detail" block re-queried the
`labelDetails` sub-object (or NULL) instead of the item ROOT object, so the
top-level "detail" was silently dropped, and long descriptions truncated at
199 chars. The parse-level discrimination proof for that behavior lives in the
gitignored scratch harness `analysis/repro/work/lsp12/repro_lsp12.c`
(BASE: detail empty / description truncated at 199 -> exit 1; fixed: both
parse fully -> exit 0).

NOTE ON SCOPE OF THIS COMMITTED TEST (per the fix gate): the completion popup
renders item LABELS only (pow.c prints `item.label`; `detail`/`description`
are parsed into the item struct but not painted anywhere), so the detail text
itself is NOT observable in the PTY stream. This test is therefore a
SURVIVAL + NO-SANITIZER guard: it proves the gopls-style completion response
is parsed end-to-end (receiveCompletionData runs, the popup renders the item
labels, a window/logMessage sent right after the response is still processed),
the editor quits cleanly with exit code 0, the document stays untouched, and
no sanitizer output appears. The BASE-vs-fix discrimination evidence is the
scratch C harness (5a) noted above.
"""
import fcntl
import os
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

MARKER = "ALWIDE_LSP12_DETAIL_SURVIVED_9k2m"
# Liveness/processing evidence: the debug build logs every parsed completion
# round to stderr (-> alwide.log).
PREFIX_LOG_MARKER = "DEBUG Completion: Prefix identified"

# Labels rendered by the completion popup (the only item field the UI paints).
LABEL_TOP = "lsp12_top_detail_probe"
LABEL_LD = "lsp12_ld_desc_probe"

# gopls-style item 1: top-level "detail", NO labelDetails at all.
ITEM_TOP_LEVEL_DETAIL = {
    "label": LABEL_TOP,
    "kind": 3,
    "detail": "func(ctx context.Context, s string) error",
}

# gopls-style item 2: top-level "detail" + a long labelDetails.description.
# 262 chars: far beyond the pre-fix METHOD_MAX_LENGTH (200) copy bound.
LONG_DESCRIPTION = "LSP12_" + ("d" * 251) + "_TAIL"  # len == 262 > 200
ITEM_LONG_DESCRIPTION = {
    "label": LABEL_LD,
    "kind": 2,
    "detail": "type lsp12_struct",
    "labelDetails": {"description": LONG_DESCRIPTION},
}

assert len(LONG_DESCRIPTION) > 200, "test invariant: description must exceed 200 chars"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_completion_detail.py (LSP-12).
# - initialize: normal response (the handshake must complete).
# - textDocument/completion: CompletionList with gopls-style items:
#   a top-level "detail" without labelDetails, and a top-level "detail"
#   plus a >200-char labelDetails.description; followed (first round only)
#   by a window/logMessage MARKER notification sent right AFTER the response,
#   proving the dispatch loop survived the completion parse.
import json
import os
import sys

LOG = @@LOG@@
MARKER = @@MARKER@@
ITEMS = @@ITEMS@@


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
    completions = 0
    marker_done = False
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
            # LSP-12 trigger: mainstream top-level "detail" (+ long
            # labelDetails.description), no malformed fields.
            send_packet(
                {
                    "jsonrpc": "2.0",
                    "id": pid,
                    "result": {"isIncomplete": False, "items": ITEMS},
                }
            )
            completions += 1
            log("INJECTED COMPLETION DETAIL (count=%d)" % completions)
            if not marker_done:
                # Liveness proof sent right AFTER the completion response: if
                # the response parsing killed the dispatch loop, this never
                # reaches the client.
                send_packet(
                    {
                        "jsonrpc": "2.0",
                        "method": "window/logMessage",
                        "params": {"type": 3, "message": MARKER},
                    }
                )
                marker_done = True
                log("INJECTED LOGMESSAGE MARKER")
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


def build_fake_server(python_exe: str, log_path: str, marker: str, items: list) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MARKER@@", repr(marker))
        .replace("@@ITEMS@@", repr(items))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Once the child is dead, writing to the PTY master can block forever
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


class TestLspCompletionDetail(unittest.TestCase):
    def test_top_level_detail_completion_survives_and_renders(self):
        import sys

        original_content = "int main(void) { return 0; }\n"

        with AlwideSession() as s:
            # The C language maps to the `clangd` exe; the harness prepends
            # its mock bin dir to PATH, so the fake server wins over any real
            # clangd installation.
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_completion_detail.log")
            items = [ITEM_TOP_LEVEL_DETAIL, ITEM_LONG_DESCRIPTION]
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, MARKER, items))
            os.chmod(server_path, 0o755)

            target = s.write_file("completiondetail.c", original_content)
            s.start(args=[target], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

            # Belt-and-braces against a blocking write: a non-blocking PTY
            # master raises BlockingIOError instead of hanging the test forever
            # if the editor dies between the liveness check and the write.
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

            # 2) Phase A — completion: every RIGHT re-asks completion; the
            #    fake server answers with gopls-style top-level "detail" items
            #    (LSP-12 payload shape).
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                try:
                    s.send(Keys.RIGHT, delay=0.15)
                except OSError:
                    break  # editor process gone
                server_log = read_text(server_log_path)
                if "INJECTED COMPLETION DETAIL" in server_log:
                    break

            # 3) Phase B — repeated rounds: more RIGHT presses, each one
            #    re-requests completion and re-parses/re-renders the same
            #    gopls-style payload (exercises the parser repeatedly).
            for _ in range(2):
                if not editor_alive(s):
                    break
                try:
                    s.send(Keys.RIGHT, delay=0.15)
                except OSError:
                    break

            if not editor_alive(s):
                time.sleep(0.2)  # grace: let the dying process's stderr land in the log
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)
            pty_text = bytes(s.pty_output).decode("utf-8", "replace")

            # 4) The completion trigger must have fired (the server injects
            #    independently of the editor's fate).
            self.assertIn(
                "INJECTED COMPLETION DETAIL",
                server_log,
                "completion with top-level detail never injected "
                f"(server log: {server_log!r})",
            )

            # 5) The editor must still be alive and the dispatch loop must
            #    have survived the response: the logMessage sent right AFTER
            #    the completion response was still processed, and
            #    receiveCompletionData ran to completion (prefix marker).
            self.assertTrue(
                editor_alive(s),
                "editor died on a gopls-style completion response (LSP-12); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                MARKER,
                editor_log,
                "the dispatch loop died on the completion response: the "
                "logMessage sent right after it was never processed (LSP-12); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                PREFIX_LOG_MARKER,
                editor_log,
                "receiveCompletionData never ran on the completion response; "
                f"editor log tail: {editor_log[-2000:]!r}",
            )

            # 6) The popup rendered the items: both labels (the only item
            #    field the UI paints) appear in the PTY stream. The detail
            #    text itself is not rendered anywhere (documented scope note
            #    above), so the parse-level discrimination proof is the
            #    scratch harness analysis/repro/work/lsp12/repro_lsp12.c.
            self.assertIn(
                LABEL_TOP,
                pty_text,
                "the completion popup never rendered the top-level-detail item "
                f"label; PTY tail: {pty_text[-2000:]!r}",
            )
            self.assertIn(
                LABEL_LD,
                pty_text,
                "the completion popup never rendered the long-description item "
                f"label; PTY tail: {pty_text[-2000:]!r}",
            )

            # 7) Clean quit: exit 0, state dumped, document untouched.
            state = s.quit(save=False, expect_quit_popup=False)
            self.assertEqual(state["files"][0]["content"], original_content)

            # 8) ASAN gate: debug builds redirect the editor's stderr (and
            #    therefore any sanitizer report) into alwide.log. (The harness
            #    quit() additionally scans the PTY stream.)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
