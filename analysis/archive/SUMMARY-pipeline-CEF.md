# SUMMARY — Fix Pipeline C/E/F (complete report, 2026-12-12)

> Orchestrator's full report of the three-batch run ordered 2026-12-11 ("run all missing
> batches sequentially"). Companion trackers: `FIXLOG.md` (per-agent table), `STATUS.md`
> (resume state), `PIPELINE_PLAN.md` §12 (dispatch plan), `REVIEW-*.md` (14 per-cluster
> fixlogs, untracked by design).

---

## 1. Mission & starting state

- Repo `/home/arno/dev/Alwide`, branch `deep-bug-analysis` @ `dfbea9e`, e2e suite 84/84,
  `make test-c` 4 probes. Batches A (LSP, 18 fixes), B (save-flow, 3 fixes + R1–R6),
  D (tree-sitter, 21 commits) previously completed and merged.
- Remaining catalog: batches **C** (buffer/data-management), **E** (terminal/UI),
  **F** (core/CLI/config/tooling) — ~50 items including LOWs.
- User directives governing the run: (1) sequential execution of all missing batches;
  (2) KV-cache-aware subagent pipeline (local strata server, ONE cache slot);
  (3) master session = orchestrator only, never fixes code; (4) every instruction recorded
  in files to survive compaction; (5) critical-review gate on ALL items — agents judge
  real-vs-intended, debug-only-vs-all-builds, and MAY refuse with rationale;
  (6) mid-run ruling (2026-12-11): **NO merges into `deep-bug-analysis` without the user's
  personal review** — batch C's accidental fast-forward merge was cancelled same-day
  (`deep-bug-analysis` reset `3fabfeb`→`dfbea9e`, `fix/buffer-dm` kept intact); future
  batches may stack on unmerged branches for small overlaps (a subagent may later resolve
  small merge conflicts).

## 2. Execution framework (KV-cache-aware)

**Constraints:** one KV-cache = one agent cached at a time → parallel dispatch buys
nothing; all dispatch synchronous + strictly sequential. Compute limited-but-fast.

**Optimizations applied:**
- **Fewer, fatter agents**: 14 clustered agents for ~51 items (2–8 items each), one agent
  per file-locality cluster, ordered so discrimination routes stay honest (C1 before C2
  because DM-04's invalid-UTF-8 route closes when C2 lands).
- **Condensed catalog facts pre-loaded into every dispatch prompt** (location, what/why,
  trigger, fix direction, scope boundaries, handoff notes) — agents never re-read the
  782-line catalog; they verify against current code by CONTENT (line numbers are at
  `5015f4c`; the branch moved through batches A–F).
- **Seed→fork reserved**: `clone_subagent` not needed this run (no big refactors; the
  architectural refusals were refused, not forked).
- **Tracker files updated after every agent** (FIXLOG.md row + verdicts) — file writes
  survive compaction and restarts; docs committed at batch ends.
- **Per-agent verification protocol** (orchestrator): commit scope via `git diff --stat`,
  assert hygiene (Rev. 4), fixlog untracked, nothing under `analysis/` staged, tracked
  tree clean; full `make test` re-run per cluster for C/E, agent-gate reliance + git
  verification for F (compute conservation; final close-out gate re-run).
- **Restart resilience**: ~5 server restarts hit the run; in every case the tree was the
  source of truth, agents completed in the background, and zero work was redone or lost.

**Per-commit gates honored throughout:** `make` clean zero warnings (debug+ASAN);
discrimination pre-fix FAIL → post-fix PASS (or a documented guard/compile-equivalence
proof where no honest discriminator exists — DM-13/DM-15/TM-16/CO-17 precedent); full
`make test` green + new regression tests; `make test-c` green; ASAN-clean; exactly one
commit per item with `fix(<area>): <summary> (ID)` + Trigger/Evidence/Repro/Catalog body;
explicit-path staging; no branch ops beyond the given branch; Rev. 4 assert rule.

---

## 3. Batch C — `fix/buffer-dm` (15 items, 15 commits, ALL FIXED)

Base `dfbea9e` (suite 84/84) → tip `3fabfeb` (suite 89/89, probes 16). Zero refusals.

### C1 — memory-safety core (4 commits)
- **DM-03** (HIGH) `44dca01` — popup paste (search/rename boxes) recorded the INSERT
  twice in undo history; coalescing merged the identical pair into one Ctrl+Z that
  applied both reversals (double-delete eating original text). Confirmed live:
  `optimizeHistory` could NOT have merged them (`canMergeInserts` needs contiguous
  ranges). Deleted the duplicate `saveAction`. Discrimination: undo result `'ade'` →
  `'abcde'`; C-probe `tests/c/test_dm03_paste_undo.c` (not honestly e2e-discriminable —
  rationale in fixlog).
- **DM-04** (MED, memory-safety) `cbea3f8` — `readNBytesCharAtCursor` checked its bound
  per CHARACTER but could emit 4 bytes per iteration → 2–3 bytes past callers' exact-size
  buffers. ASAN heap-overflow reproduced pre-fix. Fix: fit-check + `goto read_done`
  (exits BOTH loops — an inner `break` would spin). C-probe `test_dm04_read_bounds.c`.
- **DM-10** (MED) `ab036d5` — `deleteFilePart` root branch zeroed `element_number`
  BEFORE the destroy loop re-read it → leak + stale `lines_byte_count[]` + abnormal
  empty root. **Finding: the catalog's trigger is LATENT on current code** (`bulkDelete`
  passes 1-based cursors; the head keeps its line, integrity holds) — fixed per
  prescription anyway; discrimination via simulated-precondition scenario B (TS-15
  pattern): stale `lines_byte_count[0]=3` + LSan leak → clean. Follow-on NULL-deref
  equally latent; documented. C-probe `test_dm10_delete_file_part.c`.
