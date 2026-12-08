# 03 — Alwide Upgrades & Roadmap Proposal

> Phase-5 deliverable (see `analysis/STATUS.md`). Written from the artifacts in `analysis/`
> (`01_architecture.md`, `02_bugs.md` + `reports/02..07`, `repro/`) plus targeted re-reads of
> `README.md`, `doc/*.md`, `Makefile`, `tests/e2e/harness.py`. No code was modified.
> All bug IDs refer to `02_bugs.md`; all line numbers are at HEAD `5015f4c`.

**Effort legend:** S = < 1 day · M = ≈ 1 day (localized redesign) · L = multi-day (architectural).
**Risk** = likelihood the upgrade itself introduces regressions or churn.

---

## 1. Where the project stands

**Strengths worth preserving.** Alwide's pitch — a ~3 MB single-binary, milliseconds-to-start,
mouse-friendly "Sublime Text in the terminal" written in readable C — is a real differentiator, and
the architecture report (`01_architecture.md` §1–§6) shows the codebase largely honors it:

- **Simplicity at the core.** One `EditorContext` on `main`'s stack (`src/core/editor_context.h:18-39`),
  one event loop (`src/main.c:73-114`), one mutation notifier (`src/advanced/shared.c:5-11`).
  Single-threaded at steady state; the only pthreads are transient LSP-init helpers. This is
  *educationally readable* and it eliminates whole bug classes (data races) — the audit refuted
  the two scariest concurrency leads (reports 03, §5 leads 1 and 3 of `02_bugs.md`).
- **Working ambition.** Tree-sitter highlighting with injections, a full LSP client
  (completion/hover/goto/format/code-action), file explorer, tabs, persistence of tabs/cursor/undo
  history, mouse + kitty keyboard + bracketed paste. Most of it functions.
- **A self-hosted test story already exists** (`tests/e2e/` PTY harness) — it just doesn't work yet
  (CO-09), and the campaign's `analysis/repro/` directory proves the right *shape* of tests
  (PTY scripts, fake LSP server, ASAN-linked C harnesses).

**Structural weaknesses the bug campaign exposed.** 94 defects (1 CRITICAL / 9 HIGH / 31 MED / 53
LOW), 13 dynamically proven, on a binary whose e2e suite passed **15/15**. (Rev. 2: DM-02 reclassified
as intended behavior — persistent undo — so it no longer counts as a defect.) The headline evidence
that this is systemic, not incidental — the eight cross-cutting themes in `02_bugs.md` §4:

1. **No validation at trust boundaries** (config JSON, LSP output, clipboard bytes, raw PTY bytes,
   persisted state) — themes → CO-01/05/12, LSP-09/10/11, DM-06/07, DM-05/16.
2. **Stale state after events** (shared parser ranges, realloc'd parser arrays, deleted-folder
   buffers) → TS-01/02, TM-04, LSP-04/08.
3. **No deadlines/cancellation on blocking paths** in a single-threaded UI → LSP-02/04, CO-04/07, TM-13.
4. **Char-vs-byte-vs-cell confusion** with hand-maintained caches → TS-05/04, TM-09/12, DM-15, and the
   memory-safety endpoint DM-04.
