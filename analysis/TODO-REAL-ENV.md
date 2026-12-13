# TODO — real-environment findings needing deep dives

Running list of things the user hit testing `al` with real hardware/terminals,
which code-level tests (synthesized PTY sequences) could not catch. Each entry:
observation → code facts → suspected cause → next-step plan.

---

## 1. Side mouse buttons (back/forward) do not work — TM-14 area (`a644f7a`)

**Observation (user, 2026-12-13):** tested with a real mouse; side buttons
"don't seem to work". Question asked: are they even mapped to something?

**Code facts (verified):**
- YES, mapped: `click_handler.c:handleClick` — BUTTON8 → `navigateBack`,
  BUTTON9 → `navigateForward` (before every other click branch).
- The parser only accepts SGR button numbers **128 → BUTTON8, 129 → BUTTON9**
  (`kitty_protocol.c:124-135` kitty path + `:218-223` legacy path, both
  press-only after TM-14's `terminator == 'M'` gate).
- Origin: `3511122` "Support for backward/foreward mouse button. **But almost
  all terminal don't send thoses key so a bit useless...**" — the 128/129
  encoding predates the catalog fixes; TM-14 only added the press-only gate.
- The e2e test `test_tm14_side_button_navigates_back.py` synthesizes
  `\x1b[<128;...M` — it mirrors the CODE's assumption, not any real terminal.
  Test-fidelity blind spot: green tests prove nothing about real hardware.

**Suspected cause:** 128/129 is a non-standard encoding. Common terminals send
X11 buttons 8/9 → SGR `8` (press) / `40` (release, +32 modifier bit). In the
parser, base 8 → `8 & (3|32)` = 8 → matches NO branch → `bstate` stays 0 →
event silently dropped (release 40 → base 32 → also dropped). So a terminal
sending the standard encoding is a 100% no-op.

**Next-step plan (deep dive):**
1. Capture what the user's terminal actually emits: the restored
   `printEventList` stderr debug (`90c5f95`) logs every raw MEVENT → run under
   debug, click a side button, read `alwide.log` / stderr. (Or `cat -v` after
   manually emitting the enable sequences.)
2. Identify the terminal's side-button encoding (xterm-family: 8/40; some send
   9/10 or nothing; kitty: own protocol).
3. Likely fix shape: accept standard 8/9 press (+ ignore 40/41 release) in BOTH
   parser paths → BUTTON8/9; keep 128/129 for whatever terminal motivated
   `3511122` (identify it first).
4. Re-point the e2e + C probe at the REAL encoding (keep synthesized ones only
   as documented aliases).
5. Needs from user: which terminal emulator(s) they test with.

**Status:** OPEN — documented, not investigated (user will batch these).