- **DM-15** (LOW) `0392264` — `iscntrl(signed char)` UB on bytes ≥ 0x80. One-line cast
  matching `io_manager.c:136` + batch-D TS-16 precedent. **Guard, not discriminator**:
  glibc classifies ALL negative indices as non-control in every installed locale
  (verified empirically) → no pre-fix FAIL exists by design; equivalence proven.

### C2 — UTF-8 validation (3 commits)
- **DM-06** (MED) `fc5cf79` — the live clipboard stream reader consumed unvalidated
  continuation bytes → phantom multibyte chars (`c3 61` → one garbage 2-byte "char").
  Now routes through the validating reader with `'?'` replacement; the 2 dead `FILE*`
  variants deleted per catalog. Probe: phantom → `3f`; e2e: invalid-UTF-8 clipboard →
  disk `b"AB?CD"`.
- **DM-07** (MED) `7286a20` — `manualUtf8Decode` had no ceiling (leads 0xF0–0xF7 →
  up to 0x1FFFFF) and `unicode_to_utf8` returned literal NUL beyond U+10FFFF + encoded
  surrogates → NUL bytes typed through a PTY reached the disk (proven `58 00 59`),
  truncated tooling, made edits unundoable. Fix: decode/encode ceiling U+10FFFF,
  surrogate + overlong rejection; rejected input falls to the existing
  `normalize_legacy` Tier-3 fallback (documented behavior choice). E2e: NUL-free valid
  UTF-8 on disk.
- **DM-17** (LOW) `9b1bfa1` — `utf8_size` prefix-only classification accepted stray
  continuations/overlongs/5–6-byte leads (the LOAD path even accepted `{C0,80}` =
  overlong NUL). Strict classification: invalid lead → 1 → `'?'` path. ~35 consumers
  audited invariant-safe (pure function).

### C3 — state validation + hygiene (8 commits)
- **DM-16** (LOW) `c0960fa` — corrupted `.file_history` entry: unchecked `fscanf` +
  garbage rows/columns into the undo-replay primitive. Now: count check → (1,0,1,1)
  fallback + clamp BEFORE the asserts (asserts untouched, Rev. 4). E2e ×2 (corrupt
  entry → clean open).
- **DM-12** (LOW) `6cc09b1` — `saveCurrentStateControl` ignored `stat()` failure →
  uninitialized `st_mtime` persisted as the restore-integrity guard. Now: stat first,
  return false + write NOTHING on failure. C-probe `test_dm12_stat_failure.c`.
- **DM-05** (MED) `aa5050b` — restored undo descriptors were never position-validated
  (tampered column → walk off the line chain: assert abort debug / NULL deref release).
  Fix: load-time `action_descriptors_sane()` (drop whole history on any invalid
  descriptor) + replay-time `clampedLineIdentifierFor()` (belt-and-braces clamp).
  Assert untouched. E2e `test_dm05_state_descriptors.py`.
- **DM-13** (LOW) `d67669f` — 6 unchecked allocations across file_management/
  state_control (OOM → NULL-deref). NULL-checked + graceful rollback; `saveAction`
  assert KEPT (Rev. 4); `setupOpenedFiles` now returns bool — `main.c` OOM → `endwin` +
  rc 1 with a FATAL message. Guard-equivalence proof (OOM-only class, DM-15 precedent).