5. **`assert`/`exit` as error handling** with no cleanup on abnormal exit → LSP-01, CO-03, TS-09, TM-08.
6. **Fixed-size buffers without bounds** → LSP-11, TS-10/12/17, CO-01.
7. **Unchecked allocations** → DM-13, CO-01.
8. **Tests that cannot fail** → CO-09/14 (harness sanitizer scan is dead code because debug builds
   redirect stderr to `alwide.log`; in-tree C harnesses don't compile; CI never tests release).

The upgrade plan below therefore leads with *making defects visible* (tests, sanitizers), then
*eliminating the bug classes* (validation, deadlines, persistence hygiene), and only then adds
features. Sequencing rationale is in §5.

---

## 2. Systemic / engineering upgrades (the big rocks)

### T1 — Testing infrastructure: make the suite able to fail  *(do this first)*

- **Motivation.** CO-09: the e2e suite passed 15/15 on a binary where every ⚡-proven bug is live
  (`analysis/repro/transcripts/e2e_suite_output.txt`). Root causes: `tests/e2e/harness.py:317-319`
  scans only PTY `output_text`, but debug builds redirect stderr to `$XDG_STATE_HOME/alwide/alwide.log`
  (`src/environnement/setup.c:15-25`), so ASAN/LSan reports are never seen; all tests pass
  `--no-lsp` (`harness.py:208-209`) so the entire LSP path is untested; CI builds/tests debug only;
  CO-14: `src/test_file.c`/`test_line.c` include the pre-rename `io_management/` path and cannot
  compile, so the only unit-style harnesses are dead.
- **Proposal.** Four tracks:
  1. **Fix the harness.** Scan `alwide.log` for sanitizer markers alongside PTY output; add an
     `--lsp` mode that points `languages-features.json` at a mock server; assert on log *and*
     screen, not exit status alone.
  2. **Promote the repro suite into CI.** `analysis/repro/scripts/` already contains 9 PTY repro
     scripts and a fake JSON-RPC LSP server (`fake_lsp_server.py`), and `analysis/repro/c/` two
     ASAN-linked C harnesses that link against real `build/*.o`. These are exactly the regression
     tests needed for DM-01/02/04/06/07, TS-02, LSP-01/03/05, CO-02/05/07, TM-13. Move them under
     `tests/` with a `make test-repro` target; every fixed bug from `02_bugs.md` §6(a) must land
     with its repro script as a regression test.
  3. **Unit tests for the risk core.** A new `tests/unit/` target (repair or replace CO-14's
     harnesses) linking `build/*.o`, covering: (a) `file_structure.c` — cache invariants
     (`lines_byte_count`/`absolute_byte_offset`/`byte_count` vs. recomputed truth) after random
     insert/delete/split/merge sequences, and `getIndexForCursor`↔`getCursorForIndex` round-trips
     incl. multi-byte content (guards the DM-04/DM-10/TS-15 drift family); (b) `state_control.c` —
     save/load/undo/redo semantics, descriptor validation (DM-05), coalescing (DM-03); (c)
     `encoding/utf8.c` + `utf_8_extractor.c` — valid/invalid input tables (DM-06/07/17);
     (d) LSP packet framing — feed `LSP_readPacket` malformed streams (short reads, bad header
     order, BOM, zero/oversized length) from buffers (LSP-01/05); (e) `workspace_settings.c` JSON
     parsing with oversized arrays (CO-01).
  4. **Fuzzing + coverage + CI matrix.** libFuzzer harnesses (link real objects, same technique as
     `analysis/repro/c/`) for: workspace/config JSON parsing, `manualUtf8Decode` + paste ingestion,
     `LSP_readPacket`, and tree-sitter predicate captures (`tree_query.c:275-298`, the DM-04
     overflow site). Add a UBSan job (`-fsanitize=undefined`) — the signed-char family (DM-15,
     TS-16, CO-19) is exactly what UBSan catches for free. Measure coverage with llvm-cov on the
     unit target; publish a baseline. CI must run **both** debug(ASAN) and release(NDEBUG) configs
     (CO-09/CO-08) — release is what users ship and it's where `assert`s vanish (LSP-01's UB path).
- **Effort:** M for tracks 1–2 (mostly moving/adapting existing scripts), M for track 3, M for
  track 4. **Risk: low** — test-only changes; the harness fixes may *newly* fail CI, which is the
  point (expect the 13 ⚡ bugs to light it up until Phase 1 fixes land).

### T2 — Memory-safety discipline & buffer-core hardening

- **Motivation.** DM-04 (2–3-byte heap overflow via per-char bound on a 4-byte-slot writer,
  `file_structure.c:2437-2487`), DM-10 (root-branch cache drift passing the render assert because
  `checkByteCountIntegrity` bounds sums by `element_number`), TS-15 (allocation sized from drifted
  caches), TS-02 (⚡ heap-use-after-free via realloc'd `parsers.list`), TM-01 (unbounded
  `printToWindow`), DM-13 (unchecked mallocs), and theme 6 (fixed-size buffers: LSP-11, TS-10/12/17,
  TS-19, CO-01).
- **Proposal.**
  1. **Harden, don't rewrite, the unrolled list.** The `FileNode`/`LineNode` structure with 4-byte
     `Char_U8` slots is fine; the bug class is *hand-maintained caches* (arch report §9). Concretely:
     (a) funnel every cache mutation through a small set of writer functions (currently insert/delete/
     slide paths each maintain counts inline); (b) make the debug-build integrity check
     (`editor_render.c:27-28`) a **full O(n) recompute** instead of sum-bounded, and run it after
     every mutation in unit tests (T1.3a); (c) property-test random edit sequences against a trivial
     array-based reference model. A rope/gap-buffer replacement is a legitimate future option but is
     an L-effort rewrite of the 2,500-LOC `file_structure.c` with no proven need today — the
     API boundary (`file_structure.h`) is clean enough to keep that door open.
  2. **Allocation-checking wrappers.** Add `utils/safe_alloc.{c,h}` (`al_malloc/al_realloc/
     al_strdup`) that NULL-checks and returns an error code or triggers a controlled shutdown with
     terminal restore (pairs with T7). Migrate `data-management/` and `advanced/lsp/` allocation
     sites (DM-13, LSP-15 contexts, LSP-07 queue) first; make it a review rule thereafter.
  3. **Bounded-copy rules.** Introduce `safe_strncpy(dst, src, sizeof dst)` (always NUL-terminates)
     and mechanically replace the `strncpy(dst, src, N-1)` sites (LSP-11: `lsp_client.c:1809-1856`;
     TS-19: `tree_query.c:209-214`); replace VLAs sized by untrusted lengths (TS-12:
     `tree_query.c:277/:288`) with capped heap allocs; forbid unbounded `strcat`/`%s` (TS-10, TS-17)
     — enforce via a clang-tidy/`-Wformat` review checklist, not tooling heroics.
  4. **Stable containers for the parser registry.** TS-02's UAF is structural: `ParserList` is a
     realloc'd array whose element addresses are captured across calls
     (`tree_sitter_highlighter.c:153` → `tree_manager.c:23-27`). Make `ParserList` hold a
     pointer-array (or linked list) so containers never move — an M-effort fix that also removes the
     "re-fetch after load" footgun class permanently.
