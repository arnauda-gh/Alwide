#!/usr/bin/env python3
"""DM-07 end-to-end proof: raw bytes F7 BF BF BF fed to the editor decode to
codepoint 0x1FFFFF (manualUtf8Decode has no ceiling), unicode_to_utf8 returns
an all-zero Char_U8, and a literal NUL byte is inserted into the buffer —
observable in the saved file.

Sequence: open nul_test.txt, type 'X', send F7 BF BF BF, type 'Y', Ctrl+S,
quit. Expect disk file to contain X \\x00 Y (NUL between X and Y).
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
SCRATCH = os.path.join(REPO, "analysis", "repro", "work", "dm07")
TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")
BIN = os.path.join(REPO, "al")


def main():
    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH)
    home = os.path.join(SCRATCH, "home")
    os.makedirs(home)
    target = os.path.join(SCRATCH, "nul_test.txt")
    with open(target, "w") as f:
        f.write("")

    dump_path = os.path.join(SCRATCH, "dump.json")
    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_STATE_HOME"] = os.path.join(home, ".state")
    env["XDG_RUNTIME_DIR"] = os.path.join(home, ".runtime")
    os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700, exist_ok=True)
    env["TERM"] = "xterm-256color"
    env["LANG"] = "C.UTF-8"
    env.pop("DISPLAY", None)
    env.pop("ALWIDE_ASSETS_PATH", None)

    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(SCRATCH)
        os.execvpe(BIN, [BIN, "--no-lsp", "--dump-state", dump_path, target], env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
    out = bytearray()

    def drain(duration):
        end = time.monotonic() + duration
        while time.monotonic() < end:
            r, _, _ = select.select([fd], [], [], 0.05)
            if r:
                try:
                    chunk = os.read(fd, 8192)
                    if not chunk:
                        return
                    out.extend(chunk)
                except OSError:
                    return

    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        drain(0.05)
        if b"\x1b[?2004h" in out:
            break

    os.write(fd, b"X")
    time.sleep(0.1)
    os.write(fd, b"\xf7\xbf\xbf\xbf")  # the crafted 4-byte sequence -> 0x1FFFFF
    time.sleep(0.2)
    os.write(fd, b"Y")
    time.sleep(0.2)
    os.write(fd, b"\x13")  # Ctrl+S -> save
    time.sleep(0.5)
    quit_start = time.monotonic()
    os.write(fd, b"\x11")  # Ctrl+Q
    # Reap; if still alive after 1.5 s a quit popup may be showing -> Ctrl+Q once more.
    deadline = quit_start + 6
    reaped = False
    exit_status = None
    second_sent = False
    while time.monotonic() < deadline:
        drain(0.05)
        try:
            wpid, status = os.waitpid(pid, os.WNOHANG)
        except ChildProcessError:
            reaped = True
            break
        if wpid == pid:
            reaped = True
            exit_status = os.waitstatus_to_exitcode(status)
            break
        if not second_sent and time.monotonic() > quit_start + 1.5:
            os.write(fd, b"\x11")
            second_sent = True
    if not reaped:
        try:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)
        except (ProcessLookupError, ChildProcessError):
            pass
    drain(0.2)
    try:
        os.close(fd)
    except OSError:
        pass

    with open(target, "rb") as f:
        disk = f.read()

    result = {
        "disk_content_hex": disk.hex(" "),
        "disk_content_repr": repr(disk),
        "contains_nul": b"\x00" in disk,
        "has_X_and_Y_around_nul": disk == b"X\x00Y",
    }
    with open(os.path.join(TRANSCRIPTS, "dm07_pty_results.json"), "w") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result, indent=2))
    print("VERDICT:", "PROVEN" if result["contains_nul"] else "CHECK")


if __name__ == "__main__":
    main()