- **DM-14** (LOW) `f456f4c` — Ctrl+D on the LAST line walked the anchor into the
  previous line (selection included the newline boundary). Clamp branch keeps the anchor
  at line start. C-probe. Caveat: commit body says `cursor=(1,0)`, correct post-fix value
  `(2,0)` (probe enforces the right one; no rebase per rules).
- **DM-08** (LOW, dormant) `d32b0f2` — `getCursorForIndex` returned 0-based rows/columns
  vs the 1-based convention. Fixed in place (kept — `perf_bench.c` consumes it; 1-based
  semantics documented). C-probe.
- **DM-09** (LOW, dormant) `f5b69a7` — `deleteLineAtCursor` single-line branch freed
  content without recomputing `lines_byte_count[]`/`byte_count`. Recompute added.
  C-probe.
- **DM-11** (LOW, dormant) `6351bd2` — `insertNewLineInLineC` fixed-next branch reset
  the WRONG node (double-ownership landmine). Resets the stolen node + restores
  fixed/prev. C-probe.

**Batch-C rollup:** 15/15 FIXED · suite 84→89 (+5 e2e: dm05 ×1, dm06 ×1, dm07 ×1,
dm16 ×2) · probes 8→16 (+8 dm C-probes wired into `make test-c`) · zero assert changes ·
orchestrator re-ran the full suite after C1 and C3 (89/89 OK both times).

---

## 4. Batch E — `fix/terminal-ui` (16 items, 16 commits, 15 FIXED + 1 REFUSED)

Stacked on `fix/buffer-dm` (permitted by user). Base suite 89/89 → tip `c30f6d4`
(suite 99/99, probes 25).

### E1 — printToWindow pair (2 commits)
- **TM-09** (MED) `143e2e9` — `countStringFrame` reset its column ONLY on `'\n'`, not on
  soft wrap → after a wrapped string it returned the TOTAL char count since the last
  newline (and counted chars, not display cells — wide chars = 1). Signature popups got
  a wrong `offset_x` → stuck-cursor misprint feeding TM-01's `max=0` path. Fix: reset on
  soft wrap + accumulate display CELLS. C-probe: 4 pre-fix FAILs → PASS.
- **TM-01** (HIGH, security) `c3ff41e` — **corrected scope**: the defect is REAL
  (`max_line_number==0 → INT_MAX` sentinel, unchecked `wmove`, unbounded pass over
  server-controlled content) but the claimed heap-overflow EXTENT was DISPROVEN on
  ncurses 6.6 (headless probe: corner-clipping keeps all writes in bounds — 900/900
  cells, ASAN clean, cursor pinned). Fixed as hardening + render correctness: true
  remaining-rows bounds, abort on `wmove` failure, call-site audit of ALL FIVE pow.c
  sites (diagnostics `height-1`, sig prefix/label `height`, highlight `height-r_pre`,
  suffix `height-r_param`; hover/docs already true-remaining). C-probe (headless
  `newterm` + real `printToWindow`): 3 pre-fix FAILs → PASS; e2e kept as a survival /
  render-coverage guard (honest non-crash-gate, documented).

### E2 — edw repaint (4 commits)
- **TM-11** (MED) `63afeac` — **REFUSED, claim DISPROVEN**: the ghost-text mechanism
  cannot occur on ncurses 6.6 — `wprintw('\n')` erases each line's tail (chars +
  attributes) on every repaint. Committed the probe as a regression CANARY (passes
  pre-fix by design; fails if the `\n`-erase-to-EOL semantic ever drops). PTY approach
  refused: raw-stream scraping cannot show the ABSENCE of ghost cells.
- **TM-16** (LOW) `ada5637` — wide-char edge replacement kept `size = 2` (the `size = 1;`
  was commented out) → column overshoot. Uncommented; claimed downstream effects proven
  INERT in current geometry (`size` feeds only `column += size`; loop cap makes it
  exit-equivalent) — accounting now correct by invariant. Hygiene fix, documented.
- **TM-10** (LOW, dormant) `4431437` — the `#else` (non-SIMULATED_CURSOR) branch
  referenced undeclared variables: compile landmine CONFIRMED (scratch compile with
  `-USIMULATED_CURSOR` → 4 errors pre-fix). Repaired to `fc->cursor`/`fc->screen_*`/
  `LF_tab_size(fc->feature)`; post-fix compile exits 0.
