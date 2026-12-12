"""TS-19 regression: a >=99-char `#set! injection.language` override must be
NUL-terminated in InjectionDescriptor.lang_id.

Defect (analysis/02_bugs.md TS-19, LOW):
  extractInjectionDataFromCapture (src/advanced/tree-sitter/tree_query.c)
  copied the #set! override with `strncpy(injection->lang_id, override,
  LANG_ID_LENGTH - 1)` -- strncpy does NOT NUL-terminate when the source is
  >= LANG_ID_LENGTH-1 (99) chars, and injection_init zeroes only lang_id[0].
  The unterminated buffer is then consumed as a C string by
  getParserForLanguage -> loadNewParser (`snprintf(container->lang_id, ...,
  "%s", language)`) and by the getTSLanguageFromString strcmp chain = OOB
  read (the capture path fillWithNodeContent terminates correctly, and the
  bundled queries use short names -- user-editable queries make the override
  path real).

Fix (this change):
  `injection->lang_id[LANG_ID_LENGTH - 1] = '\0';` right after the strncpy
  (truncate the override to 99 chars -- an over-long language name can never
  resolve anyway; the unknown-language notify path then fires gracefully).

Scenario:
  the session's highlights-markdown.scm (harness copy -- TS-21 s6.3) is
  overwritten so the html_block injection uses a 120-char language name; a
  markdown file with an html_block (<div>) triggers it.
  Pre-fix: lang_id holds 99 'X' + uninitialized stack bytes; the snprintf /
  strcmp scan runs past the InjectionDescriptor -> ASAN stack-buffer-overflow
  (the scan only stops early if the uninitialized lang_id[99] byte happens
  to be 0 -- on this ASAN build it deterministically is not; three pre-fix
  runs all abort). Post-fix: lang_id = 99 'X' + NUL -> unknown language ->
  notifyUser "Language : 'XXX...' tree-sitter wasn't implemented !" in
  alwide.log, injection skipped, clean exit.

DISCRIMINATION:
  The TERMINATION itself is NOT e2e-observable on this build: the OOB scan
  stops at the first NUL, and the uninitialized lang_id[99] slot deterministically
  holds 0x00 on the ASAN build (three pre-fix e2e runs passed -- no ASAN report).
  The committed discriminator for the termination is the unit probe
  tests/c/test_ts19_lang_id.c (make test_ts19): it pre-fills the descriptor with
  0xAB garbage so the unterminated buffer cannot hide -- pre-fix strnlen
  returns 100 (FAIL), post-fix 99 (PASS).
  This e2e test is the companion REGRESSION for the user-visible graceful
  path: pre-fix the session happens to survive (masked) and the warning is
  present, so it does NOT fail pre-fix; post-fix it must keep passing:
  clean exit 0 + "wasn't implemented" warning naming the truncated 99-char
  language + the full 120-char name NEVER appearing in the log (truncation,
  not whole-string consumption).
"""

import os
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import read_alwide_log

MD_SRC = "<div>\n</div>\n"

# 120-char language name: >= LANG_ID_LENGTH-1 (99) so the pre-fix strncpy
# leaves lang_id unterminated.
LONG_LANG = "X" * 120

OVERRIDE_MARKER = "tree-sitter wasn't implemented"


class TestTs19LongInjectionOverride(unittest.TestCase):
    def test_long_set_injection_language_terminated(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            query_path = os.path.join(s.alwide_config_dir, "queries", "highlights-markdown.scm")
            self.assertTrue(os.path.exists(query_path),
                            "precondition: harness must copy repo assets incl. the markdown query")
            with open(query_path, "r", encoding="utf-8") as f:
                original = f.read()
            needle = '(#set! injection.language "html")'
            self.assertIn(needle, original, "bundled markdown query must carry the html override")
            with open(query_path, "w", encoding="utf-8") as f:
                f.write(original.replace(needle, f'(#set! injection.language "{LONG_LANG}")'))

            s.write_file("ts19.md", MD_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts19.md")])
            if not s.debug_log_enabled:
                self.skipTest("debug build only: release sends stderr to /dev/null (no alwide.log)")
            s._drain_pty(2.0)
            state = s.quit()  # pre-fix: ASAN stack-buffer-overflow -> non-zero exit
            self.assertEqual(state["file_count"], 1)

            log = read_alwide_log(s)
            self.assertIn(
                OVERRIDE_MARKER,
                log,
                "the truncated (99-char) override language must reach the "
                "unknown-language notify path:\n" + log[-2000:],
            )
            self.assertIn(LONG_LANG[:99], log, "warning must name the truncated language")
            self.assertNotIn(LONG_LANG, log, "the override must be truncated to 99 chars, not read whole")

            for marker in ("AddressSanitizer", "stack-buffer-overflow", "SEGV", "runtime error:"):
                self.assertNotIn(marker, log, f"sanitizer marker {marker!r} in alwide.log:\n{log[-3000:]}")


if __name__ == "__main__":
    unittest.main()