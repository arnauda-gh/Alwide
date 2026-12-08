#!/usr/bin/env python3
"""TM-13 + CO-07 dynamic proofs: input fragmentation.

CO-07: bracketed paste aborts after 100 ms idle (timeout(100) in
handleBracketedPaste, editor_input.c:141-146). Residual paste bytes are then
decoded as COMMANDS. Proof: send a paste split with a 300 ms gap where the
second fragment starts with 0x13 (Ctrl+S). On an untitled buffer a stray
Ctrl+S quits the editor ("No specified file" -> EVENT_QUIT). If the paste were
handled atomically the editor would stay alive with the text inserted.

TM-13: 20 ms per-byte getch timeout (TIME_OUT_DELAY, term_handler.h:20) splits
UTF-8 on fragmented input. Proof: send 0xC3, wait 60 ms (> 20 ms), send 0xA9
(the two bytes of U+00E9 'é'). A correct assembler yields 'é' in the buffer;
fragmented input yields mojibake/garbage. Buffer content read from --dump-state.
"""
import fcntl
import json
import os
import pty
import select
import shutil
import signal
import struct
import termios
import time

REPO = "/home/arno/dev/test/Alwide"
SCRATCH = os.path.join(REPO, "analysis", "repro", "work", "tm13_co07")
TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")
BIN = os.path.join(REPO, "al")


class MiniSession:
    def __init__(self, name):
        self.dir = os.path.join(SCRATCH, name)
        os.makedirs(self.dir, exist_ok=True)
        self.dump_path = os.path.join(self.dir, "dump.json")
        self.pid = None
        self.fd = None
        self.out = bytearray()

    def env(self):
        env = os.environ.copy()
        env["HOME"] = self.dir
        env["XDG_CONFIG_HOME"] = os.path.join(self.dir, "config")
        env["XDG_STATE_HOME"] = os.path.join(self.dir, "state")
        env["XDG_RUNTIME_DIR"] = os.path.join(self.dir, "runtime")
        os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700, exist_ok=True)
        env["TERM"] = "xterm-256color"
        env["LANG"] = "C.UTF-8"
        env.pop("DISPLAY", None)
        env.pop("ALWIDE_ASSETS_PATH", None)
        return env

    def start(self, args):
        if os.path.exists(self.dump_path):
            os.unlink(self.dump_path)
        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(self.dir)
            os.execvpe(BIN, [BIN, "--no-lsp", "--dump-state", self.dump_path] + args, self.env())
        self.pid, self.fd = pid, fd
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            self.drain(0.05)
            if b"\x1b[?2004h" in self.out:
                return
        raise RuntimeError("startup timeout")

    def drain(self, duration):
        end = time.monotonic() + duration
        while time.monotonic() < end:
            r, _, _ = select.select([self.fd], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(self.fd, 8192)
                    if not chunk:
                        return
                    self.out.extend(chunk)
                except OSError:
                    return

    def alive(self):
        if self.pid is None:
            return False
        wpid, _status = os.waitpid(self.pid, os.WNOHANG)
        if wpid == self.pid:
            self.pid = None
            return False
        return True

    def kill(self):
        if self.pid is not None:
            try:
                os.kill(self.pid, signal.SIGKILL)
                os.waitpid(self.pid, 0)
            except (ProcessLookupError, ChildProcessError):
                pass
            self.pid = None
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None

    def dump(self):
        if os.path.exists(self.dump_path):
            with open(self.dump_path) as f:
                return json.load(f)
        return None


def test_co07_fragmented_paste():
    s = MiniSession("co07")
    s.start([])  # untitled buffer: stray Ctrl+S => quit
    # Fragment 1: paste-start + first bytes.
    os.write(s.fd, b"\x1b[200~FIRST_FRAGMENT")
    # > 100 ms idle gap -> handleBracketedPaste breaks on ERR.
    time.sleep(0.35)
    # Fragment 2: begins with 0x13 (Ctrl+S) then more paste bytes + end seq.
    os.write(s.fd, b"\x13SECOND\x1b[201~")
    # Give the editor time to process: if 0x13 was executed as a command on the
    # untitled buffer, it prints "No specified file" and quits.
    deadline = time.monotonic() + 5
    exited = False
    while time.monotonic() < deadline:
        s.drain(0.05)
        if not s.alive():
            exited = True
            break
    visible = s.out.decode("utf-8", "replace")
    no_specified = "No specified file" in visible
    s.kill()
    return {
        "editor_exited_after_fragmented_paste": exited,
        "no_specified_file_message": no_specified,
        "verdict": "PROVEN" if (exited and no_specified) else ("PARTIAL" if exited else "NOT-REPRODUCED"),
    }


def test_tm13_split_utf8():
    s = MiniSession("tm13")
    target = os.path.join(s.dir, "utf8.txt")
    with open(target, "w") as f:
        f.write("")
    s.start([target])
    # Send the two bytes of 'é' (U+00E9 = C3 A9) split by 60 ms (> 20 ms timeout).
    os.write(s.fd, b"\xc3")
    time.sleep(0.06)
    os.write(s.fd, b"\xa9")
    time.sleep(0.3)
    # Also send a clean 'é' for comparison (atomic write).
    os.write(s.fd, "\u00e9".encode("utf-8"))
    time.sleep(0.3)
    # Quit (discard) and read dump-state for the buffer content.
    os.write(s.fd, b"\x11")
    time.sleep(0.3)
    if s.alive():
        os.write(s.fd, b"\x11")  # possible quit popup
        time.sleep(0.3)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and s.alive():
        s.drain(0.05)
    s.kill()
    dump = s.dump()
    content = None
    if dump and dump.get("files"):
        content = dump["files"][0].get("content")
    # What did the fragmented bytes produce vs the atomic one?
    fragmented_part = content[:1] if content else ""
    return {
        "buffer_content_repr": repr(content),
        "contains_clean_e_acute": "\u00e9" in (content or ""),
        "note": "first chars = result of fragmented C3..60ms..A9; last char = atomic 'é'",
        "verdict": "PROVEN" if content is not None and content != "\u00e9\u00e9" else "NOT-REPRODUCED",
    }


def main():
    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH)
    r1 = test_co07_fragmented_paste()
    r2 = test_tm13_split_utf8()
    out = {"CO-07": r1, "TM-13": r2}
    with open(os.path.join(TRANSCRIPTS, "tm13_co07_results.json"), "w") as f:
        json.dump(out, f, indent=2)
    print(json.dumps(out, indent=2))


if __name__ == "__main__":
    main()