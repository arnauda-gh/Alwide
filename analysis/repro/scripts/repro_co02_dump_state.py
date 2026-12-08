#!/usr/bin/env python3
"""CO-02 dynamic proof: `al --dump-state notes.c` consumes notes.c as the dump
output path and truncates/overwrites it with editor-state JSON.

Runs ./al --dump-state notes.c under a PTY in a scratch dir (clean HOME),
quits with Ctrl+Q, then shows notes.c content replaced by JSON.
"""
import fcntl
import json
import os
import pty
import select
import shutil
import signal
import struct
import sys
import termios
import time

REPO = "/home/arno/dev/test/Alwide"
SCRATCH = os.path.join(REPO, "analysis", "repro", "work", "co02")
TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")
BIN = os.path.join(REPO, "al")


def main():
    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH)
    home = os.path.join(SCRATCH, "home")
    os.makedirs(home)

    notes = os.path.join(SCRATCH, "notes.c")
    important = "important original user content\n"
    with open(notes, "w") as f:
        f.write(important)
    size_before = os.path.getsize(notes)

    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_STATE_HOME"] = os.path.join(home, ".state")
    env["XDG_RUNTIME_DIR"] = os.path.join(home, ".runtime")
    os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700, exist_ok=True)
    env["TERM"] = "xterm-256color"
    env["LANG"] = "C.UTF-8"
    env.pop("DISPLAY", None)
    # No ALWIDE_ASSETS_PATH: first run generates config from CWD assets (repo assets exist).

    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(SCRATCH)
        os.execvpe(BIN, [BIN, "--no-lsp", "--dump-state", notes], env)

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

    # wait for ncurses init
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        drain(0.05)
        if b"\x1b[?2004h" in out:
            break

    drain(0.5)
    os.write(fd, b"\x11")  # Ctrl+Q -> quit (untitled buffer, unedited -> no popup)
    exit_status = None
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        drain(0.05)
        wpid, status = os.waitpid(pid, os.WNOHANG)
        if wpid == pid:
            exit_status = os.waitstatus_to_exitcode(status)
            break
    if exit_status is None:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        exit_status = "killed-timeout"
    drain(0.2)
    try:
        os.close(fd)
    except OSError:
        pass

    with open(notes, "rb") as f:
        after = f.read()
    size_after = len(after)

    is_json = after.lstrip()[:1] == b"{"
    try:
        json.loads(after.decode("utf-8", "replace"))
        parsed = True
    except Exception:
        parsed = False

    result = {
        "exit_status": exit_status,
        "notes_c_before": important,
        "size_before": size_before,
        "size_after": size_after,
        "notes_c_after_is_json": is_json,
        "notes_c_after_parses_as_json": parsed,
        "original_content_preserved": important.encode() in after,
        "notes_c_after_head": after[:200].decode("utf-8", "replace"),
    }
    with open(os.path.join(TRANSCRIPTS, "co02_notes_c_after.txt"), "wb") as f:
        f.write(after)
    print(json.dumps(result, indent=2))
    ok = is_json and parsed and not result["original_content_preserved"]
    print("VERDICT:", "PROVEN" if ok else "CHECK")


if __name__ == "__main__":
    main()