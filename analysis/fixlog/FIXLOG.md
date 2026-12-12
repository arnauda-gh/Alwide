# FIXLOG — fix pipeline live state

Design: `analysis/PIPELINE_PLAN.md` v3 (batch model). Sequential subagents, one per bug,
incremental commits on the batch branch. Orchestrator verifies every commit independently.

## Post-batch-B review feedback — CURRENT WORK QUEUE (user, 2026-12-09)

Sequential agents, one at a time; orchestrator does NO parallel work with a running agent.

| # | Item | Branch | Status | Notes |
|---|------|--------|--------|-------|
| R1 | High-level wrapper refactor (B3) + `gui_isClosePopupActive` accessor (B1) | `fix/save-flow` | **DONE** `762c144` | new `src/core/input_actions.c/h` (`inputActionQuit`/`CloseBuffer`/`SaveNoneStatus`); editor_input.c −44 net, 0 raw field hits; assert intact :707; `gui_resetClosePopupState` exception documented; 25/25; R2 seam = `inputActionSaveNoneStatus` |
| R2 | **Save-as flow for untitled buffers** (NEW feature task) | `fix/save-flow` | **DONE** `e87cfe9` | new `save_as_popup` module + `inputActionSaveAsCommit` (setupFile → saveFileContainer → post-save wiring); all 3 paths wired; 2 tests adapted (refusal→save-as, intent preserved); editor_input.c 0-line diff; 30/30; failure→revert-to-untitled so CO-03 assert can't trip |
| R3 | Untitled-buffer phantom persistence (= CO-11 second half) | `fix/save-flow` | **DONE** `3497345` | write side skips `status==NONE` (+ current_file remap); read side skips literal `untitled` in files array + both nav stacks (upgrade path); `dumpEditorStateToJson` audited, deliberately unchanged (write-only diagnostic); e2e `test_untitled_persistence.py` ×4, ALL fail on BASE (incl. real `./untitled` file created post-relaunch); 34/34; CO-11 first half still queued for batch F |
| R4 | **Revert LSP-09** (`a2caca2` on `fix/lsp-stack`): user ruling Rev. 5 — workspace confinement was INTENDED ("we mainly trust the lsp servers") | `fix/lsp-stack` | **DONE** `c501c18` | clean `git revert`, zero conflicts; LSP-13 comparator byte-exact preserved; confinement test deleted; 0 leftover refs; suite 39→**38/38**; Rev. 5 docs ripple: orchestrator (dev `16103ed`) |
| R5 | **`editor_actions` refactor** (user, 2026-12-10): rename `input_actions`→`editor_actions`; extract ALL multi-line switch-case actions from `editor_input.c`; public API `act_NameOfTheAction()` | `fix/save-flow` | **DONE** `513d4c0` | 41 `act_*` functions; editor_input.c 828→497 (dispatch-only switches); 36 case bodies + paste/resize/save extracted; CO-03 assert moved byte-identical to `editor_actions.c:223` (Rev. 4 honored); 0 rename leftovers; suite 34/34 |
| R6 | **Workspace settings relocation** (user, 2026-12-10): `.workspace_settings` → `getAlwideStateDir(..., "workspace_settings")`, alongside `state_control`, dot removed | `dev` | **DONE** `ae29e83` | new path `$XDG_STATE_HOME/alwide/workspace_settings/<hash>` (or `~/.local/state`); legacy read-only fallback (never deletes); macro renamed (no dot); first agent crashed w/ zero residue, relaunched; suite 15→**19/19**; CO-11a flagged for batch F w/ new path |

## Merges into dev — COMPLETE 🎉 (user direction, 2026-12-10)

- **Batch B first** (`0992e1d`, plan §4 order B→A): zero textual conflicts; semantic
  merge verified — R6 relocation + R3 NONE-skip coexist in `workspace_settings.c`.
  Post-merge test-side fixes (`0f251b8`): R3 persistence tests globbed the legacy
  settings path (repointed to the state dir); R6 fresh-session dump comparison
  predated the CO-11b NONE-skip (now filters `status != NONE`); gate (iv) crafts its
  old-version file at the LEGACY location and removes the new entry so the fallback
  is exercised. Test-side only. Suite 35→38/38.
- **Batch A** (`50a4368`): one conflict — `editor_input.c` Ctrl+W (LSP-14 inline body
  vs R5 dispatch-only). Resolved per the documented B→A handoff: didClose moved into
  `act_CloseBuffer` (direct close) AND `close_buffer_popup_finish` (DM-01 save/discard
  commit), each with the `file_count > 1` guard; `close_save_as_done` deliberately
  unhooks (untitled buffers never engaged LSP — LSP-18/LSP-14 no-op guard). Unused
  `lsp_handler.h` include removed from `editor_input.c` (logic moved out).
  `test_lsp_did_close` adapted to the DM-01 seam: cancel → no didClose (new probe),
  Ctrl+S confirm → exactly one didClose. Suite **61/61** on dev `50a4368`.
- Both fix branches remain locally reviewable (`fix/lsp-stack` `c501c18`,
  `fix/save-flow` `513d4c0`); nothing pushed. Remaining queue: batches C/D/E/F
  (CO-11a atomic settings writes still pending for F, now targeting the new path).

## Rev. 6 — batch-D re-verification + scope rulings (2026-12-10)

User-directed adversarial re-verification of every disputed batch-D claim BEFORE scoping the
batch (report: `ANALYSIS-batchD-reverification.md`; scripts/transcripts: `/tmp/opencode/batchd/`
+ copied to `analysis/repro/batchd/` scratch). Harness correction: tab switch = Ctrl+Shift+UP
(`\x1b[1;6A`), not Right — an early TS-01 "no crash" was this artifact.

| Item | Verdict |
|---|---|
| TS-01 | **CONFIRMED** (HIGH) — truncation (72→4 theme SGRs) + EOF-overrun `readNu8CharAtPosition` assert abort; root-cause fix removes the trigger (assert untouched, Rev. 4) |
| TS-03 | **REFUTED** — catalog misread: editor columns are 1-based; `moveRight(begin)` compensates; live render correct (`def`/`foo`/default-after-token) |
| TS-05 | **REFUTED** — `has_changes` invalidation self-heals; 7/7 wrong-delta probes byte-identical to ground truth; PTY end-to-end clean |
| TS-06 | **PARTIAL** — no crash in 4/4 runs (garbage length deterministically 0 → silent empty query, no notify); SEGV latent; notify path exists for parse errors (proven by TS-22) |
| TS-07 | **CONFIRMED, symptom corrected** — zero theme colors on <256-color terminals (not bleed) |
| TS-08 | **CONFIRMED** — 9th language at the 255 boundary, 10th uncolored; `oc`-guard half static-only |
| TS-09 | **CONFIRMED** — exit(0) + "Attribute x is not supported." + unsaved work in other buffers lost |
| TS-21 | **CONFIRMED** — patterns 27+30 rejected at runtime; hbs stderr spam per match per frame |
| TS-22 | **NEW (LOW, ⚡)** — `highlights-go.scm` fails `ts_query_new` (`@function.builtin` capture unregistered → TSQueryErrorCapture @136) → go highlighting dead + warning |