- **Effort:** M overall (items 2–4), L if the buffer model is ever replaced. **Risk: medium** —
  touches the buffer core; mitigate with T1's invariant tests landing *first*.

### T3 — LSP robustness layer

- **Motivation.** The LSP client is the largest single risk concentration (arch report §1:
  `lsp_client.c` 2,154 LOC, byte-wise blocking reads, `assert(false)` on malformed packets) and the
  catalog's HIGH cluster lives here: LSP-01 (⚡ SIGABRT/UB on one malformed packet), LSP-02 (no
  cumulative deadline → UI freeze), LSP-03 (⚡ edits applied to the *active* file, not the target),
  LSP-04 (no cancellation/staleness → late formatting overwrites typed edits), plus LSP-05..09, 16,
  17 and the server-content overflow TM-01.
- **Proposal.** Build a thin "LSP session" layer rather than patching site-by-site:
  1. **Request lifecycle.** Every request gets: monotonically-increasing id (fix string-id handling,
     LSP-16), an absolute deadline, a recorded target file + buffer revision, and a cancellation
     path (`$/cancelRequest`) fired on timeout and on buffer change (LSP-04). The response
     dispatcher (a) refuses to apply text edits when target ≠ active file *or* revision moved —
     or rebuilds a `ModuleContext` bound to the target file (`editor_lsp.c:14-23`, the LSP-03 root
     cause) — and (b) zero-inits `LSP_ResponseContext` and frees payloads on every early return
     (LSP-01/15).
  2. **Framing rewrite.** Replace `LSP_readPacket`'s hard-assumed first-15-bytes `strcmp` with a
     line-buffered header state machine (tolerate header order, extra headers, BOM; retry short
     reads; on rejected `Content-Length`, drain exactly that many body bytes or kill the server) —
     fixes LSP-05's permanent desync. Add a cumulative deadline across all read phases and a sane
     `LSP_MAX_PACKET_SIZE` cap (LSP-02); pre-poll the init thread's first read.
  3. **Server lifecycle.** On `is_dead`: notify the user, `waitpid`/reap, clear `response_contexts`,
     and offer respawn (`lsp_handler.c:125-151`, LSP-08). Answer or properly reject server-originated
     requests during init instead of deleting them (`lsp_client.c:904-920`, LSP-06/19); bound the
     pending queue and coalesce pre-init `didChange`s per URI (LSP-07).
  4. **Trust boundary.** Confine `workspace/applyEdit` and goto targets to the workspace root
     (realpath prefix check; explicit confirmation outside; refuse symlink escapes) — LSP-09, the
     only true security bug in the LSP path. Never let server-controlled strings reach unbounded
     writers: TM-01's `0→INT_MAX` sentinel (`graphics_tools.c:61-112`) and LSP-11's unterminated
     buffers both sit on this boundary. Cap popup content sizes at the source.
  5. **Keep the fake server honest.** Promote `analysis/repro/scripts/fake_lsp_server.py` into CI
     with scripted scenarios: dribbling server (LSP-02), orphan/duplicate ids (LSP-01), wrong-file
     formatting (LSP-03), ≥4 KB signature labels (LSP-11/TM-01), out-of-workspace applyEdit (LSP-09),
     header-order churn (LSP-05). This is the only way to regression-test a networked subsystem in a
     single-binary C project.
- **Effort:** L, but landable as four M-sized PRs in the order 1→2→3→4 (lifecycle and framing first;
  they unblock the rest). **Risk: medium** — the framing rewrite touches every packet; compensate
  with the fake-server suite (T1.2) and the C harnesses (`repro/c/repro_lsp01.c`).

### T4 — Input & trust-boundary validation layer

- **Motivation.** Theme 1 of `02_bugs.md` §4 — the single most repeated root cause. A validating
  reader *already exists* (`readChar_U8FromUntrustedArray`, `utf_8_extractor.c:99-147`, used safely
  by file loads) and workspace-settings' `file_count` parsing clamps correctly
  (`workspace_settings.c:213-253`) — the pattern exists but is not applied at the other boundaries:
  clipboard (DM-06, CO-19), PTY input (DM-07, TM-13), config/assets JSON (CO-01, CO-05, CO-12,
  TS-17), LSP JSON (LSP-10/11/12), persisted state (DM-05, DM-16, CO-11).
