"""TS-02 regression: Lua cdef injection must survive the parsers.list realloc.

Defect (analysis/02_bugs.md TS-02, DYNAMIC-PROVEN):
  TS_highlightCurrentFile passes &parser->regex_map -- a pointer INTO the
  realloc-able parsers.list array -- into the match loop. A Lua cdef(...)
  injection match loads the C parser mid-highlight (getParserForLanguage ->
  addParserToParserList -> realloc(list)); when the block moves, the old
  array -- holding the still-referenced RegexMap -- is freed, and the next
  #match? predicate (the FOO_BAR line) evaluates through the stale map ->
  ASAN heap-use-after-free (read AND write); the editor aborts before the
  first paint. Evidence: analysis/repro/transcripts/ts02_asan_report.txt.

Fix (this change):
  executeHighlightQuery no longer holds a RegexMap* across the loop. It
  takes the language id (a stable string owned by TS_Data / the
  InjectionDescriptor, never by parsers.list) and re-fetches the
  ParserContainer -- &parser->regex_map included -- after
  executeInjectionHighlightQuery, the only call in the loop that can load a
  parser. Same highlights, no dangling pointer.

Scenario (stock build, no tampering -- mirrors
analysis/repro/scripts/repro_ts02_lua_uaf.py):
  a 3-line Lua file with cdef("int x = 1;") plus ALL-CAPS identifiers,
  opened in a session where the C parser is not loaded yet.

DISCRIMINATION: pre-fix the editor ASAN-aborts during the first highlight
  pass (non-zero exit, heap-use-after-free in alwide.log) and the PTY
  stream never contains the file content -- all assertions below fail.
  Post-fix: clean exit 0, no sanitizer markers, the Lua file renders, and
  the injected C content comes out with C token colors (not the enclosing
  Lua string color) -- the injection path completes and highlighting still
  works. NOTE: ncurses interleaves escape sequences between cells, so text
  assertions run on an ANSI-stripped copy of the PTY stream; color
  assertions match the SGR run emitted right before each token.

  Post-TS-08 update: the C @keyword slot assertion changed 38;5;54 ->
  38;5;26 — the TS-08 RGB-dedupe cache makes the injected C parser reuse
  the Lua parser's theme slots instead of burning a fresh second block
  (documented inline at the assertion).
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession


LUA_TRIGGER = 'cdef("int x = 1;")\nFOO_BAR = 1\nLOCAL_CONST = 2\n'

# ASAN reports land in alwide.log: debug builds redirect stderr there
# (setup.c setupProgramEnvironnemnt), not to the PTY.
SANITIZER_MARKERS = ("AddressSanitizer", "heap-use-after-free", "LeakSanitizer", "runtime error:")

# 256-color foreground SGR emitted by ncurses before a highlighted cell run.
FG_256 = rb"\x1b\[38;5;\d+m"
# Optional further CSI sequences (e.g. the \x1b[100m background) between the
# SGR and the text itself.
CSI_RUN = rb"(?:\x1b\[[0-9;?]*[A-Za-z])*"


def strip_ansi(data: bytes) -> bytes:
    """Drop CSI/OSC/DCS/esc sequences so bare screen text can be searched.

    ncurses emits attribute changes between adjacent cells, splitting words
    like 'cdef' across escape sequences; stripping recovers the text as it
    appeared on screen.
    """
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        c = data[i]
        if c != 0x1B:
            out.append(c)
            i += 1
            continue
        if i + 1 >= n:
            break
        c1 = data[i + 1]
        if c1 in (0x50, 0x58, 0x5E, 0x5F):  # DCS / PM / SOS / APC: -> BEL or ST
            j = i + 2
            while j < n:
                if data[j] == 0x07:
                    j += 1
                    break
                if data[j] == 0x1B and j + 1 < n and data[j + 1] == 0x5C:
                    j += 2
                    break
                j += 1
            i = min(j, n)
            continue
        if c1 == 0x5D:  # OSC: -> BEL or ST
            j = i + 2
            while j < n:
                if data[j] == 0x07:
                    j += 1
                    break
                if data[j] == 0x1B and j + 1 < n and data[j + 1] == 0x5C:
                    j += 2
                    break
                j += 1
            i = min(j, n)
            continue
        if c1 == 0x5B:  # CSI: params/intermediates then a final byte
            j = i + 2
            while j < n and 0x20 <= data[j] <= 0x3F:
                j += 1
            if j < n and 0x40 <= data[j] <= 0x7E:
                i = j + 1
            else:
                i = n
            continue
        # Two-/three-byte escape with intermediates (e.g. ESC ( B, ESC %).
        j = i + 1
        while j < n and 0x20 <= data[j] <= 0x2F:
            j += 1
        if j < n and 0x30 <= data[j] <= 0x7E:
            i = j + 1
        else:
            i += 2
    return bytes(out)


def colored_token_pattern(name: bytes) -> bytes:
    """Match `name` emitted right after a 256-color foreground SGR run."""
    return FG_256 + CSI_RUN + re.escape(name)


def read_alwide_log(s) -> str:
    path = os.path.join(s.state_home, "alwide", "alwide.log")
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


class TestTs02LuaCdefUaf(unittest.TestCase):
    def test_lua_cdef_injection_no_uaf_and_highlighting_survives(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("trigger.lua", LUA_TRIGGER)
            s.start(args=[os.path.join(s.work_dir, "trigger.lua")])
            # Let the render loop highlight the file several times; the
            # injection-driven parser load (the UAF trigger) happens on the
            # very first highlight pass.
            s._drain_pty(2.5)

            # quit() asserts exit code 0 and scans the PTY stream for
            # sanitizer markers. Pre-fix: the editor ASAN-aborts during the
            # first highlight pass -> non-zero exit -> AssertionError here.
            state = s.quit()

            # (i) Sanity: the Lua file is the dumped buffer, content intact.
            self.assertEqual(state["file_count"], 1)
            self.assertIn("cdef", state["files"][0]["content"])

            # (ii) No sanitizer report anywhere: alwide.log is where ASAN
            # lands (stderr redirect); the PTY stream was scanned by quit().
            log = read_alwide_log(s)
            for marker in SANITIZER_MARKERS:
                self.assertNotIn(
                    marker,
                    log,
                    f"sanitizer marker {marker!r} in alwide.log after the Lua "
                    f"cdef injection:\n{log[-3000:]}",
                )

            out = bytes(s.pty_output)
            text = strip_ansi(out)

            # (iii) Feature works post-fix: the Lua file -- including the
            # cdef(...) injection line and the ALL-CAPS constants -- was
            # rendered to the screen. Pre-fix the editor aborts BEFORE the
            # first paint, so none of the file content is in the PTY stream.
            self.assertIn(b"cdef", text, "cdef line never rendered (pre-fix: crash before first paint)")
            self.assertIn(b"FOO_BAR", text, "FOO_BAR line never rendered")
            self.assertIn(b"LOCAL_CONST", text, "LOCAL_CONST line never rendered")

            # (iv) The highlight pipeline is alive on BOTH sides of the fix:
            #  - `int` is a C keyword inside the cdef string. assets/theme
            #    maps @keyword (882,349,1000), so `int` MUST come out in the
            #    @keyword color: a broken injection would leave it in the
            #    enclosing Lua string color (28). This pins that the injected
            #    C parser's query ran and colored the injection content.
            #    TS-08 slot note: this assertion pinned 38;5;54 before TS-08
            #    (the C parser loaded SECOND, burning a fresh block: 48+2*3).
            #    With the TS-08 RGB->color dedupe cache (highlight.c), later
            #    parser loads REUSE the first parser's numbers, so the injected
            #    C parser's @keyword renders in the Lua session's slot 26
            #    (20+2*3, single-parser formula). The injection-vs-string
            #    discrimination is unchanged (keyword 26 != string 28).
            #  - `FOO_BAR` is captured through the #match? predicate -- the
            #    exact predicate path whose stale regex_map read caused the
            #    UAF -- and still comes out colorized.
            self.assertIsNotNone(
                re.search(rb"\x1b\[38;5;26m" + CSI_RUN + b"int", out),
                "`int` (C keyword inside the cdef injection) was not rendered "
                "in the @keyword color (palette 26, reused from the Lua "
                "parser's slot since TS-08) -- injection highlighting "
                "broken or missing?",
            )
            self.assertIsNotNone(
                re.search(colored_token_pattern(b"FOO_BAR"), out),
                "`FOO_BAR` (#match? predicate capture) was not rendered colorized",
            )


if __name__ == "__main__":
    unittest.main()
