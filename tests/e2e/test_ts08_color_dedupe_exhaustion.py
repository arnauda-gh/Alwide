"""TS-08 regression: color-index exhaustion after ~8 languages must not kill
syntax coloring; RGB dedupe + bounds + can_change_color guard.

Defect (analysis/02_bugs.md TS-08:367-373, MEDIUM; exhaustion evidence in
REVIEW-TS-22.md re-check, probe analysis/repro/batchd/t08_exhaustion.py):
  `initColorsForTheme` (src/terminal/highlight.c:416-443) re-initializes the
  SAME theme RGBs at FRESH indices on every parser load: 14 groups x 2
  (fg+hover) = 28 indices per language, color_index starts at 20
  (src/main.c:23). After 8 languages color_index = 244; the 9th block
  (244..271) crosses the 255 boundary (partial), the 10th (272..299) and 11th
  (300..327) are fully invalid -> those languages render with ZERO theme
  colors (probe-verified pre-fix: lua partial, mk and md dead). There was no
  can_change_color() guard (contrast term_handler.c:66-75) and no bound
  check against COLORS.

Fix (this change, within the user-approved rulings):
  (a) RGB->color-number cache: later parser loads REUSE the first parser's
      numbers (color_index stops growing at 48). Within one load every group
      still takes its sequential slot (fg = base+2i, hover = base+2i+1), so
      the single-parser slot pins of TS-21/TS-22 (26/42/24) stay valid.
  (b) Bound: never init_color at index >= COLORS; overflow falls back to
      DEFAULT_COLOR_PAIR for that group.
  (c) can_change_color() guard: terminals without `oc` skip init_color
      entirely and fall back to DEFAULT_COLOR_PAIR (fixed palette).

DISCRIMINATION (FAIL pre-fix, PASS post-fix) — same scenario as the t08
probe: open 11 language files as tabs, cycle with Ctrl+Shift+UP
(editor_input.c H_KEY_CTRL_MAJ_UP -> act_NextFile), count theme fg SGRs
(38;5;N, 20 <= N <= 255) per post-switch render chunk:
  Pre-fix: tabs 1-8 healthy; tab 9 (lua) partial (only 244..254 usable);
  tabs 10-11 (mk, md) theme-fg = 0 (dead) -> the all-tabs gate fails.
  Post-fix: every tab renders theme colors, and ALL theme fg indices stay
  inside the first parser's block 20..47 (the dedupe pin — pre-fix later
  languages re-init at 48+ and run past 255).
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession

# Same fixture set as analysis/repro/batchd/t08_exhaustion.py (11 languages;
# the go query loads since TS-22, so all 11 parsers load successfully).
FILES = [
    ("ts08_01.py", "def foo():\n    return 1\n"),
    ("ts08_02.js", "const foo = 1;\nfunction bar() { return foo; }\n"),
    ("ts08_03.c", "int foo(void) { return 1; }\n"),
    ("ts08_04.css", "a { color: red; }\n"),
    ("ts08_05.json", '{"foo": 1}\n'),
    ("ts08_06.sh", "echo foo\n"),
    ("ts08_07.java", "class Foo { int bar() { return 1; } }\n"),
    ("ts08_08.go", "package main\nfunc foo() int { return 1 }\n"),
    ("ts08_09.lua", "local foo = 1\nfunction bar() return foo end\n"),
    ("ts08_10.mk", "all:\n\techo foo\n# c\n"),
    ("ts08_11.md", "# Title\n\nSome **bold** text.\n"),
]

# Ctrl+Shift+UP -> H_KEY_CTRL_MAJ_UP -> act_NextFile (same encoding as TS-01).
TAB_NEXT = b"\x1b[1;6A"

# First-parser theme block: color_index starts at 20, 14 groups x 2 = 28
# indices -> 20..47. Dedupe must keep every later parser inside this block.
FIRST_BLOCK_MAX = 47


def theme_fg_indices(chunk: bytes):
    """Theme foreground color numbers (256-color SGRs in the theme range)."""
    idxs = []
    for m in re.findall(rb"38;5;(\d+)", chunk):
        n = int(m)
        if 20 <= n <= 255:
            idxs.append(n)
    return idxs


class TestTs08ColorDedupeExhaustion(unittest.TestCase):
    def test_eleven_language_tabs_all_render_theme_colors(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            for name, content in FILES:
                s.write_file(name, content)
            s.start(args=[os.path.join(s.work_dir, name) for name, _ in FILES])
            s._drain_pty(2.0)

            # Tab 1 renders at startup (its parser loads first: indices 20-47).
            counts = [len(theme_fg_indices(bytes(s.pty_output)))]
            for _tab in range(2, len(FILES) + 1):
                mark = len(s.pty_output)
                s.send(TAB_NEXT, delay=1.2)
                counts.append(len(theme_fg_indices(bytes(s.pty_output[mark:]))))

            state = s.quit()
            self.assertEqual(state["file_count"], len(FILES))

            # Gate (i): every tab renders theme colors. Pre-fix: the 9th loaded
            # language crosses 255 (partial) and the 10th/11th are fully dead.
            for i, count in enumerate(counts):
                lang = FILES[i][0].rsplit(".", 1)[1]
                self.assertGreater(
                    count,
                    0,
                    f"tab {i + 1} ({lang}) renders ZERO theme colors — "
                    f"pre-fix TS-08: color-index exhaustion (28 fresh indices "
                    f"per parser load; per-tab counts were {counts})",
                )

            # Gate (ii) dedupe pin: all theme fg indices stay inside the first
            # parser's block 20..47. Pre-fix, later languages re-init the same
            # RGBs at 48+ and run past 255 (lua partial would show 244..254).
            all_idx = set(theme_fg_indices(bytes(s.pty_output)))
            self.assertTrue(
                all(20 <= n <= FIRST_BLOCK_MAX for n in all_idx),
                f"theme color indices escaped the first-parser block "
                f"20..{FIRST_BLOCK_MAX}: {sorted(all_idx)} — dedupe not active?",
            )


if __name__ == "__main__":
    unittest.main()
