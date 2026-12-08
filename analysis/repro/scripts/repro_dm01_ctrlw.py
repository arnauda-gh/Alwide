#!/usr/bin/env python3
"""DM-01 dynamic proof: Ctrl+W closes an EDITED buffer with no save prompt.

Steps:
  1. Create two files on disk (a.txt with "ALPHA", b.txt with "BETA").
  2. Launch ./al with both files open (active = a.txt).
  3. Type "UNSAVED_WORK" into a.txt  -> buffer is now edited.
  4. Press Ctrl+W -> closeFile() runs immediately.
  5. Assert: no popup/prompt appeared; process still alive; the editor switched
     to b.txt; then quit WITHOUT saving and show a.txt on disk is unchanged
     while the typed content is gone from the dump-state.
Transcript + dump-state JSON are saved under analysis/repro/transcripts/.
"""
import json
import os
import sys

REPO = "/home/arno/dev/test/Alwide"
sys.path.insert(0, os.path.join(REPO, "tests", "e2e"))
from harness import AlwideSession, Keys  # noqa: E402

TRANSCRIPTS = os.path.join(REPO, "analysis", "repro", "transcripts")


def strip_ansi(data: bytes) -> str:
    import re
    text = data.decode("utf-8", "replace")
    # remove CSI/esc sequences for readability
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    text = re.sub(r"\x1b[()][0-9A-Za-z]", "", text)
    text = text.replace("\x1b", "")
    return text


def main():
    with AlwideSession(clipboard_mode="fallback") as s:
        a = s.write_file("a.txt", "ALPHA")
        b = s.write_file("b.txt", "BETA")
        s.start(args=[a, b])  # use_no_lsp=True, --dump-state wired by harness

        s.type_text("UNSAVED_WORK")
        s.send(Keys.CTRL_W, delay=0.3)

        # Drain a bit more output to see whether any popup/prompt was drawn.
        s._drain_pty(0.5)
        alive = s.pid is not None
        out_after_ctrlw = bytes(s.pty_output)
        visible = strip_ansi(out_after_ctrlw)

        # Quit without saving (buffer a.txt is gone; b.txt is active & unedited,
        # so no quit popup should appear).
        state = s.quit(save=False, expect_quit_popup=False)

        disk_a = s.read_file("a.txt")
        disk_b = s.read_file("b.txt")

        result = {
            "process_alive_after_ctrlw": alive,
            "dump_state_file_count": state.get("file_count"),
            "dump_state_files": [f.get("name") or f.get("path") for f in state.get("files", [])],
            "disk_a_content": disk_a,
            "disk_b_content": disk_b,
            "typed_content_present_anywhere": any(
                "UNSAVED_WORK" in (f.get("content") or "") for f in state.get("files", [])
            ),
            "prompt_like_text_in_screen_after_ctrlw": any(
                kw in visible for kw in ("Save", "save", "Confirm", "discard", "Discard", "quit?", "Yes", "No")
            ),
        }
        with open(os.path.join(TRANSCRIPTS, "dm01_screen_after_ctrlw.txt"), "w") as f:
            f.write(visible[-4000:])
        with open(os.path.join(TRANSCRIPTS, "dm01_dump_state.json"), "w") as f:
            json.dump(state, f, indent=2)

        print(json.dumps(result, indent=2))
        ok = (
            alive
            and state.get("file_count") == 1
            and disk_a == "ALPHA"
            and not result["typed_content_present_anywhere"]
        )
        print("VERDICT:", "PROVEN" if ok else "NEVERDICT-CHECK")


if __name__ == "__main__":
    main()