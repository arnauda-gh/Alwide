"""DM-07 end-to-end discriminator (adapted from
analysis/repro/scripts/repro_dm07_nul_pty.py, which proved the pre-fix
behavior).

Raw bytes F7 BF BF BF fed through the PTY used to decode to codepoint
0x1FFFFF (manualUtf8Decode in src/core/editor_input.c had no ceiling), and
unicode_to_utf8 turned that into an all-zero Char_U8 — a literal NUL byte —
which was inserted, saved to disk (proven: disk_content_hex "58 00 59") and
would truncate strlen-based tooling; loadFile skips NULs, so the buffer and
the file diverged.

Post-fix the out-of-range sequence is rejected by manualUtf8Decode and its
bytes fall through to the existing normalize_legacy Tier-3 fallback (each raw
byte is re-inserted as its Latin-1 codepoint, exactly what a stray high byte
already did). The saved file must contain NO NUL and stay valid UTF-8.
"""

import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestDM07NulInput(unittest.TestCase):
    def test_invalid_4byte_sequence_never_inserts_nul(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            path = s.write_file("dm07.txt", "")
            s.start(args=[path])

            s.type_text("X")
            s.send(b"\xf7\xbf\xbf\xbf", delay=0.2)  # invalid: decoded to 0x1FFFFF pre-fix
            s.type_text("Y")
            s.send(Keys.CTRL_S, delay=0.5)  # save the buffer to disk

            # quit() asserts exit code 0 and no sanitizer markers in the PTY.
            state = s.quit(save=False, expect_quit_popup=False)

            disk = s.read_file("dm07.txt", binary=True)
            self.assertNotIn(
                b"\x00",
                disk,
                f"literal NUL inserted into the buffer and saved to disk: {disk.hex(' ')}",
            )
            disk.decode("utf-8")  # must remain valid UTF-8 (raises otherwise)
            self.assertIn(b"X", disk)
            self.assertIn(b"Y", disk)

            # Buffer/dump-state consistency: no NUL in the serialized content.
            self.assertNotIn("\x00", state["files"][0]["content"])


if __name__ == "__main__":
    unittest.main()