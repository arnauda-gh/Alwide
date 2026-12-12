"""LSP-14 regression: closing a file must send textDocument/didClose.

Catalog trigger: close an LSP-enabled buffer (Ctrl+W) and reopen it.

Pre-fix, `closeFile` never notified the LSP server: only the language popup
sent a didClose (on language change). Servers kept closed documents open
forever (server-side leak), kept publishing diagnostics for dead buffers,
and saw version regressions on reopen (didOpen was hardcoded to version 1
while didChange had already moved the shared `global_version` counter up).

Post-fix:
  - every closeFile call site (Ctrl+W in editor_input.c, the explorer
    delete sync in few_action_popup.c) calls the new non-recovering helper
    `LSP_notifyLspFileDidCloseForBuffer`, which sends didClose with the
    buffer's URI to the buffer's language server;
  - untitled buffers (LSP-18: never engaged LSP) and dead/capped servers
    (LSP-08) no-op safely — no didClose, no respawn;
  - didOpen versions come from the shared monotonic counter
    (`global_version++` in lsp_client.c), so a reopen never regresses
    below a version the server already saw for that URI.

Test 1 (the catalog trigger): two .c buffers; edit the current one
(didChange bumps versions), close it with Ctrl+W -> the fake server sees
exactly one didClose for that URI (and none for the still-open buffer).
Reopen the closed file through the file explorer -> didOpen again, with a
version strictly greater than every version previously sent for that URI.
On BASE this FAILS: no didClose is ever sent, and the reopen didOpen would
carry version 1 (a regression).

Test 2 (no double didClose): change the current buffer's language via the
language popup (the OLD sender), then close the buffer. The old server must
see exactly ONE didClose (from the popup); the new server must see exactly
one didOpen + one didClose (from the close path). On BASE the close sends
nothing, so the new server never sees a didClose.

Test 3 (untitled guard): closing the single untitled buffer sends nothing
and never spawns a server (LSP-18 gate + closeFile keeps one buffer).

Test 4 (dead server): after the server dies, closing a buffer is a safe
no-op — no crash, clean quit, and NO respawn is triggered by the close.
"""
import fcntl
import json
import os
import re
import signal
import sys
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

# ---------------------------------------------------------------------------
# Fake LSP server
# ---------------------------------------------------------------------------

FAKE_SERVER_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_did_close.py (LSP-14).
# Logs every didOpen/didChange/didClose with its URI (and version), answers
# the initialize handshake, null-answers any other request. With
# EXIT_ON_DIDOPEN it kills itself right after the first didOpen (dead-server
# scenario).
import json
import os
import sys

LOG = @@LOG@@
EXIT_ON_DIDOPEN = @@EXIT_ON_DIDOPEN@@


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


def text_document_of(pkt):
    return (pkt.get("params") or {}).get("textDocument") or {}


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
        elif method == "textDocument/didOpen":
            td = text_document_of(pkt)
            log("DIDOPEN_URI: %s VERSION: %s" % (td.get("uri"), td.get("version")))
            if EXIT_ON_DIDOPEN:
                log("SERVER SELF-KILL ON DIDOPEN")
                sys.stdout.flush()
                os._exit(7)
        elif method == "textDocument/didClose":
            log("DIDCLOSE_URI: %s" % text_document_of(pkt).get("uri"))
        elif method == "textDocument/didChange":
            td = text_document_of(pkt)
            log("DIDCHANGE_URI: %s VERSION: %s" % (td.get("uri"), td.get("version")))
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # other notifications (initialized, ...): logged only
    log("SERVER EXIT")


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, OSError):
        pass  # client gone: pipe closed mid-write
