"""TS-17 regression: auto-pair insertion must not overflow `combined` for
user-configured pairs longer than the bundled single-char ones.

Defect (analysis/02_bugs.md TS-17:554, LOW):
  `ilj_handleAutoPairs` (src/advanced/intelligence/auto_pairs.c:37-39) built
  the inserted pair with `char combined[9]` + unbounded `strcat`. The config
  loader (language_feature.c:179-188) strncpy-terminates open/close within
  LF_PAIR_MAX_LENGTH (8) — up to 7 chars per side — so ANY user pair totaling
  >= 9 chars overflowed the 9-byte stack buffer. Bundled configs are
  single-char everywhere (safe as shipped); the trigger is a user-edited
  languages-features.json.

Fix (this change): size `combined` to the fields' DECLARED bound
(2 * LF_PAIR_MAX_LENGTH = 16 >= 7 + 7 + 1) and build it with snprintf; the
reject+warn branch is unreachable while the loader terminates both fields
(kept as a bounded-contract guard). No pair that the loader can produce is
rejected — unlike the catalog's load-time-validation alternative, valid user
configs keep working.

DISCRIMINATION (FAIL pre-fix, PASS post-fix):
  Overwrite languages-features.json (TS-21 §6.3: the harness copy in
  ~/.config/alwide is what default_path loads) so the lua feature carries the
  7+7-char pair ("<{({({(" / ">})})})"), open a .lua file and type '<'.
  Pre-fix: strcat writes 15 bytes + NUL into combined[9] -> ASAN
  stack-buffer-overflow, the editor dies (quit() raises on non-zero exit /
  sanitizer marker). Post-fix: the 15-char pair inserts intact, clean quit,
  and alwide.log carries NO "too long" rejection (the buffer is sized, not
  the pair refused).
"""

import json
import os
import unittest

from tests.e2e.harness import REPO_ROOT, AlwideSession
from tests.e2e.test_ts02_lua_cdef_uaf import read_alwide_log

# 7 chars each = LF_PAIR_MAX_LENGTH - 1 (the loader's strncpy bound):
# combined needs 7 + 7 + 1 = 15 bytes — pre-fix they land in combined[9].
LONG_OPEN = "<{({({("
LONG_CLOSE = ">})})})"


def long_pair_features_config():
    """The bundled features config with the lua pair replaced by the long one."""
    with open(os.path.join(REPO_ROOT, "assets", "languages-features.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    for lang in cfg:
        if lang["id"] == "lua":
            lang["pairs"] = [[LONG_OPEN, LONG_CLOSE]]
    return cfg


class TestTs17AutoPairsBounds(unittest.TestCase):
    def test_long_user_pair_inserts_without_overflow(self):
        with AlwideSession(clipboard_mode="fallback") as s:
            features_path = os.path.join(s.alwide_config_dir, "languages-features.json")
            with open(features_path, "w", encoding="utf-8") as f:
                json.dump(long_pair_features_config(), f)

            s.write_file("ts17.lua", "\n")
            # Pre-fix: the ASAN abort fires while typing '<' (the pair build),
            # i.e. before quit() — quit() then raises on the dead process.
            s.start(args=[os.path.join(s.work_dir, "ts17.lua")])
            s._drain_pty(1.0)
            s.type_text("<", delay=0.5)
            s._drain_pty(0.5)

            state = s.quit(expect_quit_popup=True)
            content = state["files"][0]["content"]
            self.assertEqual(
                content,
                LONG_OPEN + LONG_CLOSE + "\n",
                "the 7+7-char pair must insert intact (cursor parked between "
                "the halves); pre-fix the strcat overflow killed the editor",
            )

            # The fix SIZES the buffer — it must not reject the pair.
            log = read_alwide_log(s)
            self.assertNotIn(
                "too long to insert",
                log,
                "a loadable pair must never hit the bounded-contract reject",
            )


if __name__ == "__main__":
    unittest.main()