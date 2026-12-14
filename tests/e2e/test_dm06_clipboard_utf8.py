"""DM-06 end-to-end discriminator (the live clipboard-paste trigger).

loadFromClipBoard (src/utils/clipboard_manager.c) reads clipboard bytes one
at a time and decoded multibyte chars with readChar_U8FromFileWithFirstUsingFd,
which pre-fix consumed utf8_size(lead) bytes WITHOUT validating continuation
bytes: pasting 'AB' + 0xC3 0x61 + 'CD' inserted a phantom 2-byte char {C3,61}
(garbage codepoint) — byte-count caches inflated, columns misplaced, and the
save/load round-trip broken (reload maps those bytes to '?').

Post-fix the stream reader routes through readChar_U8FromUntrustedArray: the
invalid sequence becomes a single '?' (bytes of a malformed sequence are
consumed from the stream — a raw fd has no pushback), valid sequences pass
through unchanged. The saved file must be valid UTF-8 with the '?'
replacement.
"""

import unittest

from tests.e2e.harness import AlwideSession, Keys


class TestDM06ClipboardInvalidUTF8(unittest.TestCase):
    def test_paste_invalid_utf8_replaced_with_question_mark(self):
        with AlwideSession(clipboard_mode="wayland_mock") as s:
            path = s.write_file("dm06.txt", "")
            s.start(args=[path])

            # Seed the mock clipboard with invalid UTF-8: 'AB' + 0xC3 'a' + 'CD'.
            with open(s.mock_clipboard_path, "wb") as f:
                f.write(b"AB\xC3\x61CD")

            s.send(Keys.CTRL_V, delay=0.3)  # paste via the mock wl-paste
            s.send(Keys.CTRL_S, delay=0.5)  # save the buffer to disk

            # quit() asserts exit code 0 and no sanitizer markers in the PTY.
            state = s.quit(save=False, expect_quit_popup=False)

            disk = s.read_file("dm06.txt", binary=True)
            self.assertNotIn(b"\x00", disk, f"unexpected NUL in pasted content: {disk.hex(' ')}")
            disk.decode("utf-8")  # must remain valid UTF-8 (raises otherwise)
            self.assertEqual(
                disk,
                b"AB?CD",
                "invalid sequence expected as a single '?' replacement "
                "(pre-fix: phantom {C3,61} bytes round-tripped to disk as invalid UTF-8)",
            )
            self.assertEqual(state["files"][0]["content"], "AB?CD")


if __name__ == "__main__":
    unittest.main()