'''


def build_fake_server(python_exe: str, log_path: str, exit_on_didopen: bool = False) -> str:
    return (
        FAKE_SERVER_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@EXIT_ON_DIDOPEN@@", repr(exit_on_didopen))
    )


def install_fake_server(session: AlwideSession, exe: str, log_name: str, exit_on_didopen: bool = False) -> str:
    server_path = os.path.join(session.mock_bin_dir, exe)
    log_path = os.path.join(session.root_dir, log_name)
    with open(server_path, "w", encoding="utf-8") as f:
        f.write(build_fake_server(sys.executable, log_path, exit_on_didopen))
    os.chmod(server_path, 0o755)
    return log_path


# ---------------------------------------------------------------------------
# PTY helpers (orphan-test pattern: O_NONBLOCK master + /proc liveness)
# ---------------------------------------------------------------------------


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


def send_checked(session: AlwideSession, data: bytes, delay: float = 0.3) -> None:
    if not editor_alive(session):
        raise AssertionError("editor died before sending input")
    try:
        session.send(data, delay=delay)
    except OSError:
        raise AssertionError("editor died while sending input")


def wait_for(predicate, timeout: float, interval: float = 0.1) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return predicate()


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, tolerating notification popups (LSP-08 death notice,
    LSP-18 marker, edited-buffer popups). Every send is liveness-checked and
    the PTY master is O_NONBLOCK. Enforces exit code 0 + no sanitizer output
    (same gates as harness.quit) and returns the parsed --dump-state JSON.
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


def make_nonblocking(session: AlwideSession):
    flags = fcntl.fcntl(session.pty_fd, fcntl.F_GETFL)
    fcntl.fcntl(session.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)


# ---------------------------------------------------------------------------
# Server-log parsing
# ---------------------------------------------------------------------------

EVENT_RE = re.compile(r"^(DIDOPEN_URI|DIDCLOSE_URI|DIDCHANGE_URI): (\S+)(?: VERSION: (-?\d+))?$")


def parse_server_events(log_text: str, name_substr: str):
    """Ordered (kind, uri, version) events for URIs containing name_substr."""
    events = []
    for line in log_text.splitlines():
        m = EVENT_RE.match(line)
        if m and name_substr in m.group(2):
            events.append((m.group(1), m.group(2), int(m.group(3)) if m.group(3) is not None else None))
    return events


def count_events(events, kind: str) -> int:
    return sum(1 for e in events if e[0] == kind)


# Status bar (language popup): last screen row, past the " < " button.
STATUS_BAR_CLICK_PRESS_RELEASE = b"\x1b[<0;20;30M\x1b[<0;20;30m"
# Language popup: 22 languages -> popup_y = LINES-1-24 = 5, popup_x = 75.
# "Python" is list index 3 -> window row 4 -> screen row 9 zero-based ->
# SGR y=10; x=85 is inside the popup list text.
PYTHON_ROW_CLICK_PRESS_RELEASE = b"\x1b[<0;85;10M\x1b[<0;85;10m"
# File explorer: after Ctrl+E the FEW window is x=0..29, full height. The
# workspace root folder is OPEN from startup (editor_init.c: ctx->pwd.open =
# true), so the tree is: row 0 = root folder, row 1 = first file
# (alphabetical). A left click on row 1 selects lsp14_a.c and moves focus to
# the explorer; ENTER then opens it.
FEW_FIRST_FILE_CLICK_PRESS_RELEASE = b"\x1b[<0;11;2M\x1b[<0;11;2m"

C_CONTENT = "int main(void) {\n  return 0;\n}\n"


def wait_handshake_and_opens(server_log: str, expected_opens: int, timeout: float = 15.0):
    """Wait until the fake server completed the handshake and saw the given
    number of didOpen notifications (both startup buffers are opened at once)."""
    return wait_for(
        lambda: '"initialized"' in read_text(server_log)
        and count_events(parse_server_events(read_text(server_log), ""), "DIDOPEN_URI") >= expected_opens,
        timeout,
    )


class TestLspDidClose(unittest.TestCase):
    def test_close_sends_didclose_and_reopen_version_consistent(self):
        import sys

        with AlwideSession() as s:
            server_log = install_fake_server(s, "clangd", "fake_lsp_didclose.log")
            a_path = s.write_file("lsp14_a.c", C_CONTENT)
            b_path = s.write_file("lsp14_b.c", C_CONTENT)
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # Two buffers: both get didOpen at startup; buffer 0 (lsp14_a.c)
            # is the current one.
            # The editor's workspace root is $PWD (setupFileExplorer), and the
            # harness copies the runner's environment — point PWD at the
            # session's work dir (the dir the editor chdir's into) so the file
            # explorer shows the test files for the reopen step below. The env
            # is captured synchronously by start(), so PWD is restored right
            # after (make test shares one process across all test modules).
            old_pwd = os.environ.get("PWD")
            os.environ["PWD"] = s.work_dir
            try:
                s.start(args=[a_path, b_path], use_no_lsp=False)
                if not s.debug_log_enabled:
                    self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            finally:
                if old_pwd is None:
                    os.environ.pop("PWD", None)
                else:
                    os.environ["PWD"] = old_pwd
            make_nonblocking(s)

            self.assertTrue(
                wait_handshake_and_opens(server_log, 2),
                "startup didOpen for both buffers never completed "
                f"(server log: {read_text(server_log)!r})",
            )

            # Edit the current buffer (lsp14_a.c): didChange bumps the shared
            # version counter — the versions the server has now seen for a.c.
            send_checked(s, b"x", delay=0.2)
            self.assertTrue(
                wait_for(lambda: count_events(parse_server_events(read_text(server_log), "lsp14_a.c"), "DIDCHANGE_URI") >= 1, 10.0),
                f"no didChange for lsp14_a.c after typing (server log: {read_text(server_log)!r})",
            )

            # Ctrl+W on the EDITED buffer: DM-01 opens the save/discard/cancel
            # confirmation popup first (batch B→A merge seam — the didClose
            # hook lives in the popup's commit path). CANCEL must send no
            # didClose: notification and close are gated together.
            send_checked(s, Keys.CTRL_W, delay=0.5)
            send_checked(s, b"q", delay=0.5)  # cancel: buffer stays open, edits intact
            time.sleep(0.5)
            self.assertEqual(
                count_events(parse_server_events(read_text(server_log), "lsp14_a.c"), "DIDCLOSE_URI"),
                0,
                "LSP-14/DM-01: cancelling the close popup must not send didClose "
                f"(server log: {read_text(server_log)!r})",
            )

            # Ctrl+W again, confirm with Ctrl+S (save, then close): the server
            # must see a didClose for the closed file's URI, exactly once.
            # On BASE: never (test fails here).
            send_checked(s, Keys.CTRL_W, delay=0.5)
            send_checked(s, Keys.CTRL_S, delay=0.5)

            # The core catalog trigger: the server must see a didClose for the
            # closed file's URI, exactly once. On BASE: never (test fails here).
            self.assertTrue(
                wait_for(lambda: count_events(parse_server_events(read_text(server_log), "lsp14_a.c"), "DIDCLOSE_URI") >= 1, 10.0),
                "LSP-14: closing the buffer never sent textDocument/didClose "
                f"(server log: {read_text(server_log)!r})",
            )
            time.sleep(0.5)  # grace: catch any duplicate/stray sends
            server_log_text = read_text(server_log)
            a_events = parse_server_events(server_log_text, "lsp14_a.c")
            self.assertEqual(
                count_events(a_events, "DIDCLOSE_URI"),
                1,
                f"LSP-14: lsp14_a.c got {count_events(a_events, 'DIDCLOSE_URI')} didClose notifications "
                f"(expected exactly 1; server log: {server_log_text!r})",
            )
            self.assertEqual(
                count_events(parse_server_events(server_log_text, "lsp14_b.c"), "DIDCLOSE_URI"),
                0,
                "LSP-14: closing lsp14_a.c also sent a didClose for the still-open lsp14_b.c",
            )
            self.assertIn(
                "LSP-14: textDocument/didClose sent for",
                read_text(editor_log_path),
                "the editor-side LSP-14 close marker is missing from alwide.log",
            )

            # Reopen lsp14_a.c through the file explorer. The explorer root
            # folder is OPEN from startup, so row 1 is the first file
            # (alphabetical: lsp14_a.c). ESC first closes any EDW popup the
            # typing may have raised (no-op when none is open), so the FEW
            # key sequence below is not intercepted.
            CTRL_E = b"\x05"  # Keys has no CTRL_E constant; 0x05 = Ctrl+E.
            send_checked(s, Keys.ESC, delay=0.3)
            send_checked(s, CTRL_E, delay=0.4)
            send_checked(s, FEW_FIRST_FILE_CLICK_PRESS_RELEASE, delay=0.4)
            send_checked(s, Keys.ENTER, delay=0.6)  # open the selected file

            reopen_seen = wait_for(
                lambda: count_events(parse_server_events(read_text(server_log), "lsp14_a.c"), "DIDOPEN_URI") >= 2,
                10.0,
            )
            self.assertTrue(
                reopen_seen,
                "reopening lsp14_a.c through the explorer never re-sent didOpen "
                f"(server log: {read_text(server_log)!r})",
            )
            time.sleep(0.25)

            # Version consistency: the reopen didOpen must NOT regress below
            # any version the server already saw for that URI (BASE: hardcoded
            # version 1 after didChange versions 4+ -> regression).
            a_events = parse_server_events(read_text(server_log), "lsp14_a.c")
            open_events = [(kind, ver) for kind, uri, ver in a_events if ver is not None]
            self.assertGreaterEqual(len(open_events), 2)
            reopen_versions = [ver for kind, ver in open_events if kind == "DIDOPEN_URI"]
            prior_versions = [ver for kind, uri, ver in a_events[:-1] if ver is not None]
            self.assertGreater(
                reopen_versions[-1],
                max(prior_versions),
                f"LSP-14: reopen didOpen version {reopen_versions[-1]} regresses below a previously "
                f"seen version for lsp14_a.c (events: {a_events!r})",
            )
            # The didClose must sit between the two didOpens (clean lifecycle).
            kinds = [kind for kind, uri, ver in a_events]
            first_open = kinds.index("DIDOPEN_URI")
            last_open = len(kinds) - 1 - kinds[::-1].index("DIDOPEN_URI")
            self.assertIn(
                "DIDCLOSE_URI",
                kinds[first_open + 1 : last_open],
                f"the didClose does not separate the two didOpen lifecycles (events: {a_events!r})",
            )

            quit_discarding(s)

            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(sanitizer_marker, editor_log, f"sanitizer output in {editor_log_path}")

    def test_language_change_then_close_does_not_double_send(self):
        import sys

        with AlwideSession() as s:
            clangd_log = install_fake_server(s, "clangd", "fake_lsp_lang_clangd.log")
            pylsp_log = install_fake_server(s, "pylsp", "fake_lsp_lang_pylsp.log")
            c_path = s.write_file("lsp14_c.c", C_CONTENT)
            d_path = s.write_file("lsp14_d.c", C_CONTENT)

            s.start(args=[c_path, d_path], use_no_lsp=False)
            make_nonblocking(s)

            self.assertTrue(
                wait_handshake_and_opens(clangd_log, 2),
                f"startup handshake/didOpen never completed (clangd log: {read_text(clangd_log)!r})",
            )

            # Language popup: status bar click, then the "Python" row.
            # apply_language_change sends didClose to clangd (the EXISTING
            # sender) and didOpen to pylsp for lsp14_c.c.
            send_checked(s, STATUS_BAR_CLICK_PRESS_RELEASE, delay=0.4)
            send_checked(s, PYTHON_ROW_CLICK_PRESS_RELEASE, delay=0.4)

            self.assertTrue(
                wait_for(
                    lambda: count_events(parse_server_events(read_text(clangd_log), "lsp14_c.c"), "DIDCLOSE_URI") >= 1
                    and count_events(parse_server_events(read_text(pylsp_log), "lsp14_c.c"), "DIDOPEN_URI") >= 1,
                    15.0,
                ),
                "language change never produced clangd didClose + pylsp didOpen "
                f"(clangd log: {read_text(clangd_log)!r}; pylsp log: {read_text(pylsp_log)!r})",
            )

            # Now close the (Python-ified) current buffer with Ctrl+W: the
            # close path must send didClose to pylsp — and NOT a second one
            # to clangd.
            send_checked(s, Keys.CTRL_W, delay=0.5)
            self.assertTrue(
                wait_for(
                    lambda: count_events(parse_server_events(read_text(pylsp_log), "lsp14_c.c"), "DIDCLOSE_URI") >= 1,
                    10.0,
                ),
                "LSP-14: closing the language-changed buffer sent no didClose to its "
                f"(new) server (pylsp log: {read_text(pylsp_log)!r})",
            )
            time.sleep(0.5)

            clangd_text = read_text(clangd_log)
            pylsp_text = read_text(pylsp_log)
            self.assertEqual(
                count_events(parse_server_events(clangd_text, "lsp14_c.c"), "DIDCLOSE_URI"),
                1,
                "LSP-14 double-send: clangd saw more than one didClose for lsp14_c.c "
                f"(language-popup didClose + close didClose must not overlap; clangd log: {clangd_text!r})",
            )
            self.assertEqual(
                count_events(parse_server_events(pylsp_text, "lsp14_c.c"), "DIDOPEN_URI"),
                1,
                f"pylsp saw more than one didOpen for lsp14_c.c (pylsp log: {pylsp_text!r})",
            )
            self.assertEqual(
                count_events(parse_server_events(pylsp_text, "lsp14_c.c"), "DIDCLOSE_URI"),
                1,
                f"pylsp saw more than one didClose for lsp14_c.c (pylsp log: {pylsp_text!r})",
            )
            # The still-open C buffer must not be closed anywhere.
            self.assertEqual(
                count_events(parse_server_events(clangd_text, "lsp14_d.c"), "DIDCLOSE_URI"),
                0,
                "lsp14_d.c (still open) received a didClose on the clangd server",
            )

            quit_discarding(s)

            editor_log = read_text(os.path.join(s.state_home, "alwide", "alwide.log"))
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(sanitizer_marker, editor_log, "sanitizer output in editor log")

    def test_untitled_buffer_close_sends_nothing(self):
        with AlwideSession() as s:
            clangd_log = install_fake_server(s, "clangd", "fake_lsp_untitled_close.log")

            # No file arguments -> a single untitled buffer. LSP-18: it never
            # engages LSP (no server spawn, no didOpen). Ctrl+W keeps the last
            # buffer, so nothing may be sent anywhere.
            s.start(args=[], use_no_lsp=False)
            make_nonblocking(s)

            send_checked(s, Keys.CTRL_W, delay=0.5)
            time.sleep(0.5)
            self.assertTrue(editor_alive(s), "editor died on Ctrl+W with a single untitled buffer")

            quit_discarding(s)

            server_log = read_text(clangd_log)
            self.assertEqual(
                count_events(parse_server_events(server_log, ""), "DIDCLOSE_URI"),
                0,
                f"LSP-14/LSP-18: closing an untitled buffer sent a didClose "
                f"(server log: {server_log!r})",
            )
            self.assertNotIn(
                "LSP-14: textDocument/didClose sent for",
                read_text(os.path.join(s.state_home, "alwide", "alwide.log")),
                "the close path fired the LSP-14 marker for an untitled buffer",
            )

    def test_dead_server_close_noops_without_respawn(self):
        with AlwideSession() as s:
            # The fake server kills itself right after the first didOpen.
            clangd_log = install_fake_server(s, "clangd", "fake_lsp_dead_close.log", exit_on_didopen=True)
            e_path = s.write_file("lsp14_e.c", C_CONTENT)
            f_path = s.write_file("lsp14_f.c", C_CONTENT)
            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            s.start(args=[e_path, f_path], use_no_lsp=False)
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            make_nonblocking(s)

            # Wait for the death to be detected (LSP-08 marker) so the close
            # below runs against a dead cell.
            self.assertTrue(
                wait_for(lambda: "marked dead" in read_text(editor_log_path), 15.0),
                "the dead server was never marked dead "
                f"(editor log tail: {read_text(editor_log_path)[-2000:]!r})",
            )
            self.assertIn(
                "DIDOPEN_URI",
                read_text(clangd_log),
                "the server died before any didOpen was delivered (test setup race)",
            )

            # Close a buffer while the server is dead: the LSP-14 helper must
            # no-op safely (dead cell skipped) — no crash, NO respawn.
            send_checked(s, Keys.CTRL_W, delay=0.8)
            time.sleep(2.0)  # bounded window for any (forbidden) respawn notify
            editor_log = read_text(editor_log_path)
            self.assertNotIn(
                "respawning",
                editor_log,
                "LSP-14: closing a buffer against a dead server triggered a respawn "
                f"(editor log tail: {editor_log[-2000:]!r})",
            )
            self.assertTrue(editor_alive(s), "editor died closing a buffer against a dead LSP server")

            quit_discarding(s)

            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(sanitizer_marker, editor_log, f"sanitizer output in {editor_log_path}")


if __name__ == "__main__":
    unittest.main()