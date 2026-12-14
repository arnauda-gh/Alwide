"""TS-09 regression: an unsupported attribute char in the user-editable theme
must warn + skip — never exit(0).

Defect (analysis/02_bugs.md TS-09:375-379, MEDIUM):
  `getAttrForTheme` (src/advanced/theme.c:48-89) hit `default:` on an unknown
  attribute char and called `exit(0)` (:82-84). The theme file is
  user-editable (loadNewParser's notify even tells users so), so one typo'd
  char killed the editor instantly — looking like a CLEAN exit (code 0) while
  unsaved work in other buffers was lost.

Fix (this change, user-approved ruling): `notifyUser(NULL, LOG_WARNING, ...)`
naming the bad char and its group, then `break` — the loop continues and the
attribute chars parsed before the bad one stay applied (A_BOLD etc.).

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  A custom theme (overwriting the harness-copied file — repo assets/config
  pins default_path=~/.config/alwide which beats ALWIDE_ASSETS_PATH, so the
  env-var copy in the repo is NOT what gets loaded; TS-21 §6.3) puts "bx" in
  the @keyword attr field: valid 'b' then BAD 'x'.
  Pre-fix: the first @keyword render (the `local` token) calls
  getAttrForTheme -> exit(0). The process dies during/right after startup;
  quit() raises (no --dump-state JSON: exit(0) bypasses the normal shutdown)
  and "Attribute x is not supported." lands in alwide.log via the stderr
  redirect.
  Post-fix: the editor stays ALIVE (clean quit + dump-state), alwide.log
  carries the warning naming 'x' and its group ('keyword' — the fscanf
  format " @%s" strips the '@'), and the valid groups still apply —
  the `function` keyword token renders in the @keyword palette slot
  (group order in the custom theme: function=0, keyword=1 -> 20 + 2*1 =
  22, the single-parser slot formula; the raw gate token is `function`
  because the cursor cell at (0,0) splits `local` across SGR runs), the
  file text renders, exit code 0.
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import CSI_RUN, read_alwide_log, strip_ansi

# Custom theme: 3 groups; @keyword carries valid 'b' followed by BAD 'x'.
THEME_WITH_BAD_ATTR = (
    '@function (1000, 360, 341) (1000, 360, 341) ""\n'
    '@keyword (882, 349, 1000) (882, 349, 1000) "bx"\n'
    '@variable (341, 780, 1000) (341, 780, 1000) ""\n'
)

LUA_SRC = "local foo = 1\nfunction bar() return foo end\n"

# @keyword = group 1 in the custom theme -> single-parser slot 20 + 2*1 = 22.
KEYWORD_FG = rb"\x1b\[38;5;22m"

class TestTs09BadThemeAttr(unittest.TestCase):
    def test_bad_attr_char_warns_and_skips_editor_stays_alive(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            # Overwrite the harness-copied theme (TS-21 §6.3: default_path in
            # assets/config -> ~/.config/alwide beats the env-var asset path).
            theme_path = os.path.join(s.alwide_config_dir, "theme")
            with open(theme_path, "w", encoding="utf-8") as f:
                f.write(THEME_WITH_BAD_ATTR)

            s.write_file("ts09.lua", LUA_SRC)
            # Pre-fix: the first highlight pass calls getAttrForTheme on
            # @keyword -> exit(0); the editor dies around startup.
            s.start(args=[os.path.join(s.work_dir, "ts09.lua")])
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            s._drain_pty(2.5)

            # Pre-fix: quit() raises here — exit(0) skipped the normal shutdown,
            # so no --dump-state JSON exists.
            state = s.quit()
            self.assertEqual(state["file_count"], 1)
            self.assertIn("local", state["files"][0]["content"])

            # Warning logged, naming the bad char AND its group (notify pattern
            # from theme.c:14; alwide.log is where stderr/notifications land).
            # NOTE: getThemeFromFile's format " @%s" strips the '@', so the
            # logged group name is 'keyword'. The warning repeats once per
            # render pass (warn+skip per the ruling; dedupe is a LOWs-agent
            # candidate, see fixlog).
            log = read_alwide_log(s)
            self.assertIn(
                "Unsupported theme attribute 'x' in group 'keyword'; skipping.",
                log,
                f"TS-09 warning missing from alwide.log:\n{log[-3000:]}",
            )

            # Editor alive and highlighting: the fixture rendered, and the
            # VALID groups still apply — the `function` keyword token (@keyword)
            # comes out in its palette slot 22 (the 'b' before 'x' stayed
            # parsed; the color slot proves the theme list survived the bad
            # char). Gate token note: `function`/`return`, NOT `local` — the
            # cursor sits at (0,0) and printEditor_printCursor's wchgat redraw
            # splits `local` across SGR runs in the raw stream.
            out = bytes(s.pty_output)
            text = strip_ansi(out)
            for token in (b"local", b"function", b"bar"):
                self.assertIn(token, text, f"{token.decode()!r} never rendered")
            self.assertIsNotNone(
                re.search(KEYWORD_FG + CSI_RUN + b"function", out),
                "the `function` keyword (@keyword) never rendered in its "
                "palette slot 22 — valid theme groups must still apply after "
                "the bad char is skipped",
            )


if __name__ == "__main__":
    unittest.main()
