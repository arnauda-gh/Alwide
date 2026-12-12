"""TM-13 regression: a UTF-8 sequence fragmented over a fragmented link must
still decode to one character, not mojibake.

Pre-fix, the global getch timeout was TIME_OUT_DELAY (20 ms) everywhere, so
a multibyte sequence split by a >20 ms gap (high-latency SSH/multiplexers)
failed manualUtf8Decode's continuation reads and normalize_legacy re-inserted
each raw byte as Latin-1 ('é' = C3 A9 split by 60 ms became 'Ã©'). The kitty
parser's comments already claimed "up to 100ms" per byte — the code never did
it. Fix: SEQUENCE_ASSEMBLY_TIMEOUT (100 ms) for the assembly reads only; the
idle poll stays at 20 ms.

Promoted from analysis/repro/scripts/repro_tm13_co07_fragmentation.py
(TM-13 part). Discrimination: split C3..60ms..A9 then an atomic 'é'; the
dumped buffer must be exactly 'éé'. Pre-fix: 'Ã©é' (FAIL).
"""
import os
import time
import unittest

from tests.e2e.harness import AlwideSession


class TestTm13FragmentedUtf8(unittest.TestCase):
    def test_fragmented_utf8_decodes_as_one_char(self):
        with AlwideSession() as s:
            target = s.write_file("tm13_utf8.txt", "")
            s.start(args=[target])  # --no-lsp

            # 'é' = 0xC3 0xA9 split by 60 ms (> the old 20 ms timeout,
            # < the new 100 ms assembly timeout).
            os.write(s.pty_fd, b"\xc3")
            time.sleep(0.06)
            os.write(s.pty_fd, b"\xa9")
            time.sleep(0.3)
            # Atomic 'é' for comparison.
            os.write(s.pty_fd, "\u00e9".encode("utf-8"))
            time.sleep(0.3)

            state = s.quit(save=False, expect_quit_popup=True)
            content = state["files"][0]["content"]
            self.assertEqual(content, "\u00e9\u00e9",
                             f"fragmented UTF-8 produced mojibake (TM-13): {content!r}")
            self.assertNotIn("\u00c3", content)


if __name__ == "__main__":
    unittest.main()
