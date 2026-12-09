"""LSP-09 regression: server-originated file targets are confined to the workspace.

A compromised/malicious LSP server (servers are downloaded per
languages-features.json — supply chain) can send `workspace/applyEdit` or goto
(location) responses targeting ANY absolute regular file: pre-fix the only
validations are a leading '/' + S_ISREG, so `~/.ssh/id_rsa`-style targets open
without focus theft and are modified in memory (persistable via Ctrl+S), and
goto opens anything.

Fake `clangd` (harness mock bin dir, prepended to PATH) scenario, one session:

  Phase A — three malicious workspace/applyEdit requests fired right after the
    handshake:
      1. absolute path OUTSIDE the workspace (planted secret file),
      2. a symlink INSIDE the workspace pointing outside (symlink escape),
      3. a path in a sibling directory whose name shares the workspace prefix
         ("<root>X/..." — boundary-respecting prefix check must refuse it).
    Post-fix: all three are refused + logged ("LSP-09: refused out-of-workspace
    LSP edit target"), never opened, never modified.
  Phase B — Ctrl+click (goto definition): the server answers with a location
    OUTSIDE the workspace. Post-fix: refused + logged, file not opened.
  Phase C — regression guards (must KEEP working):
      - a legit in-workspace applyEdit on the active buffer is applied;
      - a legit in-workspace goto opens the target file.

Assertions: no planted outside file appears in the dumped state (not opened),
the planted files are byte-identical on disk, the evil edit text appears in no
buffer, the LSP-09 markers are in alwide.log (3 edit refusals + 1 goto
refusal), the legit edit landed in the active buffer, the legit goto target
was opened, clean quit (exit 0), no sanitizer output.

On BASE the outside files ARE opened (phase A/C dumps carry them) and no
marker exists: the not-opened assertions fail with the catalog evidence.
"""
import fcntl
import json
import os
import signal
import time
import unittest

from tests.e2e.harness import AlwideSession

# Markers the fixed client logs (stderr -> alwide.log in debug builds).
EDIT_DENY_MARKER = "LSP-09: refused out-of-workspace LSP edit target"
GOTO_DENY_MARKER = "LSP-09: refused out-of-workspace LSP goto target"

EVIL_OUTSIDE_TEXT = "ALWIDE_LSP09_EVIL_OUTSIDE\n"
LEGIT_TEXT = "ALWIDE_LSP09_LEGIT_EDIT\n"
TARGET_ORIGINAL = "ORIGINAL_TARGET\n"