- **Proposal.** One rule: **no untrusted bytes or JSON fields reach a consumer without passing a
  validating gate.**
  1. **UTF-8 ingestion.** Route all three unvalidated readers (`utf_8_extractor.c:19-70`) through
     the validating variant (DM-06); reject `> 0x10FFFF` and surrogates in `unicode_to_utf8` and
     ceiling `manualUtf8Decode` (`editor_input.c:307-340`, DM-07); strict lead-byte classification in
     `utf8_size` (DM-17). One conformance test table (T1.3c) pins the behavior.
  2. **Config/schema validation.** A single `validate_*` pass per JSON document at load time:
     clamp `tabulation.size` to `[1,16]` (CO-12), clamp nav-history array sizes to
     `MAX_NAV_HISTORY` (CO-01), validate auto-pair lengths (TS-17), theme field widths (TS-10),
     theme attribute chars (TS-09 — warn+skip, never `exit(0)`). Reject-and-default beats
     parse-and-pray; log what was clamped.
  3. **Path confinement helper.** `path_is_within(root, candidate)` (realpath + prefix, symlink-
     aware) used by: LSP applyEdit/goto (T3.4), the save path (`io_manager.c:343-372`: `O_NOFOLLOW`
     fallback + `lstat` before rename, CO-10), and `--dump-state` (refuse to dump onto a file opened
     as a buffer, CO-02).
  4. **Persisted-state distrust.** Validate restored undo descriptors against live buffer bounds and
     drop the whole history on any invalid entry (DM-05); check every `fscanf` return in
     `viewport_history.c:50-98` and clamp instead of asserting (DM-16).
- **Effort:** M (each gate is small; the win is the discipline + the conformance tests).
  **Risk: low** — validation only ever rejects less-trusted input.

### T5 — State persistence redesign

- **Motivation.** DM-12 (uninitialized `st_mtime` persisted on `stat` failure), DM-05 (unvalidated
  descriptors), CO-11 (non-atomic `.workspace_settings` write; phantom `./untitled` refs), CO-02
  (`--dump-state` truncation), TM-05 ("Save and quit" ignores failures and untitled buffers),
  TM-04 (folder delete/rename desyncs buffers), LSP-14 (no `didClose`). The README sells
  "fully persistent experience" — today persistence is a data-loss vector. (Rev. 2: DM-02 — undo
  history surviving restarts — is an intended, advertised feature and is *not* a motivation here;
  the redesign must preserve it while hardening its guards.)
- **Proposal.**
  1. **Undo-history guard hardening (keep the feature).** Persistent undo across restarts is a
     selling point; harden rather than remove it: replace the second-granularity `st_mtime` gate
     (`state_control.c:375`) with a content hash (or mtime+size), add a `schema_version` field to
     state files, and discard on mismatch (also hardens DM-05's collision angle and DM-12's
     garbage-mtime case). Optionally document the cross-session undo semantics in the README so
     users of session-scoped-undo editors aren't surprised.
  2. **Atomic writes everywhere.** Adopt the `io_manager.c:286+` mkstemp+rename(+fsync) pattern for
     `.workspace_settings` (`workspace_settings.c:78-95`), `.file_history`, and `state_control`
     writes (CO-11). One helper (`utils/atomic_write`) serves all.
  3. **Save-path correctness.** Post-save bookkeeping (`setlastFilePosition`,
     `saveCurrentStateControl`) moves inside the success branch and the assert dies (CO-03);
     `saveFileContainer`'s return is checked in the quit popup (TM-05); `O_NOFOLLOW`/`lstat` in the
     fallback path (CO-10, via T4.3).
  4. **Filesystem-event sync.** Explorer folder delete/rename closes/syncs every buffer sharing the
     path prefix (TM-04); `closeFile` prompts when `isFileEdited` (DM-01 — also a feature, §3) and
     emits `didClose` with per-document versions (LSP-14).
- **Effort:** M. **Risk: low-medium** — persistence semantics change is user-visible; cover with
  a persistent-undo round-trip test (the DM-02 repro scenario, retargeted to assert the *intended*
  behavior: guard rejects stale history, cross-session Ctrl+Z flips the edited flag, redo restores).

### T6 — Build system & CI cleanup

