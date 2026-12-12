"""LSP-08 regression: an LSP server crash mid-session is no longer terminal.

Pre-fix (catalog LSP-08), an OOM-killed or crashing server left the editor in
a dead-end state forever:

  * `markServerDead` freed pending packets but NEVER cleared
    `response_contexts` — the hover/goto/completion payloads registered for
    in-flight requests leaked for the rest of the session (the dead server
    never answers them),
  * the dead child was never `waitpid`-ed at death time: it lingered as a
    zombie until session shutdown (reaping existed only in
    `LSP_closeLSPServer`),
  * `getLSPServerForLanguage` returned the dead cell forever: every LSP
    feature for that language silently no-oped (`LSP_isServerReady` false),
    with no user notification and no respawn — only a brand-new language
    spawned a new server.

Post-fix:

  * `markServerDead` frees every response context (payloads included), logs a
    greppable "LSP-08" death marker, and reaps the child (`waitpid` WNOHANG;
    the pid is cleared on a successful reap so a later close can never signal
    a recycled pid),
  * `getLSPServerForLanguage` detects `is_dead` on an existing cell, notifies
    the user ("LSP-08: ... respawning (attempt N of 3)") and respawns the
    server for that language (full teardown via `LSP_closeLSPServer` + fresh
    `loadNewLSPServer`),
  * a per-language, per-session respawn cap (3 attempts, counters live on the
    list cell so the struct reset cannot wipe them) stops a crash-looping
    server: after the cap the language stays dead and the user is notified
    once ("respawn cap of 3 attempt(s) per session reached").

Two scenarios, both with an embedded fake `clangd` in the harness mock bin
dir (prepended to PATH, so it wins over any real clangd):

  1. `test_crash_notifies_reaps_child_and_respawns` (MODE=crash_first): the
     server completes the handshake, then CRASHES (os._exit(1)) on the first
     request-with-id — while a response context for it is pending on the
     client. The test proves: the death is logged ("marked dead" + reap
     marker), the boot-1 child is reaped (no /proc zombie), the next keystroke
     notifies + respawns (attempt 1 of 3), the respawned server is up and its
     window/logMessage is processed by the editor (dispatch loop alive), and a
     subsequent request reaches the respawned server (LSP functional again).
  2. `test_respawn_cap_stops_spawning_after_three_attempts`
     (MODE=crash_always): every boot dies 0.3 s after READY (crash-loop). The
     test drives the recovery cap: exactly 3 respawns happen (4 total server
     starts), then the cap notification appears and no further spawn occurs.

On BASE both tests fail: no "LSP-08" markers at all, the crashed child stays a
zombie, the server is never respawned (1 server start only), and the cap
notification never appears.
"""
import fcntl
import os
import re
import time
import unittest

from tests.e2e.harness import AlwideSession

SURVIVED_MARKER = "ALWIDE_LSP08_RESPAWN_SURVIVED_k3m9"
DEATH_MARKER = "marked dead"
REAP_MARKER = "reaped dead LSP server pid"
RESPAWN_MARKER = "respawning (attempt"
CAP_MARKER = "respawn cap of 3"
LSP08_MARKER = "LSP-08:"

FAKE_CLANGD_TEMPLATE = r'''#!@@PYTHON@@
# Fake LSP server for tests/e2e/test_lsp_server_crash_recovery.py (LSP-08).
# MODE=crash_first : boot 1 completes the handshake, then CRASHES
#                    (os._exit(1)) when the first request-with-id arrives —
#                    a response context for it is pending on the client at
#                    that point. Later boots stay alive, answer requests, and
#                    announce themselves with a window/logMessage right after
#                    READY (proof the editor dispatches on the new server).
# MODE=crash_always: every boot completes the handshake, logs READY, then dies
#                    0.3 s later (os._exit(1)) — models a crash-looping server
#                    (the respawn-cap scenario).
import json
import os
import sys
import time

LOG = @@LOG@@
MODE = @@MODE@@
BOOT_FILE = @@BOOT_FILE@@
SURVIVED_MARKER = @@SURVIVED_MARKER@@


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


def next_boot():
    boot = 1
    if os.path.exists(BOOT_FILE):
        try:
            with open(BOOT_FILE) as f:
                boot = int(f.read().strip() or "1")
        except ValueError:
            boot = 1
    with open(BOOT_FILE, "w") as f:
        f.write(str(boot + 1))
    return boot


def main():
    boot = next_boot()
    log("SERVER START pid=%d boot=%d" % (os.getpid(), boot))
    announced = False
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        method = pkt.get("method")
        pid = pkt.get("id")
        log("RECV: %s" % str(method))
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
            log("READY boot=%d" % boot)
            if MODE == "crash_always":
                time.sleep(0.3)
                log("SERVER DIED boot=%d" % boot)
                os._exit(1)
            if MODE == "crash_first" and boot >= 2 and not announced:
                # The respawned server is alive: prove the editor's dispatch
                # loop processes packets coming from it.
                send_packet(
                    {
                        "jsonrpc": "2.0",
                        "method": "window/logMessage",
                        "params": {"type": 3, "message": SURVIVED_MARKER},
                    }
                )
                announced = True
                log("ANNOUNCED SURVIVED marker boot=%d" % boot)
        elif method == "exit":
            break
        elif pid is not None:
            if MODE == "crash_first" and boot == 1:
                # Crash while the client holds a response context for this
                # request (registered at send time, never answered).
                log("CRASHING ON REQUEST boot=1 method=%s" % str(method))
                os._exit(1)
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # notifications (didOpen, ...): logged only
    log("SERVER EXIT")


if __name__ == "__main__":
    try:
        main()
    except (BrokenPipeError, OSError):
        pass  # client gone: pipe closed mid-write
'''


