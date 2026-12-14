"""CO-09 regression: the harness sanitizer scan must also see alwide.log reports.

Defect (analysis/02_bugs.md CO-09:588, TOOLING): `AlwideSession.quit()`
scanned ONLY the PTY `output_text` for sanitizer markers, while debug builds
redirect stderr to `$XDG_STATE_HOME/alwide/alwide.log` (setup.c
setupProgramEnvironnemnt, `_SHOW_ERROR`) — ASan/LSan reports never appear in
the scanned text, so leaks/sanitizer diagnostics only failed indirectly via
the exit-code check.

Fix: `quit()` scans `alwide.log` for sanitizer markers in addition to the PTY
text. Release builds (stderr -> /dev/null, no sanitizer runtime linked) never
create the log file: the scan is skipped — there is nothing producible to
scan. UBSan (`-fsanitize=undefined`) is not compiled in either mode; the
`runtime error:` marker stays as a forward-compat scan, and enabling UBSan
is left as a separate build decision (new UB classes could fire suite-wide).

Discrimination:
- test_planted_asan_marker_fails_session: plants `ERROR: AddressSanitizer` +
  `SUMMARY:` lines into the session's alwide.log, asserts quit() raises.
  Pre-fix (PTY-only scan): quit() succeeds -> test FAILS. Post-fix: PASS.
- test_planted_ubsan_marker_fails_session: same shape for `runtime error:`.
- test_clean_session_passes_log_scan: control — a normal debug log (notify /
  warning lines) must NOT trip the new scan (false-positive guard).

Release-build behavior: the first two tests skipTest (no alwide.log to plant
into); the control test still passes (scan skipped, quit clean).
"""

import os
import unittest

from tests.e2e.harness import AlwideSession


ASAN_PLANT = (
    "==12345==ERROR: AddressSanitizer: heap-use-after-free on address 0x603000000010\n"
    "SUMMARY: AddressSanitizer: heap-use-after-free src/example.c:1:1 in example\n"
)
UBSAN_PLANT = "src/example.c:1:1: runtime error: signed integer overflow\n"


def _plant_and_expect_failure(test, s, plant):
    log_path = os.path.join(s.state_home, "alwide", "alwide.log")
    if not os.path.exists(log_path):
        test.skipTest("debug build required: no alwide.log (release stderr -> /dev/null)")
    with open(log_path, "a", encoding="utf-8") as f:
        f.write(plant)
    with test.assertRaises(AssertionError) as ctx:
        s.quit()
    test.assertIn("alwide.log", str(ctx.exception))


class TestCo09SanitizerScan(unittest.TestCase):
    def test_planted_asan_marker_fails_session(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start([])
            _plant_and_expect_failure(self, s, ASAN_PLANT)

    def test_planted_ubsan_marker_fails_session(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.start([])
            _plant_and_expect_failure(self, s, UBSAN_PLANT)

    def test_clean_session_passes_log_scan(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("co09_clean.txt", "int main(void) { return 0; }\n")
            s.start(args=["co09_clean.txt"])
            # Must not raise: a normal debug log (notify/warning lines, no
            # sanitizer markers) passes the new alwide.log scan.
            state = s.quit()
            self.assertEqual(state["file_count"], 1)


if __name__ == "__main__":
    unittest.main()
