"""TS-10 regression: theme fscanf must be bounded and must diagnose malformed
lines — never overflow the stack struct, never truncate the theme silently.

Defect (analysis/02_bugs.md TS-10:540, LOW):
  `getThemeFromFile` (src/advanced/theme.c:19-28) parsed each theme entry with
  the unbounded format " @%s ... \\"%s\\"" into HighlightTheme.group[256] /
  .attr[10] (theme.h:15-16). A group token > 255 chars (or attr > 9) overflowed
  the STACK struct — ASAN stack-buffer-overflow, process dies. Any line not
  matching the exact 8-field pattern ended the loop with scan_res < 8 and no
  diagnostic: the rest of the theme was silently ignored.

Fix (this change): `%255s` / `%9s` (bounded by the destination sizes) + a
`notifyUser(NULL, LOG_WARNING, ...)` naming the theme file when scan_res is
neither 8 nor EOF (the loop then stops, same semantics as before, but with a
diagnostic instead of silence).

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  Custom themes overwrite the harness-copied file (TS-21 §6.3: default_path in
  assets/config pins ~/.config/alwide, which beats ALWIDE_ASSETS_PATH), following
  tests/e2e/test_ts09_bad_theme_attr.py.
  (i) long group token: a 300-char '@AAAA...' line. Pre-fix: fscanf %s writes
      301 bytes into the 256-byte group field — past the end of the stack
      HighlightTheme struct -> ASAN stack-buffer-overflow, the editor dies
      (start() or quit() raises; sanitizer marker in the PTY stream).
      Post-fix: the token is bounded (255 chars), the next format unit does not
      match the leftover token -> the malformed-line warning fires, the editor
      stays ALIVE (clean quit + dump-state), alwide.log carries
      "Malformed line in theme file".
  (ii) malformed line: "this is not a theme line" between two valid entries.
      Pre-fix: fscanf returns 0 (literal '@' mismatches 't' before any
      conversion) -> silent loop end, @keyword dropped, NO warning in
      alwide.log. Post-fix: same parse, but the warning names the theme file.
"""

import os
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import read_alwide_log

# (i) A 300-char group token: > 255 -> pre-fix %s overflows group[256] (the
# last struct field) -> ASAN stack-buffer-overflow.
LONG_GROUP_TOKEN = "@" + "A" * 300
THEME_LONG_TOKEN = (
    f"{LONG_GROUP_TOKEN} (1000, 360, 341) (1000, 360, 341) \"\"\n"
    '@keyword (882, 349, 1000) (882, 349, 1000) ""\n'
)

# (ii) A valid entry, a malformed line, then another valid entry.
THEME_MALFORMED_LINE = (
    '@function (1000, 360, 341) (1000, 360, 341) ""\n'
    "this is not a theme line\n"
    '@keyword (882, 349, 1000) (882, 349, 1000) ""\n'
)

LUA_SRC = "local foo = 1\nfunction bar() return foo end\n"

MALFORMED_WARNING = "Malformed line in theme file"


class TestTs10ThemeScanBounds(unittest.TestCase):
    def _check_theme(self, theme_content: str):
        with AlwideSession(clipboard_mode="fallback") as s:
            theme_path = os.path.join(s.alwide_config_dir, "theme")
            with open(theme_path, "w", encoding="utf-8") as f:
                f.write(theme_content)

            s.write_file("ts10.lua", LUA_SRC)
            # Pre-fix (i): the theme load happens while the parser for the
            # opened file is created — the ASAN abort can kill the process
            # during startup (start() raises) or right after (quit() raises on
            # the sanitizer marker / non-zero exit). Either way: FAIL.
            s.start(args=[os.path.join(s.work_dir, "ts10.lua")])
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            s._drain_pty(1.5)
            state = s.quit()

            # Clean shutdown + buffer round-trip: the editor survived the
            # custom theme (pre-fix (i): ASAN stack-buffer-overflow, no
            # dump-state JSON).
            self.assertEqual(state["file_count"], 1)
            self.assertIn("local foo = 1", state["files"][0]["content"])

            # Pre-fix (ii): scan_res = 0 on "this is not a theme line" ->
            # silent loop end (the @keyword entry after it is dropped with NO
            # diagnostic). Post-fix: the warning names the theme file.
            log = read_alwide_log(s)
            self.assertIn(
                MALFORMED_WARNING,
                log,
                f"TS-10 warning missing from alwide.log:\n{log[-3000:]}",
            )

    def test_long_group_token_bounded_editor_stays_alive(self):
        self._check_theme(THEME_LONG_TOKEN)

    def test_malformed_line_warns_instead_of_silent_truncation(self):
        self._check_theme(THEME_MALFORMED_LINE)


if __name__ == "__main__":
    unittest.main()