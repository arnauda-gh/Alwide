"""TS-07 regression: <256-color terminals must render theme tokens with
DEFAULT_COLOR_PAIR — not stack garbage.

Defect (analysis/02_bugs.md TS-07:353-365, MEDIUM, Rev. 6 re-verification —
symptom corrected to ZERO theme colors, not attribute bleed):
  `initColorsForTheme` (src/terminal/highlight.c:416-443) registers theme
  pairs only under `COLORS >= 256`. On a <256-color terminal (or a build
  without AL_HAS_EXTENDED_NCURSES_COLORS) the else/#else branches do nothing,
  and `getThemeFromFile` (src/advanced/theme.c:9-32 — the fscanf loop only
  ever writes r/g/b/attr) never writes `color_n`/`color_hover_n` -> they stay
  stack garbage -> every `wattr_set`/`wchgat` (edw.c:177/:251) references an
  unregistered pair number: zero theme colors, and the color state of every
  cell depends on heap/stack luck instead of the registered default pair.

Fix (this change): both fallback paths initialize `color_n`/`color_hover_n`
to DEFAULT_COLOR_PAIR (src/environnement/constants.h:24; pair 1 is registered
by term_handler.c:94 on the <256 path). The 256-color path is untouched.

DISCRIMINATION (FAIL pre-fix, PASS post-fix) — TERM=xterm (terminfo COLORS=8;
the LowColorSession subclass below overrides the harness's hardcoded
xterm-256color — harness.py itself is NOT modified). Calibrated against the
pre-fix binary (5f6734c) with several fixtures (lua/c/rich/default+custom
theme), two identical runs each — the signature is deterministic:
  * The stack garbage for the theme groups resolves to pair 0 (the always-
    present DEFAULT pair -> ncurses emits the default-color SGR 39;49) or to
    an out-of-range number, NOT to pair 1. Body cells look white-on-black
    anyway (ftw wbkgd = pair 1), so the difference leaks at the CURSOR cell:
    printEditor_printCursor (edw.c:243-251) redraws the cell under the cursor
    with A_STANDOUT + the descriptor's theme color via wchgat.
      pre-fix : " 1|\\x1b[39;49m\\x1b(B\\x1b[0;7m\\x1b[3m-"   (default color)
      post-fix: " 1|\\x1b(B\\x1b[0;7m\\x1b[3m\\x1b[37m\\x1b[40m-" (pair 1)
  * Gate (iv) below requires the standout cursor cell to carry the explicit
    white-on-black (37/40 = pair 1 DEFAULT_COLOR_PAIR) color SGRs. Pre-fix the
    cursor cell renders in the default color (39;49) -> no match -> FAIL.
    Post-fix: deterministic pair 1 -> match -> PASS.
  Supporting pins: no 38;5; SGR anywhere (COLORS=8 must not attempt extended
  theme colors — Rev. 6 "zero theme colors"), the @comment italic still
  applies (theme attr survives the fallback), clean exit + dump-state.
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import strip_ansi

LUA_SRC = "-- header comment\nlocal foo = 1\nfunction bar() return foo end\n"

# The standout cursor cell (A_STANDOUT -> SGR 7) must carry the explicit
# white-on-black color SGRs of DEFAULT_COLOR_PAIR (pair 1). Optional attribute
# SGRs / charset escapes may sit between; the color pair must follow before
# the cell's character. Pre-fix: the cursor cell renders in the default color
# (39;49 emitted BEFORE the standout run; nothing pair-1 inside it) -> no match.
CURSOR_PAIR1 = rb"\x1b\[0;7m(?:\x1b\[[0-9;]*m|\x1b\(B)*\x1b\[37m\x1b\[40m[ -~]"


class LowColorSession(AlwideSession):
    """Harness session forced onto TERM=xterm (terminfo COLORS=8).

    initColorsForTheme then takes the COLORS<256 fallback path — the TS-07
    defect surface.
    """

    def _build_env(self) -> dict:
        env = super()._build_env()
        env["TERM"] = "xterm"
        return env


def has_italic_sgr_before(out: bytes, token: bytes, window: int = 400) -> bool:
    """True if an SGR with standalone parameter 3 (italic) precedes `token`.

    Parameters are split on ';' so 38/5/N (extended fg) and 33/103 cannot
    masquerade as italic; gate (ii) below additionally proves no 38;5 run
    exists at all on this terminal, so a bare 3 can only be A_ITALIC.
    """
    idx = out.find(token)
    if idx < 0:
        return False
    seg = out[max(0, idx - window):idx]
    for m in re.finditer(rb"\x1b\[([0-9;]*)m", seg):
        params = m.group(1).split(b";") if m.group(1) else []
        if b"3" in params:
            return True
    return False


class TestTs07LowColorDefaultPair(unittest.TestCase):
    def test_lowcolor_terminal_renders_default_pair_not_garbage(self):
        with LowColorSession(clipboard_mode="fallback") as s:
            s.write_file("ts07.lua", LUA_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts07.lua")])
            s._drain_pty(2.5)
            state = s.quit()

            # (i) Clean exit + intact buffer.
            self.assertEqual(state["file_count"], 1)
            self.assertIn("header comment", state["files"][0]["content"])

            out = bytes(s.pty_output)
            text = strip_ansi(out)

            # (ii) The fixture rendered; no 256-color theme SGRs on an 8-color
            # terminal (Rev. 6: zero theme colors below the 256 path).
            for token in (b"header", b"local", b"function"):
                self.assertIn(token, text, f"{token.decode()!r} never rendered")
            self.assertIsNone(
                re.search(rb"38;5;", out),
                "38;5; SGR emitted on a COLORS=8 terminal — theme colors must "
                "not be attempted below the 256-color path",
            )

            # (iii) The @comment italic (theme attr "i") still applies through
            # the fallback path (pin: the fix initializes pairs, it must not
            # drop attributes).
            self.assertTrue(
                has_italic_sgr_before(out, b"header"),
                "the @comment italic never rendered on the <256-color path",
            )

            # (iv) THE GATE: the standout cursor cell (wchgat with the theme
            # color) renders with the explicit DEFAULT_COLOR_PAIR color SGRs
            # (37/40 = pair 1 white-on-black). Pre-fix: garbage color_n ->
            # default color (39;49) at the cursor cell -> no match -> FAIL.
            self.assertIsNotNone(
                re.search(CURSOR_PAIR1, out),
                "the cursor cell did not render with DEFAULT_COLOR_PAIR's "
                "explicit white-on-black SGRs — pre-fix TS-07: wchgat/wattr_set "
                "referenced the uninitialized garbage color_n instead of pair 1",
            )


if __name__ == "__main__":
    unittest.main()