def build_fake_server(python_exe: str, log_path: str, mode: str, boot_file: str) -> str:
    return (
        FAKE_CLANGD_TEMPLATE.replace("@@PYTHON@@", python_exe)
        .replace("@@LOG@@", repr(log_path))
        .replace("@@MODE@@", repr(mode))
        .replace("@@BOOT_FILE@@", repr(boot_file))
        .replace("@@SURVIVED_MARKER@@", repr(SURVIVED_MARKER))
    )


def read_text(path: str) -> str:
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def editor_alive(session: AlwideSession) -> bool:
    """True while the editor process exists and is not a zombie.

    Same protection as the orphan-response test: once the child is dead,
    writing to the PTY master can block forever, so liveness must be checked
    before every send.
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


def proc_entry_exists(pid: int) -> bool:
    """True while /proc/<pid> still exists.

    A reaped child has no /proc entry at all; an unreaped dead child is a
    zombie and still has one. So "entry gone" is the reap evidence.
    """
    try:
        with open(f"/proc/{pid}/stat", "rb"):
            pass
    except OSError:
        return False
    return True


def wait_until(predicate, timeout: float, what: str):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.05)
    raise AssertionError(f"Timed out after {timeout}s waiting for: {what}")


def type_into(session: AlwideSession, text: str):
    """Send keys with the liveness/blocked-write protection (orphan-test pattern)."""
    if not editor_alive(session):
        raise AssertionError("Editor died unexpectedly before a keystroke could be sent.")
    try:
        session.type_text(text, delay=0.15)
    except OSError:
        raise AssertionError("PTY write failed: the editor process is gone.")


def parse_boot_pid(server_log: str, boot: int):
    match = re.search(r"SERVER START pid=(\d+) boot=%d\b" % boot, server_log)
    if match is None:
        raise AssertionError(f"no 'SERVER START pid=... boot={boot}' line in server log:\n{server_log}")
    return int(match.group(1))


class TestLspServerCrashRecovery(unittest.TestCase):
    def _start_session_with_fake_server(self, session: AlwideSession, mode: str):
        import sys

        server_path = os.path.join(session.mock_bin_dir, "clangd")
        server_log_path = os.path.join(session.root_dir, "fake_lsp_crash.log")
        boot_file = os.path.join(session.root_dir, "fake_lsp_crash_boot")
        with open(server_path, "w", encoding="utf-8") as f:
            f.write(build_fake_server(sys.executable, server_log_path, mode, boot_file))
        os.chmod(server_path, 0o755)

        target = session.write_file("crash.c", "int main(void) { return 0; }\n")
        session.start(args=[target], use_no_lsp=False)
        if not session.debug_log_enabled:
            self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")

        # Belt-and-braces against a blocking write (orphan-test pattern).
        flags = fcntl.fcntl(session.pty_fd, fcntl.F_GETFL)
        fcntl.fcntl(session.pty_fd, fcntl.F_SETFL, flags | os.O_NONBLOCK)

        editor_log_path = os.path.join(session.state_home, "alwide", "alwide.log")
        return server_log_path, editor_log_path

    def test_crash_notifies_reaps_child_and_respawns(self):
        with AlwideSession() as s:
            server_log_path, editor_log_path = self._start_session_with_fake_server(s, "crash_first")

            # 1) The handshake must complete.
            wait_until(lambda: "READY boot=1" in read_text(server_log_path), 15.0, "fake server boot=1 READY")

            # 2) First keystroke: askCompletion registers a response context
            #    (textDocument/completion request) — the fake server crashes
            #    (os._exit(1)) on exactly that request.
            type_into(s, "x")
            wait_until(
                lambda: "CRASHING ON REQUEST boot=1" in read_text(server_log_path),
                15.0,
                "fake server crash on the first request",
            )

            # 3) Death detection: the LSP-08 death marker must reach the editor
            #    log (pre-fix: nothing — the server dies silently).
            wait_until(
                lambda: DEATH_MARKER in read_text(editor_log_path),
                15.0,
                "LSP-08 'marked dead' marker in the editor log",
            )
            editor_log = read_text(editor_log_path)
            self.assertIn(LSP08_MARKER, editor_log, f"no LSP-08 marker at all; log tail: {editor_log[-2000:]!r}")

            # 4) Reap evidence: the boot-1 child must be reaped (no zombie left
            #    in /proc). Pre-fix nothing waitpid-ed at death time.
            boot1_pid = parse_boot_pid(read_text(server_log_path), 1)
            wait_until(
                lambda: not proc_entry_exists(boot1_pid),
                10.0,
                f"boot-1 child (pid {boot1_pid}) reaped (no /proc entry left)",
            )
            self.assertIn(
                f"{REAP_MARKER} {boot1_pid}",
                read_text(editor_log_path),
                "the dead child was not reaped by markServerDead (no reap marker)",
            )

            # 5) Next keystroke: notify + respawn (attempt 1 of 3). Pre-fix the
            #    dead cell was returned forever — no marker, no new process.
            type_into(s, "x")
            wait_until(
                lambda: f"{RESPAWN_MARKER} 1 of 3)" in read_text(editor_log_path),
                15.0,
                "LSP-08 respawn notification (attempt 1 of 3)",
            )

            # 6) The respawned server is up, and the editor processes packets
            #    from it (window/logMessage marker via the dispatch loop).
            wait_until(
                lambda: "ANNOUNCED SURVIVED marker boot=2" in read_text(server_log_path),
                15.0,
                "respawned server (boot=2) announcement",
            )
            wait_until(
                lambda: SURVIVED_MARKER in read_text(editor_log_path),
                15.0,
                f"editor processed the respawned server's logMessage ({SURVIVED_MARKER})",
            )

            # 7) LSP functional again: the next request reaches the respawned
            #    server (boot 1 already received one completion before dying).
            type_into(s, "x")
            wait_until(
                lambda: read_text(server_log_path).count("RECV: textDocument/completion") >= 2,
                15.0,
                "a completion request reaching the respawned server",
            )

            # 8) Clean quit: editor alive, exit 0, file sane. The typed keys
            #    left the buffer dirty, so the quit popup needs the two-step
            #    "quit without saving" confirmation.
            state = s.quit(save=False, expect_quit_popup=True)
            content = state["files"][0]["content"]
            self.assertIn("int main", content)

            # 9) ASAN/LSAN gate: debug builds redirect stderr (and any
            #    sanitizer report) into alwide.log.
            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )

    def test_respawn_cap_stops_spawning_after_three_attempts(self):
        with AlwideSession() as s:
            server_log_path, editor_log_path = self._start_session_with_fake_server(s, "crash_always")

            # Boot 1: READY, then dies 0.3 s later on its own; the editor must
            # detect the death (dispatch-loop poll on the closed pipe).
            wait_until(lambda: "SERVER DIED boot=1" in read_text(server_log_path), 15.0, "boot=1 self-crash")
            wait_until(lambda: DEATH_MARKER in read_text(editor_log_path), 15.0, "death detection for boot=1")

            # Three respawn attempts, each driven by a keystroke after the
            # previous death was detected.
            for attempt in (1, 2, 3):
                type_into(s, "x")
                wait_until(
                    lambda a=attempt: f"{RESPAWN_MARKER} {a} of 3)" in read_text(editor_log_path),
                    15.0,
                    f"respawn notification (attempt {attempt} of 3)",
                )
                wait_until(
                    lambda b=attempt + 1: f"SERVER DIED boot={b}" in read_text(server_log_path),
                    15.0,
                    f"boot={attempt + 1} crash",
                )
                wait_until(
                    lambda c=attempt + 1: read_text(editor_log_path).count(DEATH_MARKER) >= c,
                    15.0,
                    f"death detection for boot={attempt + 1}",
                )

            # The cap: one more keystroke after the 4th death must produce the
            # cap notification and NO further respawn.
            type_into(s, "x")
            wait_until(
                lambda: CAP_MARKER in read_text(editor_log_path),
                15.0,
                "respawn-cap notification ('giving up')",
            )

            editor_log = read_text(editor_log_path)
            server_log = read_text(server_log_path)
            self.assertEqual(
                server_log.count("SERVER START"),
                4,
                f"expected exactly 4 server starts (1 initial + 3 respawns), got:\n{server_log}",
            )
            self.assertNotIn(
                f"{RESPAWN_MARKER} 4 of",
                editor_log,
                "a 4th respawn was attempted past the cap",
            )

            # Editor stays alive with the language dead and quits cleanly
            # (two-step: the typed keys left the buffer dirty).
            state = s.quit(save=False, expect_quit_popup=True)
            self.assertIn("int main", state["files"][0]["content"])

            editor_log = read_text(editor_log_path)
            for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:"):
                self.assertNotIn(
                    sanitizer_marker,
                    editor_log,
                    f"sanitizer output detected in {editor_log_path}",
                )


if __name__ == "__main__":
    unittest.main()
