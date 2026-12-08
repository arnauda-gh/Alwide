#!/usr/bin/env python3
"""TS-02 dynamic proof attempt: heap use-after-free via Lua cdef injection.

Trigger file:
    cdef("int x = 1;")   <- injection match; loads the C parser MID-highlight
                             -> addParserToParserList -> realloc(parsers.list)
                             -> old array (holding the RegexMap the caller
                                still references) is freed
    FOO_BAR = 1          <- next match; its #match? predicate evaluates through
                             the stale &parser->regex_map -> UAF read/write

Run ./al under a PTY (ASAN debug build). If ASAN catches the UAF the editor
aborts and prints a heap-use-after-free report to the PTY (stderr).
"""
import fcntl
import os
import pty
import select
import shutil
import signal
import struct
import termios
import time

REPO = "/home/arno/dev/test/Alwide"
SCRATCH = os.path.join(REPO, "analysis", "repro", "work", "ts02")
TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")
BIN = os.path.join(REPO, "al")

LUA_TRIGGER = """cdef("int x = 1;")
FOO_BAR = 1
LOCAL_CONST = 2
"""


def main():
    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH)
    home = os.path.join(SCRATCH, "home")
    os.makedirs(home)
    lua = os.path.join(SCRATCH, "trigger.lua")
    with open(lua, "w") as f:
        f.write(LUA_TRIGGER)

    dump_path = os.path.join(SCRATCH, "dump.json")
    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_STATE_HOME"] = os.path.join(home, ".state")
    env["XDG_RUNTIME_DIR"] = os.path.join(home, ".runtime")
    os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700, exist_ok=True)
    env["TERM"] = "xterm-256color"
    env["LANG"] = "C.UTF-8"
    env["ALWIDE_ASSETS_PATH"] = os.path.join(REPO, "assets")
    env.pop("DISPLAY", None)

    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(SCRATCH)
        os.execvpe(BIN, [BIN, "--no-lsp", "--dump-state", dump_path, lua], env)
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

    # Let the render loop highlight the file several times.
    drain(3.0)

    # Did the editor crash (ASAN abort) during highlighting?
    reaped = False
    exit_status = None
    try:
        wpid, status = os.waitpid(pid, os.WNOHANG)
        if wpid == pid:
            reaped = True
            exit_status = os.waitstatus_to_exitcode(status)
    except ChildProcessError:
        reaped = True

    if not reaped:
        # Still alive: quit normally and check.
        os.write(fd, b"\x11")
        time.sleep(0.5)
        deadline2 = time.monotonic() + 5
        while time.monotonic() < deadline2:
            drain(0.05)
            try:
                wpid, status = os.waitpid(pid, os.WNOHANG)
                if wpid == pid:
                    reaped = True
                    exit_status = os.waitstatus_to_exitcode(status)
                    break
            except ChildProcessError:
                reaped = True
                break
        if not reaped:
            try:
                os.kill(pid, signal.SIGKILL)
                os.waitpid(pid, 0)
            except (ProcessLookupError, ChildProcessError):
                pass
            exit_status = "killed"
    drain(0.3)
    try:
        os.close(fd)
    except OSError:
        pass

    text = out.decode("utf-8", "replace")
    # ASAN output lands in the editor's log (stderr is redirected there), not the PTY.
    log_path = os.path.join(home, ".state", "alwide", "alwide.log")
    log_text = ""
    if os.path.exists(log_path):
        with open(log_path, errors="replace") as f:
            log_text = f.read()
    asan_uaf = "heap-use-after-free" in log_text or "heap-use-after-free" in text
    asan_any = "AddressSanitizer" in log_text or "AddressSanitizer" in text
    with open(os.path.join(TRANSCRIPTS, "ts02_pty_output.txt"), "w") as f:
        f.write(text[-20000:])
    if log_text:
        with open(os.path.join(TRANSCRIPTS, "ts02_asan_report.txt"), "w") as f:
            f.write(log_text)

    result = {
        "editor_crashed_during_highlight": reaped and exit_status not in (0, "killed"),
        "exit_status": exit_status,
        "asan_heap_use_after_free": asan_uaf,
        "asan_any_report": asan_any,
    }
    import json
    with open(os.path.join(TRANSCRIPTS, "ts02_results.json"), "w") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result, indent=2))
    if asan_uaf:
        # print the key ASAN lines from the log
        idx = log_text.find("ERROR: AddressSanitizer")
        if idx >= 0:
            print(log_text[idx:idx + 900])
        else:
            idx = text.find("ERROR: AddressSanitizer")
            print(text[idx:idx + 900])
    print("VERDICT:", "PROVEN" if asan_uaf else ("NO-CRASH" if not asan_any else "ASAN-OTHER"))


if __name__ == "__main__":
    main()