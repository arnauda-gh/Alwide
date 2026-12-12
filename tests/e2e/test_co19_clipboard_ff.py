"""CO-19 end-to-end discriminator: clipboard paste byte handling + size cap.

loadFromClipBoard (src/utils/clipboard_manager.c) read the helper stream into a
SIGNED char and broke on `c == EOF`: a clipboard byte 0xFF reads as -1 and the
paste SILENTLY STOPPED mid-stream. iscntrl(c) on the signed char was UB for
bytes >= 0x80 (DM-15 class), and there was no size bound at all — a huge
wl-paste/xclip output allocated straight into the buffer.

Post-fix: bytes are read as unsigned char, EOF comes only from read()'s return,
iscntrl gets a well-defined argument, and a single paste is capped at
MAX_CLIPBOARD_PASTE_BYTES (4 MB, the repo's only historical buffer bound).
0xFF is not a control char: DM-17 strict lead classification routes it to the
'?' replacement path, and valid UTF-8 around it must pass through unchanged.
"""

import unittest

from tests.e2e.harness import AlwideSession, Keys

# Keep in sync with MAX_CLIPBOARD_PASTE_BYTES in src/utils/clipboard_manager.c.
MAX_CLIPBOARD_PASTE_BYTES = 4000000


class TestCO19ClipboardReaderBytes(unittest.TestCase):
    def test_0xff_midstream_does_not_truncate_paste(self):
        with AlwideSession(clipboard_mode="wayland_mock") as s:
            path = s.write_file("co19.txt", "")
            s.start(args=[path])

            # Seed: 'AB' + 0xFF + valid 'é' (C3 A9) + 'CD'.
            with open(s.mock_clipboard_path, "wb") as f:
                f.write(b"AB\xFF\xC3\xA9CD")

            s.send(Keys.CTRL_V, delay=0.5)  # paste via the mock wl-paste
            s.send(Keys.CTRL_S, delay=0.5)  # save the buffer to disk

            state = s.quit(save=False, expect_quit_popup=False)

            disk = s.read_file("co19.txt", binary=True)
            self.assertEqual(
                disk,
                b"AB?\xC3\xA9CD",
                "0xFF must not end the stream (pre-fix: paste truncated to b'AB'); "
                "0xFF routes to '?' via strict lead classification and the valid "
                "multibyte sequence must pass through unchanged",
            )
            self.assertEqual(state["files"][0]["content"], "AB?\u00e9CD")

    def test_paste_size_cap(self):
        with AlwideSession(clipboard_mode="wayland_mock") as s:
            path = s.write_file("co19cap.txt", "")
            s.start(args=[path])

            oversized = b"A" * (MAX_CLIPBOARD_PASTE_BYTES + 65536)
            with open(s.mock_clipboard_path, "wb") as f:
                f.write(oversized)

            s.send(Keys.CTRL_V, delay=25.0)  # paste via the mock wl-paste
            s.send(Keys.CTRL_S, delay=2.0)

            state = s.quit(save=False, expect_quit_popup=False)

            disk = s.read_file("co19cap.txt", binary=True)
            self.assertEqual(
                len(disk),
                MAX_CLIPBOARD_PASTE_BYTES,
                f"paste expected to stop at the {MAX_CLIPBOARD_PASTE_BYTES}-byte cap "
                f"(pre-fix: all {len(oversized)} bytes inserted, unbounded)",
            )
            self.assertEqual(disk, b"A" * MAX_CLIPBOARD_PASTE_BYTES)
            self.assertEqual(len(state["files"][0]["content"]), MAX_CLIPBOARD_PASTE_BYTES)


if __name__ == "__main__":
    unittest.main()