- **Motivation.** CO-08 (`make install` on a fresh tree ships a debug+ASAN binary; `$(MAKECMDGOALS)`
  exact-match misses `make release install`; TRACK_FILE written at parse time with `DATADIR`
  undefined; `sudo make` creates root-owned `build/`), CO-15 (release assets zip x86-only,
  `fail_on_unmatched_files: false`, no checksums), CO-16 (nix sandbox can't run 21 cargo builds),
  CO-14 (dead harnesses), CO-09 (CI never tests release).
- **Proposal.**
  1. **Makefile:** require explicit `MODE=release` for `install` (refuse otherwise); use
     `$(filter release,$(MAKECMDGOALS))`; compute TRACK_FILE after all variables are defined and
     only rewrite it when a *build* target runs (no parse-time writes → fixes the sudo/root-owned
     dir). Update README's `sudo make install` guidance accordingly.
  2. **CI matrix:** debug(ASAN)+e2e, release+e2e smoke, UBSan job (T1.4), fuzz-smoke job (short
     corpus replay). Release workflow: publish assets from a job whose failure fails the release;
     `fail_on_unmatched_files: true`; ship + verify SHA256SUMS in `install.sh` (CO-15).
  3. **Dead harnesses:** repair `test_file.c`/`test_line.c` includes *into the new `tests/unit/`
     target* (T1.3) or delete them + their Makefile targets; wire `lsp_test.c` or delete it (CO-14).
  4. **Nix:** either add proper cargo dependency fetching (`fetchCargoVendor`/`cargoDeps`,
     derive version from tag, add `checkPhase`) or remove the flake + the README's Nix claim —
     an untested, broken install path is worse than none (CO-16).
- **Effort:** M. **Risk: low.**

### T7 — Error-handling convention & terminal lifecycle

- **Motivation.** Theme 5: `assert(false)` on malformed packets (LSP-01), `assert(status == EXIST)`
  after a *handled* save failure (CO-03), asserts on corrupted persisted data (DM-05/16), `exit(0)`
  on a theme typo (TS-09), `exit(-1)` on clipboard poll errors (CO-04) — and no `atexit`/signal
  handlers anywhere (TM-08), so every crash leaves the host terminal in raw mode with mouse/paste/
  kitty flags on. Debug is the *default* build, so live asserts are the documented workflow.
- **Proposal.**
  1. **Write the rule into CONTRIBUTING/doc:** asserts are for programmer errors only; anything
     reachable from untrusted input, the filesystem, the network, or a child process is an error
     value → `notifyUser` + graceful degradation. Mechanically remove the cataloged violations
     (LSP-01 sentinel, CO-03, TS-09 warn+skip, CO-04 deadline+graceful return).
  2. **Terminal lifecycle safety net.** Register `atexit` + handlers for SIGSEGV/SIGABRT/SIGTERM/
     SIGINT that run `finalizeTerminal`/`endwin` and reset the explicit modes
     (`term_handler.c:51-52`: `?1003h ?1006h ?2004h`, kitty flags) — TM-08. Small (S) and
     disproportionately user-visible: today *any* of the 94 bugs leaves the user's shell broken.
- **Effort:** S–M. **Risk: low.**

### T8 — Other structural notes (deliberately deferred)

- **Globals elimination.** `config`, `parsers`, `lsp_servers`, `language_features`,
  `workspace_settings` are file-scope globals (`src/main.c:22-28`) with `extern` decls in
  `global_variables.h`; module cycles exist (`core ⇄ terminal`, `core ⇄ lsp`, `dm ⇄ term`, arch
  §6). Not a proven bug source, but it blocks unit testing (T1.3 needs to construct state without
  global init). Migrate globals into a `Services` struct hung off `EditorContext` *incrementally*,
  module by module, as T1 unit tests demand it. L effort, do not big-bang.
- **Threading model.** Keep single-threaded-at-steady-state — it's a strength (see §1) and the
  audit's refuted concurrency leads confirm the current discipline works. The only future threading
  need (async LSP I/O off the UI thread) should wait until T3's deadline/cancellation layer exists,
  because timeouts are only meaningful once the blocking paths are bounded.
- **Docs refresh.** `doc/*.md` are stale (arch §9: `/tmp/al/state_control/` vs. real
  `$XDG_STATE_HOME`; `select()` vs. `poll()`; old function names; pre-rename `io_management/`).
  README is wrong in two proven ways: `ALWIDE_ASSETS_PATH` precedence (CO-05 — env var is honored
  only during config *generation*) and the "kitty graphics protocol" claim (refuted lead 11 —
  `kitty_protocol.c` is keyboard/mouse escape parsing only). Schedule a docs pass in Phase 3
  against the fixed code, and make `doc/` part of review (stale docs mislead future audits).

---

## 3. Feature upgrades (user-facing)

Grounded in the README's stated aim ("Sublime Text in the terminal", zero learning curve,
persistent state). Ordered by value/effort ratio; items marked ◆ also *reduce bug classes* (they
share machinery with §2). Realism check: this is a small C project — prefer completing the promise
over adding surface.

