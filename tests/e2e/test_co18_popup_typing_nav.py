"""CO-18 regression: keys consumed by popups must not pollute the nav history.

Pre-fix, dispatchInput called handleNavigationHistoryEvent UNCONDITIONALLY
after the dispatch pipeline — even when handlePopupInput consumed the key.
Typing in the search popup therefore started a typing session at the FILE
CURSOR's position and pushed a phantom back-stack entry; a later Ctrl+U
popped it and produced a jarring jump back to the popup-open cursor position
(a no-op/jarring jump — the catalog's CO-18).

Fix: the pipeline now tracks which stage handled the key; popup-consumed keys
skip the nav-history event entirely.

Discrimination: 12-line file; 5x DOWN (cursor row 6); Ctrl+F opens the search
popup; type "ab" (popup-consumed; pre-fix pushes a phantom entry at row 6);
ESC closes the popup; 3x DOWN (row 9); Ctrl+U. Pre-fix: the phantom entry is
popped -> cursor jumps back to row 6. Post-fix: back stack is empty -> no-op,
cursor stays on row 9. Unedited buffer -> direct quit; dump-state carries the
cursor.
"""
import time
import unittest

from tests.e2e.harness import AlwideSession, Keys

DOWN5 = Keys.DOWN * 5
DOWN3 = Keys.DOWN * 3


class TestCo18PopupTypingNav(unittest.TestCase):
    def test_popup_typing_does_not_push_phantom_nav_entry(self):
        content = "".join(f"line{i}\n" for i in range(1, 13))  # 12 lines
        with AlwideSession(rows=30, cols=100) as s:
            target = s.write_file("co18.c", content)
            s.start(args=[target], use_no_lsp=True)

            s.send(DOWN5, delay=0.4)            # cursor row 1 -> 6
            s.send(Keys.CTRL_F, delay=0.3)      # search popup opens
            s.send(b"ab", delay=0.4)            # popup-consumed typing
            s.send(Keys.ESC, delay=0.3)         # popup closes
            s.send(DOWN3, delay=0.4)            # cursor row 6 -> 9
            s.send(b"\x15", delay=0.4)          # Ctrl+U: navigateBack
            time.sleep(0.3)

            state = s.quit(save=False, expect_quit_popup=False)
            cursor = state["files"][0]["cursor"]
            self.assertEqual(
                cursor["row"],
                9,
                f"popup typing polluted the nav history (pre-fix: Ctrl+U popped "
                f"the phantom typing-start entry and jumped back; got "
                f"row={cursor['row']} col={cursor['col']}, expected row=9)",
            )


if __name__ == "__main__":
    unittest.main()
