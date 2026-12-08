#!/usr/bin/env python3
"""TM-02 / C-01 dynamic proof: Ctrl+S on an untitled buffer quits the editor.

Launch ./al with NO file argument (untitled buffer), type text, press Ctrl+S.
Expected per editor_input.c:708-712: io_file->status == NONE -> printf + EVENT_QUIT.
We observe the process exiting (non-zero or zero) right after Ctrl+S with the
typed content unsaved, and capture the screen showing 'No specified file'.
"""
import json
import os
import re
import sys
import time

REPO = "/home/arno/dev/test/Alwide"
sys.path.insert(0, os.path.join(REPO, "tests", "e2e"))
from harness import AlwideSession, Keys  # noqa: E402

TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")


def strip_ansi(data: bytes) -> str:
    text = data.decode("utf-8", "replace")
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    text = re.sub(r"\x1b[()][0-9A-Za-z]", "", text)
    return text.replace("\x1b", "")


def main():
    s = AlwideSession(clipboard_mode="fallback")
    try:
        s.start(args=[])  # no file -> untitled buffer; --no-lsp + --dump-state added by harness

        s.type_text("precious untitled work")
        s.send(Keys.CTRL_S, delay=0.1)
        # give the app time to process and (per bug) exit
        end = time.monotonic() + 5.0
        exited = False
        exit_status = None
        while time.monotonic() < end:
            s._drain_pty(0.05)
            wpid, status = os.waitpid(s.pid, os.WNOHANG)
            if wpid == s.pid:
                exited = True
                exit_status = os.waitstatus_to_exitcode(status)
                s.pid = None
                break
        if not exited:
            os.kill(s.pid, 2)  # SIGINT to let ncurses restore
            try:
                os.waitpid(s.pid, 0)
            except ChildProcessError:
                pass
            s.pid = None

        visible = strip_ansi(bytes(s.pty_output))
        with open(os.path.join(TRANSCRIPTS, "tm02_screen_after_ctrls.txt"), "w") as f:
            f.write(visible[-4000:])

        dump_state = None
        if os.path.exists(s.state_json_path):
            with open(s.state_json_path) as f:
                dump_state = json.load(f)
            # keep a copy in transcripts
            with open(os.path.join(TRANSCRIPTS, "tm02_dump_state.json"), "w") as f:
                json.dump(dump_state, f, indent=2)

        result = {
            "process_exited_after_ctrl_s": exited,
            "exit_code": exit_status,
            "no_specified_file_message_on_screen": "No specified file" in visible,
            "buffer_was_edited": any(f.get("edited") for f in (dump_state or {}).get("files", [])),
            "no_file_ever_written_to_disk": os.listdir(s.work_dir) == [],
        }
        print(json.dumps(result, indent=2))
        ok = exited and result["no_specified_file_message_on_screen"] and result["no_file_ever_written_to_disk"]
        print("VERDICT:", "PROVEN" if ok else "CHECK-MANUALLY")
    finally:
        s.cleanup()


if __name__ == "__main__":
    main()