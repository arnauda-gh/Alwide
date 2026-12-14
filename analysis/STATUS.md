# Alwide Deep Analysis — Status Tracker

> This file is the source of truth for the analysis progress. It survives context
> compaction. **Read this file first when resuming.**

## ⚑ RESUME STATE (final, 2026-12-07)
**The report campaign is COMPLETE — no pending report work.** Final catalog: 94 defects
(**2 CRIT / 9 HIGH / 33 MED / 50 LOW**, incl. 4 LOW-MED); 13 ⚡DYNAMIC / 78 📖STATIC / 3 ❓SUSPECT.
Revision history: Rev. 1 audit → Rev. 2 (DM-02 = intended feature) → Rev. 3 (product-level
re-review verdicts folded inline + **5 severity upgrades APPLIED**: TM-02→CRIT, CO-05→HIGH,
CO-07/TM-11/TS-09→MED; TS-03 kept MED but leads fix order). All deliverables consistent
(see `analysis/README.md` index). Repo source untouched: git shows only `?? analysis/`
+ 2 pre-existing dirty lib/ submodule entries. Nothing committed yet.
**Pipeline status: Batch A COMPLETE + review applied (`fix/lsp-stack`: 19/19 fixed → 18
fixes + LSP-09 RECLASSIFIED WORKS-AS-INTENDED (Rev. 5), reverted by `c501c18`; tip
`c501c18`, suite 15→38/38) · Batch B COMPLETE + review feedback applied (`fix/save-flow`:
3/3 incl. BOTH CRITICALs + R1 wrapper refactor `762c144` + R2 save-as feature `e87cfe9` +
R3 untitled-persistence fix `3497345`; tip `513d4c0` after R5 `editor_actions` refactor,
suite 34/34) · **BOTH MERGED INTO DEV (user, 2026-12-10):** B `0992e1d` (zero conflicts;
semantic merge verified R6↔R3), test-side adaptations `0f251b8`, A `50a4368` (one conflict:
LSP-14 didClose re-homed into `act_CloseBuffer` + `close_buffer_popup_finish` per the B→A
handoff; cancel→no-didClose probe added); dev tip `50a4368`, suite **61/61**. R6 settings
relocation `ae29e83` rode along on dev. Review-phase records:
`analysis/fixlog/{REVIEW-refactor-input-actions,REVIEW-save-as-flow,CO-11b-
untitled-persistence,LSP-09-REVERT,REVIEW-editor-actions-refactor,REVIEW-workspace-settings-
location}.md`. Summaries: `SUMMARY-{lsp-stack,save-flow}.md`.
Fix branches remain local-only for review; next batch per user direction
(plan §4.4 D5: C/D/E/F; CO-11a atomic writes pending for F, targeting the new settings
path). Live state: `analysis/fixlog/FIXLOG.md`; design: `PIPELINE_PLAN.md` v3.
Rev. 4: CO-03 WORKS-AS-INTENDED (asserts = intentional fail-fast). Rev. 5: LSP-09
WORKS-AS-INTENDED (the editor trusts its LSP servers).
**Rev. 6 (2026-12-10):** adversarial re-verification of the batch-D candidates — TS-03/TS-05
**REFUTED** (catalog misreads: 1-based columns; self-healing tree invalidation), TS-06
**PARTIAL** (silent empty query — no crash here, SEGV latent), TS-07 CONFIRMED (zero colors,
not bleed), TS-01/TS-08/TS-09/TS-21 CONFIRMED; **new TS-22** (go query asset dead). REAL pool
80→79. User rulings fix the batch-D scope (FIXLOG "Rev. 6" section): 8 non-LOW fixes + all 12
LOWs under a **critical-review gate** (agents may refuse non-pertinent items, reported at
batch end). **Batch D (`fix/tree-sitter`) launches from `deep-bug-analysis`.** Workspace
notes: active checkout is now `/home/arno/dev/Alwide`; `deep-bug-analysis` is pushed to
origin; `dev` was reset by user decision to pristine `5015f4c` (all pipeline work lives on
`deep-bug-analysis`). Batches C/E/F still queued after D.
**Batch D COMPLETE (2026-12-11):** `fix/tree-sitter` (off `deep-bug-analysis`@`2b08729`) —
**21 commits**, suite 15→**84/84**, ASAN-clean, build zero warnings, Rev. 4 honored (zero
debug-assert removals; TS-18 consolidated two duplicate asserts into `whd_grow`, fail-fast
preserved). Main fixes: TS-06/TS-02/TS-01/TS-21/TS-22 (+`#lua-match?` follow-up)/TS-07/TS-08/
TS-09. LOW critical-review gate verdicts (12 items): **10 FIXED** (TS-04/10/11/12/14/16/17/18/
19/20) · **TS-15 PARTIAL** (buffer-sizing fixed; O(n²) scan + byte-wise case-folding REFUSED —
architectural) · **TS-13 REFUSED** (NULL-tree unreachable via ordinary input; gate
unsatisfiable). Fixlogs: `REVIEW-TS-{01,02,06,21,22}.md`, `REVIEW-THEME.md`,
`REVIEW-LOW-{TS,MISC}.md` (untracked by design). Server restarts killed agent sessions 4×
during the batch — tree state always survived; resumed via sessionID. **C/E/F pipeline
LAUNCHED (user directive 2026-12-11, plan `PIPELINE_PLAN.md` §12):** run batches C→E→F
sequentially on the local strata server (one KV-cache → sequential synchronous dispatch;
one clustered agent per file-locality cluster with pre-loaded catalog facts; master session
= orchestrator only; critical-review gate on ALL items — agents may refuse with rationale;
each completed batch fast-forward-merged into `deep-bug-analysis`). Clusters: C1–C3
(buffer-dm: DM-03/04/10/15 · DM-06/07/17 · DM-05/08/09/11/12/13/14/16) · E1–E5
(terminal-ui) · F1–F6 (core-cli, incl. CO-11a atomic settings writes). Live tracker:
`fixlog/FIXLOG.md` §"Pipeline C/E/F".
**Batch C COMPLETE (2026-12-11):** `fix/buffer-dm` — **15 commits** (C1 DM-03/04/10/15 ·
C2 DM-06/07/17 · C3 DM-05/08/09/11/12/13/14/16), all 15 FIXED (zero refusals), suite
84→**89/89**, `make test-c` **16/16**. **NOT MERGED — kept for user review** (standing
order 2026-12-11: `deep-bug-analysis` stays at `dfbea9e`; merges only on the user's
personal review — an accidental fast-forward was cancelled same-day). **Batch E
(`fix/terminal-ui`) launching**, cut STACKED on `fix/buffer-dm`@`3fabfeb` (user permits
stacking for overlapping batches; E's own diff = `git diff fix/buffer-dm..fix/terminal-ui`;
only overlap is main.c, small). E1 TM-09+TM-01 first.
**Batch E COMPLETE (2026-12-12):** `fix/terminal-ui` — **16 commits** (E1 TM-09/01 · E2
TM-16/10/12 + TM-11 canary · E3 TM-06/07/15/17 · E4 TM-08/03/13/14 · E5 TM-04/18), suite
89→**99/99**, `make test-c` **25/25**, ASAN-clean. **15 FIXED + 1 REFUSED** (TM-11
ghost-text DISPROVEN on ncurses 6.6 — canary guard committed). **NOT MERGED — kept for
user review** (`git diff fix/buffer-dm..fix/terminal-ui`). **Batch F (`fix/core-cli`)
cut STACKED on `fix/terminal-ui`** (F1 CO-05+CO-12 running).
**Batch F COMPLETE (2026-12-12) — 🏁 PIPELINE C/E/F COMPLETE:** `fix/core-cli` (stacked on
E) — **18 commits** (F1 CO-05/12 · F2 CO-02/01/17/11+11a · F3 CO-04/13/19 · F4 CO-07/18/20
· F5 CO-08/14/15 · F6 CO-09), suite 103→**118/118**, `make test-c` **30/30**, release-mode
suite proven green. Verdicts: 16 FIXED · CO-11-2nd-half + CO-09b ALREADY-FIXED · **CO-06
REFUSED** (disproven live) · **CO-16 REFUSED** (nix unverifiable) · CO-09a UBSan = user
decision. **ALL THREE BRANCHES AWAIT USER REVIEW** (standing order — `deep-bug-analysis`
stays at `dfbea9e`): C = `dfbea9e..fix/buffer-dm` (15 commits) · E =
`fix/buffer-dm..fix/terminal-ui` (16) · F = `fix/terminal-ui..fix/core-cli` (18).
Fixlogs: `REVIEW-{DM-C1..C3,TM-E1..E5,CO-F1..F6}.md` (untracked by design).
**STANDING ORDERS (user, 2026-12-09):** (1) every fix-subagent prompt MUST carry the
WORKING STYLE block (canonical template: `PIPELINE_PLAN.md` §7): batch-read tools to load
whole files/fixlogs in one round, never re-read; straight to the point; minimal, non-redundant
deliberation; trust own knowledge + already-loaded context, re-check only when necessary.
(2) Orchestrator STOPS instantly after launching a subagent — never do any job in parallel
with a running subagent. (3) Batch B (`fix/save-flow`: DM-01, TM-02, TM-05) is approved to
start automatically when Batch A ends — no further authorization needed.**