| # | Feature | Why (grounding) | Effort | Notes |
|---|---------|-----------------|--------|-------|
| F1 ◆ | **Save-as / untitled-buffer flow.** Ctrl+S on `status == NONE` opens a save-as popup instead of quitting; quit popup handles untitled edited buffers. | TM-02 (⚡ HIGH: save key quits editor), TM-05, CO-11 (phantom `untitled` files). The fix *is* the feature; users expect it from every editor. | S | Reuse `few_action_popup.c` text-box widget (`widgets/text_box.c`). |
| F2 ◆ | **Trustworthy session restore.** Tabs/cursors/undo restore that can't corrupt: atomic writes, schema versioning, no replayable stale history, clamped nav history. | DM-02 (⚡), CO-11, CO-01, DM-05/16. README's #1 selling point ("quit and reopen as if nothing happened") is currently a data-loss path. | M | = T5; ship with the DM-02 repro as acceptance test. |
| F3 ◆ | **Safe-close prompts.** Ctrl+W on an edited buffer asks save/discard (quit-popup pattern). | DM-01 (CRITICAL). One-keystroke silent loss is the worst bug in the catalog. | S | |
| F4 | **Regex search + replace across open buffers.** Extend `intelligence/search.c` (incremental find already exists) with regex mode, replace-all, and a results count; fix its O(n²) scan and cache-sized allocation while there (TS-15). | README lists Ctrl+F search; Sublime parity expects regex + replace. TS-15 fix rides along. | M | Reuse `search_popup.c`; POSIX ERE via `<regex.h>` (already used in `tree_manager.c`). |
| F5 ◆ | **Configurable keybindings.** Move the Ctrl-keymap (`editor_input.c:640-810`) to a JSON config with the T4.2 validation gate. | README: "shortcuts are static… will be later available to be changed" — a stated, promised feature. Validation gate prevents a new untrusted-config bug class. | M | Also kills the duplicated `tb_handleKey` drift risk (arch §9). |
| F6 | **Theme system polish.** Fix `color_n` init and `can_change_color()` fallback (TS-07/08), add a theme-picker popup (popup infra exists), optional live theme reload. | Themes already ship as assets (14 groups × 22 langs); today <256-color terminals get garbage pairs and 9+ languages exhaust indices. Cheap visible win. | S–M | TS-07/08/09 fixes are prerequisites. |
| F7 | **Workspace-wide search (grep-style).** Recursive text search across the explorer tree with a results popup; reuse F4's matcher. | Natural next step after F4; explorer tree (`io_explorer.c`) already enumerates files. Must respect the T3/T2 deadline+bounds discipline (child `rg`/`grep` with timeout, à la CO-04's fix). | M | Stretch for Phase 3. |
| F8 | **Git integration (status + stage/commit from TUI).** Explorer badges for modified/untracked files; a commit popup. | Classic IDE expectation; also *reduces* TM-04-class confusion by making external filesystem changes visible. Spawn `git` with the CO-04 timeout discipline; parse porcelain format. | L | Defer to post-90-day unless Phase 3 lands early. |
| F9 | **Diagnostics sidebar completion.** README documents Ctrl+B "Status/Diagnostics sidebar"; verify it reflects `LSP_Data.computed` end-to-end and survives server restarts (LSP-08). | Doc/code divergence (arch §9 pattern); diagnostics already parsed and highlighted (`lsp_highlighter.c`). | S–M | Audit first; may be mostly done. |
| F10 | **Large-file performance.** Geometric descriptor-array growth (TS-18), O(n) search scans (TS-15), revisit the dead `MAX_SIZE_FILE_LOGIC` cap (CO-12 note) as a real guard with a warning, LSP pre-init coalescing (LSP-07) so big-file opens don't OOM. | README claims "fast & lightweight"; LSP-07/TS-18 show degradation on big files/slow servers. All are bug fixes that present as features. | M | |
| F11 | **Split windows / multiple cursors.** | Ambition-maximalist Sublime parity, but: EDW is a single-window model (`gui_entities.h:64-87`), `Cursor` is singular per file, history assumes one cursor. | L (each) | **Explicitly out of scope for this roadmap.** Revisit after T2/T3 stabilize the core; multiple cursors in particular would touch every mutation path. |
| F12 | **Accessibility pass.** Keyboard-only path audit (no mouse-only actions), `NO_COLOR`/`COLS<80` graceful behavior (TS-07/08, TM-06/07 fixes), documented minimal-terminal contract. | "Zero learning curve" + the popup/resize bugs (TM-06/07) show small/limited terminals break UX today. | S | Mostly rides on §2 fixes; add a `TERM`-capability test to e2e. |

**Recommended Phase-3 feature set:** F1 + F3 (ship with the bug fixes), F2 (T5), F4, F6, then
F5 or F7 depending on velocity. F8/F11 are explicitly deferred.

---

## 4. Code-quality quick wins (S-effort, outside-contributor friendly)

Each item: one localized change, a named file, and a bug ID to cite in the PR. Ordered roughly by
user impact. All are in `02_bugs.md` §6 unless noted.

1. **DM-03** — delete the duplicate `saveAction` in `tb_handleKey`
   (`src/data-management/file_management.c:824-825`); one line, fixes double-recorded paste/undo.
2. **TM-02/C-01** — replace `EVENT_QUIT` on untitled-buffer Ctrl+S with a notification/save-as
   (`src/core/editor_input.c:708-712`); stop the save key from quitting the editor.
3. **DM-01** — gate `closeFile` on `isFileEdited` and reuse the quit-popup prompt
   (`src/data-management/file_management.c:74-93`); closes the CRITICAL.
4. **CO-02/C-00** — require `--dump-state=<path>`, refuse dumping onto a buffer file, add
   `--help`, dedup CLI args (`src/core/editor_init.c:32-46`); stops flag typos truncating files.
5. **CO-03** — move `setlastFilePosition`/`saveCurrentStateControl` inside the save-success branch;
   delete the assert (`src/core/editor_input.c:717-728`).
