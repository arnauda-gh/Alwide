"""TS-01 regression: included_ranges must be reset after an injected parse.

Defect (analysis/02_bugs.md TS-01, HIGH, Rev. 6 re-confirmed):
  executeInjectionHighlightQuery sets ts_parser_set_included_ranges on the
  CACHED SHARED parser of the injected language (the only set site in src/,
  never reset). Rendering an HTML file with a <script> injection leaves the
  shared javascript parser pinned to the script's byte window inside
  index.html. parseTree is lazy (editor_state.c: only the current file is
  parsed, when tree == NULL), so the next .js file opened as a tab parses on
  the poisoned parser: it is truncated to the stale window (most of the file
  unhighlighted), or -- if the stale window lies past the new file's end --
  the input reader walks past EOF and the debug build aborts on
  readNu8CharAtPosition's assert (file_structure.c). Evidence:
  analysis/fixlog/ANALYSIS-batchD-reverification.md (t01: 72 -> 4 theme SGRs,
  ratio 0.056; EOF-overrun SIGABRT).

Fix (this change):
  ts_parser_set_included_ranges(parser, NULL, 0) immediately after the
  injected parse in executeInjectionHighlightQuery -- shared-parser cache
  design kept, ranges never leak into the next file of that language.

Fixtures are the t01 repro's (analysis/repro/batchd/t01_injection_ranges.py):
  index.html with 3 padding lines pushes the <script> window to ~= bytes
  [289, 332); main.js (~1 kB) contains that window (truncation gate);
  small.js is 18 bytes -- window start is past its EOF (overrun gate).

DISCRIMINATION (two gates, both FAIL pre-fix, both PASS post-fix):
  (i)  TRUNCATION: open index.html + main.js, switch tab with
       Ctrl+Shift+UP (editor_input.c H_KEY_CTRL_MAJ_UP -> act_NextFile;
       NOT Ctrl+Shift+Right), then count theme foreground SGRs (38;5;N,
       N >= 20) emitted after the switch. Pre-fix the poisoned parse loses
       the content highlights: measured 4 (distinct {54, 70}, chrome); the
       clean control measured 72. Post-fix the whole file highlights again:
       assert >= 20 theme SGRs and >= 4 distinct colors.
  (ii) EOF-OVERRUN: same flow with the 18-byte small.js -- the stale window
       [289,332) lies entirely past EOF. Pre-fix: SIGABRT (assert abort) ->
       quit() sees a non-zero exit / dead-pty write failure. Post-fix:
       clean exit 0 and no assert/sanitizer markers in alwide.log.
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import read_alwide_log, strip_ansi

# --- fixtures (verbatim sizes/content from the t01 repro) ---------------------

# 3 padding lines -> <script> raw_text starts around byte 289, window ~= [289, 332)
PAD = "\n".join(
    f"<!-- padding line {i:03d} pushes the script window off the top -->" for i in range(3)
)
HTML = f"""<!DOCTYPE html>
<html>
<head><title>t</title></head>
<body>
{PAD}
<script>
const q = 1;
function mini() {{ return q; }}
</script>
</body>
</html>
"""

# Real JavaScript, ~1 kB, so the stale window [289,332) lies INSIDE it
# (truncation, not EOF overrun). Keywords/strings/comments/numbers give
# plenty of theme captures (control: 72 theme-fg SGRs).
MAIN_JS = '''import { readFileSync } from "node:fs";

// configuration loader with a few helpers
const DEFAULTS = { retries: 3, timeout: 2500 };

function loadConfig(path, options = {}) {
    const merged = { ...DEFAULTS, ...options };
    try {
        const raw = readFileSync(path, "utf8");
        return JSON.parse(raw);
    } catch (error) {
        console.error("failed to read config:", error.message);
        return merged;
    }
}

class Registry {
    constructor(name) {
        this.name = name;
        this.items = new Map();
    }
    add(key, value) {
        if (this.items.has(key)) {
            throw new Error("duplicate key: " + key);
        }
        this.items.set(key, value);
        return this;
    }
    get(key) {
        return this.items.get(key) ?? null;
    }
}

export function createRegistry(name = "default") {
    const registry = new Registry(name);
    for (let i = 0; i < 10; i++) {
        registry.add("key" + i, i * 42);
    }
    return registry;
}

const config = loadConfig("/etc/alwide.json", { retries: 5 });
export default config;
'''

SMALL_JS = "x = 1\ny = 2\nz = x + y\n"  # 18 bytes < window start -> EOF overrun

# Ctrl+Shift+UP -> H_KEY_CTRL_MAJ_UP -> act_NextFile (editor_input.c).
# Harness correction from the re-verification: tab switch is NOT
# Ctrl+Shift+Right (\x1b[1;6C does nothing).
TAB_NEXT = b"\x1b[1;6A"

# Theme foreground SGRs below index 20 are not theme colors; the t01 metric
# counted 38;5;N with N >= 20. Control (main.js alone): 72; pre-fix poisoned
# tab-switch chunk: 4 (distinct {54, 70} -- chrome/leaked artifacts).
THEME_FG_MIN_POST_FIX = 20
THEME_DISTINCT_MIN_POST_FIX = 4


def theme_fg_counts(chunk: bytes):
    idxs = [int(m) for m in re.findall(rb"38;5;(\d+)", chunk)]
    theme = [i for i in idxs if i >= 20]
    return len(theme), len(set(theme))


class TestTs01InjectedRangesReset(unittest.TestCase):
    def test_plain_js_fully_highlighted_after_html_injection(self):
        """Gate (i): truncation -- the .js tab must render fully highlighted."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("index.html", HTML)
            s.write_file("main.js", MAIN_JS)
            s.start(args=[os.path.join(s.work_dir, "index.html"),
                          os.path.join(s.work_dir, "main.js")])
            # index.html renders first -> the <script> injection poisons the
            # shared JS parser's included_ranges (pre-fix: never reset).
            s._drain_pty(1.5)

            mark = len(s.pty_output)
            s.send(TAB_NEXT, delay=2.0)  # switch to main.js -> lazy parseTree
            chunk = bytes(s.pty_output[mark:])

            state = s.quit()  # pre-fix this session exits cleanly too

            self.assertEqual(state["file_count"], 2)

            # (i) The post-switch render must carry the FULL JS highlighting.
            # Pre-fix: stale window [289,332) truncates the parse -> measured
            # 4 theme SGRs / 2 distinct (chrome); control: 72.
            n_theme, n_distinct = theme_fg_counts(chunk)
            self.assertGreaterEqual(
                n_theme,
                THEME_FG_MIN_POST_FIX,
                f"only {n_theme} theme-fg SGRs ({n_distinct} distinct) after "
                "switching to main.js -- stale included_ranges truncation "
                f"(pre-fix measured 4, control 72). Chunk tail:\n"
                f"{chunk[-1500:]!r}",
            )
            self.assertGreaterEqual(n_distinct, THEME_DISTINCT_MIN_POST_FIX)

            # Sanity: the file content itself was rendered (text assertions
            # on the ANSI-stripped stream; ncurses splits words across SGRs).
            # Tokens from the visible viewport (lines 1-29 of a 30-row screen).
            text = strip_ansi(chunk)
            self.assertIn(b"loadConfig", text)
            self.assertIn(b"console.error", text)

    def test_tiny_js_no_eof_overrun_after_html_injection(self):
        """Gate (ii): EOF-overrun -- stale window past EOF must not abort."""
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("index.html", HTML)
            s.write_file("small.js", SMALL_JS)
            s.start(args=[os.path.join(s.work_dir, "index.html"),
                          os.path.join(s.work_dir, "small.js")])
            s._drain_pty(1.5)  # html renders -> poisons the shared JS parser

            # The stale window [~289, ~332) lies entirely past small.js's
            # 18-byte EOF. Pre-fix: the reader walks past EOF ->
            # readNu8CharAtPosition assert abort (SIGABRT) -> quit() below
            # surfaces a non-zero exit (or a dead-pty write error).
            s.send(TAB_NEXT, delay=2.0)

            state = s.quit()  # asserts exit code 0 + PTY sanitizer scan
            self.assertEqual(state["file_count"], 2)

            # The debug-build assert/sanitizer evidence lands in alwide.log
            # (stderr redirect), not the PTY stream.
            log = read_alwide_log(s)
            for marker in ("Assertion", "AddressSanitizer", "SEGV", "runtime error:"):
                self.assertNotIn(
                    marker,
                    log,
                    f"crash marker {marker!r} in alwide.log after switching to "
                    f"the 18-byte small.js (EOF overrun):\n{log[-3000:]}",
                )


if __name__ == "__main__":
    unittest.main()