REAL pool 80→**79**. Catalog Rev. 6 applied (`02_bugs.md`: strikethrough TS-03/TS-05 with
reclassification notes, revised TS-06/TS-07, new TS-22, roadmap rows).

**User rulings (batch-D scope, 2026-12-10):**
- TS-03/TS-05: reclassify (Rev. 6), no code change.
- TS-01: reset `included_ranges` after injection (keep the shared-parser cache).
- TS-06: NULL guard + `length=0` init + **user notification** on missing/unusable query.
- TS-22: new catalog item, fixed in batch D.
- TS-07: default-pair init (<256-color terminals in scope).
- TS-08: RGB-dedupe across languages + bounds-check/COLORS graceful degrade + `can_change_color()` guard.
- TS-09: warn + skip bad attribute (editor stays alive).
- TS-21: implement valueless `#set!` (boolean property); DROP the dead `#offset!`/tagged-template patterns from bundled queries.
- LOWs: **all 12 in scope, WITH a critical-review gate** — each agent must critically assess whether the "issue" is real/pertinent; agents MAY refuse a fix and must report it at batch end (user has not personally reviewed the LOWs).
- Base: `fix/tree-sitter` off `deep-bug-analysis`.

**Batch-D queue (`fix/tree-sitter`, one commit per item):** TS-06 → TS-02 → TS-01 → TS-21 →
TS-22 → TS-07 → TS-08 → TS-09 → LOWs (critical gate, ID order: TS-04, TS-10, TS-11, TS-12,
TS-13, TS-14, TS-15, TS-16, TS-17, TS-18, TS-19, TS-20) — max 20 commits.