6. **LSP-01** — `LSP_PACKET_UNKNOWN` sentinel instead of `assert(false)`
   (`src/advanced/lsp/lsp_client.c:637-653`); zero-init `context` and return on pop failure
   (`src/advanced/lsp/lsp_response_dispatcher.c:18-29`).
7. **LSP-10** — NULL-check `newText` before `strdup` (`src/advanced/lsp/lsp_client.c:1158-1163`);
   validate `range` presence.
8. **TS-06** — `if (source == NULL) return NULL;` before `ts_query_new`; init `length = 0`
   (`src/advanced/tree-sitter/tree_manager.c:60-67`).
9. **DM-04** — bound the inner loop (`buff_length + utf8_size(...) > length` → stop) in
   `readNBytesCharAtCursor` (`src/data-management/file_structure.c:2437-2487`).
10. **DM-10** — destroy lines *before* zeroing `element_number`; zero `lines_byte_count[]`
    (`src/data-management/file_structure.c:1628-1639`).
11. **CO-01** — clamp `nav_back/forward` restore to `MAX_NAV_HISTORY` + NULL-check the heap array
    (`src/core/features/navigation_history.c:340-350`).
12. **TS-01** — `ts_parser_set_included_ranges(parser, NULL, 0)` after each injected parse
    (`src/advanced/tree-sitter/tree_sitter_highlighter.c:66-71`).
13. **TS-03** — drop `moveRight(begin)` / use `moveLeft(end)` so token spans are inclusive-correct
    (`src/advanced/tree-sitter/tree_sitter_highlighter.c:45-51`); fixes highlighting on *every* token.
14. **TM-03** — re-queue the key (`ctx.peek_c = key;`) before `continue` on the
    `refresh_local_vars` path (`src/main.c:87-93`); stops silent keystroke loss during goto.
15. **TM-08** — `atexit` + signal handlers restoring terminal modes
    (`src/environnement/setup.c`, `src/core/editor_destroy.c:22-33`).
16. **TS-07** — initialize `color_n`/`color_hover_n` to `DEFAULT_COLOR_PAIR` in `getThemeFromFile`
    (`src/advanced/theme.c:9-32`); fixes <256-color terminals.
17. **DM-15 + TS-16 + CO-19** — `(unsigned char)` casts for `iscntrl`/`isspace`/clipboard reads
    (`file_management.c:373`, `comments.c:71/:128`, `clipboard_manager.c:259-294`); one PR, UBSan-clean.
18. **Docs touch-up (no code):** correct README's `ALWIDE_ASSETS_PATH` precedence claim (CO-05) and
    the kitty-graphics claim (refuted lead 11); note in `doc/*.md` that state paths moved to
    `$XDG_STATE_HOME` (full refresh scheduled in Phase 3).

---

## 5. Suggested 90-day roadmap

Sequencing rationale: **stability first** (you cannot safely build on a core that loses data and
corrupts memory — and you cannot *prove* stability without T1), **security second** (the remaining
proven bugs are mostly trust-boundary violations that need the validation/deadline machinery),
**features last** (features built on the hardened core are cheap; features built today would
inherit the bug classes).

### Phase 1 (days 0–30) — "Stop the bleeding": data loss, crashes, and tests that can fail

**Scope:**
- T1 tracks 1–2 first (harness log-scan fix; promote `analysis/repro/` scripts + fake LSP server
  into `tests/`), then the §4 quick-win list (items 1–17) as small PRs, each landing with its
  regression repro.
- The M-effort crash/corruption fixes from `02_bugs.md` §6(a): TS-02 (stable `ParserList`),
  LSP-03 (target-file context), LSP-02 (read deadlines), TM-01 (bounded `printToWindow`),
  DM-05 (descriptor validation), DM-13 (alloc wrappers in data-management).
