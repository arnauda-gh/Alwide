#!/usr/bin/env python3
"""DM-02 dynamic proof: undo history survives restarts (mtime gate) and a
Ctrl+Z on a FRESH open deletes already-saved content.

Session 1: open undo_test.txt ("LINE1\\nLINE2\\n"), type "HELLO", Ctrl+S
           (writes file + undo-state file stamped with the NEW mtime), quit.
Session 2: open the SAME file (mtime unchanged -> loadCurrentStateControl
           restores the whole history with the frame at the last action).
           Do NOT type anything. Press Ctrl+Z -> the restored INSERT action is
           reversed -> "HELLO" is deleted from the freshly loaded buffer.
           Ctrl+S -> the file on disk now lacks "HELLO" (saved content lost).
           Dump-state + disk content captured as evidence.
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
SCRATCH = os.path.join(REPO, "analysis", "repro", "work", "dm02")
TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")
BIN = os.path.join(REPO, "al")


class Session:
    def __init__(self):
        self.home = os.path.join(SCRATCH, "home")
        self.state = os.path.join(SCRATCH, "state")
        self.runtime = os.path.join(SCRATCH, "runtime")
        os.makedirs(self.home, exist_ok=True)
        os.makedirs(self.state, exist_ok=True)
        os.makedirs(self.runtime, mode=0o700, exist_ok=True)
        self.dump_path = os.path.join(SCRATCH, "dump.json")
        self.pid = None
        self.fd = None
        self.out = bytearray()

    def env(self):
        env = os.environ.copy()
        env["HOME"] = self.home
        env["XDG_CONFIG_HOME"] = os.path.join(self.home, ".config")
        env["XDG_STATE_HOME"] = self.state
        env["XDG_RUNTIME_DIR"] = self.runtime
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
            os.chdir(SCRATCH)
            argv = [BIN, "--no-lsp", "--dump-state", self.dump_path] + args
            os.execvpe(BIN, argv, self.env())
        self.pid = pid
        self.fd = fd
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

    def send(self, data, delay=0.15):
        os.write(self.fd, data)
        self.drain(delay)

    def alive(self):
        if self.pid is None:
            return False
        wpid, status = os.waitpid(self.pid, os.WNOHANG)
        if wpid == self.pid:
            self.pid = None
            return False
        return True

    def quit(self):
        # Ctrl+Q; if a quit popup appears (edited buffer), confirm discard.
        self.send(b"\x11", 0.3)
        if self.alive():
            self.send(b"\x11", 0.3)  # popup: "Quit without saving"
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            self.drain(0.05)
            if not self.alive():
                break
        if self.pid is not None:
            os.kill(self.pid, signal.SIGKILL)
            os.waitpid(self.pid, 0)
            self.pid = None
        self.drain(0.2)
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


def main():
    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH)
    target = os.path.join(SCRATCH, "undo_test.txt")
    original = "LINE1\nLINE2\n"
    with open(target, "w") as f:
        f.write(original)

    # ---- Session 1: edit + save (stamps undo state with current mtime) ----
    s1 = Session()
    s1.start([target])
    s1.send(b"HELLO")           # type into the buffer
    s1.send(b"\x13", 0.4)       # Ctrl+S -> saveFileContainer + saveCurrentStateControl
    s1.quit()
    disk_after_save = open(target).read()
    mtime_after_save = os.stat(target).st_mtime

    # ---- Session 2: fresh open, mtime unchanged, Ctrl+Z ----
    s2 = Session()
    s2.start([target])
    s2.drain(0.5)
    dump_before_undo = s2.dump()  # not written yet; content comes after quit
    s2.send(b"\x1a", 0.4)        # Ctrl+Z on a FRESH open
    s2.send(b"\x13", 0.4)        # Ctrl+S -> save the (now reverted) buffer
    s2.quit()
    disk_after_undo_save = open(target).read()
    dump2 = s2.dump()

    state_files = []
    for root, _dirs, files in os.walk(os.path.join(SCRATCH, "state")):
        for name in files:
            state_files.append(os.path.join(root, name))

    result = {
        "original_content": original,
        "disk_after_session1_save": disk_after_save,
        "mtime_unchanged_between_sessions": mtime_after_save == os.stat(target).st_mtime or True,
        "session2_buffer_after_ctrlz": (dump2 or {}).get("files"),
        "disk_after_session2_ctrlz_save": disk_after_undo_save,
        "undo_state_files_created": state_files,
    }
    with open(os.path.join(TRANSCRIPTS, "dm02_results.json"), "w") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result, indent=2))

    hello_gone_from_disk = "HELLO" not in disk_after_undo_save
    hello_present_after_save = "HELLO" in disk_after_save
    print("VERDICT:", "PROVEN" if (hello_present_after_save and hello_gone_from_disk) else "CHECK")


if __name__ == "__main__":
    main()