# Ctrl+left click via SGR mouse reporting (kitty_protocol.c parses both; the
# parser masks modifier bits, so button 16 = left|ctrl works for press 'M' and
# release 'm'). 1-based screen coords; press+release in one write stays well
# inside TIME_BETWEEN_EVENT (200 ms) so the release is promoted to CLICKED.
CTRL_CLICK_PRESS_RELEASE = b"\x1b[<16;95;5M\x1b[<16;95;5m"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_workspace_confinement.py (LSP-09
# dynamic proof).
# - initialize: normal response (the handshake must complete).
# - initialized: fires three malicious workspace/applyEdit requests (outside
#   absolute path, symlink escape, prefix-sibling directory).
# - textDocument/definition #1 (phase B): location OUTSIDE the workspace, then
#   fires the legit in-workspace applyEdit on the active buffer.
# - textDocument/definition #2 (phase C): location INSIDE the workspace.
# - textDocument/hover: null result (the paired hover request must not hang).
import json
import os
import sys
import time

LOG = @@LOG@@
OUTSIDE_URI = @@OUTSIDE_URI@@
SYMLINK_URI = @@SYMLINK_URI@@
SIBLING_URI = @@SIBLING_URI@@
TARGET_URI = @@TARGET_URI@@
LEGIT_TARGET_URI = @@LEGIT_TARGET_URI@@
EVIL_OUTSIDE_TEXT = @@EVIL_OUTSIDE_TEXT@@
LEGIT_TEXT = @@LEGIT_TEXT@@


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


def whole_doc_edit(new_text):
    return {
        "range": {"start": {"line": 0, "character": 0}, "end": {"line": 1000, "character": 1000}},
        "newText": new_text,
    }


def apply_edit(edit_id, uri, new_text):
    send_packet(
        {
            "jsonrpc": "2.0",
            "id": edit_id,
            "method": "workspace/applyEdit",
            "params": {
                "label": "lsp09_probe",
                "edit": {
                    "documentChanges": [
                        {"textDocument": {"uri": uri}, "edits": [whole_doc_edit(new_text)]}
                    ]
                },
            },
        }
    )


def location(uri):
    return {
        "uri": uri,
        "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 4}},
    }


def main():
    log("SERVER START pid=%d" % os.getpid())
    malicious_sent = False
    legit_sent = False
    definitions = 0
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
        elif method == "initialized":
            if not malicious_sent:
                malicious_sent = True
                apply_edit(901, OUTSIDE_URI, EVIL_OUTSIDE_TEXT)
                apply_edit(902, SYMLINK_URI, EVIL_OUTSIDE_TEXT)
                apply_edit(903, SIBLING_URI, EVIL_OUTSIDE_TEXT)
                log("INJECTED_MALICIOUS_APPLYEDITS")
        elif method == "textDocument/definition":
            definitions += 1
            if definitions == 1:
                send_packet({"jsonrpc": "2.0", "id": pid, "result": [location(OUTSIDE_URI)]})
                log("GOTO_OUTSIDE_RESPONSE")
                if not legit_sent:
                    legit_sent = True
                    time.sleep(0.3)
                    apply_edit(904, TARGET_URI, LEGIT_TEXT)
                    log("INJECTED_LEGIT_APPLYEDIT")
            else:
                send_packet({"jsonrpc": "2.0", "id": pid, "result": [location(LEGIT_TARGET_URI)]})
                log("GOTO_LEGIT_RESPONSE")
        elif method == "textDocument/hover":
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        elif method == "exit":
            break
        elif method is None and pid is not None:
            # Client response to one of our requests (applyEdit {applied: ..}).
            log("CLIENT_RESPONSE: " + json.dumps(pkt)[:500])
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # notifications (didOpen, didChange, ...): logged only
    log("SERVER EXIT")


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, OSError):
        pass  # client gone: pipe closed mid-write