**Progress:** TS-06 **DONE** `3733a59` — guard + notify via the existing graceful path (no
new mechanism); discrimination 2/2 pre-fix FAIL → post-fix PASS; 61→**63/63**;
`REVIEW-TS-06.md`; rider: `error_offset/error_type` zero-init (needed by the routed branch,
no behavior change). · TS-02 **DONE** `5c3bb9d` — approach (a): stable `lang_id` + re-fetch
via `getParserForLanguage` after the injection call (READ+WRITE UAF sites + nested case);
(b) rejected (would touch every site for the same effect); discrimination: pre-fix ASAN UAF
PROVEN → post-fix NO-CRASH; committed test pre-fix FAIL → post-fix PASS; 63→**64/64**;
`REVIEW-TS-02.md` (incl. TS-01 handoff notes). · TS-01 **DONE** `0519bcc` — reset
`ts_parser_set_included_ranges(parser, NULL, 0)` immediately after the injected parse,
before the nested highlight call (no realloc-dangle; TS-02 re-fetch untouched); shared-parser
cache kept per ruling; discrimination: pre-fix both gates FAIL (4 SGRs < 20 threshold; SIGABRT
-6 EOF-overrun) → post-fix PASS; 64→**66/66**; 0 assert-statement changes (Rev. 4);
`REVIEW-TS-01.md` (incl. 3 notes for the TS-21 agent). · TS-21 **DONE** `3de9bf6` — valueless
`#set!` → `cJSON_CreateTrue()` predicate result (tree_query.c:179, Done-step lookahead);
dropped tagged-template + `#offset!` patterns from highlights-javascript.scm (−22; audit:
zero leftovers over 21 bundled queries); discrimination: pre-fix gate (i) `#set!` match not
applied + gate (ii) `Unsupported predicates` spam != [] → post-fix both PASS; 66→**68/68**;
`REVIEW-TS-21.md` (flags `#lua-match?` highlights-query.scm:57,64,67 = second spam source,
folded into the next agent's batch). · TS-22 **DONE** (clustered agent, 2 commits): `ae4a2b6` go `@function.builtin`
capture registered (query loads; t08 re-check: go consumes full 28-block 216-243,
theme-fg 0→7) + `5f6734c` `#lua-match?`→`#match?` converted (option (a); 3
directives now @keyword, zero spam; a conversion typo was caught by the gate);
68→**70/70**; `REVIEW-TS-22.md` (theme-cluster notes: missing function.builtin
group, capture-priority quirk, slot formula). · TS-07/08/09 theme cluster **DONE** (3 commits; agent survived two server
restarts — commits/fixlog were already on the tree, orchestrator verified +
re-ran suite): `399923a` TS-07 default-pair init on <256-color paths (cursor-cell
gate, ×2 runs) · `d108883` TS-08 RGB dedupe (`theme_rgb_cache`; color_index stops
growing at 48; mk/md tabs resurrected; TS-02 pin 54→26 update approved+documented)
· `a0b6ebd` TS-09 warn+skip replaces `exit(0)` on bad theme attr; discrimination
pre-fix FAIL → post-fix PASS per item; 70→**73/73**; `REVIEW-THEME.md` (5 notes
for the LOWs agent: TS-09 warn spam per render pass, cache bloat, hover-pair
bounds SUSPECT, stdlib.h remnant, missing function.builtin group).
· LOWs cluster (2 sequential agents, critical-review gate — verdict per item,
refusal with rationale allowed): **L1 DONE** (6 commits, 73→**79/79**;
orchestrator-verified + suite re-run): `81a7b42` TS-04 viewport row range ·
`24480b6` TS-11 regcomp guard + POSIX digit classes (glibc `\d`-in-class wrong
semantics proven live) · `a17640f` TS-19 lang_id NUL-termination (e2e-masked →
C-probe discriminator `make test_ts19`) · `724f4fd` TS-12 heap predicate buffers
(12 MB stack overflow reproduced pre-fix) · `3adf080` TS-20 depth cap 8 +
priority clamp (cyclic-query overflow reproduced) · `06ca9d4` TS-04 test
decoupling. **TS-13 REFUSED** (NULL-tree unreachable via ordinary input;
fault-injection gate unsatisfiable — SUSPECT provision invoked; rationale in
`REVIEW-LOW-TS.md`). · **L2 DONE** (6 commits, 79→**84/84**; orchestrator-verified + suite re-run):
`1eb21bc` TS-10 theme fscanf bounded (`%255s`/`%9s`) + malformed-line warning ·
`334501b` TS-14 ACTION_NONE guard + zero-init descriptor (C-probe discriminator;
ordinary-input reachability documented) · `95e60fd` TS-15 search buffers sized by
actual Σ sizeChar_U8 (**O(n²) scan + byte-wise case-folding REFUSED** —
architectural/semantics-changing, rationale in `REVIEW-LOW-MISC.md`) · `8e19c81`
TS-16 half-open comment-toggle end + unsigned-char isspace · `62e7cb2` TS-17
auto-pair combined buffer sized to pair fields (sizing chosen over rejection so
valid configs never refused) · `90373cc` TS-18 geometric descriptor capacity
(catalog's "seed from history" documented provably redundant). Assert hygiene:
the only hits are the `descriptors != NULL` asserts consolidated into `whd_grow`
(fail-fast preserved, Rev. 4 ✓). 3 C-probes (`make test_ts14/15/18`) + 3 e2e.

## Batch D — `fix/tree-sitter` — COMPLETE 🎉

**21 commits** (9 main: TS-06/02/01/21/22 + lua-match follow-up + TS-07/08/09 ·
L1: 5 LOW fixes + 1 test-decoupling · L2: 6 LOW fixes). LOW verdicts: **11 fixed
(TS-15 partial), 1 refused (TS-13** — NULL-tree unreachable via ordinary input,
gate unsatisfiable, SUSPECT provision invoked**)**. Suite **84/84**, ASAN-clean,
build zero warnings. Batches C/E/F await user direction.

## Batch B — `fix/save-flow` — COMPLETE 🎉 (history)

- **Branch:** `fix/save-flow` · created 2026-12-09 from dev `645fbcf` (batch-A docs commit;
  source content == BASE `dfd4d2d`) · baseline was 15/15 · **final tip: `07bc1a3`** —
  **3/3 DONE**, suite 15 → 25/25, summary: `SUMMARY-save-flow.md`.
- **Queue (plan §4.2; CO-03 excluded — Rev. 4 WORKS-AS-INTENDED):** DM-01 (CRIT) →
  TM-02 (CRIT) → TM-05 (MED). Merge order B→A: batch B merges BEFORE fix/lsp-stack;
  collision notes in `LSP-14.md` (committed, dev) carry the DM-01 handoff.
- **Done & verified:** **DM-01** `b21469d` (Ctrl+W gate: edited buffer → close-buffer popup
  [Ctrl+S save-then-close / `d` discard / `q` cancel]; caller-side — `file_management.c`
  0-line diff; CO-03 assert untouched, 0 assert lines in diff; e2e `test_close_buffer.py` ×5;
  20/20; repro flip PROVEN→popup; B→A merge note: LSP-14 didClose must also hook
  `close_buffer_popup_finish`). · **TM-02** `e87b987` (Ctrl+S NONE-branch: notifyUser +
  break, never EVENT_QUIT; raw printf gone; saved-file path + CO-03 assert byte-identical,
  0 assert lines in diff; e2e `test_save_untitled.py` ×2; 22/22; repro flip PROVEN→alive;
  line-709 EVENT_QUIT verified = Ctrl+Q handler, legitimate). · **TM-05** `07bc1a3`
  (quit popup: saveFileContainer return checked — abort+notify on failure; quit refused
  while edited untitled buffer exists; happy path unchanged; 0 assert lines in diff; e2e
  `test_quit_save.py` ×3; 25/25; BASE: silent exit on both failure scenarios).
- **Batch B closed 2026-12-09.** Next batch per user direction (plan §4.4 D5: per-batch
  user pick; severity-driven recommendation after B: D → C → E → F).
- Rules carried over: explicit-path staging only, never stage `analysis/`; no branch ops
  beyond the given branch; no lib/; timeout discipline + O_NONBLOCK PTY pattern; WORKING
  STYLE prompt block (STATUS.md standing order 1).

| # | ID | Sev | Repro asset | Status | Commit | Notes |
|---|----|-----|-------------|--------|--------|-------|
| 1 | DM-01 | CRIT ⚡ | `scripts/repro_dm01_ctrlw.py` | **DONE** | `b21469d` | Ctrl+W gate + close-buffer popup; file_management.c untouched; e2e `test_close_buffer.py` ×5; verified 20/20 |
| 2 | TM-02 | CRIT ⚡ | `scripts/repro_tm02_ctrls_untitled.py` | **DONE** | `e87b987` | notifyUser + break on NONE status; never quit from save; e2e `test_save_untitled.py` ×2; verified 22/22 |
| 3 | TM-05 | MED 📖 | none — agent added test | **DONE** | `07bc1a3` | save-failure abort+notify; untitled refusal; e2e `test_quit_save.py` ×3; verified 25/25 — **BATCH B COMPLETE** |

## Batch A — `fix/lsp-stack` — COMPLETE (history)
- **BASE:** `dfd4d2d` (docs commit on `dev`, 2026-12-08) · baseline `make test`: **15/15 OK**
- **Batch A: COMPLETE** 🎉 — branch `fix/lsp-stack` · 2026-12-08 → 2026-12-09 ·
  **19/19 bugs fixed, final tip: `4a35d28`** · suite 15 → **39/39** · ready for user review.
- **Rev. 5 (2026-12-09, user review):** **LSP-09 RECLASSIFIED WORKS-AS-INTENDED** — the
  editor trusts its LSP servers; confinement was not a defect. Fix reverted by `c501c18`
  (branch tip now `c501c18`, 20 commits, suite **38/38**); LSP-13 + all siblings preserved
  byte-exact. Batch A effective record: **18 fixes + 1 reclassified**.
- **Milestone 2026-12-09:** all **12 non-LOW** Batch A bugs DONE (LSP-01..12); LOW phase
  (rows 13–19) in progress.
- **Standing order (user, 2026-12-09):** when Batch A ends, start Batch B
  (`fix/save-flow`: DM-01, TM-02, TM-05) — no further authorization needed.
- **Done & orchestrator-verified:** **LSP-05** `088f2b0` (header resync + body drain; e2e
  `test_lsp_resync.py`; 16/16) · **LSP-02** `70454cb` (10 s absolute deadline across ALL
  read phases; e2e `test_lsp_deadline.py`; 17/17) · **LSP-01** `8627bef` (orphan responses
  dropped gracefully, zero-init dispatcher ctx; e2e `test_lsp_orphan_response.py`; 18/18;
  **Rev. 4 honored — `LSP_getPacketType` assert untouched**) · **LSP-10** `9d268b6`
  (malformed TextEdits skipped at parse + chokepoint; e2e `test_lsp_null_newtext.py`;
  19/19; also touched `lsp_tools.c` as the single skip-chokepoint — documented**) ·
  **LSP-11** `9ca6ab8` (9 `strncpy`→`snprintf` sites: 6 catalog + 3 same-pattern found by
  content; e2e `test_lsp_oversized_signature.py` survival guard; 20/20; BASE-fail evidence
  via scratch harness discrimination) · **LSP-03** `b7a9503` (refuse-drop formatting
  responses targeting a non-active file; e2e `test_lsp_wrong_file_format.py`; 21/21;
  **agent session interrupted after commit — orchestrator verified independently incl.
  BASE discrimination; fixlog reconstructed**) · **LSP-04** `3fa4503` (staleness guard:
  per-file edit counter + guard snapshot, discard-before-allocation, de-dup in-flight
  formatting, timeout-unregister → orphan-drop composition; **`editor_input.c` 0-line
  diff — CO-03 assert byte-identical, clean batch-B seam**; e2e
  `test_lsp_stale_formatting.py`; 22/22) · **LSP-12** `2cf0315` (detail parsed from item
  root, root-wins; description bound `sizeof` not 200; **0 assert lines in diff — Rev. 4
  honored**; e2e `test_lsp_completion_detail.py` survival guard; 23/23; BASE discrimination
  via harness vs parent-commit snapshot) · **LSP-06** `858e90d` (logMessage recursion →
  iterative; minimal null/error answers to server requests during init; e2e
  `test_lsp_log_message_flood.py`; 24/24; BASE discrimination: ASAN stack-overflow on
  50k-message flood → fixed drains in 2.5 s) · **LSP-07** `ae94fbc` (didChange coalesced
  per URI in place; queue cap 64 refuse-new + greppable drop log; checked allocs; e2e
  `test_lsp_did_change_coalesce.py`; 25/25; deterministic BASE-fail + harness 200→1/400→64) ·
  **LSP-08** `34d7215` (markServerDead frees response_contexts + waitpid reap; lazy
  recovery with user notification + **respawn cap 3/lang/session**; context fns locked;
  e2e `test_lsp_server_crash_recovery.py` ×2 scenarios; 27/27; BASE: zombie-Z + no-respawn
  probe; `lsp_handler.h` exception documented — struct fields) · **LSP-09** `a2caca2`
  (workspace confinement: realpath + boundary-respecting prefix, symlink-escape refusal,
  fail-closed, deny+notify; code actions confined via chokepoint; e2e
  `test_lsp_workspace_confinement.py`; 28/28; BASE: all 3 outside targets opened+modified) ·
  **LSP-13** `ae4f070` (SWO comparator + stable end-position key; e2e
  `test_lsp_same_position_edits.py`; 29/29; BASE fails deterministically in harness AND e2e) ·
  **LSP-15** `484ed9c` (free payload on file-not-found/error/unknown-method returns; audit
  confirmed orphan-drop + LSP-03 refuse-drop already safe; e2e `test_lsp_error_response_leak.py`;
  30/30; BASE LSAN: 48B+36B leaks @ hover/goto, fixed clean) · **LSP-16** `42c6a95`
  (stringify-both-sides canonical id matching; pop by wire id item; echoes verbatim; UB
  conversion killed; e2e `test_lsp_string_request_ids.py`; 31/31; BASE captured the UB live:
  `{"id": 9.22e18}` echo + init marked dead) · **LSP-17** `dafffc8` (SKIP-LSP policy — `"/"`
  fallback rejected: would defeat LSP-09 confinement; getLSPWorkspacePath helper + getLocalURI
  NULL guard; e2e `test_lsp_null_pwd.py`; 32/32; BASE: ASAN SEGV in strncpy ← getLocalURI) ·
  **LSP-18** `522e2c3` (design B: LSP disabled for untitled buffers at the setLspDatas
  chokepoint — no save-as flow exists so synthetic URI buys nothing; honest notification; e2e
  `test_lsp_untitled_buffer.py` ×2; 34/34; BASE: `file://untitled` → exact cataloged drop) ·
  **LSP-19** `114c260` (`LSP_buildServerRequestAnswer`: -32601 + result:null acks for
  showMessageRequest/(un)registerCapability; init loop upgraded from LSP-06 stop-gaps;
  $/progress consume-and-drop; e2e `test_lsp_server_requests.py` both windows; 35/35; BASE:
  RESULT_NULL for unknown requests captured) · **LSP-14** `4a35d28` (didClose via call-site
  helper — `closeFile`/`file_management.c` 0-line diff, batch-B zone preserved; version
  session-monotonic; 4-test e2e `test_lsp_did_close.py`; 39/39; BASE: no didClose + version 1).
- **Final item:** LSP-14 `4a35d28` — DONE, verified, logged (see above). Batch A closed.
- Housekeeping 2026-12-09: `tests/e2e/__pycache__/` (agent-run junk) removed TWICE —
  add `__pycache__/` to .gitignore in the batch-end docs commit. `analysis/PIPELINE_PLAN.md`
  has uncommitted WORKING-STYLE template edits (post-BASE, on the fix branch) — fold into
  the batch-end docs commit.
- **Prompt protocol update (user, 2026-12-09):** every subagent prompt now carries a
  WORKING STYLE block — batch-read tools to load many files per round; straight to the
  point; trust own knowledge + already-read files; minimal redundant deliberation;
  re-check only when necessary. Applies to all agents from LSP-07 onward
  (canonical template: `PIPELINE_PLAN.md` §7).
- Resolved incident 2026-12-08: LSP-05 agent's scratch harness deadlocked (writer on a
  full pipe, `anon_pipe_write`); orchestrator SIGTERMed it; agent resumed and completed.
  Lesson institutionalized: every agent prompt now carries a timeout-discipline rule.
- **Rev. 4 ruling (user):** CO-03 = WORKS-AS-INTENDED (excluded). Debug-build asserts are
  intentional fail-fast — LSP-01/LSP-12 fix scope limited to release-path safety / parsing
  correctness; no commit may be framed as "remove the assert".

## Batch A queue (order = commit order on the branch)

| # | ID | Sev | Repro asset | Status | Commit | Notes |
|---|----|-----|-------------|--------|--------|-------|
| 1 | LSP-05 | MED ⚡ | `c/repro_lsp01.c` + `transcripts/lsp01_lsp05_output.txt` | **DONE** | `088f2b0` | header resync + body drain; e2e `test_lsp_resync.py`; verified 16/16 |
| 2 | LSP-02 | HIGH 📖 | none — agent added test | **DONE** | `70454cb` | 10 s absolute deadline, all phases; e2e `test_lsp_deadline.py`; verified 17/17 |
| 3 | LSP-01 | HIGH ⚡ | `c/repro_lsp01.c` + same transcript | **DONE** | `8627bef` | Rev. 4 honored: release UB fixed; getPacketType assert untouched; e2e `test_lsp_orphan_response.py`; verified 18/18 |
| 4 | LSP-10 | MED 📖 | none — agent added test | **DONE** | `9d268b6` | malformed TextEdits skipped (parse + `lsp_tools.c` chokepoint); e2e `test_lsp_null_newtext.py`; verified 19/19 |
| 5 | LSP-11 | MED 📖 | none — agent added test | **DONE** | `9ca6ab8` | 9 snprintf conversions; e2e `test_lsp_oversized_signature.py`; verified 20/20 |
| 6 | LSP-03 | HIGH ⚡ | `scripts/repro_lsp03_wrong_file.py` + `fake_lsp_server.py` | **DONE** | `b7a9503` | refuse-drop when target != active; repro flipped (b.py clean); e2e `test_lsp_wrong_file_format.py`; verified 21/21 (fixlog reconstructed post-interruption) |
| 7 | LSP-04 | HIGH 📖 | none — agent added test | **DONE** | `3fa4503` | staleness guard + de-dup + timeout unregister; editor_input.c untouched; e2e `test_lsp_stale_formatting.py`; verified 22/22 |
| 8 | LSP-12 | MED 📖 | none — agent added test | **DONE** | `2cf0315` | detail from item root (root-wins); description sizeof bound; assert byte-identical (Rev. 4); e2e `test_lsp_completion_detail.py`; verified 23/23 |
| 9 | LSP-06 | MED 📖 | none — agent added test | **DONE** | `858e90d` | recursion → loop; init answers (minimal, LSP-19 keeps -32601 infra); e2e `test_lsp_log_message_flood.py`; verified 24/24 (BASE: stack-overflow) |
| 10 | LSP-07 | MED 📖 | none — agent added test | **DONE** | `ae94fbc` | coalesce per URI + cap 64 refuse-new; e2e `test_lsp_did_change_coalesce.py`; verified 25/25 |
| 11 | LSP-08 | MED 📖 | none — agent added test | **DONE** | `34d7215` | reap + free contexts + notify + respawn cap 3; e2e `test_lsp_server_crash_recovery.py`; verified 27/27 |
| 12 | LSP-09 | MED 📖 (sec) | none — agent added test | **REVERTED (Rev. 5)** | `a2caca2` → reverted by `c501c18` | WORKS-AS-INTENDED per user ruling ("we trust the LSP servers"); confinement + test removed; LSP-13 preserved byte-exact; suite 38/38 |
| 13 | LSP-13 | LOW 📖 | none — agent added test | **DONE** | `ae4f070` | SWO comparator + end-position key; e2e `test_lsp_same_position_edits.py`; verified 29/29 |
| 14 | LSP-15 | LOW 📖 | none — agent added test | **DONE** | `484ed9c` | free payload on 3 leak paths; audit: orphan-drop + refuse-drop safe; e2e `test_lsp_error_response_leak.py`; verified 30/30 |
| 15 | LSP-16 | LOW 📖 | none — agent added test | **DONE** | `42c6a95` | canonical id string matching both sides; UB killed; e2e `test_lsp_string_request_ids.py`; verified 31/31 |
| 16 | LSP-17 | LOW 📖 | none — agent added test | **DONE** | `dafffc8` | skip-LSP policy + getLocalURI NULL guard; e2e `test_lsp_null_pwd.py`; verified 32/32 |
| 17 | LSP-18 | LOW 📖 | none — agent added test | **DONE** | `522e2c3` | design B: LSP off for untitled buffers (chokepoint gate); e2e `test_lsp_untitled_buffer.py` ×2; verified 34/34 |
| 18 | LSP-19 | LOW 📖 | none — agent added test | **DONE** | `114c260` | -32601 + acks both windows; $/progress dropped; e2e `test_lsp_server_requests.py`; verified 35/35 |
| 19 | LSP-14 | LOW 📖 | none — agent added test | **DONE** | `4a35d28` | didClose call-site helper; closeFile untouched (0-line diff); e2e `test_lsp_did_close.py` ×4; verified 39/39 — **BATCH A COMPLETE** |

## Batch summaries
*(filled at batch end — `analysis/fixlog/SUMMARY-lsp-stack.md`)*

---

# Pipeline C/E/F — RUNNING (user directive 2026-12-11)

All remaining batches run sequentially on the local strata server (one KV-cache →
sequential synchronous dispatch; condensed catalog facts pre-loaded per agent; master
session = orchestrator only). Full plan: `PIPELINE_PLAN.md` §12. **Critical-review gate
applies to ALL items** (real vs intended / debug-only vs all-builds; refusal with
rationale allowed). Merge strategy: each completed batch fast-forward-merged into
`deep-bug-analysis` (flagged for user veto). Batch order C → E → F; each cuts off the
then-current `deep-bug-analysis` tip.

## Batch C — `fix/buffer-dm` (off `deep-bug-analysis`@`dfbea9e`, suite baseline 84/84)

| Agent | Cluster | Items | Status | Commits | Notes |
|---|---|---|---|---|---|
| C1 | memory-safety core | DM-03 (HIGH), DM-04, DM-10, DM-15 | **DONE** | `44dca01` DM-03 · `cbea3f8` DM-04 · `ab036d5` DM-10 · `0392264` DM-15 | Orchestrator-verified + suite re-run 84/84, `make test-c` 8/8. All 4 FIXED. DM-10 trigger proven LATENT on current code (fixed per prescription + simulated-precondition probe); DM-15 guard-not-discriminator (glibc classifies all negative indices non-control in every locale — equivalence proven); DM-03 e2e-undiscriminable → C-probe `test_dm03`; 4 new `tests/c/test_dm*.c` probes. Fixlog `REVIEW-DM-C1.md` (C2/C3 notes: stale repro build cmd, DM-04 short-read semantics for consumers, DM-11 pointer) |
| C2 | UTF-8 validation | DM-06, DM-07, DM-17 | **DONE** | `fc5cf79` DM-06 · `7286a20` DM-07 · `9b1bfa1` DM-17 | Orchestrator-verified + suite re-run **86/86**, `make test-c` 11/11. All 3 FIXED. DM-06: live clipboard stream reader → validating '?' replacement, 2 dead FILE* variants deleted. DM-07: decode ceiling U+10FFFF + surrogate/overlong rejection (NUL-on-disk proven pre-fix `58 00 59` → clean); rejected input → normalize_legacy Tier-3. DM-17: strict lead classification (load path no longer accepts overlong `{C0,80}`); ~35 consumers verified invariant-safe. 3 C-probes + 2 e2e. Fixlog `REVIEW-DM-C2.md` (notes for C3; flags uncataloged signed-iscntrl hygiene at clipboard_manager.c:294 + graphics_tools.c:57 → defer to F/E batches) |
| C3 | state + hygiene | DM-05, DM-08, DM-09, DM-11, DM-12, DM-13, DM-14, DM-16 | **DONE** | `c0960fa` DM-16 · `6cc09b1` DM-12 · `aa5050b` DM-05 · `d67669f` DM-13 · `f456f4c` DM-14 · `d32b0f2` DM-08 · `f5b69a7` DM-09 · `6351bd2` DM-11 | Orchestrator-verified + suite re-run **89/89**, `make test-c` 16/16. All 8 FIXED, zero refusals. DM-05: load-time `action_descriptors_sane()` + replay-time clamp (assert untouched). DM-13: 6 allocs NULL-checked, graceful rollback; `setupOpenedFiles` now returns bool (main.c OOM → `endwin`+rc 1). DM-16: fscanf count → (1,0,1,1) fallback + clamp before asserts. Dead-code DM-08/09/11 fixed in place (DM-08 kept for perf_bench.c 1-based semantics). Caveat: DM-14 commit body says `cursor=(1,0)`, correct post-fix value `(2,0)` (probe enforces the right one; no rebase per rules). 5 C-probes + 3 e2e. Fixlog `REVIEW-DM-C3.md` |

## Batch C — COMPLETE 🎉 (2026-12-11)

**15 items → 15 commits** (C1: 4 · C2: 3 · C3: 8), suite 84→**89/89** (net +5 e2e: dm06/dm07 ×1 + dm05 ×1 + dm16 ×2), `make test-c` **16/16** (ts14/15/18/19 + dm03/04/10/15/06/07/17/08/09/11/12/14), ASAN-clean, build zero warnings, Rev. 4 honored (zero assert removals; DM-13/16 validate+clamp inputs instead). All 15 items FIXED — zero refusals, zero BLOCKED. **NOT MERGED — branch kept for USER REVIEW** (standing order 2026-12-11: no merges into `deep-bug-analysis` without the user's review; the accidental fast-forward was cancelled same-day, `deep-bug-analysis` back at `dfbea9e`).

## Batch E — `fix/terminal-ui` (PENDING — cuts after C merge)

E1 TM-09+TM-01 · E2 TM-11/16/10/12 · E3 TM-06/07/15/17 · E4 TM-08/03/13/14 · E5 TM-04+TM-18

| Agent | Cluster | Items | Status | Commits | Notes |
|---|---|---|---|---|---|
| E1 | printToWindow pair | TM-09, TM-01 (HIGH) | **DONE** | `143e2e9` TM-09 · `c3ff41e` TM-01 | Orchestrator-verified + suite re-run **90/90**, `make test-c` **18/18**. Both FIXED. TM-09: soft-wrap column reset + display-cell counting (4 pre-fix probe FAILs). TM-01: **corrected scope** — defect REAL (0→INT_MAX sentinel, unchecked wmove, unbounded pass over server input) but claimed heap-overflow extent **DISPROVEN on ncurses 6.6** (headless probe: corner-clipping keeps writes in bounds, ASAN clean); fixed as hardening + render correctness (3 pre-fix probe FAILs → PASS) + call-site audit of all 5 pow.c sites + e2e survival guard. Handoffs: E5/TM-18 (newwin silently drops negative-begx popups), E2/TM-12 (status strings ASCII-only → cell change no-op today). Fixlog `REVIEW-TM-E1.md` |
| E2 | edw repaint | TM-11, TM-16, TM-10, TM-12 | **DONE** | `63afeac` TM-11 canary (test-only) · `ada5637` TM-16 · `4431437` TM-10 · `b86431e` TM-12 | test-c 20/20 RC=0 (orchestrator-confirmed pre-interrupt); agent's `make test` 90/90. **TM-11 REFUSED (disproven)**: ncurses 6.6 `wprintw('\n')` erases each line's tail every repaint — no ghost text; canary probe committed as regression guard (passes pre-fix by design). TM-16 FIXED (hygiene; claimed effects proven inert in current geometry, accounting corrected by invariant). TM-10 FIXED (dead `#else` compile landmine confirmed: 4 errors pre-fix with `-USIMULATED_CURSOR` → repaired to `fc->*`, compiles clean). TM-12 FIXED (negative `wmove` target → stuck cursor loses status, scratch-proven; clamp `x_right` + UTF-8 walk-back truncation; cell-counting already done by E1's TM-09). 2 C-probes (TM-12 pre-fix 2 FAIL → PASS). Fixlog `REVIEW-TM-E2.md` (notes: edw.c:285 `print EDW` stderr leftover → E3/TM-17; ncurses `\n`/`wmove`-ERR semantics) |
| E3 | popups/click/mouse | TM-06, TM-07, TM-15, TM-17 | **DONE** | `80da459` TM-06 · `aa09279` TM-07 · `34145a3` TM-15 · `781e145` TM-17 | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **93/93**, `make test-c` **23/23**, ASAN-clean. All 4 FIXED with full discrimination (TM-06 probe 2 pre-FAIL + e2e `[ Languages ]` missing pre → post; TM-07 probe 3 pre-FAIL + e2e editor-visible pre-count 0 → 9; TM-15 e2e cursor (10,0) → (1,0); TM-17 probe 2 pre-FAIL + real outside-click close). TM-06: anchors clamped y/x<0→0 + NULL toplevel freed & unregistered + caller NULL-checks. TM-07: `clamp_few_width()` cap COLS−reserve (`FILE_EXPLORER_WIDTH_RESERVE`) + `act_Resize` re-clamp. Fixlog `REVIEW-TM-E3.md` (E4/E5 notes: logInput main.c:89 untouched = F4/CO-20; TM-18 downward-anchor handoff; harness wheel/resize constraints) |
| E4 | lifecycle/input | TM-08, TM-03, TM-13, TM-14 | **DONE** | `5f2e45d` TM-08 · `620ece6` TM-03 · `07102c9` TM-13 · `a644f7a` TM-14 | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **97/97**, `make test-c` **24/24**, ASAN-clean. All 4 FIXED with discrimination. TM-08: two-phase terminal-restore guard (tcgetattr pre-initscr + write(2)/tcsetattr signal handlers SA_RESETHAND re-raise + atexit); e2e status-256/no-markers → all 6 markers. TM-03: LSP-refresh jump now runs runPostProcessing and dispatches the key (peek_c untouched = F4/CO-06); deterministic SIGSTOP/SIGCONT e2e `2 != 3` → 3. TM-13: 100 ms `SEQUENCE_ASSEMBLY_TIMEOUT` around escape-body + UTF-8 continuation reads (idle poll stays 20 ms); `Ã©é` → `éé`. TM-14 catalog REFINED: buttons were DEAD (not aliasing) — MOUSE_VERSION-2 ncurses lacks BUTTON8/9 defs, fallbacks truncate to 0; redefined to free bits 29/24 + press-only SGR gating (kitty_protocol.c edit documented). Fixlog `REVIEW-TM-E4.md` (E5 notes: SIGHUP/SIGQUIT uncovered — documented; deterministic LSP test patterns) |
| E5 | explorer sync + popup geometry | TM-04, TM-18 | **DONE** | `d435dfd` TM-04 · `ad4b32e` TM-18 | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **99/99**, `make test-c` **25/25**, ASAN-clean. TM-04 FIXED (refined: ghost needs dir reappearance — saveFile fails cleanly on ENOENT while gone; no-didClose + workspace persistence of dead paths real today; prefix-sync mirrors single-file semantics; e2e pre-FAIL ghost-resurrect → PASS). TM-18 FIXED (ncurses 6.6 scratch: `newwin(0,...)` fills remaining rows/NULLs at edges; height clamp + above-cursor anchor + coord clamps; probe pre-FAIL(5) → PASS; no honest e2e — popup still renders misplaced pre-fix). Fixlog `REVIEW-TM-E5.md` (batch-E close-out: mouse state-machine hazards, `gui_adaptEDWPopup` unclamped-newwin same-class finding, F4 notes) |

## Batch E — COMPLETE 🎉 (2026-12-12)

**16 items → 16 commits** (E1: 2 · E2: 4 · E3: 4 · E4: 4 · E5: 2), suite 89→**99/99** (+6 e2e: tm01/06/07/15… net: tm01 + tm06 + tm07 + tm15 + tm08 + tm03 + tm13 + tm14 + tm04 = +9 e2e tests over the batch, some clusters added probes only), `make test-c` 16→**25/25** (+9 probes), ASAN-clean, build zero warnings, Rev. 4 honored (zero assert removals; TM-08 restore-via-signal-handlers preserves abort semantics). Verdicts: **15 FIXED + 1 REFUSED** (TM-11 ghost-text DISPROVEN on ncurses 6.6 — `wprintw('\n')` erases to EOL every repaint; canary probe committed as regression guard). Catalog refinements: TM-01 heap-overflow extent disproven (fixed as hardening), TM-14 dead-not-aliasing, TM-04 ghost precondition refined. **NOT MERGED — branch `fix/terminal-ui` kept for USER REVIEW** (standing order; review diff = `git diff fix/buffer-dm..fix/terminal-ui`). **Batch F (`fix/core-cli`) cutting STACKED on `fix/terminal-ui`** (user permits stacking; overlaps main.c/editor_input.c are small, regions disjoint).

## Batch F — `fix/core-cli` (PENDING — cuts after E merge)

F1 CO-05+CO-12 · F2 CO-02/01/17/11+11a · F3 CO-04/13/19 · F4 CO-07/06/18/20 · F5 CO-08/14/15/16 · F6 CO-09

| Agent | Cluster | Items | Status | Commits | Notes |
|---|---|---|---|---|---|
| F1 | config trust boundary | CO-05 (HIGH), CO-12 | **DONE** | `8710fc7` CO-05 · `781ae90` CO-12 | Orchestrator-verified (scope/assert/fixlog/spot-check); agent gates: `make test` **103/103**, `make test-c` **26/26**, ASAN-clean, 0 warnings. CO-05 FIXED: CWD `./assets` gated behind explicit `--dev-assets` (build-mode gate removed) + `ALWIDE_ASSETS_PATH` re-checked EVERY run (stale baked path overridden). Brief premise corrected: harness DOES set `ALWIDE_ASSETS_PATH` (harness.py:167) → env-always-wins broke 8 injection tests; valid-local-tree-beats-env residual documented for F6. Discrimination: e2e pre-2/4-FAIL → 4/4. CO-12 FIXED: `tabulation.size` clamped `max(1,min(size,16))` at parse, NaN/non-int → default 2 + warning; probe pre-FAIL(5) → PASS. Fixlog `REVIEW-CO-F1.md` (F2 note: keep `--dev-assets` + `loadConfig(bool)` contract; F6 note: harness env line vestigial) |
| F2 | CLI + settings persistence | CO-02, CO-01, CO-17, CO-11+11a | **DONE** | `9988d12` CO-02 · `afe81a7` CO-01 · `65d7d56`+`57f69cd` CO-17 · `23b02bf` CO-11+CO-11a | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **108/108**, `make test-c` **29/29**, ASAN-clean, 0 warnings. CO-02: space-form `--dump-state` refuses existing files (harness-compatible refinement), `=`-form forces but never targets an open buffer, `--help`, realpath dedup, dir guard (pre 4F+1E → 5/5). CO-01: nav arrays clamped at parse + NULL-checked (pre-fix ASAN stack-overflow verbatim). CO-17: isDir guard + getcwd-over-$PWD + follow-up fixing a self-caught stack-use-after-return (10 suite failures → 0). CO-11: atomic settings write (serialize-first + mkstemp+fsync+rename+dir-fsync, pre `424→64 bytes` destruction → PASS); untitled half **ALREADY-FIXED** by batch B `3497345` (verified, no re-fix). **CO-11a DONE** (user-queued item). Fixlog `REVIEW-CO-F2.md` (F6 notes: getcwd-keyed workspace hash, 0600 settings semantics, stale-PWD harness finding) |
| F3 | clipboard trio | CO-04, CO-13, CO-19 | **DONE** | `1faf64b` CO-19 · `fbe790a` CO-04 · `80c1a91` CO-13 | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **112/112**, `make test-c` 29/29, ASAN-clean, 0 warnings. All 3 FIXED with live reproductions. CO-04: 50 ms poll + 2 s **progress-reset** stall deadline (documented deviation: overall-duration would truncate legitimate 4 MB pastes — ~29 s measured), graceful errors, kill-before-reap; popup path deadlock also fixed. CO-13: race REAL (probe reproduced `[BBBB, BBBB]`) → unique `last_clip.<pid>.<seq>` O_EXCL + self-unlink; fallback mode race-unreachable (documented). CO-19: unsigned bytes, EOF only from `read()`, 4 MB cap (0xFF truncation pre-fix `b'AB'` → complete); resolves C2's flagged iscntrl UB. Fixlog `REVIEW-CO-F3.md` (F4 notes: paste-path semantics, deadline-design warning) |
| F4 | input pipeline | CO-07, CO-06, CO-18, CO-20 | **DONE** | `55af08d` CO-07 · `a988e4b` CO-18 · `635b10f` CO-20 | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **115/115**, `make test-c` **30/30**, ASAN-clean, 0 warnings. CO-07 FIXED: drain until `\033[201~` end marker or progress-reset 2 s stall (CO-04 design); cap/missing-marker/explorer-focus all notify (drain re-located in `editor_actions.c` by content — act_* refactor). **CO-06 REFUSED**: claimed swallow unreachable — packed keys round-trip exactly through `normalize_legacy` keyname()-NULL fallback; two LIVE pre-fix proofs (drag+DOWN dispatched, drag+ESC closed popup); hardening implemented-then-reverted per protocol; catalog-correction note for Rev. 7 in fixlog. CO-18 FIXED: dispatchInput propagates handling stage (pre `6 != 9` phantom entries → PASS). CO-20 HARDENED (design-choice): `logInput` gated behind `ALWIDE_LOG_INPUT=1` (README updated) + notifyUser stderr capped 16 MB; sanitizer flow verified (ASAN → fd 2 directly, proven via re-run). Fixlog `REVIEW-CO-F4.md` (F6 notes: logging-gating semantics) |
| F5 | build/release hygiene | CO-08, CO-14, CO-15, CO-16 | **DONE** | `8d94a45` CO-08 · `b397304` CO-14 · `6a55981` CO-15 | Orchestrator-verified (scope/assert/fixlog — the 1 assert hit = deleted dead `test_file.c` harness, whole-file removal per CO-14 ✓); agent gates: `make test` **115/115**, `make test-c` **30/30**, ASAN-clean, 0 warnings, release binary verified ASAN-free (0 `__asan` symbols vs 713 debug). CO-08: install refuses non-release (`$(error)` exit 2), `$(filter release,...)` matching, recipe-driven mode tracking (no parse-time writes, PREFIX-aware). CO-14: test_file/test_line deleted (API-drifted, fail even with repaired includes), lsp_test kept → `tests/c/`, −611 LOC. CO-15: release publication gated on `needs: build` + 9-file verification + `fail_on_unmatched_files: true`; install.sh requires + verifies SHA256SUMS (simulated: corrupted/missing → refusal). **CO-16 REFUSED**: no nix in environment; proper fix needs cargoHash computable only by running nix — placeholder = knowingly-broken derivation; ready fix shape in fixlog. Fixlog `REVIEW-CO-F5.md` (F6 notes: Makefile mode state, CI install-goal coupling) |
| F6 | test harness hardening | CO-09 | **DONE** | `fa2d291` CO-09a · `ed21267` CO-09c | Orchestrator-verified (scope/assert/fixlog); agent gates: `make test` **118/118** debug, `make test-c` **30/30**, release proof `make release && make test MODE=release` → **118 run OK (28 skipped, 0 fail)**. CO-09a FIXED: `quit()` now scans `alwide.log` for sanitizer markers (pre-fix planted markers MISSED → post 3/3 PASS); UBSan-enable REFUSED-narrowing (documented for user decision). CO-09b ALREADY-FIXED (batches A–F closed every catalog class; 15+ LSP fake-server tests use `use_no_lsp=False`). CO-09c FIXED: new `release-tests` CI job (make release → `nm __asan` refusal gate → `make test MODE=release`); caught + fixed two F5 interactions: the **mode-flip trap** (`make test` after `make release` silently rebuilds DEBUG) and **CO-08's gate breaking `editor-compilation.yml`'s install step**. 22 existing test files got skip-guards on 26 alwide.log-CONTENT assertions (forced by release job, documented). Release `test-c`: 29/30 — `test_dm06` fails from a **probe bug** (`assert` side-effect discarded by NDEBUG; src exonerated) → fix shape documented, CI excludes test-c with rationale. Fixlog `REVIEW-CO-F6.md` (3 open user decisions: UBSan, dm06 probe + test-c re-add, release-side observables) |

## Batch F — COMPLETE 🎉 (2026-12-12)

**19 catalog items (+CO-11a) → 18 commits** (F1: 2 · F2: 5 · F3: 3 · F4: 3 · F5: 3 · F6: 2), suite 103→**118/118**, `make test-c` 26→**30/30**, release-mode suite proven green, ASAN-clean, build zero warnings, Rev. 4 honored (zero assert removals). Verdicts: **16 FIXED** (incl. CO-11a atomic settings writes + CO-20 hardening) · **CO-11 2nd half ALREADY-FIXED** (batch B `3497345`, verified) · **CO-09b ALREADY-FIXED** (coverage closed mid-pipeline) · **2 REFUSED**: CO-06 (claimed swallow DISPROVEN — two live pre-fix proofs; catalog-correction note for Rev. 7) + CO-16 (nix unverifiable here; ready fix shape documented) · CO-09a UBSan sub-decision REFUSED-narrowing (user decision). **NOT MERGED — branch `fix/core-cli` kept for USER REVIEW** (`git diff fix/terminal-ui..fix/core-cli`).

---

# 🏁 PIPELINE C/E/F — COMPLETE (2026-12-12)

**3 branches, 49 fix/test commits, ~50 catalog items, suite 84→118/118, probes 16→30/30** — all awaiting user review (standing order: no merges). Review diffs: C = `git diff dfbea9e..fix/buffer-dm` · E = `git diff fix/buffer-dm..fix/terminal-ui` · F = `git diff fix/terminal-ui..fix/core-cli`. Verdict rollup: **46 FIXED · 2 ALREADY-FIXED · 2 REFUSED (CO-06 disproven, CO-16 unverifiable) · partial/narrowed: CO-09a UBSan (user decision)**. Open user decisions: UBSan enable, dm06 probe NDEBUG bug (+test-c release re-add), release-side observables for the 26 skip-guarded assertions, CO-16 nix fix shape, merge order for the three branches.