## Project snapshot
- Repo: `/home/arno/dev/test/Alwide` — "Alwide", a TUI IDE in C (~24k LOC in `src/`, binary `al`).
- Features: tree-sitter syntax highlighting, LSP client, mouse support, persistence (tabs/undo/undo-history), popups, file explorer, kitty graphics protocol.
- Build: `make` (clang, debug mode = `-g -D_SHOW_ERROR -fsanitize=address`), `make release`. Grammars are Rust `.rlib` submodules under `lib/`. Tests: `make test` → Python PTY e2e suite in `tests/e2e/`.
- Background build started at: 2026-12-06 (log: `/tmp/opencode/alwide_build.log`, output binary `al`).

## Analysis layout
- `analysis/STATUS.md` — this file (track goals here).
- `analysis/01_architecture.md` — high-level: what does what, module graph, data flows.
- `analysis/02_bugs.md` — consolidated, **proven** bug list (with triggers/proofs).
- `analysis/03_upgrades.md` — upgrade proposals.
- `analysis/reports/` — raw per-module reports written by subagents:
  - `02_data_management.md` — data-management/ (file_structure.c 2519L, file_management.c 878L, state_control.c 681L, utf8/utf16, utf_8_extractor)
  - `03_lsp.md` — advanced/lsp/ (lsp_client.c 2154L + dispatcher/features)
  - `04_treesitter_intelligence.md` — advanced/tree-sitter/ + advanced/intelligence/ + theme
  - `05_terminal.md` — terminal/ (term_handler, key_management, click_handler, highlight, kitty_protocol, windows/*)
  - `06_core_io_config_utils.md` — core/, io-management/, config/, utils/, environnement/, build system, tests/
  - `07_bug_verification.md` — dynamic proofs (compiled repros, ASAN traces, e2e runs)

## Bug candidate ledger (filled by bug-hunt subagents; verified in phase 3)
Format: `ID | module | file:line | severity | status(candidate/PROVEN/REJECTED)`

From subagent 2 (data-management → `reports/02_data_management.md`, 17 findings):
- DM-01 | data-mgmt | closeFile path | CRITICAL data loss (Ctrl+W w/o save prompt) | STATIC-PROVEN
- DM-02 | data-mgmt | state_control restore | ~~HIGH data loss~~ → **RECLASSIFIED Rev.2: WORKS-AS-INTENDED** (persistent undo is advertised; mtime gate + saved_state_id sync + edited-flag + redo make it consistent; repro's "loss" needed forced Ctrl+S after Ctrl+Z) | FEATURE
- DM-03 | data-mgmt | popup paste | HIGH (Ctrl+V double-record → undo deletes twice) | STATIC-PROVEN
- DM-04 | data-mgmt | readNBytesCharAtCursor | MEDIUM (up to 3B overread) | SUSPECT→verify
- DM-05 | data-mgmt | restored history descriptors | MEDIUM crash on tampered state | STATIC-PROVEN
- DM-06 | data-mgmt | clipboard UTF-8 validation | MEDIUM phantom chars | STATIC-PROVEN
- DM-07 | data-mgmt | unicode_to_utf8 >0x10FFFF | MEDIUM NUL/WTF-8 into buffer | STATIC-PROVEN
- DM-10 | data-mgmt | deleteFilePart root branch | MEDIUM leak+cache drift (≥202-line files) | STATIC-PROVEN (crash SUSPECT)
- DM-08/09/11 | data-mgmt | dead-code defects | LOW | STATIC-PROVEN
- DM-12..17 | data-mgmt | misc (OOM, clamp, iscntrl, fscanf, utf8_size) | LOW | STATIC-PROVEN
- C-00 | core | editor_init.c parseCliArgs | LOW: no --help; unknown flag treated as filename | observed live
- C-01 | core | editor_input.c:708 | Ctrl+S on untitled buffer → EVENT_QUIT | candidate (from arch agent)

From subagent 3 (LSP → `reports/03_lsp.md`, 19 findings; NOTE: arch-pass leads re init-thread race + stale FileContainer ptr REFUTED with evidence in report):
- LSP-01 | HIGH crash | assert(false) no-id/no-method packets; uninitialized ResponseContext dispatch in release | STATIC-PROVEN
- LSP-02 | HIGH hang | no overall read timeout; slow-dribbling server freezes UI | STATIC-PROVEN
- LSP-03 | HIGH corruption | response applies edits via ACTIVE file not target file (tab switch mid-request) | STATIC-PROVEN
- LSP-04 | HIGH data loss | no request cancellation/staleness; late formatting overwrites typed edits | STATIC-PROVEN
- LSP-05 | MEDIUM | header parse abandons stream on short reads/order issues → desync | STATIC-PROVEN
- LSP-06 | MEDIUM | unbounded recursion on logMessage → stack overflow; server requests during init unanswered | STATIC-PROVEN
- LSP-07 | MEDIUM | unbounded pending queue pre-init → OOM/flood | STATIC-PROVEN
- LSP-08 | MEDIUM | dead server never restarted; zombies; payload leaks | STATIC-PROVEN
- LSP-09 | MEDIUM security | applyEdit/goto open+modify ANY absolute path (no workspace confinement) | STATIC-PROVEN
- LSP-10 | MEDIUM | strdup(NULL) when textEdit lacks newText | STATIC-PROVEN
- LSP-11 | MEDIUM | strncpy unterminated ≥4091-char signature strings | STATIC-PROVEN
- LSP-12 | MEDIUM | completion detail from wrong JSON field; label-less items abort | STATIC-PROVEN
- LSP-13..19 | LOW | qsort UB compareTextEdit; no didClose; payload leaks; string ids NaN; PWD NULL; untitled URI; wrong method responses | STATIC-PROVEN

From subagent 4 (tree-sitter+intelligence → `reports/04_treesitter_intelligence.md`, 21 findings):
- TS-01 | HIGH | included_ranges never reset on shared parser → later files parse in stale byte window | STATIC-PROVEN
- TS-02 | HIGH | &parser->regex_map held across parsers.list realloc → heap UAF (Lua cdef trigger) | STATIC-PROVEN pattern (ASAN verify)
- TS-03 | MEDIUM | moveRight(begin)+inclusive end → first/last char highlight off-by-one | STATIC-PROVEN
- TS-05 | MEDIUM | TSPoint.column is bytes, code passes char cols → drift on non-ASCII | STATIC-PROVEN
- TS-06 | MEDIUM | missing query file → ts_query_new NULL-deref | STATIC-PROVEN
- TS-07 | MEDIUM | color_n uninitialized <256-color terminals → garbage pair | STATIC-PROVEN
- TS-08 | MEDIUM | initColorsForTheme skips can_change_color; exhaustion ~8 langs | STATIC-PROVEN
- TS-21 | MEDIUM | valueless #set! rejects whole match → JS tagged-template dead | STATIC-PROVEN
- TS-04, TS-09..20 | LOW (TS-09 → **MEDIUM, Rev.3**) | misc (viewport row, exit(0), fscanf %s, regcomp, VLA, NULL tree, uninit descriptor, getLineString, isspace, auto_pairs strcat, perf, strncpy, injection depth) | mostly STATIC-PROVEN
- **DM-04 verdict: REACHABLE** via invalid UTF-8 (DM-06/07) → phantom multibyte → column misland → 2-byte heap overflow of length+1 buffers at tree_query.c:281/292/225→tree_manager.c:317. Trigger: paste \xf7\xbf\xbf\xbf into Python file w/ #eq? predicate under ASAN.

From subagent 5 (terminal/UI → `reports/05_terminal.md`, 18 findings + 9 refuted leads):
- TM-01 | HIGH | printToWindow max_line_number==0→INT_MAX unbounded write; heap overflow via server content | STATIC-PROVEN logic (ASAN verify)
- TM-02 | ~~HIGH~~ → **CRITICAL (Rev.3)** | **= C-01 CONFIRMED**: Ctrl+S untitled buffer → EVENT_QUIT discards work (editor_input.c) | STATIC-PROVEN
- TM-03 | MEDIUM | **= arch lead CONFIRMED**: keystroke dropped when refresh_local_vars set (main.c:90-93) | STATIC-PROVEN
- TM-04 | MEDIUM | folder delete/rename in explorer doesn't sync buffers → Ctrl+S resurrects files | STATIC-PROVEN
- TM-05 | MEDIUM | quit popup "Save and quit" skips untitled buffers; ignores save failures | STATIC-PROVEN
- TM-06 | MEDIUM | strong_focus popup on newwin failure → invisible key-swallowing popup (LINES/COLS<25) | STATIC-PROVEN
- TM-07 | MEDIUM | FEW widen unbounded → editor windows off-screen | STATIC-PROVEN
- TM-08 | MEDIUM | no atexit/signal handler → crash leaves terminal modes broken | STATIC-PROVEN
- TM-09 | MEDIUM | countStringFrame no wrap reset → signature popup misplacement (feeds TM-01) | STATIC-PROVEN
- TM-10 | LOW | **= edw.c:318 dead #else landmine CONFIRMED** | STATIC-PROVEN
- TM-11..18 | LOW (TM-11 → **MEDIUM, Rev.3**) | ftw ghost text; status bar; 20ms timeout splits UTF-8 (SUSPECT); button masks UB; gutter click; wide char; dead code; popup height 0 | mostly STATIC-PROVEN

From subagent 6 (core/io/config/utils/build/tests → `reports/06_core_io_config_utils.md`, 20 findings):
- CO-01 | MEDIUM | nav-history restore unbounded JSON arrays → fixed items[100] stack overflow | STATIC-PROVEN
- CO-02 | MEDIUM | `--dump-state notes.c` consumes next arg → O_TRUNC overwrite of file; no --help (= C-00 expanded) | STATIC-PROVEN
- CO-03 | MEDIUM | assert(io_file->status==EXIST) after failed save aborts debug builds | STATIC-PROVEN
- CO-04 | MEDIUM | clipboard paste busy-spin no timeout w/ stalled child → UI freeze; exit(-1) skips cleanup | STATIC-PROVEN
- CO-05 | MEDIUM security → **HIGH (Rev.3)** | debug builds auto-load CWD ./assets → repo RCE via languages-features.json execvp | STATIC-PROVEN
- CO-06 | LOW-MED | packed key into raw-byte peek_c slot → keystroke after mouse drag mis-decoded/dropped | STATIC-PROVEN
- CO-07 | LOW-MED → **MEDIUM (Rev.3)** | bracketed paste 100ms idle abort → residual bytes as commands (pastejacking incomplete) | STATIC-PROVEN
- CO-08 | LOW-MED | make install fresh tree ships debug+ASAN; MODE tracking quirks; DATADIR not in TRACK_FILE | STATIC-PROVEN
- CO-09 | LOW-MED | e2e sanitizer assertions dead; no LSP/CLI/resize/mouse coverage; CI never tests release | STATIC-PROVEN
- CO-10 | LOW-MED | saveFile fallback open(O_TRUNC) lacks O_NOFOLLOW → symlink truncation | STATIC-PROVEN
- CO-11..20 | LOW | workspace non-atomic save+phantom untitled; tabulation.size unvalidated; last_clip race (SUSPECT); test_file/test_line broken includes (=CO-14); CI assets zip x86-only; nix build fails; isDir uninit stat; nav history popup pollution; clipboard EOF truncation; keystroke logging in debug | mostly STATIC-PROVEN
- Refuted by subagent 6: repo-planting .workspace_settings attack (lives in ~/.config keyed by path hash); shell injection in LSP launch (execvp verified).

## Phase plan
- [x] Phase 0: scaffold + background build — **DONE**: `al` binary built with ASAN (debug mode). `--help` is NOT a flag (launches TUI; unknown args treated as filenames) — candidate C-00.
- [x] Phase 1: Architecture overview — **DONE** → `analysis/01_architecture.md` (361 lines).
  Riskiest areas flagged by subagent 1:
  1. LSP_readPacket header parse (lsp_client.c:308-444) + assert(false) in LSP_getPacketType
  2. LSP init thread vs main thread sharing LSP_Server (lsp_handler.c:153-181, lsp_client.h:66-73)
  3. Hand-maintained byte caches (lines_byte_count/absolute_byte_offset/byte_count) drift
  4. Ctrl+S on untitled buffer returns EVENT_QUIT (editor_input.c:708-712) — candidate C-01
  5. Stale-pointer surface FileContainer realloc vs LSP ModuleContext; dead #else edw.c:318-320
- [x] Phase 2a: Bug hunt data-management — **DONE** → `reports/02_data_management.md` (17 findings, ledger updated)
- [x] Phase 2b: Bug hunt LSP — **DONE** → `reports/03_lsp.md` (19 findings; 2 arch leads refuted)
- [x] Phase 2c: Bug hunt tree-sitter + intelligence — **DONE** → `reports/04_treesitter_intelligence.md` (21 findings; DM-04 confirmed reachable via UTF-8 vector)
- [x] Phase 2d: Bug hunt terminal/UI — **DONE** → `reports/05_terminal.md` (18 findings; C-01 confirmed as TM-02, input-drop lead confirmed as TM-03, edw dead-#else confirmed as TM-10)
- [x] Phase 2e: Bug hunt core/io/config/utils/env/build — **DONE** → `reports/06_core_io_config_utils.md` (20 findings; C-00 expanded to CO-02; 2 leads refuted)
- [x] Phase 3: Dynamic verification — **DONE** → `reports/07_bug_verification.md` + `analysis/repro/` (2 C harnesses, 9 PTY scripts, fake LSP server, 17 transcripts). **15/15 targeted candidates dynamically PROVEN, 0 refuted**: DM-01, TM-02/C-01, DM-04 (ASAN heap-buffer-overflow WRITE file_structure.c:2476), DM-06, DM-07 (NUL saved to disk), TS-02 (ASAN heap-use-after-free via Lua cdef), LSP-01 (SIGABRT), LSP-05 (stream desync), LSP-03 (formatting landed in wrong buffer via fake LSP), CO-02 (notes.c truncated by --dump-state), CO-05 (repo RCE via CWD assets), DM-02 (undo-after-restart — later RECLASSIFIED as intended feature, see Rev. 2 note below), CO-07+TM-13 (fragmented paste → Ctrl+S executed). E2E suite: 15/15 pass despite all bugs live → confirms CO-09 coverage gap.
- [x] Phase 4: Consolidate `02_bugs.md` — **DONE** (702 lines; originally 95 bugs cataloged, Rev. 2 → 94 after DM-02 reclassification; 1 CRIT/9 HIGH/31 MED/53 LOW; 13 dynamic-proven, 78 static-proven, 3 suspect; dedup C-01→TM-02, C-00→CO-02; refuted list + fix roadmap included)
- [x] Phase 5: Upgrades report — **DONE** → `03_upgrades.md` (463 lines; 90-day roadmap: stop-the-bleeding → trust boundaries → features/polish)
- [x] Phase 6: Final summary — **DONE** → `analysis/README.md` (index of all deliverables)

## Rev. 3 (2026-12-07): Product-level re-review of the whole catalog
- User request: new pass on EVERY cataloged bug asking "real issue or intended feature?"
  **without re-entering the code** — judge from `02_bugs.md` descriptions + README/doc promises
  + mainstream editor conventions (Vim/Emacs/VS Code/Sublime/nano).
- Single sequential subagent → `analysis/04_re_review.md` (**DONE**, 215 lines, all 95 IDs judged).
- Calibration example: DM-02 (Rev. 2, already reclassified INTENDED — burden of proof for
  INTENDED is positive evidence of intent, else REAL).
- **Verdict counts:** REAL 82 · INTENDED 1 (DM-02) · DESIGN-CHOICE 1 (CO-20) · DORMANT 6
  (DM-08/09/11, TM-10/14/17) · TOOLING 5 (CO-08/09/14/15/16) · NEEDS-CODE-CHECK 0.
- **Severity-upgrade candidates** (review §5): CO-05 MED→HIGH (proven default-build repo RCE),
  TM-02 HIGH→CRITICAL candidate, CO-07 LOW-MED→MEDIUM (proven command exec from fragmented paste),
  TM-11 LOW→MED candidate, TS-09 LOW→MED candidate.
- User approved ("Continue") → **folded into `02_bugs.md` as inline Rev. 3 tags** (DONE):
  verdict tags on 12 entries (6 DORMANT: DM-08/09/11, TM-10/14/17 · 5 TOOLING: CO-08/09/14/15/16 ·
  1 DESIGN-CHOICE: CO-20); upgrade-candidate tags on 6 (CO-05→HIGH, TM-02→CRITICAL cand.,
  CO-07→MEDIUM, TM-11→MEDIUM cand., TS-09→MEDIUM cand., TS-03 promote-in-fix-order);
  header Rev. 3 note + §2.1 verdict cross-cut added.
- User said **"yes apply the change"** → **5 severity upgrades APPLIED** (DONE): TM-02 HIGH→CRITICAL,
  CO-05 MEDIUM→HIGH, CO-07 LOW-MED→MEDIUM, TM-11 LOW→MEDIUM, TS-09 LOW→MEDIUM; TS-03 kept MEDIUM,
  promoted in fix order (leads §6(c); roadmap row moved (d)→(c)). Entries relocated between §3
  severity sections (TS-09/TM-11/CO-07 reformatted from compact LOW style to full #### style);
  counts now **2 CRIT / 9 HIGH / 33 MED / 50 LOW (incl 4 LOW-MED) = 94**; header Result line, §2.1
  table + cross-cut, §2.2 top-5 labels, §3 intro, DM-01 "only CRITICAL" claim, roadmap all updated.

## CAMPAIGN COMPLETE (2026-12-07)
94 bugs cataloged (2 CRIT / 9 HIGH / 33 MED / 50 LOW after Rev. 3 upgrades; originally 1/9/31/53); 13 dynamically proven, 78 static-proven, 3 suspects.
**Rev. 2:** DM-02 reclassified as WORKS-AS-INTENDED after user review (persistent undo = advertised feature;
see 02_bugs.md §5 row 21 for rationale). Original repro transcripts retained as feature demonstrations.
**Rev. 3:** product-level re-review of all 95 IDs (`04_re_review.md`, no code re-audit) → 82 REAL ·
1 INTENDED · 1 DESIGN-CHOICE · 6 DORMANT · 5 TOOLING; verdicts folded into `02_bugs.md` inline;
**5 severity upgrades APPLIED on user decision** (TM-02→CRIT, CO-05→HIGH, CO-07/TM-11/TS-09→MED;
entries relocated between §3 sections; counts 2/9/33/50).
Deliverables: README.md (index), 01_architecture.md, 02_bugs.md, 03_upgrades.md, reports/02-07, repro/ (proofs).
Repo source untouched; only `analysis/` added (git status: `?? analysis/` + 2 pre-existing dirty submodule entries).

## Rules for resumed work
1. Subagents are launched **sequentially, NEVER in parallel** (user requirement).
2. Every subagent writes its report to a file; main context keeps only pointers + status.
3. Bugs must not be speculative in the final report: each needs a trigger case and either
   a dynamic proof (crash/ASAN/wrong output) or an airtight static proof (exact code path with line numbers).
4. Update the ledger + phase checkboxes here after every subagent completes.

## NEXT STEP (PLANNED for a future script — NOT started; needs explicit user go-ahead)
Goal: fix the cataloged bugs via a pipeline of **sequential** subagents (rule 1 above still
applies — NEVER parallel), one git branch + one commit per bug.
**Design plan: `analysis/PIPELINE_PLAN.md` (v3, 2026-12-08 — batch model)** — review unit
= **batch branch with incremental commits** (1 commit/bug by default); six batch groups
defined from the catalog file-overlap data (B save-flow · A lsp-stack · C buffer-dm ·
D tree-sitter · E terminal-ui · F core-cli); main-tree workspace; phase-0 docs commit = BASE.
**Decisions SETTLED: main tree; commit `analysis/` to dev first; local only, never push;
batch model (D7, 2026-12-08).**
**LAUNCHED 2026-12-08: Batch A** (`fix/lsp-stack`, 19 bugs — user go-ahead "Start batch A").
Rev. 4: CO-03 (batch B) reclassified WORKS-AS-INTENDED — debug-build asserts are intended
fail-fast, never re-file them; where a real defect coexists with an assert (LSP-01, LSP-12),
fix scope = release-path safety / parsing correctness only. Live state:
`analysis/fixlog/FIXLOG.md`. Batches B–F queued pending user go-ahead.

**Source of truth for the fixes — `analysis/02_bugs.md`:**
- §3 catalog entries: per bug = Location (`file:line` at HEAD `5015f4c`), What & why, Trigger,
  Evidence, Impact, Fix.
- §6 Fix Priority Roadmap: groups (a) data-loss/crash must-fix → (b) security → (c) correctness
  → (d) hygiene; effort legend S (<1 d) / M (~1 d) / L (multi-day); quick wins first within each
  group; suggested-sequencing paragraph at the end. CRITICAL pair first: **DM-01, TM-02**.
- Scope: 82 REAL items are the fix candidates; 6 DORMANT (dead code — fix or delete),
  5 TOOLING (build/CI/tests), 1 DESIGN-CHOICE (CO-20 — harden, don't "fix"),
  1 INTENDED (**DM-02 — never touch**).

**Per-bug verification assets (use as before/after proof):**
- `analysis/repro/scripts/repro_*.py` — PTY repros driving `./al` with isolated HOME/XDG
  (pattern: `--no-lsp --dump-state <path>`; keys Ctrl+S=`\x13`, Ctrl+Q=`\x11`, Ctrl+Z=`\x1a`,
  Ctrl+Y=`\x19`).
- `analysis/repro/c/repro_dm04.c` + harness pattern linking `build/*.o` under ASAN.
- `analysis/repro/fake_lsp_server.py` for LSP-path bugs; transcripts in `analysis/repro/transcripts/`.
- The 13 ⚡-proven bugs have runnable repros — a fix commit should show its repro flipping fail→pass.

**Build / test facts:**
- `make` = debug default (clang `-g -D_SHOW_ERROR -fsanitize=address`); `make release`;
  `make test` = Python PTY e2e (15 tests — currently 15/15 even with bugs live; CO-09 gap).
- Grammars are Rust `.rlib` submodules under `lib/` (cargo-built, 21 crates). **Do not touch lib/**
  (2 pre-existing dirty entries: `lib/tree-sitter-cpp`, `lib/tree-sitter-latex`).

**Git state (re-verify before starting):** branch `dev` @ `5015f4c` ("Add --dump-state CLI flag
and Python PTY E2E test suite"); remote `origin` = `git@github.com:arnauda-gh/Alwide.git`;
tree clean except `?? analysis/`. `.gitignore` covers `build/`, `target/`, `.idea` — `analysis/`
is NOT ignored.

**Open decisions the pipeline script must settle:**
1. Commit `analysis/` into the repo (branch from `dev`) or keep it untracked?
2. Branch naming (e.g. `fix/DM-01-closefile-save-prompt`)? Base branch: `dev` or a fresh one?
3. Commit message format: bug ID + title + evidence/repro reference?
4. Post-fix gate per commit: `make test` + the bug's repro script (+ ASAN build for memory bugs)?
5. Fix DORMANT/TOOLING items too, or REAL-only?
6. Push to `origin` or keep branches local?