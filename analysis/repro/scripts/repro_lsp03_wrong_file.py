#!/usr/bin/env python3
"""LSP-03 dynamic proof: a formatting response for file A is applied to the
ACTIVE file B after a tab switch (wrong-buffer corruption).

Setup: fake LSP server (scripts/fake_lsp_server.py) configured as the python
LSP exe via CWD assets (first-run config pinning, debug build). Two python
buffers: a.py ("AAA_LINE"), b.py ("BBB_LINE").

Sequence:
  1. launch ./al a.py b.py   (LSP enabled; server auto-spawned for both)
  2. wait for initialize handshake
  3. Ctrl+R on a.py          -> askFormatting(a.py), NO wait (editor_input.c:616)
  4. immediately Ctrl+Shift+Up -> active file becomes b.py
  5. fake server answers the formatting request 1s later with a
     whole-document edit "EVIL_FORMAT_MARKER\\n"
  6. responseDispatcher resolves target file = a.py (by request context name)
     but applyTextEditsArray uses data->cursor = b.py's cursor
     (editor_lsp.c:19) -> the edit lands in b.py's buffer.
  7. quit (discard), read --dump-state: expect b.py == marker, a.py unchanged.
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
SCRATCH = os.path.join(REPO, "analysis", "repro", "work", "lsp03")
TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")
BIN = os.path.join(REPO, "al")
FAKE_SERVER = os.path.join(REPO, "analysis", "repro", "scripts", "fake_lsp_server.py")
MARKER = "EVIL_FORMAT_MARKER\n"


def main():
    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH)
    home = os.path.join(SCRATCH, "home")
    os.makedirs(home)
    log_path = os.path.join(SCRATCH, "fake_lsp.log")

    # Assets with the weaponized python LSP entry (mimics untrusted repo).
    shutil.copytree(os.path.join(REPO, "assets"), os.path.join(SCRATCH, "assets"))
    lf_path = os.path.join(SCRATCH, "assets", "languages-features.json")
    with open(lf_path) as f:
        features = json.load(f)
    for entry in features:
        if entry.get("id") == "python":
            entry["lsp"]["exe"] = FAKE_SERVER
            entry["lsp"]["arguments"] = []
    with open(lf_path, "w") as f:
        json.dump(features, f, indent=2)
    os.chmod(FAKE_SERVER, 0o755)

    a_path = os.path.join(SCRATCH, "a.py")
    b_path = os.path.join(SCRATCH, "b.py")
    with open(a_path, "w") as f:
        f.write("AAA_LINE\n")
    with open(b_path, "w") as f:
        f.write("BBB_LINE\n")

    dump_path = os.path.join(SCRATCH, "dump.json")
    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_STATE_HOME"] = os.path.join(home, ".state")
    env["XDG_RUNTIME_DIR"] = os.path.join(home, ".runtime")
    os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700, exist_ok=True)
    env["TERM"] = "xterm-256color"
    env["LANG"] = "C.UTF-8"
    env["FAKE_LSP_LOG"] = log_path
    env["FAKE_LSP_FORMAT_DELAY"] = "1.0"
    env.pop("DISPLAY", None)
    env.pop("ALWIDE_ASSETS_PATH", None)

    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(SCRATCH)
        os.execvpe(BIN, [BIN, "--dump-state", dump_path, a_path, b_path], env)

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

    def alive():
        nonlocal pid
        if pid is None:
            return False
        wpid, status = os.waitpid(pid, os.WNOHANG)
        if wpid == pid:
            pid = None
            return False
        return True

    # 1. startup + LSP init handshake
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        drain(0.05)
        if b"\x1b[?2004h" in out:
            break
    drain(2.5)  # let initialize/initialized/didOpen complete

    server_log_init = open(log_path).read() if os.path.exists(log_path) else ""
    init_ok = "RECV" in server_log_init and "initialize" in server_log_init

    # 2. Ctrl+R on a.py (active file, index 0) -> formatting request, no wait.
    os.write(fd, b"\x12")
    drain(0.05)
    # 3. immediately switch to b.py: Ctrl+Shift+Up = CSI 1;6A
    os.write(fd, b"\x1b[1;6A")
    drain(0.3)
    # 4. wait for the delayed formatting response to arrive and be applied.
    drain(2.5)

    # 5. quit (b.py is now 'edited' -> quit popup; second Ctrl+Q = discard)
    os.write(fd, b"\x11")
    time.sleep(0.4)
    if alive():
        os.write(fd, b"\x11")
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline and alive():
        drain(0.05)
    if pid is not None:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        pid = None
    drain(0.2)
    try:
        os.close(fd)
    except OSError:
        pass

    dump = None
    if os.path.exists(dump_path):
        with open(dump_path) as f:
            dump = json.load(f)
    server_log = open(log_path).read() if os.path.exists(log_path) else ""

    files = (dump or {}).get("files", [])
    a_content = next((f.get("content") for f in files if f.get("path", "").endswith("a.py")), None)
    b_content = next((f.get("content") for f in files if f.get("path", "").endswith("b.py")), None)
    format_uri_lines = [l for l in server_log.splitlines() if l.startswith("FORMAT_REQUEST_URI")]

    result = {
        "lsp_initialized": init_ok,
        "formatting_requested_uri": format_uri_lines,
        "a_py_content": a_content,
        "b_py_content": b_content,
        "active_file_index": (dump or {}).get("active_file_index"),
        "disk_a": open(a_path).read(),
        "disk_b": open(b_path).read(),
    }
    with open(os.path.join(TRANSCRIPTS, "lsp03_results.json"), "w") as f:
        json.dump(result, f, indent=2)
    with open(os.path.join(TRANSCRIPTS, "lsp03_fake_server_log.txt"), "w") as f:
        f.write(server_log)
    print(json.dumps(result, indent=2))

    proven = (
        b_content == MARKER            # edit for a.py landed in b.py's buffer
        and a_content == "AAA_LINE\n"  # a.py buffer itself unchanged
        and any("a.py" in l for l in format_uri_lines)  # request targeted a.py
    )
    print("VERDICT:", "PROVEN" if proven else "CHECK")


if __name__ == "__main__":
    main()