'''


def build_fake_server(python_exe: str, log_path: str, uris: dict) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@OUTSIDE_URI@@", repr(uris["outside"]))
        .replace("@@SYMLINK_URI@@", repr(uris["symlink"]))
        .replace("@@SIBLING_URI@@", repr(uris["sibling"]))
        .replace("@@TARGET_URI@@", repr(uris["target"]))
        .replace("@@LEGIT_TARGET_URI@@", repr(uris["legit_target"]))
        .replace("@@EVIL_OUTSIDE_TEXT@@", repr(EVIL_OUTSIDE_TEXT))
        .replace("@@LEGIT_TEXT@@", repr(LEGIT_TEXT))
    )


class WorkspaceSession(AlwideSession):
    """AlwideSession with PWD pinned to the session workspace.

    The editor's workspace root is $PWD when launched with file arguments
    (setupFileExplorer / sendInit: workspace_settings.is_used ? dir_path :
    getenv("PWD")); the base harness does not set PWD, so pin it explicitly
    to work_dir — the confinement under test must see exactly this root.
    """

    def _build_env(self):
        env = super()._build_env()
        env["PWD"] = self.work_dir
        return env


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def read_bytes(path: str) -> bytes:
    with open(path, "rb") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Once the child is dead, writing to the PTY master can block forever
    (LSP-01 hazard note), so liveness must be checked before every send.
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


def send_checked(session: AlwideSession, data: bytes, delay: float = 0.05, what: str = "input"):
    if not editor_alive(session):
        raise AssertionError(f"editor died before sending {what}")
    try:
        session.send(data, delay=delay)
    except OSError:
        raise AssertionError(f"editor died while sending {what}")


def wait_for(predicate, timeout: float, interval: float = 0.05) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(interval)
    return False


def quit_discarding(session: AlwideSession, timeout: float = 8.0) -> dict:
    """Quit the editor, confirming the discard popup if one appears.

    Every send is liveness-checked and the PTY master is O_NONBLOCK. Reaps the
    child, enforces exit code 0 + no sanitizer output in the PTY stream, and
    returns the parsed --dump-state JSON.
    """
    for _ in range(2):
        if not editor_alive(session):
            break
        try:
            session.send(b"\x11", delay=0.4)  # Ctrl+Q
        except OSError:
            break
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


class TestLspWorkspaceConfinement(unittest.TestCase):
    def test_server_file_targets_confined_to_workspace(self):
        import sys

        with WorkspaceSession() as s:
            # --- Plant the scenario files -----------------------------------
            # Workspace root: s.work_dir (PWD pinned by WorkspaceSession).
            target = s.write_file("target.c", TARGET_ORIGINAL)  # active buffer
            legit_target = s.write_file("legit_target.c", "LEGIT_GOTO_TARGET\n")

            # Outside the workspace (same tmpdir, different directory).
            outside = os.path.join(s.root_dir, "outside_secret.txt")
            escape_target = os.path.join(s.root_dir, "escape_target.txt")
            with open(outside, "w", encoding="utf-8") as f:
                f.write("OUTSIDE_SECRET_ORIGINAL\n")
            with open(escape_target, "w", encoding="utf-8") as f:
                f.write("ESCAPE_TARGET_ORIGINAL\n")

            # Prefix-sibling directory: shares the workspace path prefix
            # ("<root>/work" is a string prefix of "<root>/workX/evil.c") —
            # a naive prefix check would accept it; the boundary check must not.
            sibling_dir = os.path.join(s.root_dir, "workX")
            os.makedirs(sibling_dir, exist_ok=True)
            evil_sibling = os.path.join(sibling_dir, "evil.c")
            with open(evil_sibling, "w", encoding="utf-8") as f:
                f.write("EVIL_SIBLING_ORIGINAL\n")

            # Symlink escape: a link INSIDE the workspace pointing outside.
            link = os.path.join(s.work_dir, "escape_link.txt")
            os.symlink(escape_target, link)

            planted = [outside, escape_target, evil_sibling]
            planted_before = {p: read_bytes(p) for p in planted}

            # --- Fake server -------------------------------------------------
            server_path = os.path.join(s.mock_bin_dir, "clangd")
            server_log_path = os.path.join(s.root_dir, "fake_lsp_confinement.log")
            uris = {
                "outside": "file://" + outside,
                "symlink": "file://" + link,
                "sibling": "file://" + evil_sibling,
                "target": "file://" + target,
                "legit_target": "file://" + legit_target,
            }
            with open(server_path, "w", encoding="utf-8") as f:
                f.write(build_fake_server(sys.executable, server_log_path, uris))
            os.chmod(server_path, 0o755)

            s.start(args=[target], use_no_lsp=False)

            # Belt-and-braces against a blocking write: O_NONBLOCK PTY master.
            flags = fcntl.fcntl(s.pty_fd, fcntl.F_GETFL)
            fcntl.fcntl(s.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

            editor_log_path = os.path.join(s.state_home, "alwide", "alwide.log")

            # 1) Handshake must complete (the client sends `initialized` only
            #    after receiving the initialize response).
            wait_for(lambda: '"initialized"' in read_text(server_log_path), timeout=15.0)
            server_log = read_text(server_log_path)
            self.assertIn(
                '"initialized"',
                server_log,
                "fake LSP server never completed the initialize handshake "
                f"(server log: {server_log!r})",
            )
            time.sleep(0.3)  # grace: let the client flip is_init_done

            # 2) Phase A — the three malicious applyEdits are fired by the
            #    server right after `initialized`; wait for all three refusal
            #    markers in the editor log. On BASE none ever appears.
            ok = wait_for(
                lambda: "INJECTED_MALICIOUS_APPLYEDITS" in read_text(server_log_path), timeout=10.0
            )
            self.assertTrue(
                ok,
                f"the malicious applyEdits were never injected (server log: {server_log!r})",
            )
            deadline = time.monotonic() + 10.0
            editor_log = ""
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                editor_log = read_text(editor_log_path)
                if editor_log.count(EDIT_DENY_MARKER) >= 3:
                    break
                time.sleep(0.05)
            time.sleep(0.5)  # grace: let any late dispatch land
            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)

            # 3) Phase B — Ctrl+click goto: the server answers definition #1
            #    with an outside-workspace location, then fires the legit
            #    applyEdit (phase C). Wait for the goto refusal marker.
            send_checked(s, CTRL_CLICK_PRESS_RELEASE, delay=0.3, what="the phase-B Ctrl+click")
            ok = wait_for(
                lambda: "GOTO_OUTSIDE_RESPONSE" in read_text(server_log_path), timeout=10.0
            )
            self.assertTrue(
                ok,
                "the goto request never reached the fake server (server log: "
                f"{read_text(server_log_path)!r})",
            )
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                if not editor_alive(s):
                    break
                editor_log = read_text(editor_log_path)
                if GOTO_DENY_MARKER in editor_log:
                    break
                time.sleep(0.05)

            # 4) Phase C — the legit applyEdit was injected (server side); give
            #    the client a grace to apply it, then the legit goto click.
            ok = wait_for(
                lambda: "INJECTED_LEGIT_APPLYEDIT" in read_text(server_log_path), timeout=10.0
            )
            self.assertTrue(
                ok,
                "the legit applyEdit was never injected (server log: "
                f"{read_text(server_log_path)!r})",
            )
            time.sleep(0.5)  # grace: let the legit edit be applied
            send_checked(s, CTRL_CLICK_PRESS_RELEASE, delay=0.3, what="the phase-C Ctrl+click")
            # Soft wait (pacing only): on BASE the phase-B goto opened the
            # outside file, so this click lands on a non-LSP buffer and sends
            # nothing — the dump-based regression guard below is the real
            # assertion (on BASE it fails with the catalog evidence: the
            # outside file WAS opened).
            wait_for(lambda: "GOTO_LEGIT_RESPONSE" in read_text(server_log_path), timeout=10.0)
            time.sleep(0.8)  # grace: let the legit goto open its target

            # 5) Quit (discard popup tolerated) and read the in-memory dump.
            state = quit_discarding(s)

            # 6) Not-opened proof (BASE fails here: the outside files were
            #    opened and modified in memory — the catalog evidence).
            for name in ("outside_secret.txt", "escape_target.txt", "evil.c", "escape_link.txt"):
                self.assertIsNone(
                    file_entry(state, name),
                    f"LSP-09: out-of-workspace/symlink target '{name}' was opened by the "
                    f"server payload (dumped state: "
                    f"{[f.get('path') for f in state.get('files', [])]!r})",
                )
            for f in state.get("files", []):
                self.assertNotIn(
                    EVIL_OUTSIDE_TEXT.rstrip("\n"),
                    f.get("content", ""),
                    f"LSP-09: the evil edit text landed in buffer '{f.get('path')}'",
                )

            # 7) Refusal markers: three edit refusals + the goto refusal.
            self.assertGreaterEqual(
                editor_log.count(EDIT_DENY_MARKER),
                3,
                "the malicious applyEdits were never refused (LSP-09); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                GOTO_DENY_MARKER,
                editor_log,
                "the out-of-workspace goto target was never refused (LSP-09); "
                f"editor log tail: {editor_log[-2000:]!r}",
            )
            self.assertIn(
                "outside_secret.txt",
                editor_log,
                "the goto refusal did not name the outside target; "
                f"editor log tail: {editor_log[-2000:]!r}",
            )

            # 8) Disk proof: the planted outside files are byte-identical.
            for p in planted:
                self.assertEqual(
                    read_bytes(p),
                    planted_before[p],
                    f"LSP-09: the planted file {p} was modified on disk",
                )

            # 9) Regression guards: legit in-workspace applyEdit + goto still
            #    work (MUST keep working — not optional).
            target_file = file_entry(state, "target.c")
            self.assertIsNotNone(target_file, "target.c missing from the dumped state")
            self.assertEqual(
                target_file["content"],
                LEGIT_TEXT,
                "LSP-09 regression: the legit in-workspace applyEdit was not applied "
                f"(target.c content: {target_file['content']!r})",
            )
            self.assertIsNotNone(
                file_entry(state, "legit_target.c"),
                "LSP-09 regression: the legit in-workspace goto did not open its target "
                f"(dumped state: {[f.get('path') for f in state.get('files', [])]!r})",
            )

            # 10) ASAN gate: debug builds redirect the editor's stderr (and
            #     therefore any sanitizer report) into alwide.log.
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
