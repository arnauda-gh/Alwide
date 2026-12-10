"""TS-21 follow-up regression: #lua-match? directive patterns converted to #match?.

Defect (found during TS-21 — analysis/fixlog/REVIEW-TS-21.md §6 item 2, lines
150-157): the three Lispy/comment-directive patterns in
`assets/queries/highlights-query.scm:57,64,67` used `#lua-match?`, which
`executeCurrentPredicate` (src/advanced/tree-sitter/tree_query.c) does not
implement — no lua-match branch -> the fall-through at :190 printed
"Unsupported predicates : 'lua-match?'." ONCE PER MATCH PER RENDER FRAME and
rejected every match -> the directive comments (;; inherits: / ;extends /
;format-ignore) rendered only via the plain `(comment) @comment` pattern
(dead @keyword intent + log spam).

Fix (this change, option (a) — convert, don't drop): rewrite each predicate as
ERE `#match?` (the supported predicate, tree_query.c:100-122 -> regexec):
  `^;+ *inherits *:`          identical in ERE (Lua `*` == ERE `*` here)
  `^;+ *extends *$`           identical in ERE
  `^;+%s*format%-ignore%s*$`  -> `^;+[[:space:]]*format-ignore[[:space:]]*$`
(Lua `%s` -> POSIX `[[:space:]]`, `%-` -> literal `-`; the full `ignore`
literal must stay — verified against glibc regcomp/regexec.)
No Lua runtime added (out of scope per ruling).

DISCRIMINATION (both gates FAIL pre-fix, PASS post-fix):
  (i)  NO SPAM: opening a .scm file with directive comments. Pre-fix: one
       "Unsupported predicates : 'lua-match?'" line per match per frame
       (probe: 9 lines over ~2.5s). Post-fix: zero.
  (ii) DIRECTIVE COMMENTS STILL HIGHLIGHTED AS @keyword: post-fix the
       converted predicates accept the matches; @keyword (capture index 11,
       priority 12) outranks @comment (capture index 6, priority 7) in
       tphd_mergeAttributes (highlight.c:105-108, higher/equal priority
       wins) -> the directive comments render in the @keyword color
       (38;5;26, single-parser session — TS-21-pinned slot). Pre-fix the
       matches were rejected -> the comments rendered ONLY in the @comment
       color (38;5;24; probe-verified).
"""

import os
import re
import unittest

from tests.e2e.harness import AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import CSI_RUN, read_alwide_log

# Leading-comment directives (patterns 1+2 require the comment to be the last
# of the program's LEADING comment run) plus a bare format-ignore. All three
# match the converted ERE predicates.
SCM_SRC = """;; inherits: python
;extends
;format-ignore
(named_node
  name: (identifier) @type)
"""

# @keyword is the 4th theme group -> fg color_index 20 + 2*3 = 26 (TS-21's
# KEYWORD_FG, single-parser session). @comment is the 3rd group -> 24.
KEYWORD_FG = rb"\x1b\[38;5;26m"
COMMENT_FG = rb"\x1b\[38;5;24m"


class TestTs21LuaMatchDirective(unittest.TestCase):
    def test_no_lua_match_spam_and_directives_highlighted(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            s.write_file("ts22.scm", SCM_SRC)
            s.start(args=[os.path.join(s.work_dir, "ts22.scm")])
            # Several render frames: the pre-fix rejection fires once per
            # match per frame (probe: 9 lines over ~2.5s).
            s._drain_pty(2.5)
            state = s.quit()

            self.assertEqual(state["file_count"], 1)

            log = read_alwide_log(s)
            # Gate (i): no per-match predicate spam.
            spam = [line for line in log.splitlines() if "Unsupported predicates" in line]
            self.assertEqual(
                spam,
                [],
                f"{len(spam)} 'Unsupported predicates' line(s) with the bundled "
                f"query-language asset (pre-fix: one per #lua-match? match per "
                f"render frame, e.g. \"Unsupported predicates : 'lua-match?'.\"):\n"
                + "\n".join(spam[:5]),
            )

            out = bytes(s.pty_output)

            # Gate (ii): each directive comment renders in the @keyword color.
            # Pre-fix the #lua-match? matches were rejected -> the comments
            # rendered only via (comment) @comment (slot 24), never slot 26.
            # A few literal chars (bg SGR `\x1b[100m` + a leading `; `) may
            # sit between the fg SGR and the token.
            for token in (b"inherits", b"extends", b"format-ignore"):
                self.assertIsNotNone(
                    re.search(KEYWORD_FG + CSI_RUN + rb"[ -~]{0,6}" + re.escape(token), out),
                    f"{token.decode()!r} directive comment never rendered in the "
                    f"@keyword color (pre-fix: #lua-match? unsupported -> match "
                    f"rejected, comment fell back to @comment)",
                )

            # And the @comment color must NOT precede the directive tokens in
            # the LAST render frame (pre-fix rendering). Check the final
            # occurrence of each token; only the directive lines are checked
            # here (the plain @type identifier line keeps its own color).
            for token in (b"inherits", b"extends", b"format-ignore"):
                idx = out.rfind(token)
                self.assertGreaterEqual(idx, 0, f"{token.decode()!r} never rendered")
                window = out[max(0, idx - 160):idx]
                self.assertNotIn(
                    COMMENT_FG,
                    window,
                    f"{token.decode()!r} directive still rendered in the @comment "
                    f"color (pre-fix: lua-match pattern dead)",
                )


if __name__ == "__main__":
    unittest.main()