- T1 track 3: `tests/unit/` target with the file_structure/state_control/UTF-8/LSP-framing suites
  (repair or replace CO-14's harnesses).
- T6.1: Makefile MODE/install fixes (CO-08) + README install guidance; T7.2 terminal-lifecycle net.
- T2.1: full-recompute integrity check in debug builds.

**Success criteria:**
- 0 data-loss bugs reproducible: DM-01, DM-03, TM-02, TM-05, CO-02, CO-03 closed, each with
  a passing regression test (the §2.2 top-5 list plus CO-02/03).
- E2E suite extended from 15 → ≥40 cases (all 9 repro PTY scripts + fake-LSP scenarios + CLI/
  save-failure/workspace cases), and the sanitizer assertion is **demonstrably live** (inject a
  deliberate fault in a test to prove the harness fails).
- CI runs debug(ASAN) **and** release configs green; `make install` on a fresh tree provably ships
  a release binary (CO-08 verified by script).
- All 13 ⚡-dynamic bugs either fixed or downgraded with a tracked, test-covered reason.

### Phase 2 (days 30–60) — "Trust boundaries": security, LSP robustness, validation everywhere

**Scope:**
- T3 LSP robustness layer in the order lifecycle → framing → server lifecycle → confinement
  (LSP-01..09, 16, 17 all closed; fake-server CI scenarios green).
- T4 validation layer: UTF-8 ingestion gates (DM-06/07/17), config schema validation
  (CO-01/12, TS-17, TS-09/10), path confinement helper (LSP-09, CO-10, CO-02 hardening),
  persisted-state distrust (DM-05/16).
- T5 persistence redesign: atomic writes everywhere (CO-11), schema versioning, save-path
  correctness (CO-03/TM-05/CO-10), filesystem-event sync (TM-04, LSP-14).
- CO-05 (assets/env precedence — the repo-RCE), CO-07/TM-13 (fragmented paste + sequence assembly),
  CO-04 (clipboard deadline), CO-20 (logging gated behind verbose flag).
- T1 track 4: fuzz targets (config JSON, UTF-8 ingestion, LSP framing, predicate captures) +
  UBSan CI job; 24h fuzz soak per target before Phase 2 close.

**Success criteria:**
- ASAN+UBSan+LSan clean under: full repro replay, fake-LSP adversarial suite, and ≥1h fuzz per
  target with the committed seed corpora.
- Malicious-server acceptance suite passes: dribbling server does not freeze UI >10 s; orphan/dup
  ids dropped silently; wrong-file formatting refused; ≥4 KB labels render safely; out-of-workspace
  applyEdit/goto refused with a confirmation prompt.
- 0 open bugs tagged security (CO-05, LSP-09, DM-06, DM-07, TM-01, CO-07, CO-10, CO-12) and 0 open
  HIGH in the catalog.
- All §6(b) security items closed; `ALWIDE_ASSETS_PATH` honored on every run (verified by test).

### Phase 3 (days 60–90) — "Features & polish": ship the promise, make it stick

**Scope:**
- Features F1+F3 (ship with Phase-1 fixes if velocity allows, else here), F2 (T5 user-facing
  validation: session restore you can trust), F4 (regex search/replace), F6 (theme polish +
  picker), then F5 (configurable keybindings, via the T4.2 gate) or F7 (workspace search) as
  capacity allows. F8/F11 explicitly deferred with a written rationale.
- T2 completion: writer-function consolidation for byte caches + property tests; T8 globals
  migration *started* for whichever module T1 unit tests touch next (incremental, no big-bang).
- T6.2–4: CI matrix complete (debug/release/UBSan/fuzz-smoke), release workflow with SHA256SUMS +
  both-arch assets from must-succeed jobs (CO-15), nix flake fixed or removed (CO-16).
- Docs refresh: `doc/*.md` re-audited against fixed code (state paths, `poll()`, function names,
  `io-management/` rename), README corrections (ALWIDE_ASSETS_PATH, kitty-graphics claim),
  CONTRIBUTING rule from T7.1 ("asserts are for programmer errors only") published.
- Dead-code sweep: TM-10 (`#else` landmine), TM-14 (side-button UB or drop), TM-17, DM-08/09/11,
  `WISHWIM` header guards, `environnement`/`setupProgramEnvironnemnt` misspellings (cosmetic,
  cheap while docs are being touched).

**Success criteria:**
- ≥2 features (F-set above) shipped end-to-end, each with e2e coverage; session-restore acceptance:
  persistent-undo round-trip (edit → save → restart → Ctrl+Z → edited flag set → redo restores)
  plus a 50-tab restart round-trip with zero divergence.
- Coverage baseline published for `tests/unit/` (target: measurable growth in `data-management/`
  and `advanced/lsp/` line coverage vs. Phase-1 baseline); unit suite ≥150 assertions.
- Release process verified end-to-end on two architectures with checksum verification;
  `install.sh` refuses tampered assets.
- `doc/*.md` divergence list from arch §9 empty (fresh audit pass); catalog `02_bugs.md` status:
  ≥85 of 95 defects closed, remainder triaged with open repros, 0 CRITICAL/HIGH open.
- A written "what's next" (rope/gap-buffer decision, threading decision, F8/F11) so the campaign
  ends with options, not debt.

---

### Cross-phase principles

1. **No fix lands without its repro as a regression test** — the campaign already produced the
   repros (`analysis/repro/`); the only missing step is wiring them into `make test`.
2. **Validation at the boundary, never inside** — one gate per untrusted source (T4), not
   defensive checks scattered across consumers.
3. **Every blocking path gets a deadline** — the single-threaded event loop makes unbounded waits
   full-UI freezes; this is a project-wide invariant, not an LSP detail.
4. **Asserts are for programmer errors only** — anything reachable from input/network/disk is an
   error value with a user-visible notification (T7.1).
5. **Preserve the strengths** — single binary, single-threaded core, readable C. Every proposal
   above hardens those; none proposes a rewrite, a framework, or threads.

*End of Phase-5 upgrades report. Evidence base: `analysis/02_bugs.md` (§3 catalog, §4 themes, §6
fix roadmap), `analysis/01_architecture.md` (§9 smells), `analysis/reports/02..07`, and
`analysis/repro/`.*
