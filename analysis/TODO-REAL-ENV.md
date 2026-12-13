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

---

# PART 2 — Architecture TODOs (user-directed, 2026-12-13)

## A. Single path/dir resolution API — "where goes where" rework

**The fact:** the repo has NO single authority for "which folder does what".
Path/dir knowledge is fragmented across ad-hoc `getenv` sites and per-module
assembly:

- `tools.c`: `getAlwideStateDir` (XDG_STATE_HOME → HOME → /tmp fallback,
  absolute-validated for XDG only), `getAlwideRuntimeDir` (XDG_RUNTIME_DIR).
- `config.c`: HOME + `ALWIDE_ASSETS_PATH` assembly, no absolute validation.
- `viewport_history.c` (×3), `language_feature.c`: HOME-based paths, ad hoc.
- `editor_init.c` / `workspace.c`: CO-17 trusted-cwd block (getcwd → PWD
  fallback + isDir) — the SAME block duplicated.
- `lsp_handler.c:291`: `getenv("PWD")` returned RAW (the one unvalidated
  $PWD-as-directory site; LSP-17 handles NULL only).
- temp dir: no unified notion (mkstemp sites resolve their own parents).

**The goal (user):** ONE api, ONE way to get pwd / cwd / state dir / temp dir /
config dir / assets dir / runtime dir. Every consumer calls the same module;
trust rules (absolute-validation, getcwd-over-$PWD, isDir checks) live in ONE
place instead of being re-invented (or forgotten) per call site.

**Sketch:** new `src/utils/paths.{c,h}` — e.g. `paths_cwd(buf,n)` (CO-17
logic), `paths_pwd_fallback(buf,n)`, `paths_state_dir(sub,buf,n)`,
`paths_runtime_dir(...)`, `paths_config_dir(...)`, `paths_temp_dir(...)`,
`paths_assets_dir(...)`; migrate all listed consumers; centralize the env
trust policy (XDG absolute-check extended to HOME branches per the audit).

**First step already designed (see audit 2026-12-13):** extract the CO-17
block into `tools.c:getTrustedCwd`, use it in editor_init.c + workspace.c +
lsp_handler.c:291 (closes the raw-$PWD gap); add `home[0]=='/'` validation in
tools.c HOME branch + config.c. The full paths-module rework supersedes that
as step 1 of this TODO when picked up.

**Status:** OPEN — design sketch recorded; not started.

## B. test_co13_rapid_copy flake under high parallelism

**Fact (2026-12-13):** `test_co13_rapid_copy` failed 2/9 suite runs
(content assertion on the mock helper's `out.$$` files), standalone
always OK, never reproduced in 4 subsequent full-suite runs. The test's
mock does `sleep 0.6; cat > out.$$` per copy — under 63-worker
contention the helper completion can lag the test's read, or rapid
copies interleave. COPY path only (saveToClipBoard) — unrelated to any
pending src change (observed while testing CO-04 notify follow-up).

**Plan:** reproduce under `E2E_JOBS=63` with the failure tail captured;
likely fix = wait-for-file-content polling in the test instead of fixed
timing, or `$$`→`$PPID`-unique naming. Low priority (intermittent).

**Status:** OPEN — logged during CO-04 notify work.

## C. Pending items extracted from REVIEW-*.md (pre-deletion, 2026-12-13)

- **dm06 NDEBUG probe fix (ready one-liner)**: tests/c/test_dm06_utf8_readers.c:54
  `assert(pipe(fds) == 0);` has a side effect inside assert() — NDEBUG discards
  pipe() → garbage fds. Replace with `if (pipe(fds) != 0) { perror("pipe");
  return 1; }`, then re-add `make test-c MODE=release` to the release-tests CI
  job. No other probe carries the pattern (src exonerated; release e2e dm06 passes).
- **TS-13 (OPEN, orthogonal to TS-14)**: NULL-tree guards on onStateChangeTS /
  TS_highlightCurrentFile — TS-14 keys on action.action, no overlap.
- **SIGHUP/SIGQUIT terminal-restore coverage**: initscr signal handlers cover
  SIGTERM/SIGINT/SIGWINCH/SIGTSTP only; SIGHUP exits status 1 without restore
  (mechanism uninvestigated, possibly ncurses), SIGQUIT dies core (fine).
  Extend the sigaction set in term_activateTerminalRestore if SIGHUP restore
  ever matters.
- **logInput unconditional (main.c)**: still unconditional debug logging —
  CO-20 gating flag decision stands (open).
- **highlight.c dead cache fields**: maximum_size_history/last_resize maintained
  (whd_reset) but never used for growth (exact-size realloc at both sites).