- **TM-12** (LOW) `b86431e` — status bar: `wmove(0, width−str_len)` with a NEGATIVE
  target returns ERR → cursor stuck → the WHOLE status lost on narrow terminals
  (scratch-proven). Fix: clamp `x_right` + truncate the left path with a UTF-8 walk-back.
  (a) cell-vs-char measurement was already closed by E1's TM-09 (stale catalog item);
  (c) non-observable overflow fixed as hygiene. Probe: 2 pre-fix FAILs → PASS, guards
  byte-identical pre/post.

### E3 — popups/click/mouse (4 commits)
- **TM-06** (MED) `80da459` — small terminals: negative popup anchors → `newwin` NULL →
  the node stayed registered `visible && strong_focus` → EVERY key routed to a phantom
  popup (app looks frozen; Enter could silently change the file's language). Fix: clamp
  anchors y/x<0→0 + NULL toplevel freed & UNREGISTERED (no `destroy_cb` — caller-owned
  payload) + caller NULL-checks in language_popup/few_action_popup. Probe: 2 pre-FAILs;
  e2e: `[ Languages ]` popup missing pre-fix → visible+usable post-fix.
- **TM-07** (MED) `aa09279` — unbounded explorer widen pushed the editor fully
  off-screen; resize never re-clamped. Fix: `clamp_few_width()` (cap `COLS −
  FILE_EXPLORER_WIDTH_RESERVE`, floor 0) in `gui_resizeFEW`/`gui_switchFEW` +
  `act_Resize` re-clamp. Probe: 3 pre-FAILs → PASS; e2e: editor-visible marker count
  0 → 9.
- **TM-15** (LOW) `34145a3` — gutter (`lnw`) click with no diagnostic marker fell through
  to the cursor action with `x_click < 0` → cursor jumped to the viewport's left edge.
  The `lnw` branch now consumes all non-scroll events (wheel still falls through).
  E2e: cursor `(10,0)` pre-fix → `(1,0)` post-fix.
- **TM-17** (LOW) `781e145` — three parts: dead synthesized BUTTON4/5 release blocks +
  `printEventList` call + 5 per-repaint stderr prints removed (incl. a `print FEW`
  leftover beyond the catalog's named sites — documented); the commented-out outside-click
  close implemented as real `gui_closeEDWPopup` for diagnostics/hover popups. Probe:
  2 pre-FAILs → PASS.

### E4 — lifecycle/input (4 commits)
- **TM-08** (MED) `5f2e45d` — abnormal exit left raw mode + mouse/bracketed-paste/kitty/
  beam-cursor ON (host terminal broken until `reset`). Discovery: ncurses installs its
  OWN SIGTERM/SIGINT handlers (endwin+exit(1)) that do NOT cover app modes. Fix:
  two-phase guard — `tcgetattr` pre-initscr + `write(2)`/`tcsetattr` signal handlers
  post-initscr (`SA_RESETHAND`, re-raise preserves core/exit semantics — Rev. 4
  compatible: no assert touched) + `atexit` for the normal path. E2e: status-256 +
  no-markers pre-fix → all 6 disable markers post-fix. SIGHUP/SIGQUIT remain uncovered
  (documented).
- **TM-03** (MED) `620ece6` — typing while an LSP goto response landed: the
  `refresh_local_vars` branch `continue`d and EAT the key. Fix: run `runPostProcessing`
  and fall through to dispatch the already-read key (`peek_c` untouched — CO-06/F4
  territory respected). Deterministic SIGSTOP/SIGCONT e2e: `2 != 3` z's pre-fix → 3.
- **TM-13** (LOW, ⚡proven) `07102c9` — the 20 ms per-byte `getch` timeout split
  multibyte/escape sequences on fragmented links (proven mojibake `Ã©é`). Fix: 100 ms
  `SEQUENCE_ASSEMBLY_TIMEOUT` around escape-body + UTF-8 continuation reads; the idle
  poll stays 20 ms. Built on C2's DM-07 ceiling (untouched). E2e: `Ã©é` → `éé`.
- **TM-14** (LOW, dormant) `a644f7a` — **catalog refined**: side buttons 8/9 were DEAD,
  not aliasing (MOUSE_VERSION-2 ncurses lacks the `BUTTON8/9` defs; the 64-bit fallbacks
  truncate to 0 in 32-bit `bstate` — a clang warning proves it). Fix: redefined to free
  bits 29/24 + press-only SGR gating; one documented `kitty_protocol.c` edit (else
  double-navigation per click). Probe: 5 pre-FAILs → PASS; e2e `6 != 2` → row 2.

### E5 — explorer sync + popup geometry (2 commits)
- **TM-04** (MED) `d435dfd` — folder delete/rename in the explorer didn't sync open
  buffers. **Refined**: the ghost-resurrection needs the directory to REAPPEAR (saveFile
  fails cleanly on ENOENT while it's gone), but no-`didClose` + workspace persistence of
  dead paths are real today. Fix: prefix-sync helpers mirroring the single-file semantics
  (every buffer under the affected tree synced/closed). E2e: ghost-resurrect `True is
  not false` + `2 != 1` pre-fix → PASS.
- **TM-18** (LOW) `ad4b32e` — popup height computed to 0 with the cursor on the last
  visible row → popup silently missing/empty. ncurses 6.6 scratch proved `newwin(0,...)`
  fills remaining rows (covering the status bar) or NULLs at edges. Fix: height clamp
  ≥1 + above-cursor anchoring + begy/begx/size clamps (never negative — E1's finding).
  Probe: 5 pre-FAILs (begy=10/maxy=14 over status bar; two `pow=(nil)` cases) → PASS.
  No honest e2e: pre-fix the popup still renders (misplaced) — PTY scraping cannot
  assert placement; probe carries the exact geometry (documented).

**Batch-E rollup:** 15 FIXED + 1 REFUSED (TM-11 disproven + canary) · suite 89→99
(+10 e2e: tm01/06/07/15/08/03/13/14/04) · probes 16→25 (+9: tm09/01/11/12/06/07/17/14/18)
· zero assert changes · catalog refinements: TM-01 extent disproven, TM-04 precondition
refined, TM-14 dead-not-aliasing.

---

## 5. Batch F — `fix/core-cli` (20 IDs incl. CO-11a, 18 commits, 16 FIXED + 2 ALREADY-FIXED halves + 2 REFUSED + 1 narrowing)

Stacked on `fix/terminal-ui`. Base suite 99/99 → tip `1509afa` (suite 118/118 debug,
probes 30, release suite proven).

### F1 — config trust boundary (2 commits)
- **CO-05** (HIGH, security, ⚡proven repo-RCE) `8710fc7` — first run inside a cloned
  repo baked the repo's `assets/languages-features.json` into the config → opening a
  file of that language `execvp`'d the REPO's chosen binary (proven: marker script
  executed, `pwned.txt` written); and `ALWIDE_ASSETS_PATH` was consulted only at config
  generation (README's top-precedence claim false). Fix: CWD `./assets` gated behind an
  explicit `--dev-assets` CLI flag (build-mode gate REMOVED); `ALWIDE_ASSETS_PATH`
  re-checked EVERY run, overriding a STALE baked path. Brief-premise correction: the
  harness DOES set `ALWIDE_ASSETS_PATH=<repo assets>` (harness.py:167) → unconditional
  env-always-wins would have broken 8 injection tests; the valid-local-tree-beats-env
  residual is documented for F6. E2e ×4: pre-fix 2/4 FAIL (marker executed without the
  flag; env ignored with stale config) → 4/4.
- **CO-12** (LOW) `781ae90` — `tabulation.size` from config unvalidated → a huge value
  made Tab/file-open/paste loop effectively forever. Clamped at parse `max(1, min(size,
  16))`; non-integer/NaN → default 2 + warning; stock 2/4/8 unaffected. Probe: 5
  pre-FAILs → PASS.

### F2 — CLI + settings persistence (5 commits)
- **CO-02** (MED, ⚡proven file-destroyer) `9988d12` — `al --dump-state notes.c` ate
  `notes.c` as the dump path and overwrote it with JSON state at exit. Fix: space-form
  `--dump-state` REFUSES existing non-dump files (harness-compatible refinement — bare
  refusal broke harness.py:210 + restart tests); `=`-form forces but NEVER targets an
  open buffer; `--help` added; realpath dedup of file args; dir-arg S_ISREG guard.
  E2e: pre-fix 4 FAILs + 1 error → 5/5.
- **CO-01** (MED) `afe81a7` — nav-history restore copied an unbounded count into a fixed
  `items[100]` stack array → controllable stack smash from a crafted settings file.
  Clamped to `MAX_NAV_HISTORY` at parse + heap arrays NULL-checked (parse & save side).
  Pre-fix: ASAN stack-buffer-overflow verbatim (navigation_history.c:348, exit 1).
- **CO-17** (LOW) `65d7d56` + follow-up `57f69cd` — `isDir()` read an uninitialized
  `stat` buffer on failure; the explorer trusted a spoofable `$PWD` over `getcwd`.
  Guards + getcwd-preferred at both call sites. The follow-up fixes a
  stack-use-after-return the agent's OWN full-suite gate caught (10 failures → 0) —
  lesson recorded in the fixlog: "run the full suite before committing startup-path
  changes".
- **CO-11 + CO-11a** (LOW; CO-11a = the user-queued atomic-settings-write item)
  `23b02bf` — settings were saved non-atomically (`fopen "w"` truncates immediately;
  kill mid-write → all tabs/UI/nav state lost). Fix: serialize-first + mkstemp + fsync +
  rename + dir-fsync (0600 mode), mirroring the proven file-save path. Discrimination:
  pre-fix state destruction `424→64 bytes` → PASS. CO-11's SECOND half (phantom
  `./untitled` persistence) verified **ALREADY-FIXED** by batch B (`3497345`: NONE-skip +
  sentinel defenses, `test_untitled_persistence.py` green) — no re-fix.

### F3 — clipboard trio (3 commits)
- **CO-19** (LOW) `1faf64b` — the paste reader used a SIGNED `char` with `c == EOF`
  → byte `0xFF` silently truncated the paste mid-stream; signed `iscntrl` UB; no size
  cap. Fix: unsigned bytes, EOF only from `read()`'s return, 4 MB cap (documented
  choice), safe reap. Also resolves the signed-iscntrl site C2 had flagged. Pre-fix
  disk `b'AB'` → post `b'AB?éCD'`; cap probe `4065536 != 4000000` → PASS.
- **CO-04** (MED) `fbe790a` — `poll(fds,1,0)+continue` with no timeout while the helper
  child lived → busy-spin forever (whole event loop frozen); `exit(-1)` ×2 on transient
  errors; the popup path `getClipboardText` had the same spin + a waitpid-on-live-writer
  deadlock. Fix: 50 ms poll timeout + 2 s PROGRESS-RESET stall deadline (documented
  deviation from the catalog's overall-duration idea: a 4 MB legit paste measures ~29 s
  of insertion time — an overall deadline would truncate it), graceful errors,
  kill-before-reap. E2e: frozen-editor TimeoutError pre-fix → graceful post.
- **CO-13** (LOW, ❓SUSPECT) `80c1a91` — the `last_clip` truncate race is REAL: probe
  reproduced `[BBBB, BBBB]` (fixed `O_TRUNC` temp file vs fully-detached grandchild
  reader, no synchronization possible). Fix: unique `last_clip.<pid>.<seq>` (O_EXCL) +
  grandchild self-unlink post-open; the fallback mode keeps the fixed name (race
  unreachable there; contract pinned by 2 existing tests).

### F4 — input pipeline (3 commits + 1 refusal)
- **CO-07** (MED, security, ⚡proven pastejacking) `55af08d` — bracketed paste aborted
  on 100 ms idle → residual paste bytes decoded as COMMANDS (proven: residual `0x13`
  fired the save→quit flow). Fix: drain until the `\033[201~` END MARKER or a
  progress-reset 2 s stall deadline (CO-04 design); cap-truncation, missing end marker,
  and explorer-focus pastes all NOTIFY. The drain had moved to `editor_actions.c` (batch-B
  act_* refactor) — located by content. E2e: pre-fix ERROR+FAIL → 2/2 PASS.
- **CO-06** (LOW-MED) — **REFUSED, claim DISPROVEN**: packed keys round-trip EXACTLY
  through `normalize_legacy`'s `keyname()`-NULL fallback (`K_SPECIAL(0, c)` preserves
  flag+mods+code; identical at `5015f4c`). Two live pre-fix proofs: drag+DOWN dispatched
  (cursor row 10), drag+ESC closed the popup. A `peek_key` hardening was implemented,
  passed, then REVERTED per protocol (no failure mode → no commit); the fix shape is
  documented for a future audit. Catalog-correction note recorded for Rev. 7.
- **CO-18** (LOW) `a988e4b` — typing in popups pushed phantom back-stack entries (typing
  sessions recorded at the FILE cursor's position). Fix: `dispatchInput` propagates the
  handling stage; popup-consumed keys skip `handleNavigationHistoryEvent`. Pre-fix
  `6 != 9` phantom entries → PASS.
- **CO-20** (LOW, DESIGN-CHOICE — harden per ruling) `635b10f` — every keystroke logged
  to `alwide.log` in the default (debug) configuration (secrets at rest, unbounded).
  Fix: `logInput` gated behind `ALWIDE_LOG_INPUT=1` (README updated); `notifyUser`
  stderr capped at 16 MB with a one-shot note (suppression over rotation — rationale
  documented). Sanitizer flow verified NOT affected (ASAN writes fd 2 directly, never
  via logInput/notifyUser) and proven by re-running an existing test. LSP packet dumps
  go to a separate `lsp.log` (out of scope, documented). Probe: 3 pre-FAILs → PASS.

### F5 — build/release hygiene (3 commits + 1 refusal)
- **CO-08** (LOW-MED, users) `8d94a45` — `make install` shipped the debug+ASAN build
  (fresh clone → empty `build/.mode`); goal-matching missed `make release install`;
  parse-time TRACK_FILE writes (root-owned `build/` under sudo; PREFIX changes never
  rebuilt). Fix: install REFUSES non-release (`$(error)`, exit 2); `$(filter release,
  $(MAKECMDGOALS))`; recipe-driven mode/CFLAGS tracking (no parse-time writes,
  PREFIX-aware via the final DATADIR). Evidence: dry runs byte-identical; `make release
  install` → 0 sanitize flags; installed release binary has **0 `__asan` symbols**
  (debug: 713).
- **CO-14** (LOW-MED, dev) `b397304` — `test_file.c`/`test_line.c` included the
  pre-rename `io_management/` path → targets couldn't compile; `lsp_test.c` wired to no
  target. Judgment: test_file/test_line fail even with repaired includes (batch-refactored
  APIs: `initWrittableFileFromFile`/`saveFile` signatures changed, `removeCharInLine`/
  `insertCharInLine` removed) → DELETED per the catalog's own criterion; `lsp_test`
  compiles vs current APIs → KEPT, moved to `tests/c/`, braced case bodies, 0 warnings.
  −611 LOC of dead harness.
- **CO-15** (LOW-MED, users) `6a55981` — the release workflow built the assets zip on
  x86_64 only, swallowed misses (`fail_on_unmatched_files: false`), raced two jobs onto
  one tag; `install.sh` hard-depended on the zip with NO checksum verification. Fix:
  publication gated on a `needs: build` job verifying the full 9-file set with
  `fail_on_unmatched_files: true`; install.sh requires + verifies SHA256SUMS before
  installing. Simulated locally (API stubbed, real `file://` downloads): happy path ✓ /
  corrupted tarball → mismatch refusal, nothing installed ✓ / missing zip → refusal ✓.
- **CO-16** (LOW, nix packaging) — **REFUSED**: no `nix` in the environment (verified);
  the proper fix needs a `cargoHash` computable only by RUNNING nix — a placeholder would
  be a knowingly-broken derivation; dev-facing, README disclaims Nix. Ready fix shape
  documented in `REVIEW-CO-F5.md` for a nix-equipped machine.

### F6 — test harness hardening (2 commits; the pipeline's finale)
- **CO-09a** `fa2d291` — the harness's `quit()` scanned PTY text only while debug builds
  redirect stderr → `alwide.log` → sanitizer reports never seen by the scan. Fix: scan
  the log too (`SUMMARY: ` footers included; release-safe: no log file → skip).
  Discrimination: planted markers MISSED pre-fix (2 FAIL) → 3/3 PASS; new permanent
  canary `test_co09_sanitizer_scan.py`. UBSan enabling: REFUSED-narrowing (new UB
  classes could redden the suite unaudited; the marker scan stays forward-compatible) —
  left as a USER decision.
- **CO-09b** — **ALREADY-FIXED**: batches A–F closed every catalog coverage class
  (CLI F2, assets F1, fragmented paste F4, LSP auto-spawn via 15+ `use_no_lsp=False`
  fake-server tests, nav F4, workspace F2, save-failure `test_save_as.py`). The one live
  harness-level gap was (a) itself.
- **CO-09c** `ed21267` — new `release-tests` CI job (`make release` → `nm __asan`
  refusal gate → `make test MODE=release`). Two critical F5 interactions found + fixed:
  (1) the MODE-FLIP TRAP — `make test` after `make release` silently rebuilds DEBUG
  (verified live); CI must pass `MODE=release`; (2) CO-08's install gate BROKE the
  pre-existing `editor-compilation.yml` install step (`Makefile:30` refusal, verified via
  `make -n`) → workflow fixed in scope. Release tolerance: skip-guards added to the 26
  `alwide.log`-CONTENT assertions across 22 existing test files (forced by the release
  job; documented). Release proof: `make release && make test MODE=release` → **118 run,
  OK, 28 skipped, 0 fail** (186.9 s). Release `test-c`: 29/30 — `test_dm06` fails from a
  PROBE bug (`assert(pipe(...)==0)` side-effect discarded by NDEBUG; src exonerated —
  the release e2e dm06 passes) → out of scope; fix shape documented; CI excludes test-c
  with inline rationale.

**Batch-F rollup:** 16 FIXED (incl. CO-11a + CO-20 hardened) · CO-11-2nd-half + CO-09b
ALREADY-FIXED (verified, not re-fixed) · CO-06 REFUSED (disproven live) · CO-16 REFUSED
(unverifiable) · CO-09a UBSan narrowing = user decision · suite 99→118 (+19 e2e) ·
probes 25→30 (+5: co12/01/17/11a/20) · release-mode suite proven green · zero assert
removals.

---

## 6. Pipeline totals & quality record

| Metric | Value |
|---|---|
| Agents dispatched | 14 sequential clustered (C1–C3, E1–E5, F1–F6) |
| Catalog items handled | ~51 (incl. CO-11a) |
| Fix/test commits | **49** (C 15 · E 16 · F 18) + 3 docs commits |
| Verdicts | **46 FIXED · 2 ALREADY-FIXED · 3 REFUSED (TM-11, CO-06 disproven; CO-16 unverifiable) · 1 narrowing (CO-09a UBSan)** |
| E2E suite | **84 → 118/118** (+34 tests) |
| C-probe suite | **4 → 30/30** (+26 probes) |
| Release mode | suite proven green (118 OK / 28 skipped); installed binary verified ASAN-free |
| Rev. 4 compliance | zero debug-assert removals across all 3 batches (assert hits were comment refs, dead-harness deletion, and TM-08's abort-preserving signal handlers) |
| ASAN/LSan | clean on every session and probe |
| Server restarts | ~5 — every one recovered via tree-state verification + background results; zero rework, zero lost commits |
| Merge discipline | `deep-bug-analysis` NEVER merged without review (batch C's accidental FF merge cancelled same-day per user ruling) |

### Catalog corrections worth folding into Rev. 7
1. **TM-01**: heap-overflow extent disproven on ncurses 6.6 (hardening fix stands).
2. **TM-11**: ghost-text impossible (`\n` erases to EOL); canary guard committed.
3. **TM-14**: side buttons DEAD, not aliasing (MOUSE_VERSION-2 defs missing).
4. **TM-04**: ghost resurrection needs directory reappearance; real impact = no-didClose + dead-path persistence.
5. **CO-06**: claimed key-swallow disproven (exact round-trip through the normalize fallback).
6. **DM-10**: catalog trigger latent on current code (1-based bulkDelete cursors).
7. **CO-09b**: coverage gaps closed mid-pipeline; the surviving gap was the log scan (fixed).

### Open user decisions
1. **Merges**: C→E→F order yields three clean fast-forwards into `deep-bug-analysis`
   (stacked branches); I run them on your word.
2. **UBSan**: enable in the debug build, or keep the forward-compatible marker scan?
3. **`test_dm06` probe** NDEBUG bug: apply the documented one-line fix + re-add `test-c`
   to release CI?
4. **CO-16 (nix)**: apply the documented fix shape blind, or leave refused?
5. **26 skip-guarded release assertions**: add release-side observables later, or accept?
6. **Rev. 7 catalog pass**: fold the corrections above into `02_bugs.md`.
7. **Push**: none performed (D6) — `deep-bug-analysis` and all fix branches are local-only.

## 7. Branch & artifact state (at report time)

- `deep-bug-analysis` @ `dfbea9e` — untouched, awaiting review (standing order).
- `fix/buffer-dm` @ `3fabfeb` — 15 fixes + docs. Review: `git diff dfbea9e..fix/buffer-dm`.
- `fix/terminal-ui` @ `c30f6d4` — 16 fixes + docs. Review: `git diff fix/buffer-dm..fix/terminal-ui`.
- `fix/core-cli` @ `1509afa` (+ this summary commit) — 18 fixes + docs. Review: `git diff fix/terminal-ui..fix/core-cli`.
- Fixlogs (untracked by design): `analysis/fixlog/REVIEW-{DM-C1..C3, TM-E1..E5, CO-F1..F6}.md`
  — per-item verdicts, discrimination tails, cross-cluster handoffs, open-decision notes.
- Final tree state: debug build restored (713 `__asan` symbols), suite 118/118, probes 30/30.