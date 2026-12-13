# 02 — Alwide Consolidated Bug Report (DEFINITIVE)

> **FROZEN — Rev. 7 FINAL — DONE (2026-12-13).** This catalog is the ID registry of
> record; it is archived, no longer a work queue. Final verdicts of the review wave:
> **TM-15** = INTENDED FEATURE (gutter-click fall-through, user ruling) · **TM-03** =
> dropped (key-drop on `refresh_local_vars` is intended) · all other REAL items fixed
> through pipeline batches A–F (see `SUMMARY-pipeline-CEF.md` and the per-fix fixlogs
> beside this file). Sources cited below (`reports/`, `repro/`, `PIPELINE_PLAN.md`)
> were superseded and removed; their content lives on in the fixlogs + git history.
> Governance for the NEXT pass: `../PIPELINE-METHOD.md` + `README.md` (this folder).

**Repo:** `/home/arno/dev/test/Alwide` — "Alwide", a TUI IDE in C (~24k LOC in `src/`, binary `al`).
**Date:** 2026-12-07 · **Code state:** working tree at HEAD `5015f4c` (all line numbers verified against it).
**Sources:** module reports `analysis/reports/02_data_management.md` (DM-\*), `03_lsp.md` (LSP-\*), `04_treesitter_intelligence.md` (TS-\*), `05_terminal.md` (TM-\*), `06_core_io_config_utils.md` (CO-\*), dynamic verification `07_bug_verification.md`, product-level re-review `04_re_review.md` (Rev. 3), runnable artifacts in `analysis/repro/`.
**Result:** **94 unique defects** — 2 CRITICAL, 9 HIGH, 33 MEDIUM, 50 LOW (incl. 4 LOW-MED). Proof classes: 13 ⚡DYNAMIC-PROVEN, 78 📖STATIC-PROVEN, 3 ❓SUSPECT.
**Rev. 2 (2026-12-07):** DM-02 **reclassified as WORKS-AS-INTENDED** (persistent undo is an advertised feature; see §5 row 21) — originally cataloged as HIGH data loss.
**Rev. 3 (2026-12-07):** product-level re-review of all 95 IDs (`04_re_review.md`, no code re-audit): verdicts **82 REAL · 1 INTENDED · 1 DESIGN-CHOICE · 6 DORMANT · 5 TOOLING**. No defects removed; no item reclassified out of REAL except those tagged. Verdict tags added inline to the 12 reclassified entries; **the 5 severity upgrades from review §5 are now APPLIED** (TM-02→CRITICAL, CO-05→HIGH, CO-07→MEDIUM, TM-11→MEDIUM, TS-09→MEDIUM; TS-03 keeps MEDIUM, promoted in fix order) — counts and §3 sections updated accordingly.
**Rev. 4 (2026-12-08):** CO-03 **reclassified as WORKS-AS-INTENDED** per user ruling — debug-build asserts (here `assert(io_file->status == EXIST)` on a failed save) are **intentional fail-fast tripwires, not defects**. Excluded from fix-pipeline scope; REAL candidate pool 82→**81**. General ruling recorded in `PIPELINE_PLAN.md`: never re-file debug-only assert aborts as bugs; where a real defect coexists with an assert (LSP-01, LSP-12), the fix scope is the release-path safety / parsing correctness — a fix must never be framed as "remove the assert".
**Rev. 5 (2026-12-09):** LSP-09 **reclassified as WORKS-AS-INTENDED** per user ruling — the editor **trusts its LSP servers** ("we mainly trust the lsp-servers"); workspace confinement of apply-edit/goto targets is not a defect. The batch-A fix (`a2caca2`) was **reverted** by `c501c18` on `fix/lsp-stack` (all sibling fixes preserved byte-exact; confinement e2e removed; suite 39→38). REAL candidate pool 81→**80**. Entry stays in the catalog as a record.
**Rev. 6 (2026-12-10):** adversarial re-verification of the batch-D candidates (user-directed; `fixlog/ANALYSIS-batchD-reverification.md`) — **TS-03 and TS-05 REFUTED as catalog misreads**: TS-03's "off-by-one" assumed 0-based columns, but the editor is **1-based** (col 0 = virtual), so `moveRight(begin)` + the raw end yield exactly the correct inclusive range (live-verified: `def`/`foo` render correctly, char-after-token stays default); TS-05's drift never manifests — `has_changes` invalidation forces re-lex and the tree **self-heals** (7/7 wrong-delta probes byte-identical to ground truth, sensitive control included; PTY end-to-end clean). Both reclassified out of the fix pool; entries stay as records. **TS-06 revised**: no crash in 4/4 runs — the uninitialized length is deterministically 0 → a **silent empty query** (highlighting silently lost, no notify); the claimed SEGV is latent (other builds). **TS-07 symptom corrected**: <256-color terminals get **zero** theme colors (all pairs unregistered → uniform default), not attribute bleed. **TS-22 added (new, LOW, ⚡)**: bundled `highlights-go.scm` fails `ts_query_new` (unregistered `@function.builtin` capture) → Go highlighting dead + warning. REAL pool 80→**79** (−TS-03, −TS-05, +TS-22). Batch-D scope rulings recorded in `fixlog/FIXLOG.md`.

---

## 1. Methodology

All analysis was read-only with respect to the product: no file under `src/`, `lib/`, `Makefile`, or `tests/` was modified; every scratch artifact lives under `analysis/repro/`. The audit ran in three stages:

1. **Architecture pass** → `analysis/01_architecture.md`. Produced the module graph, data flows, and a "riskiest areas" list (LSP header parsing, init-thread sharing of `LSP_Server`, hand-maintained byte caches, Ctrl+S-on-untitled, stale-pointer surface). Two raw candidates came from this pass: **C-00** (CLI args / missing `--help`) and **C-01** (Ctrl+S → `EVENT_QUIT`); both were absorbed into module findings (see ID reconciliation below).
2. **Five sequential module bug-hunt audits** (subagents launched strictly one at a time): data-management (DM-\*), LSP (LSP-\*), tree-sitter/intelligence/theme (TS-\*), terminal/UI (TM-\*), core/io/config/utils/build/tests (CO-\*). Each report traced every finding from user action to defective line, and recorded investigated-and-cleared leads in appendices (consolidated in §5 here).
3. **Dynamic verification phase** → `reports/07_bug_verification.md` + `analysis/repro/`. Every targeted candidate was turned into a runnable artifact: two C harnesses linked against the real `build/*.o` objects under ASAN, and nine PTY scripts driving the real `./al` binary with isolated `HOME`/`XDG_*` dirs under `analysis/repro/work/` (including a fake JSON-RPC LSP server over stdio). ASAN traces and PTY transcripts are retained in `analysis/repro/transcripts/`.

**Evidence classes** (assigned to the *primary claim* of each finding; secondary aspects may be weaker and are noted inline):

| Class | Meaning |
|---|---|
| ⚡ **DYNAMIC-PROVEN** | Defect reproduced in a running build via a runnable artifact in `analysis/repro/` (crash, ASAN report, wrong output, or observed behavior), with transcript retained. |
| 📖 **STATIC-PROVEN** | Complete code path from user action to defect verified with exact `file:line` links; no runtime artifact (or runtime manifestation deliberately not attempted). |
| ❓ **SUSPECT** | Mechanism identified but reachability/impact not yet established; a concrete verification step is given. |

**ID reconciliation (dedup):**
- **C-01 == TM-02** — identical defect (Ctrl+S on untitled buffer). One entry: **TM-02** (cross-ref C-01).
- **C-00 ⊂ CO-02** — CO-02 fully characterizes and expands the CLI candidate. One entry: **CO-02** (cross-ref C-00).
- **DM-04 ↔ TS-05** — *linked but distinct*: TS-05 (char-vs-byte columns in edit descriptors) is one of the desync feeders that can drive DM-04's `readNBytesCharAtCursor` overflow; DM-04's own memory-safety defect was proven at the read-path level with its own harness. Both kept as separate entries with cross-references.
- **LSP-14** (no `didClose`) has its root cause in `closeFile` but is a distinct protocol defect from DM-01 (no save prompt); kept separate. **DM-16**'s root cause lives in `io-management/viewport_history.c`; kept under its DM id with a scope note.

All findings from the five reports are retained — no LOW was dropped. (Rev. 2: DM-02 reclassified as intended behavior per user review; see §5.)

---

## 2. Executive Summary

### 2.1 Counts

| Severity | ⚡ DYNAMIC | 📖 STATIC | ❓ SUSPECT | Total |
|---|---|---|---|---|
| CRITICAL | 2 | 0 | 0 | **2** |
| HIGH | 4 | 5 | 0 | **9** |
| MEDIUM | 6 | 27 | 0 | **33** |
| LOW (incl. 4 LOW-MED) | 1 | 46 | 3 | **50** |
| **Total** | **13** | **78** | **3** | **94** |

*Rev. 3 applied: TM-02 HIGH→CRITICAL · CO-05 MEDIUM→HIGH · CO-07, TM-11, TS-09 →MEDIUM (entries relocated in §3; proof classes unchanged).*
*Rev. 4 applied: CO-03 → WORKS-AS-INTENDED (debug-build assert = intentional fail-fast, user ruling 2026-12-08); entry stays in the counts as cataloged; fix-candidate pool 82→81 REAL.*
*Rev. 6 applied: TS-03/TS-05 REFUTED (catalog misreads — entries stay in the counts as cataloged); TS-22 added (LOW, ⚡); TS-06 revised (silent empty query; SEGV latent); TS-07 symptom corrected (zero colors, not bleed); fix-candidate pool 80→79 REAL.*

⚡ set: DM-01, DM-04, DM-06, DM-07, TS-02, LSP-01, LSP-03, LSP-05, CO-02, CO-05, TM-02 (=C-01), CO-07, TM-13. ❓ set: TS-13, CO-13, CO-16. (Verification report 07 phrases its result as "15/15 targeted candidates proven"; that count includes the paired C-01/TM-02 id and did not separately exercise TS-01, whose shared-parser mechanism is subsumed by the TS-02 proof. DM-02 was dynamically exercised but **reclassified as intended behavior** in Rev. 2 — see §5 row 21.)

The existing e2e suite (`make test`, 15 tests) passed **15/15 on the same binary** in which all of the above are live (`analysis/repro/transcripts/e2e_suite_output.txt`) — direct corroboration of CO-09 (test-suite coverage gap).

**Rev. 3 verdict cross-cut** (`04_re_review.md`, judged from product promises + editor conventions, not code): of the 94 defects — **82 REAL** (62 user-runtime defects proper + build/security items), **6 DORMANT** (genuine defects in unreachable/dead paths: DM-08, DM-09, DM-11, TM-10, TM-14, TM-17 — hygiene, zero current user impact), **5 TOOLING** (build/CI/test issues: CO-08 users, CO-09 dev, CO-14 dev, CO-15 users, CO-16 dev/packaging), **1 DESIGN-CHOICE** (CO-20 — README affirmatively documents the debug logging workflow), **1 INTENDED** (DM-02, Rev. 2). Severity upgrades from review §5 **APPLIED**: CO-05→HIGH, TM-02→CRITICAL, CO-07→MEDIUM, TM-11→MEDIUM, TS-09→MEDIUM (entries relocated in §3); TS-03 keeps MEDIUM but leads the correctness fix order (deterministic on every token, contradicts the README highlighting promise).

### 2.2 Top 5 bugs

**1. DM-01 — Ctrl+W silently destroys edited buffers (CRITICAL, ⚡ — now matched by TM-02 at #2).** `closeFile` (`file_management.c:74-93`) frees the buffer *and its entire undo history* with no `isFileEdited` check and no prompt. PTY repro (`scripts/repro_dm01_ctrlw.py`): open two files, type `UNSAVED_WORK` into one, press Ctrl+W — dump-state shows `file_count` 2→1, the typed text exists nowhere, disk untouched, no prompt on screen. One keystroke of silent, unrecoverable loss; the quit popup *does* guard this path, which makes the omission look like an oversight rather than a design choice.

**2. TM-02 / C-01 — Ctrl+S on an untitled buffer quits the whole editor, discarding all work (CRITICAL, ⚡ — Rev. 3 upgrade from HIGH).** `editor_input.c:708-712` prints raw text (`"No specified file"`) into the alternate screen and returns `EVENT_QUIT`. PTY repro (`scripts/repro_tm02_ctrls_untitled.py`): type into a new buffer, press Ctrl+S → editor exits **with code 0** (looks like a clean quit), every unsaved buffer lost. The universal save reflex is the kill switch.

**3. TS-02 — heap use-after-free in the highlighter, triggered by a 3-line Lua file (HIGH, ⚡).** `TS_highlightCurrentFile` holds `&parser->regex_map` (a pointer into `parsers.list`) while an injection match (`cdef(...)` → C parser) triggers `realloc(parsers.list)`, freeing the old array mid-loop; the next `#match?` predicate reads/writes freed memory. **ASAN heap-use-after-free reproduced via a 3-line Lua file** (`scripts/repro_ts02_lua_uaf.py` → `transcripts/ts02_asan_report.txt`: `READ of size 4 ... getRegexForRegexId tree_manager.c:288:34 ... freed by realloc ... tree_manager.c:25:16`); the editor aborts on first render, no tampering or special config needed.

**4. LSP-01 — one malformed packet aborts the editor; orphan responses dispatch an uninitialized context (HIGH, ⚡).** `LSP_getPacketType` ends in `assert(false)` for packets with neither `id` nor `method` → SIGABRT (exit 134) in the default debug/ASAN build; in release the dispatcher proceeds with an uninitialized `LSP_ResponseContext` (garbage `strcmp` → segfault). Proven both directly and via the live pipe path (`scripts/repro_lsp01.c` → `transcripts/lsp01_lsp05_output.txt`).

**5. LSP-03 — formatting response for file A is applied to active file B (HIGH, ⚡).** Response handlers resolve the *target* file by name but apply edits through the *active* file's cursor/history/payload (`editor_lsp.c:19`, `lsp_formatting.c:32-33`). Proven with a real fake LSP server (`scripts/repro_lsp03_wrong_file.py` + `fake_lsp_server.py`): Ctrl+R in `a.py`, instantly switch to `b.py`, server answers a.py's request → **the whole-document edit landed in `b.py`'s buffer** (`transcripts/lsp03_results.json`: `"b_py_content": "EVIL_FORMAT_MARKER\n"`), while a.py's undo history is poisoned. Silent cross-file corruption.

*Reclassified in Rev. 2:* **DM-02** (undo history auto-restores after restart) was originally listed here as HIGH data loss; user review correctly identified persistent undo as an **advertised feature** with a deliberate mtime guard — see §5 row 21 for the full rationale.

*Honourable mentions (all also ⚡-proven):* **CO-05** (now **HIGH** per Rev. 3 — untrusted-repo RCE: first run inside a cloned repo `execvp`s the repo's chosen binary — `"marker_script_executed": true`), **DM-04** (ASAN heap-buffer-overflow WRITE at `file_structure.c:2476`), **DM-07** (literal NUL byte typed through the PTY reaches the saved file: `"disk_content_hex": "58 00 59"`).

---
## 3. Bug Catalog

One entry per defect, ordered by severity, then module (data-management → LSP → tree-sitter/intelligence → terminal → core/io/config). Paths are relative to the repo root. *(Rev. 3: TM-02 → CRITICAL, CO-05 → HIGH, TS-09/TM-11/CO-07 → MEDIUM; entries relocated accordingly.)* "Fix" entries come from the originating module reports.

### CRITICAL

#### DM-01 — Ctrl+W silently destroys edited buffers · CRITICAL · ⚡DYNAMIC-PROVEN
- **Location:** `src/data-management/file_management.c:74-93` (`closeFile`, destroy at `:21-31`); trigger `src/core/editor_input.c:703-706`.
- **What & why:** `closeFile` unconditionally calls `destroyFileContainer`, which frees the buffer **and the entire undo history**. Neither it nor the Ctrl+W handler ever checks `isFileEdited` — no save prompt, no confirmation, no state save. The quit popup *does* gate on `isFileEdited` (`quit_popup.c:53`), so the omission is inconsistent with the app's own convention. The `*file_count == 1` guard only spares the sole remaining buffer.
- **Trigger:** open ≥2 files, type unsaved changes into one, press **Ctrl+W** → buffer gone instantly.
- **Evidence:** `analysis/repro/scripts/repro_dm01_ctrlw.py` (PTY) → `transcripts/dm01_dump_state.json`: `"dump_state_file_count": 1` (was 2), `"disk_a_content": "ALPHA"` (unsaved work never written), `"typed_content_present_anywhere": false`; `transcripts/dm01_screen_after_ctrlw.txt` shows no prompt. Process stayed alive — no quit, no dialog.
- **Impact:** silent, unrecoverable loss of unsaved work with a single keystroke. One of two CRITICALs in the codebase (the other: TM-02 — Rev. 3 upgrade).
- **Fix:** check `isFileEdited` in `closeFile` (or the caller); reuse the quit-popup save/discard pattern, or refuse to close.

#### TM-02 (= C-01) — Ctrl+S on an untitled buffer quits the editor, discarding all unsaved work · CRITICAL · ⚡DYNAMIC-PROVEN · **Rev. 3: upgraded from HIGH** (loses *all* buffers — broader than DM-01 — same silent-data-loss class)
- **Location:** `src/core/editor_input.c:708-712`; exit path `main.c:102-103` (`goto end` → `destroyEditorContext`).
- **What & why:** when `io_file->status == NONE` (untitled buffer), Ctrl+S `printf`s raw text into the alternate screen (corrupting the TUI) and returns `EVENT_QUIT`. No quit popup is shown (that path exists only for Ctrl+Q), so **all** unsaved work — untitled buffers and edited on-disk files alike — is lost, and the process exits 0 (looks like a clean quit).
- **Trigger:** open a new/untitled buffer, type something, press **Ctrl+S** (the universal save reflex).
- **Evidence:** `scripts/repro_tm02_ctrls_untitled.py` (PTY) → `transcripts/tm02_screen_after_ctrls.txt` + `tm02_dump_state.json`: `"process_exited_after_ctrl_s": true`, `"exit_code": 0`, `"buffer_was_edited": true`, `"no_file_ever_written_to_disk": true`, `"No specified file"` on screen.
- **Impact:** total loss of unsaved work on a save keystroke.
- **Fix:** on `NONE` status show a notification/save-as flow; never return `EVENT_QUIT` from a save action.

### HIGH

#### ~~DM-02~~ — Undo history auto-restores after restart · **RECLASSIFIED: WORKS-AS-INTENDED (Rev. 2)**
- **Original claim:** HIGH data loss — Ctrl+Z on a fresh open deletes already-saved content (`state_control.c:333-462`, `loadCurrentStateControl`; mtime gate `:375-378`).
- **Why reclassified:** persistent undo across restarts is an **advertised feature** (README: *"tabs, cursor positions, workspace setup, and even undo/redo history are fully preserved"*), and the implementation is internally consistent and deliberate:
  1. The mtime gate (`state_control.c:375`) is an intentional integrity check — history is restored **only if** the file is unchanged since the save.
  2. `file_management.c:125` syncs `saved_state_id` to the restored frame, so a fresh open is correctly "not edited".
  3. A cross-session Ctrl+Z moves the frame back → `isFileEdited` becomes **true** (`tb_isEdited`, `file_management.c:676`) → the buffer is marked modified and the quit popup warns "Unsaved Changes". The divergence is **signaled, not silent**.
  4. The state file is only ever written **after** a successful `saveFileContainer` (`editor_input.c:726`, `quit_popup.c:54-56`) — persisted history can never diverge from disk content.
  5. Ctrl+Y redo re-applies the action — fully recoverable.
  6. The original repro's "loss on disk" required the script to **force a Ctrl+S after the Ctrl+Z**; "undo, then save" changing the file is what saving means in any editor (Vim's undofile has identical semantics).
- **Residual (design, not defect):** surprising for users of session-scoped undo (VS Code/Sublime start empty on open); the mtime guard has second granularity (external writes within the same second go undetected). Related *real* issues kept separately: **DM-12** (garbage `st_mtime` on `stat()` failure), **DM-05** (unvalidated restored descriptors).
- **Evidence trail:** `scripts/repro_dm02_undo_restart.py` + `transcripts/dm02_results.json` remain valid observations of the feature working as designed.

#### DM-03 — Popup Ctrl+V records the paste twice; one Ctrl+Z deletes the pasted range twice · HIGH · 📖STATIC-PROVEN
- **Location:** `src/data-management/file_management.c:815-829` (`tb_handleKey` Ctrl+V branch; second `saveAction` at `:824-825`) with `file_management.c:418-426` (`insertCharArrayAtCursorWithState`, which *already* records the insertion); coalescing recursion `state_control.c:40-42`.
- **What & why:** the paste helper records an INSERT action, then the caller records an identical one (same descriptors, same timestamp). Undo coalescing collapses same-keystroke actions (<300 ms apart) into one Ctrl+Z that applies *both* reversals: the first deletes the pasted range, the second deletes the same range again — now covering the original text after the paste point.
- **Trigger:** in the search popup (`search_popup.c:150`) or rename/file-action popup (`few_action_popup.c:509`): type `def`, Home, Ctrl+V (clipboard `XY`) → buffer `XYdef`; one Ctrl+Z → buffer `f`. Requires a functioning clipboard backend. The main editor's Ctrl+V (`editor_input.c:688-695`) and bracketed paste are *not* affected.
- **Evidence:** deterministic double-record whenever `getClipboardText` returns `len > 0`; every link quoted in report 02. Note (report 04, A.10): the second `saveAction` passes `onEachStateChange = NULL`, so the tree is edited once — history-only corruption.
- **Impact:** buffer corruption on undo exactly where it matters (rename targets, search queries); undo untrustworthy.
- **Fix:** delete the second `saveAction` at `file_management.c:824-825`.

#### LSP-01 — Malformed/orphan packets: `assert(false)` abort (debug), uninitialized-context UB (release) · HIGH · ⚡DYNAMIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:637-653` (`assert(false)` at `:651`); `src/advanced/lsp/lsp_response_dispatcher.c:18-29` (uninit `LSP_ResponseContext context` at `:21`, `assert(pop_result)` at `:23`, garbage `strcmp` at `:25`).
- **What & why:** a packet with neither `id` nor `method` hits `assert(false)` — SIGABRT in every debug/ASAN build. In release (`NDEBUG`) it routes to `responseDispatcher`, where a duplicate/orphan response makes `LSP_popResponseContext` fail and `context` stays stack garbage: `strcmp` over 4096 uninitialized bytes runs until segfault or misroutes. `LSP_getPacketType` is called on **every** received packet on the live path (`runBackgroundProcess → handleLspServers → LSP_dispatchOnReceive → LSP_readPacketAsJSON`).
- **Trigger:** any misbehaving server emitting `{"jsonrpc":"2.0"}`, a truncated-then-resynced stream, or answering a request id twice (no request timeout exists — see LSP-04, so late duplicates land here).
- **Evidence:** `analysis/repro/c/repro_lsp01.c` (linked against real `lsp_client.o`) → `transcripts/lsp01_lsp05_output.txt`: `lsp_client.c:651: LSP_packetType(...): Assertion 'false' failed. Aborted (EXIT=134)` — reproduced both directly and framed through a real pipe via the live read path.
- **Impact:** one malformed packet deterministically kills the editor (debug) or yields uninitialized-read UB (release).
- **Fix:** return an `LSP_PACKET_UNKNOWN` sentinel instead of `assert(false)` and drop it in `dispatcher()`; zero-init `context` (`= {0}`) and return when `pop_result == false`.

#### LSP-02 — No overall deadline in `LSP_readPacket`: a dribbling server freezes the whole UI · HIGH · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:308-444` (per-read `poll` timeouts reset on every successful read, `:421-440`; first read at `:313` has no poll at all on the init thread).
- **What & why:** the 2 s body-read timeout is per *read*, not cumulative. A server sending `Content-Length: 67108864` (the accepted max) and trickling ≥1 byte every <2 s keeps the main thread inside `LSP_readPacket` for hours — the event loop never reaches `getch` or repaints: **the entire editor is frozen**. Even benignly, a header-then-stall server costs ≈3–4 s of freeze per packet; the init thread's unguarded first read can block forever on a server that never answers `initialize` (its LSP then dies silently — LSP-08).
- **Trigger:** malicious/stuck server, or a genuinely huge diagnostics packet from a slow server on a big file.
- **Evidence:** loop structure quoted in report 03; no cumulative deadline exists anywhere in the read path. (The earlier "blocking reads hang forever" lead was downgraded to this by per-read timeouts — see §5.)
- **Impact:** full UI freeze, unrecoverable without killing the editor; trivially weaponized.
- **Fix:** track an absolute deadline (e.g. start + 10 s) across all phases and abort (marking the server dead) when exceeded; cap `LSP_MAX_PACKET_SIZE` sanely; pre-poll the first read.

#### LSP-03 — Response handlers apply target-file edits through the ACTIVE file's cursor/history → cross-file corruption · HIGH · ⚡DYNAMIC-PROVEN
- **Location:** `src/core/editor_lsp.c:14-23` (payload always points at the active file, cursor at `:19`); `src/advanced/lsp/lsp_response_dispatcher.c:25-31` (target resolved by name); `src/advanced/lsp/lsp-features/lsp_formatting.c:32-33` (three different files mixed in one `applyTextEditsArray` call).
- **What & why:** the dispatcher finds the request's target file, but `data->cursor`/`data->payload_state_change` belong to whatever file is *active* when the response arrives. `applyTextEditsArray` then clamps the target's absolute ranges inside the wrong buffer, records the actions in the *target's* undo history (poisoning it), and fires `didChange` for the wrong URI. Same root cause weakens completion anchoring and goto-choice popups.
- **Trigger:** Ctrl+R (or Ctrl+S with its 200 ms budget) in `a.py`, immediately switch tab to `b.py`; when the response lands the edit lands in `b.py`.
- **Evidence:** `scripts/repro_lsp03_wrong_file.py` + `scripts/fake_lsp_server.py` (real JSON-RPC over stdio) → `transcripts/lsp03_results.json`: `"formatting_requested_uri": [...a.py]` (server log `lsp03_fake_server_log.txt`), `"b_py_content": "EVIL_FORMAT_MARKER\n"`, `"a_py_content": "AAA_LINE\n"` — the a.py edit landed in b.py's buffer; `"active_file_index": 1`.
- **Impact:** silent corruption of the wrong buffer, poisoned undo history, server-side document divergence.
- **Fix:** refuse to apply text edits when `file != activeFile` (or rebuild a ModuleContext bound to `file`); store the cursor descriptor with the request context and validate before applying.

#### LSP-04 — No cancellation/staleness checks: late formatting overwrites typed edits; Ctrl+S saves before formatting lands · HIGH · 📖STATIC-PROVEN
- **Location:** `src/core/editor_input.c:708-729` (Ctrl+S: `askFormatting` + `waitForLspResponse(ctx, 200)` then saves the *unformatted* buffer); `src/core/editor_lsp.c:51-61` (busy-wait gives up; request stays registered); `lsp_formatting.c:11-40, 42-61`; `lsp_client.c:1955-1973`.
- **What & why:** real formatters routinely exceed the 200 ms budget, so the unformatted buffer is saved and stamped; when the full-document edit set lands later it is applied over the (possibly newly typed) text with **no revision/version check anywhere**, silently discarding edits. Ctrl+R is fully async with no de-duplication — repeated presses stack multiple whole-document edit sets. Per-keystroke completions are never cancelled (`$/cancelRequest` never sent), so out-of-order responses repopulate the popup with stale results.
- **Trigger:** Ctrl+S a moderately large file (formatter slower than 200 ms), keep typing while the response is in flight; or mash Ctrl+R.
- **Evidence:** timeout value, apply-on-arrival path, and absence of any staleness check all quoted in report 03; the overwrite needs only a normal edit-during-latency sequence.
- **Impact:** data loss (typed edits overwritten), wrong save state, stale completion popups.
- **Fix:** tag formatting requests with a buffer revision and discard stale responses; on timeout cancel or drop the response context; de-dup pending formatting/completion requests.

#### TS-01 — `included_ranges` never reset on the shared parser → later files of an injected language parse in a stale byte window · HIGH · 📖STATIC-PROVEN
- **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:66-71` (`executeInjectionHighlightQuery` sets ranges on the **cached shared** parser; the only `ts_parser_set_included_ranges` call in `src/`, never reset); consumers `tree_manager.c:243-265` (`parseTree`), `:209-232` (`onStateChangeTS`); vendored `lexer.c:388-400`/`parser.c:2072-2097` verified to retain ranges across parses.
- **What & why:** highlighting an HTML/Markdown/Lua file with injections (e.g. `<script>`, fenced code, `cdef(...)`) leaves the injected language's parser (JS/C/...) with the byte window of *that one file*. The next `.js` file reuses the poisoned parser: the lexer starts at the stale `start_byte`, `internalReaderForTree` reads the new file at the old file's row/column, and the tree covers only the stale window — most of the file unhighlighted or garbage-parsed. If the stale window lies beyond the new file's end, the reader walks past EOF (`assert(line_id.line != NULL)` abort in debug, NULL-deref in release), and `ts_tree_edit` with out-of-range positions is UB; predicate reads at stale points feed DM-04.
- **Trigger:** open an HTML file with `<script>` (or a Markdown file with a code fence, or Lua with `cdef`), then open any file of the injected language.
- **Evidence:** poisoning statically proven (single set site, no reset, lexer retains ranges). Downstream consequences (truncated tree, reader overrun) marked SUSPECT in report 04; verification note: TS-02's proof subsumes the stale-shared-parser mechanism family.
- **Impact:** after one visit, every later file of that language renders with missing/corrupted highlights; possible crash or UB tree edits.
- **Fix:** `ts_parser_set_included_ranges(parser, NULL, 0)` immediately after the injected parse, or give injections a dedicated short-lived parser.

#### TS-02 — Stale `&parser->regex_map` across injection-triggered `parsers.list` realloc → heap use-after-free · HIGH · ⚡DYNAMIC-PROVEN
- **Location:** capture `src/advanced/tree-sitter/tree_sitter_highlighter.c:153` (+ nested `:88-89`); realloc `src/advanced/tree-sitter/tree_manager.c:23-27`; use `tree_query.c:90-98` (`getOrCreateRegex`/`match`) and `tree_manager.c:280-285` (`addRegexPatternToRegexMap` — UAF read **and** write).
- **What & why:** `TS_highlightCurrentFile` captures a pointer *into* the `parsers.list` array and passes `&parser->regex_map` into the match loop. An injection match whose language isn't loaded yet calls `addParserToParserList` → `realloc(list->list)`; when the block moves, the old array (containing the still-held `RegexMap`) is freed. The next match with a `#match?`/`#eq?` predicate evaluates through the stale map: reads `->size`/`->items`, writes `->size++`, `realloc`s via the freed `->items` pointer.
- **Trigger:** open a **3-line Lua file** containing `cdef("int x = 1;")` plus any ALL-CAPS identifier (`#match? @constant "^[A-Z][A-Z_0-9]*$"` at `highlights-lua.scm:143`) in a session where the C parser isn't loaded. No tampering, no special config. (HTML/Markdown injectors don't trigger it — no regex predicates; JS injectors are dead per TS-21.)
- **Evidence:** `scripts/repro_ts02_lua_uaf.py` (PTY, real ASAN build) → `transcripts/ts02_asan_report.txt`: `ERROR: AddressSanitizer: heap-use-after-free ... READ of size 4 ... #0 getRegexForRegexId tree_manager.c:288:34 ... freed by realloc ... #1 addParserToParserList tree_manager.c:25:16 ... #3 executeInjectionHighlightQuery tree_sitter_highlighter.c:60:38`. Editor exited status 1 on first render. (Editor stderr is redirected to `alwide.log` — see CO-20/CO-09.)
- **Impact:** heap corruption/crash during rendering of Lua files with `cdef`; latent for any query set mixing injections and regex predicates.
- **Fix:** re-fetch the container after any call that can load a parser, or make `ParserList` a stable container (pointer array/linked list) so addresses never move.

#### TM-01 — `printToWindow`: `max_line_number == 0` → `INT_MAX` unbounded write; stuck-cursor wrap past window bottom → heap overflow · HIGH · 📖STATIC-PROVEN
- **Location:** `src/terminal/graphics_tools.c:61-112` (`printToWindow`; sentinel at `:66-68`, loop `:76-96`); server-content call sites `src/terminal/windows/pow.c:364` (signature label, `max=0`), `pow.c:374` (docs, `max = height-(cur_y+1)` ≤ 0 when label fills popup), `pow.c:271` (hover, `max=0` when cursor near bottom).
- **What & why:** with the `0 → INT_MAX` sentinel the loop has no bound. `wmove` past the window bottom fails silently (cursor stuck), so subsequent characters are written at the stuck cursor and ncurses auto-wraps through the window's slack rows below the bottom — overflowing the heap buffer allocated for the window. The loop only stops when the *string* ends.
- **Trigger:** an LSP server-controlled signature label longer than the popup (kilobyte labels from generated bindings; cf. LSP-11), or a hover doc printed with the cursor near the screen bottom (hover popups are under-allocated: sized at width ≤10000, then clamped to screen). TM-09 feeds this path with wrong `offset_x`.
- **Evidence:** unbounded loop + failing-`wmove` logic statically proven (ncurses semantics verified against man pages/headers). The exact heap-corruption extent is SUSPECT — recommended verification: ASAN build + mock LSP server returning a ~4 KB signature label on a narrow terminal.
- **Impact:** heap corruption/crash; content crosses the trust boundary (malicious/buggy server), so security-relevant.
- **Fix:** never map `0 → INT_MAX`; require callers to pass the true remaining row count; abort as soon as `wmove` fails; size popups from content measured at the *final* clamped width.

#### CO-05 — Debug builds auto-load CWD `./assets` → untrusted-repo RCE via `languages-features.json` · HIGH (security) · ⚡DYNAMIC-PROVEN · **Rev. 3: upgraded from MEDIUM** (proven default-build repo RCE, two-command trigger; debug gate is not a control since `make` defaults to debug)
- **Location:** `src/config/config.c:79-87` (CWD assets, `_SHOW_ERROR`-only), `:52`+`:75` (`ALWIDE_ASSETS_PATH` read only inside the first-run branch); exec chain `src/config/language_feature.c:200-232` → `src/advanced/lsp/lsp_handler.c:135-148` (auto-spawn) → `src/advanced/lsp/lsp_client.c:53,145` (`whereis` + `fork` + `execvp`).
- **What & why:** the **default** build (`make`) generates `~/.config/alwide/config` on first run only. If that first run happens inside a freshly cloned untrusted repo shipping `assets/languages-features.json`, the config pins `default_path` to the repo's assets; opening any file of that language then `execvp`s the repo's chosen binary with the repo's chosen arguments at user privilege — `git clone evil && cd evil && al .`. The code comment acknowledges the risk but gates it on debug — while debug is the documented default workflow (README). Second independent defect: the README claims `ALWIDE_ASSETS_PATH` has top precedence, but the env var is consulted **only while generating the config**; later runs silently use the baked path.
- **Trigger:** first run of a default build inside a cloned repo with assets; or any later run relying on `ALWIDE_ASSETS_PATH`.
- **Evidence:** `scripts/repro_co05_cwd_assets.py` (scratch dir mimicking `git clone evil && cd evil && al .`, clean HOME, no `--no-lsp`) → `transcripts/co05_generated_config.txt`: `"marker_script_executed": true` (payload wrote `pwned.txt`), config pinned to the CWD assets.
- **Impact:** code execution from a cloned repo in the default configuration; broken documented asset-override behavior.
- **Fix:** always re-check `ALWIDE_ASSETS_PATH` (env overrides persisted `default_path`); gate CWD-assets behind an explicit opt-in flag (e.g. `--dev-assets`) instead of build mode.

### MEDIUM

#### DM-04 — `readNBytesCharAtCursor` writes up to 3 bytes past the requested length; callers allocate exactly `length+1` · MEDIUM (memory safety) · ⚡DYNAMIC-PROVEN
- **Location:** `src/data-management/file_structure.c:2437-2487` (per-char bound check `:2468`, multi-byte write `:2475-2478`), via `readNBytesAtPosition` (`:2489-2518`). Exact-size callers: `tree_query.c:277/:281` and `:288/:292` (VLAs `content[content_length+1]`, `#eq?`/`#match?` predicates), `tree_query.c:225 → tree_manager.c:313-319` (injection lang capture), `tree_manager.c:305/:317` (heap `malloc(content_length+1)`).
- **What & why:** the bound is checked per *character*, but each iteration can emit up to 4 bytes: entering the inner loop with `buff_length == length-1` on a 4-byte char writes `dest[length-1 .. length+2]` — 2 bytes past the callers' exact-size buffers. Needs a tree/buffer desync so node byte ranges end mid-character; report 04's verdict: **REACHABLE** — primary vector = invalid UTF-8 fed by DM-06/DM-07 (tree-sitter decodes each invalid byte as 1 byte, the editor stores phantom/mis-grouped `Char_U8`s claiming more → node columns fall mid-element); secondary vectors TS-05 (char/byte drift) and TS-01 (stale window). The "fast edits" desync theory was REJECTED (edits are synchronous; reparse precedes render).
- **Trigger:** paste invalid UTF-8 (e.g. raw `\xf7\xbf\xbf\xbf`) into a Python/JavaScript file whose language query uses `#eq?`/`#match?` (12 of 22 bundled queries qualify), keep a matching token in the viewport → ASAN abort in debug, silent stack corruption in release.
- **Evidence:** `analysis/repro/c/repro_dm04.c` (real `file_structure.o`, ASAN) → `transcripts/dm04_asan_output.txt`: `ERROR: AddressSanitizer: heap-buffer-overflow ... WRITE of size 1 ... #0 readNBytesCharAtCursor src/data-management/file_structure.c:2476:29 ... 0 bytes after 6-byte region`. Caveat: proven at the read-path level with a mid-character-ending read length; the tree-desync precondition was not reproduced end-to-end.
- **Impact:** 2–3-byte stack/heap overflow (VLA smash / heap metadata corruption) when triggered.
- **Fix:** stop the inner loop when `buff_length + utf8_size(...) > length`, or have callers allocate `length + 4`.

#### DM-05 — Restored undo history accepts unvalidated row/column descriptors; first Ctrl+Z crashes or corrupts · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/data-management/state_control.c:398-449` (`fscanf` descriptor parsing, no validation) consumed at `state_control.c:112-113/:131-132/:141-144` (`doReverseAction`) → `file_structure.c:402-423` (`moduloLineIdentifierR`; asserts `:406/:413`, NULL walk in release `:414`).
- **What & why:** the loader validates payload *lengths* (16 MiB cap, clean discard on corruption) but never the row/column *values*. `tryToReachAbsRow` clamps rows, but `moduloLineIdentifierR` trusts columns: an out-of-range column walks off the line chain — `assert(line->next != NULL)` aborts debug/ASAN, release derefs NULL (segfault); in-range-but-wrong columns silently misapply the edit. Aggravator: the state file authenticates only by filename hash + mtime (no path/content hash), so a hash collision + `touch -r` applies one file's history to another.
- **Trigger:** edit + Ctrl+S to create the state file; tamper it (keep the mtime line) setting some action's `column` to e.g. `999999`; reopen; Ctrl+Z.
- **Evidence:** no runtime validation exists anywhere between `fscanf` and `moduloLineIdentifierR` (report 02 quotes the full chain).
- **Impact:** local crash on open+undo or silent corruption from a tampered/corrupted state file.
- **Fix:** validate descriptors against live buffer bounds at load; drop the whole history on any invalid descriptor; store/verify the absolute path (or content hash) in the state file.

#### DM-06 — Unvalidated UTF-8 readers: malformed clipboard bytes enter the buffer as phantom multibyte characters · MEDIUM · ⚡DYNAMIC-PROVEN
- **Location:** `src/data-management/utf_8_extractor.c:19-36/:38-53/:55-70` (three readers that consume `utf8_size()` bytes without checking continuation bytes); live trigger `src/utils/clipboard_manager.c:313-314`. Contrast the validating `readChar_U8FromUntrustedArray` (`:99-147`, used safely by file loading `io_manager.c:164`). The two `FILE*` variants currently have no callers (latent).
- **What & why:** the fd variant swallows following bytes as "continuations" — `0xC3` + `0x61` becomes one 2-byte "character" with a garbage codepoint — inflating `byte_count` caches, misplacing downstream columns, and breaking the save/load round-trip (reload maps the bytes to `?`). It also feeds DM-04's desync precondition and pairs with DM-17 (misclassified lead bytes).
- **Trigger:** Ctrl+V with a clipboard containing invalid UTF-8 (Latin-1 `caf\xe9`, lone continuation byte `0x80`) — external tools produce these routinely for non-UTF-8 locales.
- **Evidence:** `repro_dm04 dm06` → `transcripts/dm04_asan_output.txt`: `[DM-06] returned Char_U8: c3 61 00 00 (utf8_size=2) ... CONFIRMED: invalid continuation 'a' accepted as 2-byte phantom char`, while the validating variant returns `3f` (`?`) for the same input.
- **Impact:** silent buffer corruption, wrong LSP/tree-sitter columns, broken round-trip; feeder for DM-04.
- **Fix:** route all three readers through `readChar_U8FromUntrustedArray`, or delete the unused variants and validate continuation bytes in the fd variant.

#### DM-07 — `unicode_to_utf8` returns NUL for codepoints > 0x10FFFF and encodes surrogates; `manualUtf8Decode` has no ceiling · MEDIUM · ⚡DYNAMIC-PROVEN
- **Location:** `src/data-management/encoding/utf8.c:3-25` (fall-through `:24` returns all-zero `Char_U8` == NUL; `:13` includes surrogates); decoder `src/core/editor_input.c:307-340` (`(first & 0xF8) == 0xF0` matches leads `0xF0-0xF7` → `0x1FFFFF`); insertion `editor_input.c:433-458` (filters only `<32`/`127`).
- **What & why:** raw bytes `F7 BF BF BF` decode to `0x1FFFFF` (no ceiling), `unicode_to_utf8` falls through and returns NUL, and `insertCharInLineC` inserts a literal NUL byte. Surrogate leads (`ED A0 80`) pass and are encoded as WTF-8. The NUL then: truncates `strlen`-based tooling (a delete-action dump containing it can record as `ACTION_NONE` → unundoable), is written to disk on save, and is *skipped* on load (`io_manager.c:136/:157-160`) → buffer/file divergence and parser desync (DM-04 feeder).
- **Trigger:** any terminal/PTY feeding the raw bytes (`printf '\xf7\xbf\xbf\xbf' > /dev/tty`, scripted PTY, hostile ssh session).
- **Evidence:** unit: `repro_dm04 dm07` → `unicode_to_utf8(0x1FFFFF)` = `00 00 00 00`, surrogate `0xD800` → WTF-8 `ed a0 80 00`. End-to-end PTY: `scripts/repro_dm07_nul_pty.py` → `transcripts/dm07_pty_results.json`: `"disk_content_hex": "58 00 59"` — X\<NUL\>Y saved to disk.
- **Impact:** buffer/file corruption with embedded NULs, unundoable edits, downstream parser desync.
- **Fix:** reject `c > 0x10FFFF` and surrogates in `unicode_to_utf8`; ceiling `manualUtf8Decode` at `0x10FFFF` and reject surrogate/overlong forms.

#### DM-10 — `deleteFilePart` root branch zeroes `element_number` before the destroy loop → leak + stale caches + abnormal empty root · MEDIUM · 📖STATIC-PROVEN (follow-on crash ❓SUSPECT)
- **Location:** `src/data-management/file_structure.c:1628-1639` (root branch: `element_number = 0` at `:1631` **before** the loop at `:1634` re-reads it → 0 iterations; `free(lines)` at `:1637` frees slots, not contents); live caller `bulkDelete` `file_structure.c:2116-2117`.
- **What & why:** every `LineNode` chain's `ch` arrays and non-fixed segments leak; `lines_byte_count[]` is left stale (contrast `initEmptyFileNode` `:822-834`); `checkByteCountIntegrity` bounds sums by `element_number`, so the drift passes the render-time assert (`editor_render.c:28`) silently. Reachability (correcting an earlier "unreachable" note): for a ≥202-line file, a selection from (1,0) down to row ≥202 + Delete/Ctrl+X gives `length ≥ 200 == element_number` → root branch executes.
- **Trigger:** open a ≥202-line file; cursor at line 1 col 0; extend selection to line 202+; Delete or Ctrl+X.
- **Evidence:** STATIC-PROVEN for leak + stale cache + persistent empty root node (`lines == NULL`, `element_number == 0`). Follow-on NULL-deref SUSPECT: row references landing on the empty root reach `getLineForFileIdentifier` (`:1377-1384`), whose `relative_row == 0` branch derefs `file->prev->lines` (NULL; hazard acknowledged by a commented-out assert). Verify: ASAN build, perform trigger, then Ctrl+Home/arrow navigation/typing.
- **Impact:** per-occurrence leak (~200 lines of char arrays), silent byte-cache drift, out-of-invariant empty root node with plausible NULL-deref. The drift is also a TS-15 (`getLineString`) heap-overflow feeder.
- **Fix:** destroy lines *before* zeroing `element_number`; zero `lines_byte_count[]` (reuse `initEmptyFileNode` semantics minus prev/next reset).

#### LSP-05 — Packet-stream desynchronization: header parse consumes bytes then abandons the stream · MEDIUM · ⚡DYNAMIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:308-413` (first read `:313`; rejection paths `:324` and `:364-366` return NULL after consuming bytes; `{`-scan limit `:393-413`).
- **What & why:** every failure path returns NULL *after* consuming ≥1 stream byte, so the stream position is lost: short first reads cascade into total packet loss; header order (`Content-Type` first) or a UTF-8 BOM fails the hard-assumed first-15-bytes `strcmp`; a rejected `Content-Length` (0 or >64 MiB) leaves the body unconsumed so the connection is **permanently** broken (all subsequent LSP silently no-ops — no restart path, LSP-08). The body read itself handles short reads correctly; only the header path is fragile.
- **Trigger:** multi-`write()` server, Eclipse JDT LS-style header order, BOM, or a zero/oversized length.
- **Evidence:** `repro_lsp01 desync` → `transcripts/lsp01_lsp05_output.txt`: stream `GARBAGE\r\n\r\n` + a perfectly valid packet → `Error with lsp read : expected 'Content-Length:' but got ...` three times in a row; the valid packet was never parsed.
- **Impact:** cascading packet loss, permanently dead LSP connection, lost responses (context leaks, LSP-15), stale diagnostics/completions.
- **Fix:** buffer headers line-by-line until `\r\n\r\n` (tolerate order + extra headers), retry short reads, and on rejection drain exactly `content_length` body bytes (or mark the server dead and restart).

#### LSP-06 — Unbounded recursion on `window/logMessage` → stack overflow; server requests during init dropped · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:462-478` (recursion at `:473` — one stack frame per log message); init loop `:904-920` (deletes server-originated requests without answering at `:918-919`).
- **What & why:** a server streaming `window/logMessage` recurses without a depth counter: on the init thread (~10⁵ messages at 8 MB stack ÷ ~64 B/frame) → SIGSEGV kills the whole editor; on the main loop, depth grows while the pipe stays non-empty. Separately, a server sending `window/workDoneProgress/create`/`client/registerCapability` *during* `initialize` and awaiting a response stalls → `is_dead` → that language's LSP is gone for the session.
- **Trigger:** chatty/logging server; malicious server can weaponize the recursion.
- **Evidence:** recursion has no depth counter; init loop provably never responds to requests (report 03).
- **Impact:** crash (malicious server kills the editor) / LSP permanently disabled (protocol stall).
- **Fix:** replace recursion with a `while` loop; answer server requests during init (or at least respond null/error).

#### LSP-07 — Unbounded pending queue + full-text `didChange` per keystroke while initializing → OOM/flood · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:594-615` (queue: no cap, no coalescing, unchecked malloc); `src/advanced/lsp/lsp_emitter.c:44-51` (before `is_init_done`, every change embeds the **entire** file text).
- **What & why:** opening a 5 MB file whose server takes minutes to initialize (rust-analyzer/jdtls cold cache) produces a `didChange` carrying the whole buffer per keystroke → ~5 MB/keystroke growth → OOM in under a minute; when init completes, the flush loop (`lsp_client.c:955-986`) writes everything back-to-back, flooding the server with stale full-document snapshots (CPU meltdown). Response contexts for queued requests also stay registered.
- **Trigger:** open a big file while the language server warms up.
- **Evidence:** queue has no bound; full-dump branch triggers on `!is_init_done` (report 03).
- **Impact:** memory exhaustion/hang; degrades every slow-init + big-file session.
- **Fix:** coalesce pending `didChange`s per URI (keep only the latest), cap queue length, and/or skip change notifications until `initialized`.

#### LSP-08 — Server crash is terminal for the session: no restart, zombies, leaked contexts · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_handler.c:125-151` (dead cells returned forever; only NEW languages spawn); `src/advanced/lsp/lsp_client.c:194-203` (`markServerDead`: frees pending packets but never clears `response_contexts`, never `waitpid`s; reaping exists only in `LSP_closeLSPServer:213`).
- **What & why:** an OOM-killed or crashing server (common with rust-analyzer on huge workspaces) becomes a zombie, leaks hover/goto payloads, and every LSP feature for that language silently no-ops (`LSP_isServerReady` false) for the rest of the session — no user notification, no respawn.
- **Trigger:** any LSP server crash during a session.
- **Evidence:** control flow quoted in report 03.
- **Impact:** LSP silently dead after one crash; zombie accumulation; small payload leaks.
- **Fix:** on `is_dead`, notify + attempt respawn (`LSP_resetServerStruct` + `loadNewLSPServer`); clear response contexts in `markServerDead`; `waitpid` on death (or SIGCHLD reaper).

#### ~~LSP-09~~ — No workspace confinement: malicious server can open + modify ANY absolute file · ~~MEDIUM (security)~~ · **RECLASSIFIED: WORKS-AS-INTENDED (Rev. 5)**

> **Reclassification note (Rev. 5, user ruling 2026-12-09):** the editor intentionally trusts
> its LSP servers; apply-edit/goto targeting any absolute path is intended behavior, not a
> defect. The batch-A confinement fix (`a2caca2`) was reverted by `c501c18` on `fix/lsp-stack`
> (fix + regression test removed; LSP-13 and all sibling fixes preserved byte-exact). Entry
> kept in the catalog as a record.
- **Location:** `src/advanced/lsp/lsp-features/lsp_tools.c:179-203` (`applyWorkspaceEditToFiles` unopened-target branch: `openNewFile` at `:187` on ANY absolute regular file, edits applied `:197`); `lsp_goto.c:12-35` (`jumpToLocation`); URI decoding `tools.c:462-510` (rejects NUL/non-`file://`, but permits `..` and any absolute path; `realpath` follows symlinks).
- **What & why:** the only validations are `file_name[0] == '/'` and `S_ISREG`. A compromised server (servers are downloaded per `languages-features.json` — supply chain) can send `workspace/applyEdit` targeting `~/.ssh/id_rsa` or `~/.bashrc`: the file opens without focus theft and is modified **in memory**; a later Ctrl+S persists it. Goto likewise opens anything.
- **Trigger:** malicious/compromised LSP server response.
- **Evidence:** code quoted in report 03.
- **Impact:** arbitrary file disclosure (secrets rendered in the editor) and in-memory modification of arbitrary files, persistable.
- **Fix:** confine apply-edit/goto targets to the workspace root (prefix check after `realpath`), require explicit confirmation outside it, refuse symlink escapes.

#### LSP-10 — `strdup(NULL)` crash: text edits without `newText` · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:1158-1163` (`strdup(new_text)` at `:1161`), `:1177-1180` (`cJSON_GetStringValue` returns NULL when `newText` missing).
- **What & why:** glibc `strdup(NULL)` dereferences the pointer → SIGSEGV. Reachable from four request types: completion items (`:1664`, additionalTextEdits `:1672`), formatting (`lsp_formatting.c:29`), workspace/code-action edits (`:1194`, `:1240`). (The missing-`range` variant degrades to NaN→clamp; `newText` has no such path.)
- **Trigger:** any server response carrying a `TextEdit`/`textEdit` without `newText` (malformed server; happens in the wild with `{"range":…}` placeholders).
- **Evidence:** statically proven; universally crashes.
- **Impact:** one packet kills the editor.
- **Fix:** `if (!new_text) new_text = "";` (or skip the edit); validate `range` presence too.

#### LSP-11 — Unterminated fixed-size buffers from oversized server strings (signature labels/docs) · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:1809, 1814, 1817, 1834, 1853, 1856` (`strncpy(dst, src, MESSAGE_LENGTH-1)` = 4091 with no NUL guarantee; buffers are exactly `char[4092]`).
- **What & why:** with `strlen(src) ≥ 4091` the buffer is left non-terminated and `dst[4091]` uninitialized; consumers run unbounded scans — `strlen(sig->label)` (`lsp_signature_help.c:38`), `strchr` (`:67`), `countStringFrame`, popup printing (`pow.c:370-375`) — reading past the struct into adjacent heap: information leak into the popup or segfault. Same pattern for parameter labels and docs. (`snprintf`-based parsers elsewhere are correctly bounded.)
- **Trigger:** server emitting ≥4 KB signature labels — trivial for a malicious one (cf. TM-01).
- **Evidence:** statically proven (code quoted).
- **Impact:** crash / heap info leak via malformed server response.
- **Fix:** `snprintf(dst, sizeof(dst), "%s", src)` everywhere, or `strncpy` + explicit `dst[sizeof-1] = '\0'`.

#### LSP-12 — Completion `detail` parsed from the wrong JSON object; label-less items abort debug builds · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/lsp/lsp_client.c:1605-1620` (second block re-queries `labelDetails`/NULL at `:1618` instead of the item root `json`), `:1602` (`assert(cJSON_GetObjectItem(json, "label") != NULL)`).
- **What & why:** any completion response using the (far more common) top-level `detail` field — gopls, rust-analyzer, pyright — never shows details, because the code re-queries the `labelDetails` sub-object (double-copying) or NULL. Label-less items abort debug/ASAN builds (release prints `(null)`). Minor: `description` (`char[4092]`) copied with `METHOD_MAX_LENGTH` (200) at `:1613` — gratuitous truncation.
- **Trigger:** any completion popup from a mainstream server.
- **Evidence:** statically proven.
- **Impact:** wrong UI (missing detail text); debug-build abort on malformed items.
- **Fix:** `cJSON_GetObjectItem(json, "detail")` at `:1618`; replace the label assert with default/skip; use `sizeof(item->description)`.

#### ~~TS-03~~ — Highlight off-by-one: first char of every token unhighlighted, char after token styled · ~~MEDIUM~~ · **RECLASSIFIED: REFUTED — catalog misread (Rev. 6)**

> **Reclassification note (Rev. 6, 2026-12-10, adversarial re-verification):** the catalog
> entry misread the index representation — the editor's columns are **1-based** (column 0 is
> virtual), so `moveRight(begin)` + the raw `byteCursorToCursor(end)` yield exactly the correct
> inclusive range. Live verification: `def` → fg26×3, `foo` → fg20×3, char-after-token renders
> DEFAULT — no shift anywhere. No code defect; no fix applied. Evidence:
> `fixlog/ANALYSIS-batchD-reverification.md` (t03 transcript). The original analysis below is
> kept as a record of the misread.

- **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:45-51` (`moveRight(begin)` at `:48`; exclusive end kept inclusive at `:49`); inclusive semantics `src/terminal/highlight.c:41-42` (`tphd_isCursorIn`) and `:231` (insert loop); same pattern in `src/advanced/lsp/lsp_highlighter.c:20-22/:36-38` (diagnostics + hover).
- **What & why:** a token spanning char columns `[S, E-1]` (tree-sitter end exclusive) produces the descriptor `[S+1, E]` inclusive; the renderer looks up descriptors per character with no compensation (`edw.c:157-169`). On `foo bar`: `f` default, `oo` colored, the space after colored, `b` default, `ar` colored. Deterministic on every token, every frame; also shifts LSP diagnostic underlines and hover ranges by one char.
- **Trigger:** any file with syntax highlighting enabled.
- **Evidence:** all links verified in report 04.
- **Impact:** visually broken highlighting everywhere.
- **Fix:** `begin = byteCursorToCursor(start_point)` (drop `moveRight`) and `end = moveLeft(...end_point)`, or convert descriptors to half-open consistently.

#### ~~TS-05~~ — Edit descriptors use CHAR columns where tree-sitter expects BYTE columns → tree drift on non-ASCII · ~~MEDIUM~~ · **RECLASSIFIED: REFUTED — no observed drift (Rev. 6)**

> **Reclassification note (Rev. 6, 2026-12-10, adversarial re-verification):** the claimed
> char/byte drift never manifests: `has_changes` invalidation (vendored `subtree.c:723`)
> forces re-lexing and the tree **self-heals**. C probe: 7/7 wrong-delta scenarios → trees
> byte-identical to ground truth (S0 control drifts → probe is sensitive). PTY end-to-end:
> typed cells on non-ASCII lines keep correct color across repeated edits. User report from
> the implementation phase ("it was working") corroborated. No fix; a defensive char→byte
> conversion is NOT applied (no observed impact — dead code otherwise). Evidence:
> `fixlog/ANALYSIS-batchD-reverification.md` (t05/t05_pty transcripts, t05_drift.c). The
> original analysis below is kept as a record.

- **Location:** `src/data-management/state_control.c:606-681` (`actionToChangeDescriptor`: char columns at `:616/:624`, `countStringFrame` char counting at `:642/:645`), applied at `src/advanced/tree-sitter/tree_manager.c:209-232` (`onStateChangeTS` → `ts_tree_edit`). Byte-column consumer: vendored `lexer.c:210` (`extent.column += lookahead_size`).
- **What & why:** `TSPoint.column` is byte-based, but the edit points are built from char columns (`cursor_to_desc` absolute_column = element count; `countStringFrame` counts chars). On any line with non-ASCII chars before the edit point, the tree's point extents drift: (1) highlight misalignment on edited non-ASCII lines; (2) incremental reparse decides reuse on drifted extents; (3) predicate navigation toward a drifted byte column lands **mid-character** → DM-04 overflow precondition. The buffer itself stays authoritative (byte fields correct), so no direct corruption from the edit. `DELETE_ONE` is safe (single-byte chars only). **Cross-ref:** this is feeder #1 for DM-04's desync (linked, distinct defect).
- **Trigger:** type anywhere on a line containing multi-byte characters (e.g. after `# café — note`); drift grows with multi-byte chars left of each edit.
- **Evidence:** char-column producers and byte-column consumer verified in report 04; DM-04 linkage marked SUSPECT there, and DM-04's read-path overflow is now independently ⚡-proven.
- **Impact:** progressively corrupted syntax trees/highlights on edited non-ASCII lines; feeds DM-04.
- **Fix:** convert char→byte column when building `TSInputEdit` points (walk the line accumulating `utf8_size`), in both branches.

#### TS-06 — Missing query file → `ts_query_new(NULL, garbage)` NULL-deref crash · MEDIUM · 📖STATIC-PROVEN

> **Re-verification (Rev. 6, 2026-12-10): PARTIAL** — mechanism confirmed (uninitialized
> `length` + no NULL guard before `ts_query_new`), but **no crash in 4/4 runs**: the garbage
> is deterministically 0 → a **silent empty query** (highlighting silently lost, no notify).
> The instant-SEGV claim is latent (other builds/stack states). The notify path
> (`tree_manager.c` graceful-failure branch) fires for query PARSE errors — proven live by
> the TS-22 go-asset failure — but NOT for a missing file. **User-approved scope:** NULL
> guard + `length = 0` init + user notification on missing/unusable query.

- **Location:** `src/advanced/tree-sitter/tree_manager.c:60-67` (`loadQueries`: uninitialized `long length` at `:62`, `source = loadFullFile(path, &length)` at `:63`, passed straight to `ts_query_new` at `:64`); `src/utils/tools.c:211-238` (`loadFullFile` returns NULL **without setting `*length`** on every failure path); vendored `query.c:2979-3014` (validates only the language, then parses the source).
- **What & why:** if `assets/queries/highlights-<lang>.scm` is missing/unreadable while the theme loads fine, `ts_query_new` dereferences NULL with a garbage length → segfault. The graceful-failure path (`tree_manager.c:179-185`) is never reached because the crash happens inside `ts_query_new`.
- **Trigger:** user edited/removed a query asset, or config `default_path` points at a tree with `theme/` but no `queries/`; open any file of that language (or trigger an injection into it).
- **Evidence:** all links verified in report 04.
- **Impact:** hard crash on file open with a missing query asset.
- **Fix:** `if (source == NULL) return NULL;` before `ts_query_new`; init `length = 0`.

#### TS-07 — `color_n`/`color_hover_n` stack garbage on <256-color terminals → style leak · MEDIUM · 📖STATIC-PROVEN

> **Re-verification (Rev. 6, 2026-12-10): CONFIRMED, symptom corrected** — on TERM=linux the
> result is **ZERO theme colors** (uniform default), not attribute bleed: every theme pair is
> unregistered on the <256 path, so every `wattr_set` fails and ncurses keeps the default.
> Impact stands; **user-approved fix:** initialize `color_n`/`color_hover_n` to the default pair.

- **Location:** `src/advanced/theme.c:9-32` (`getThemeFromFile` never sets them; `fscanf` fills colors+attr only); `src/terminal/highlight.c:416-443` (`initColorsForTheme` assigns only under `COLORS >= 256`); consumed `tree_sitter_highlighter.c:32` → `edw.c:177` (`wattr_set`).
- **What & why:** on terminals reporting `COLORS < 256` (or builds without `AL_HAS_EXTENDED_NCURSES_COLORS`), the pair numbers stay stack garbage; `wattr_set` fails and ncurses keeps the last-set pair → every highlighted token renders with the **previous** character's attributes (colors bleed).
- **Trigger:** `TERM=linux` or any <256-color terminal; open any source file.
- **Evidence:** fields never written on the <256 path; consumer verified (report 04).
- **Impact:** unreadable highlighting on 8/16-color terminals.
- **Fix:** initialize `color_n = color_hover_n = DEFAULT_COLOR_PAIR` in `getThemeFromFile`/`initHighlightThemeList`.

#### TS-08 — `initColorsForTheme` ignores `can_change_color()`; color indices exhaust after ~8 languages · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/highlight.c:416-431` (no `can_change_color()` guard — contrast `term_handler.c:66-75` which has it for UI colors; no bound checks); globals `src/main.c:22-23` (`color_pair = 6`, `color_index = 20`); 14 theme groups × 22 languages in `assets/`.
- **What & why:** (1) on terminals advertising 256 colors but without `oc` capability, every `init_color` fails → all theme pairs reference undefined colors → no syntax colors at all; (2) each language theme consumes 2×14 = 28 indices: after 8 languages `color_index = 244`, the 9th needs 272 > 255 → every subsequently opened language is uncolored. Hover pairs (`color_pair + 1000`) additionally assume `COLOR_PAIRS > ~1020` (SUSPECT, terminal-dependent).
- **Trigger:** `TERM` with 256 colors but no `oc`; or open 9+ distinct language files in one session.
- **Evidence:** missing guard + index arithmetic verified against `main.c:23` and 14 theme groups.
- **Impact:** loss of syntax coloring on affected terminals / after moderate multilingual use.
- **Fix:** guard with `can_change_color()` and fall back to the fixed palette; reuse/clip indices; bound-check against `COLORS`/`COLOR_PAIRS`.

#### TS-09 — `getAttrForTheme` calls `exit(0)` on an unknown theme attribute character · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/theme.c:48-86` (`:82-84`; attrs >10 chars silently truncated at `:51`).
- **What & why:** the theme file is user-editable (`loadNewParser` tells users so); one typo'd attribute char kills the editor instantly with `exit(0)` — looking like a clean exit, with unsaved work in other buffers lost. A user-editable input surface must never be fatal. *Rev. 3: upgraded LOW→MEDIUM.*
- **Trigger:** typo one attribute character in a theme file → editor exits instantly (exit 0, looks clean); other buffers' unsaved work lost.
- **Fix:** warn and skip (continue), or fail the theme load gracefully.

#### TS-21 — Valueless `#set!` rejects the whole match → JS tagged-template injection dead; `#offset!` unsupported + stderr spam · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/advanced/tree-sitter/tree_query.c:162-178` (`#set!` handling: second `peekType` at `:172-174` returns false for valueless properties), `:124-182` (unsupported `#offset!` → `fprintf(stderr, ...)` + false at `:180`); bundled patterns `assets/queries/highlights-javascript.scm:208-216` (tagged templates, `#set! injection.combined`) and `:231-235` (hbs, `#offset!`); vendored bare-symbol parsing `query.c:2334-2347`.
- **What & why:** tree-sitter parses bare symbols like `injection.combined` as String steps, so `(#set! injection.combined)` yields `[set!, injection.combined, Done]` — the interpreter's second value check sees `Done` and rejects the **entire match**. Consequences: JS tagged-template injection silently non-functional; the hbs pattern dies plus one stderr line per match per render frame; `injection.combined`/`include-children` semantics are unimplemented anyway. Valueful injections (html/markdown/lua) work correctly.
- **Trigger:** open a `.js` file containing `` html`<b>${x}</b>` `` (no HTML highlighting inside); or `` hbs`<App/>` `` (stderr spam every frame).
- **Evidence:** predicate-stream layout verified against the vendored parser; rejection path line-by-line. (This also explains why TS-02's bundled trigger is Lua `cdef`, not JS.)
- **Impact:** bundled injection features silently dead; stderr I/O every frame for affected files.
- **Fix:** treat valueless `#set! name` as a boolean property (consume + store + return true); implement or drop `#offset!`; implement combined/include-children if wanted.

#### TM-03 — Keystroke silently dropped when a background LSP response sets `refresh_local_vars` · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/main.c:87-93` (drop point: `continue` with a comment admitting the drop); `src/core/editor_lsp.c:25-38`; `src/advanced/lsp/lsp-features/lsp_goto.c:103-104` + `:23-25`; `src/data-management/file_management.c:41` (flag set **before** the already-open check) + `:191`.
- **What & why:** `readNextInput` reads key `K`; `runBackgroundProcess` dispatches pending LSP responses synchronously; a goto response with one location → `jumpToLocation` → `openNewFile` sets `refresh_local_vars` (even when the file is already open); back in main, `continue` discards `K` — never re-queued (`peek_c` not set) → the keystroke is silently eaten. (Arch-pass lead #1 CONFIRMED; notification expiry does *not* trigger it — only file-opening dispatch paths do.)
- **Trigger:** open `a.py` referencing a symbol in `b.py`, press goto (Ctrl+]/F12-style) and type rapidly — characters typed while the response lands disappear.
- **Evidence:** complete chain verified end-to-end in report 05.
- **Impact:** silent keystroke loss during LSP response windows (heavy goto/refactor users).
- **Fix:** re-queue the key (`ctx.peek_c = key; continue;`) or dispatch the key first; optionally don't set the flag for already-open files.

#### TM-04 — Folder delete/rename in explorer doesn't sync buffers → Ctrl+S resurrects deleted files · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/windows/popups/few_action_popup.c:556-598` (`execute_delete_action`: directory branch has no buffer sync; `syncFileDeleted` only for single files at `:590`), `:357-408` (rename flow: `syncFileRenamed` files-only), `:67-83` (`syncFileDeleted` matches by *exact* `path_abs`).
- **What & why:** deleting/reloading a folder rebuilds the explorer tree from disk, but open `FileContainer`s for files inside it survive with stale `path_abs`. A later save writes the old path, recreating the deleted file (ghost) or forking it from the rename.
- **Trigger:** open `a.py` inside `f/`; delete `f/` via the explorer context popup; press Ctrl+S → `f/a.py` recreated.
- **Evidence:** statically proven (report 05).
- **Impact:** deleted files resurrect on save; renamed files fork; integrity confusion.
- **Fix:** on directory delete/rename, iterate `ctx->files` and close/sync every buffer whose `path_abs` shares the affected prefix.

#### TM-05 — Quit popup "Save and quit" skips untitled buffers and ignores save failures · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/windows/popups/quit_popup.c:49-63` (`isFileEdited(fc) && fc->io_file.status != NONE` filter; `saveFileContainer` return ignored; `force_quit = true` regardless).
- **What & why:** (a) an edited **untitled** buffer fails the `status != NONE` filter → discarded after the user explicitly chose "Save and quit"; (b) a save that fails (read-only fs, ENOSPC, permissions) is ignored and the app quits anyway.
- **Trigger:** have an edited untitled buffer (or an unsaveable file), choose "Save and quit".
- **Evidence:** statically proven; `saveFileContainer`'s status is checked elsewhere (`editor_input.c:717`), showing the convention.
- **Impact:** silent loss of unsaved work against the user's explicit save intent.
- **Fix:** check the return value, abort quit + notify on failure; for untitled edited buffers, prompt save-as or refuse.

#### TM-06 — Invisible strong-focus popup swallows all keyboard input when `newwin` fails · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/windows/tpw.c:6-44` (`gui_createToplevelPopup` registers the popup with `visible && strong_focus` even when `newwin` returns NULL on negative y/x); `src/terminal/click_handler.c:575-609` (`dispatchInputToTPW` routes every non-mouse key to the first visible popup regardless of window existence; consumed at `:605-607`); triggers `language_popup.c:189-195` (`popup_y = LINES-1-24` → negative when `LINES < 25`; `popup_x = COLS-25`), `few_action_popup.c:296-304`.
- **What & why:** on small terminals (split windows), the popup is created off-screen → `newwin` fails → the node is still linked as a visible strong-focus popup, so **every key is routed to it and consumed** while nothing is painted: the app looks frozen. Side effect: Enter while "frozen" applies a language change to the current file (`language_popup.c:134-137`). Recovery exists (ESC/left-click/'q') but is undiscoverable.
- **Trigger:** terminal with `LINES < 25` (or `COLS < 25`); click the status bar (language popup) or an explorer item (context popup).
- **Evidence:** geometry + registration + routing chain verified in report 05 (`getbegy(NULL)` returns ERR — no crash).
- **Impact:** UI appears hung; possible unintended language change.
- **Fix:** if `newwin` returns NULL, free the popup and don't register it; clamp geometry to fit the screen.

#### TM-07 — Unbounded FEW width pushes the editor fully off-screen; resize never re-clamps · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/click_handler.c:511-527` (widen +1 per event, no upper bound; shrink bounded at `:524`); `src/terminal/windows/few.c:29-51` (`gui_resizeFEW` re-lays out EDW); `src/terminal/windows/edw.c:61-64` (`ftw`/`lnw` `begin_x` grows with `few_width`); `src/core/editor_input.c:263-271` (`KEY_RESIZE` re-lays out but never re-clamps `few_width`).
- **What & why:** `newwin` only fails on negative args, so once `few_width ≥ COLS` the editor windows are created fully off-screen — the editor becomes invisible (only the explorer shows). Shrinking the terminal below the explorer width does the same. Recoverable via Ctrl+E or scroll-right.
- **Trigger:** scroll-left/shift-scroll on the explorer repeatedly; or shrink the terminal.
- **Evidence:** statically proven (report 05).
- **Impact:** user believes the editor/file vanished; disorienting.
- **Fix:** cap `few_width` (e.g. `≤ COLS - 20`) in the widen path; re-clamp in the resize handler.

#### TM-08 — Terminal state not restored on abnormal exit (crash leaves mouse/paste/kitty modes on) · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/core/editor_destroy.c:22-33` (`finalizeTerminal` runs only on normal exit `:202`); `src/environnement/setup.c:14` (only `SIGPIPE` ignored; no `atexit`, no signal handlers — grep-verified); `src/terminal/term_handler.c:51-52` (modes enabled at startup: `?1003h ?1006h ?2004h`, beam cursor, kitty flags).
- **What & why:** on assert/segfault/SIGTERM the terminal stays in raw mode with all-motion mouse tracking on — every subsequent click/scroll in the shell emits escape sequences into the command line — plus bracketed paste, kitty keyboard flags, beam cursor. Broken until `reset`/`stty sane`; ncurses does not auto-restore. Debug builds have reachable asserts (e.g. `editor_input.c:438`, `:724`).
- **Trigger:** any crash (this audit produced several).
- **Evidence:** absence of handlers proven + documented ncurses behavior (report 05).
- **Impact:** host terminal left broken after any crash.
- **Fix:** register `atexit` + signal handlers (SIGSEGV/SIGABRT/SIGTERM/SIGINT) running `finalizeTerminal`/`endwin` + mode reset.

#### TM-09 — `countStringFrame` never resets `*current_column` on soft wrap → popup misplacement (feeds TM-01) · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/graphics_tools.c:19-44` (column incremented per char at `:33`, row advanced at `:39`, column reset only on `'\n'` at `:22`).
- **What & why:** after a wrapped string, `*current_column` holds the **total** char count since the last newline, not the last-row column (and counts chars, not display cells — a wide char counts 1 despite `charPrintSize == 2`). Consumers: `gui_printSignatureHelpPopup` (`pow.c:342-354`) passes it as `offset_x` → `wmove` fails when `c ≥ width` → highlighted parameter/suffix printed at the stuck cursor (overlap/missing content), feeding TM-01's unbounded path with `max = 0`; status bar (`edw.c:487/:502`) passes NULL width → TM-12.
- **Trigger:** signature with an active parameter whose prefix wraps (long label, narrow terminal).
- **Evidence:** statically proven (report 05).
- **Impact:** popup layout corruption; misaligned status bar; amplifies TM-01.
- **Fix:** reset `*current_column = 0` on soft wrap; accumulate display cells when the caller needs cell columns.

#### TM-11 — Ghost text: `ftw` never erased between repaints; shortened lines keep stale characters · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/terminal/windows/edw.c:272-334` (only `wmove(ftw, 0, 0)` at `:277`; grep-verified: no `werase`/`wclear`/`redrawwin` on `ftw` anywhere in `src`); `printEditor_printFileContent` stops at end-of-line (`:126-215`, no padding when `hasElementAfterLine` false, `:209-212`).
- **What & why:** stale characters from a longer line survive every repaint — an everyday editing operation leaves visibly wrong text on screen, so users may think their edits failed. *Rev. 3: upgraded LOW→MEDIUM (visibly broken core editing UX).*
- **Trigger:** type `hello world`, delete `world` → screen still shows `hello world` (also after scrolling onto shorter lines).
- **Fix:** pad drawn lines with spaces to `column_count - 3`, or `werase(ftw)` at repaint start.

#### CO-01 — Unbounded nav-history restore overflows fixed `items[100]` on main's stack · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/core/features/navigation_history.c:340-350` (`restoreNavigationHistory` copies `settings->nav_back_size` entries into `NavigationLocation[100]` inside `EditorContext ctx`, which lives on main's stack — `main.c:48`); unbounded source `src/io-management/workspace_settings.c:259-293` (`nav_back_size = cJSON_GetArraySize(...)`, no clamp; heap array malloc'd unchecked); bound constant `navigation_history.h:8`; call site `main.c:62-64`.
- **What & why:** a workspace-settings file with >100 `nav_back`/`nav_forward` entries (hand-crafted, corrupted by sync tooling, or written by another version) writes ~4 KB/entry past the stack array — with attacker-chosen `file_path[4096]` content this is a classic controllable stack smash. Secondary: unchecked malloc → NULL deref on failure (huge array from a 16 MB JSON). The *files* array parsing clamps properly (`workspace_settings.c:213-253`) — the nav arrays were simply missed.
- **Trigger:** `al` in a directory whose `~/.config/alwide/.workspace_settings/<hash>` contains a 200-entry `nav_back` array.
- **Evidence:** missing bound + fixed destination quoted (report 06). Exploitability beyond crash SUSPECT (ASLR/canaries; verify with ASAN + 200-entry file). Writer requires HOME write access → caps realistic severity.
- **Impact:** crash at startup on corrupted settings; potential code execution if settings can be influenced.
- **Fix:** clamp `size = min(nav_back_size, MAX_NAV_HISTORY)` (and NULL-check the heap array), or clamp in `JSONToWorkspaceSettings`.

#### CO-02 (= C-00) — CLI: `--dump-state` eats the next arg → O_TRUNC file overwrite; no `--help` · MEDIUM · ⚡DYNAMIC-PROVEN
- **Location:** `src/core/editor_init.c:32-41` (greedy `opts.dump_state_path = argv[++i]` consumes ANY next arg), `src/core/editor_destroy.c:176` (`O_WRONLY|O_CREAT|O_TRUNC`), `editor_init.c:9-46` (no `--help`; unknown flags → filenames at `:42`).
- **What & why:** `al --dump-state notes.c` (plausible intent: "dump state and open notes.c") consumes `notes.c` as the dump path — the file is never opened as a buffer — and at exit `dumpEditorStateToJson` **truncates it and writes JSON state over it**. Related CLI defects folded in from C-00: `al --help`/`al -x` have no help — the string becomes a buffer filename (Ctrl+S then creates a file literally named `--help`); `--dump-state` with no value silently no-ops; duplicate file args (`al a.c a.c`) open two independent buffers with no dedup; `al somedir/` has no `S_ISREG` guard (silent empty buffer). Flags *are* accepted after file args (parser stops only at `--`).
- **Trigger:** `al --dump-state notes.c` — a flag typo destroys the file.
- **Evidence:** `scripts/repro_co02_dump_state.py` (PTY) → `transcripts/co02_notes_c_after.txt`: notes.c 32 bytes → 331 bytes, parses as JSON, `"original_content_preserved": false`.
- **Impact:** silent destruction of user files via a plausible CLI invocation; poor UX.
- **Fix:** require `--dump-state=<path>`; refuse to dump onto a file opened as a buffer; add `--help`; dedup CLI file args by realpath.

#### ~~CO-03~~ — `assert(io_file->status == EXIST)` aborts the editor when a save fails (debug builds) · ~~MEDIUM~~ · **RECLASSIFIED: WORKS-AS-INTENDED (Rev. 4)**

> **Rev. 4 (2026-12-08, user ruling):** debug-build asserts are **intentional fail-fast
> tripwires** — an assert firing on a failed save is the debug build doing its job, not a
> defect. CO-03 is excluded from fix scope. The release-mode observation below (post-save
> bookkeeping running after a failed save) is retained for the record only — it is **not**
> a pipeline fix target; if it is ever revisited it needs a fresh user decision.

- **Location:** `src/core/editor_input.c:717-728` (assert after the failure notification).
- **What & why:** when `saveFileContainer` fails (read-only dir, ENOSPC, DONT_EXIST race), the "Failed to save file!" notification is shown — then `assert(io_file->status == EXIST)` fires because status is still `DONT_EXIST` → SIGABRT in debug builds, which is the **default** `make` target. In release the assert vanishes but the code proceeds to `setlastFilePosition` + `saveCurrentStateControl` for a file that was *not* saved — persisting undo state keyed to an unsaved path (weakens the restore-integrity gate; see DM-12).
- **Trigger:** open a new buffer whose directory is read-only (or fill the disk); Ctrl+S.
- **Evidence:** control flow quoted; save-failure returns enumerated in `io_manager.c` (report 06).
- **Impact:** crash on a recoverable error (worst in the default configuration); spurious undo-state persistence in release.
- **Fix:** move post-save bookkeeping inside the success branch; delete the assert.

#### CO-04 — Clipboard paste busy-spins forever with a stalled helper; `exit(-1)` skips cleanup · MEDIUM · 📖STATIC-PROVEN
- **Location:** `src/utils/clipboard_manager.c:262-285` (`loadFromClipBoard`: `poll(fds, 1, 0)` + `continue` with no timeout while the child lives; `exit(-1)` on poll/waitpid errors at `:263-266/:274-278`), `:352-380` (`getClipboardText`); triggers `editor_input.c:691` (Ctrl+V) and `file_management.c:815-827` (popup Ctrl+V).
- **What & why:** `xclip -out` blocks until the X selection exists; `wl-paste -n` blocks until a clipboard owner responds. With a stalled/dead-but-unreaped helper, `poll` returns 0 every round and the loop spins **forever** — the entire event loop is blocked inside the key handler (no rendering, no input; only external SIGINT/SIGKILL recovers, and since there's no handler/atexit — TM-08 — the terminal is left broken). `exit(-1)` converts transient errors into data loss + broken terminal.
- **Trigger:** Ctrl+V when the configured clipboard tool stalls (dead X server, busy Wayland session).
- **Evidence:** loop structure + `exit(-1)` paths quoted (report 06); hang needs a misbehaving helper (run `xclip` against a dead X server).
- **Impact:** full UI freeze (DoS); abrupt exit loses work.
- **Fix:** real poll timeout (50–100 ms) with an overall deadline (~2 s), kill child + break on expiry; replace `exit(-1)` with a graceful return.

#### CO-07 — Bracketed paste aborts on 100 ms idle → residual paste bytes executed as commands; silent 4 MB truncation · MEDIUM (security) · ⚡DYNAMIC-PROVEN
- **Location:** `src/core/editor_input.c:141-146` (`timeout(100)` + `break` on ERR), `:190`, `:95-99` (`appendPasteByte` silent cap), `:131-221`.
- **What & why:** paste fragments with >100 ms gaps (large paste over SSH, flow control, busy multiplexer) leave residual bytes in the tty queue, decoded by the normal pipeline: `normalize_legacy` maps control bytes 1–31 to commands, so a `0x11`/`0x13`/`0x03` byte triggers quit/save/copy — exactly the pastejacking class bracketed-paste stripping (commit f9eae1e) was added to stop; its test only covers atomic single-write pastes. >4 MB pastes truncate silently; pastes while `focused_panel == PANEL_EXPLORER` drop silently. *Rev. 3: upgraded LOW-MED→MEDIUM (in-repo pastejacking mitigation defeated, command execution proven).*
- **Evidence:** `scripts/repro_tm13_co07_fragmentation.py` → `transcripts/tm13_co07_results.json`: paste-start + `FIRST_FRAGMENT` + 350 ms gap + `\x13SECOND\x1b[201~` → `"editor_exited_after_fragmented_paste": true` (residual `0x13` executed Ctrl+S → quit).
- **Fix:** keep draining until the `\033[201~` end marker or queue quiescence; warn on truncation; handle the explorer-panel case.

### LOW

Compact entries, grouped by module. All locations at HEAD `5015f4c`; triggers given where live, "dead" where unreachable today.

#### Low — data-management (DM)

**DM-08 · LOW · 📖 · DORMANT (Rev. 3: no callers — hygiene) — `getCursorForIndex` returns 0-based rows/columns, violating the 1-based convention.** `src/data-management/file_structure.c:2283-2346` (`abs_row = 0` at `:2285`, results `:2337-2343`). Everywhere else rows are 1-based (`getLineForFileIdentifier` expects `relative_row >= 1`; `tryToReachAbsRow` clamps ≥1); a cursor from here would index one slot too low, and row 0 is out of convention. Dead today: only caller `readNu8CharAtIndex` (`:2431-2434`) has none. *Fix:* make 1-based (`abs_row = 1`, `relative_row = i + 1`) or delete the function + declaration.

**DM-09 · LOW · 📖 · DORMANT (Rev. 3: declaration only — hygiene) — `deleteLineAtCursor` single-line branch frees content without updating byte caches (dead code).** `src/data-management/file_management.c:285-294` (`destroyFullLine` at `:290` never touches `lines_byte_count[]`/`byte_count`). No callers exist (declaration only). If ever used on a single-line file: cache over-count → wrong LSP byte indices and the `checkByteCountIntegrity` render assert (`editor_render.c:28`) would fire. *Fix:* recompute `lines_byte_count[0]`/`byte_count` after destruction, or delete.

**DM-11 · LOW · 📖 · DORMANT (Rev. 3: unreachable today — hygiene) — `insertNewLineInLineC` fixed-next branch re-initializes the WRONG node (double-ownership landmine, dead code).** `src/data-management/file_structure.c:1884-1890`: `newLine` stole `line_id.line->next`'s `ch`/counts (`:1855-1859`); if that node were `fixed`, the correct cleanup would reset `line_id.line->next`, but `:1888` resets `line_id.line` — erasing pre-cursor content while the fixed next node keeps a pointer to the stolen array (double-free + content loss). Unreachable today: middle chain segments are never `fixed` (verified via `fixed`-assignment audit). *Fix:* `initEmptyLineNode(line_id.line->next)`, or `assert(false)` + documented unreachability.

**DM-12 · LOW · 📖 — `saveCurrentStateControl` ignores `stat()` failure, persists uninitialized `st_mtime`.** `src/data-management/state_control.c:298-300`. On stat failure (file deleted/unreadable race) a garbage mtime is persisted as the state file's integrity guard; a successful save racing a concurrent write can persist a stale mtime, weakening the persistent-undo restore gate (see DM-05; DM-02 itself is intended behavior). *Fix:* check `stat`'s return; skip the save on failure (caller `editor_input.c:726-728` handles failure).

**DM-13 · LOW · 📖 — Unchecked allocations across the module (OOM → NULL-deref/UB).** `file_management.c:58` (`openNewFile` realloc; NULL → NULL arithmetic at `:61`), `:91` (closeFile shrink realloc), `:108` (`history_root` malloc; NULL → deref at `:125`), `:165` (`setupOpenedFiles` malloc; NULL → crash at `:170`), `state_control.c:85-87` (`saveAction` malloc guarded only by assert; release derefs NULL at `:88`), `:524/:531` (`mergeDeleteActions` malloc/realloc unchecked). Same class noted for LSP-side mallocs (report 03 Notes). *Fix:* check every allocation; abort the operation with an error return.

**DM-14 · LOW · 📖 — `selectLine` clamp on the last line selects the wrong range.** `src/data-management/file_management.c:553-565` (Ctrl+D, caller `editor_input.c:811-815`): when there is no next line, `moveLeft(tmp)` at a line start walks to the *previous* line's last column, so the selection becomes [prev-line-end, line-end] — including the newline boundary, inconsistent with every other line. *Trigger:* ≥2-line file; Ctrl+Home; go to last line; Ctrl+D. *Fix:* keep `tmp` at the line start in the clamp branch.

**DM-15 · LOW · 📖 — `iscntrl(c)` called with a signed `char` for bytes ≥ 0x80 (UB).** `src/data-management/file_management.c:373` (`insertCharArrayAtCursor`). Every non-ASCII paste/undo feeds bytes ≥ 0x80 → negative values → non-conforming UB (glibc tolerates). The repo does it correctly at `io_manager.c:136`. *Fix:* `iscntrl((unsigned char)c)`.

**DM-16 · LOW · 📖 — Unchecked `fscanf` + `assert(loaded_row >= 1)` on corrupted `.file_history`.** Root cause out of scope: `src/io-management/viewport_history.c:50` (unchecked `fscanf`) and `:82-98` (asserts `:89-90`); in-scope consumer `file_management.c:122` (`setupFileContainer`) trusts the result. A truncated/corrupted history entry leaves row/column/screen garbage: debug builds abort on open of the affected file; release feeds garbage columns into `moduloLineIdentifierR` (same unvalidated-column primitive as DM-05) and garbage viewport coords. *Trigger:* corrupt one `.file_history` entry (crash during write, disk full); open the file. *Fix:* check `fscanf` count, fall back to (1,0); clamp instead of asserting.

**DM-17 · LOW · 📖 — `utf8_size`/`utf8_to_unicode` misclassify stray continuation bytes and overlong leads (defensive layer).** `src/data-management/encoding/utf8.c:47-58` (lead-byte prefix only: `0x80-0xBF` and `0xC0/0xC1` classified as 2-byte starts), `:27-45`. Reachable today only via DM-06 (invalid clipboard bytes); every consumer then inflates byte caches and misplaces columns. *Fix:* validate like `readChar_U8FromUntrustedArray` at entry points, or return an error for invalid leads.

#### Low — LSP (LSP)

**LSP-13 · LOW · 📖 — `compareTextEdit` qsort comparator never returns 0 → UB + nondeterministic order.** `src/advanced/lsp/lsp-features/lsp_tools.c:227-238` (`:237` returns 1 for equal elements). Same-position edits (servers emit these in refactors) violate strict weak ordering; `applyTextEditsArray` applies bottom-to-top relying on this order, so two same-position edits can apply in either order → corrupted result. Crash risk low; wrong-output risk real. *Fix:* return 0 for equal positions; stable secondary key (end position).

**LSP-14 · LOW · 📖 — `closeFile` never sends `textDocument/didClose`; reopen re-sends `didOpen` at version 1 (cross-module).** `src/data-management/file_management.c:74-93` (no didClose; only the language popup sends one, `language_popup.c:66`); `src/advanced/lsp/lsp_client.c:1913` (hardcoded version 1); `lsp_emitter.c:9` (`global_version` never resets). Servers keep closed docs open forever (server-side leak), publish discarded diagnostics, and see version regressions on reopen. *Fix:* notify didClose in `closeFile` for LSP-enabled buffers; track per-document versions.

**LSP-15 · LOW · 📖 — Error/orphan/unknown-method response paths leak the popped context's payload.** `src/advanced/lsp/lsp_response_dispatcher.c:26-29` (file-not-found), `:33-43` (server `error` responses — hover `LSP_Position*`, goto `GotoContext*` leak on **every** errored hover/goto), `:74-76` (unknown method). Bounded per request, unbounded over time. *Fix:* `free(context.payload)` before each early return.

**LSP-16 · LOW · 📖 — String request ids (JSON-RPC-legal) break id matching.** `src/advanced/lsp/lsp_client.c:996-1002` (`(unsigned long)cJSON_GetNumberValue(id_obj)`; cJSON 1.7.19 returns NaN for non-numbers; `(unsigned long)NaN` is UB → `0xFFFFFFFF80000000` on x86-64), `:915`. A server answering `initialize` with a string id never matches → init loop spins → server marked dead (LSP-08); string ids on responses hit LSP-01's pop-failure path. *Fix:* compare ids as cJSON items (or stringify both sides).

**LSP-17 · LOW · 📖 — `sendInit` passes `getenv("PWD")` which may be NULL → `strncpy(NULL)` segfault.** `src/advanced/lsp/lsp_handler.c:155-156`; `src/utils/tools.c:182-190` (`realpath(NULL)` fails → fallback `strncpy(abs_path, NULL, ...)` at `:185`). With no workspace settings and `PWD` unset (`env -u PWD al file.py`, some service/PTY launchers), the init thread segfaults at first LSP launch. *Fix:* NULL-check the workspace path (fallback `"/"` or skip LSP); guard `getLocalURI`.

**LSP-18 · LOW · 📖 — Untitled buffers get the invalid URI `file://untitled`; their diagnostics are silently dropped.** `src/io-management/io_manager.c:425` (`path_abs = "untitled"`); `lsp_client.c:1097-1104` (`getLocalURI`); `tools.c:462-510` (`decodeFileURI` requires leading `/`) → echoing diagnostics fail decode → dropped at `lsp_notification_dispatcher.c:30-33`. *Trigger:* assign an LSP language to an untitled buffer via the language popup. *Fix:* use an in-memory scheme URI (`untitled://alwide/<id>`) or disable LSP requests until a real path exists.

**LSP-19 · LOW · 📖 — Server-originated requests answered incorrectly or ignored.** `src/advanced/lsp/lsp_dispatcher.c:36-40` (unknown requests get `{"result": null}` instead of `-32601 MethodNotFound`); `window/showMessageRequest`, `client/registerCapability`, `$/progress` never answered (`lsp_notification_dispatcher.c:43-45` logs "NOT SUPPORTED"); during init they are deleted outright (LSP-06). Chatty servers can stall. *Fix:* respond `-32601`; implement showMessageRequest (respond null) and registerCapability (ack).

#### Low — tree-sitter / intelligence / theme (TS)

**TS-04 · LOW · 📖 — Viewport point-range end stops *at* the last visible row; multi-byte-heavy last-row tokens can be filtered out.** `src/advanced/tree-sitter/tree_sitter_highlighter.c:142-148` (`end.row = screen_y + height - 2` is the last 0-based visible row, not one past; `screen_x`-based char columns used as byte columns at `:144/:147`). Pure-ASCII lines are masked by the over-wide `end.column`, but a last-visible-row line carrying ≥3 extra bytes from multi-byte chars can push a token's start past `end_point` → filtered (`query.c:4585-4593`) → token renders unhighlighted. *Fix:* `end.row = screen_y + height - 1`; convert char columns to bytes (or widen both ends).

**TS-10 · LOW · 📖 — Unbounded `%s` in theme `fscanf` → stack overflow; malformed lines silently truncate the theme.** `src/advanced/theme.c:19-28` (`:22-24`; fields `attr[10]`, `group[256]` per `theme.h:15-16`). A group token >255 chars or attr token >9 chars overflows the stack struct; any line not matching the exact 8-field pattern ends the loop silently (rest of theme ignored, no diagnostic). *Fix:* `%255s`/`%9s`; report when `scan_res` is neither 8 nor EOF.

**TS-11 · LOW · 📖 — `regcomp` return ignored → uninitialized `regex_t` → `regexec` UB; bundled `\d` patterns non-POSIX.** `src/advanced/tree-sitter/tree_manager.c:280-285` (`:284` unchecked); consumed `tree_query.c:294-295`. Bundled queries use `\d` inside bracket expressions (`highlights-c.scm:4`, `highlights-cpp.scm:4`, `highlights-java.scm:60`, `highlights-javascript.scm:59`): POSIX ERE has no `\d` — glibc likely accepts it with **wrong semantics** (constants containing digits silently fail to match); stricter libcs may reject → UB path. *Fix:* check `regcomp`; skip+warn on failure; replace `\d` with `0-9`.

**TS-12 · LOW · 📖 — VLAs sized by node content length → stack overflow on large nodes.** `src/advanced/tree-sitter/tree_query.c:275-284` (`:277`) and `:286-298` (`:288`): `char content[content_length + 1]` with unbounded `content_length` from `#eq?`/`#any-of?`/`#match?` predicate captures; a multi-MB literal in view allocates a multi-MB stack VLA per evaluation (injection recursion TS-20 multiplies depth). *Fix:* heap-allocate or cap at a sane predicate length (e.g. 64 KiB).

**TS-13 · LOW · ❓ — No NULL-tree guards: `ts_tree_edit(NULL)` / `ts_tree_root_node(NULL)` after a failed parse.** `src/advanced/tree-sitter/tree_manager.c:209-232` (`:231` checks only `is_active`), `tree_sitter_highlighter.c:150`; vendored `tree.c:38-39/:55-56` deref `self`. `ts_parser_parse` can return NULL and `parseTree` stores it; a keystroke or repaint then derefs NULL. Guards provably missing; failure mode not reachable via ordinary input (SUSPECT — fault-inject a parse failure to confirm). *Fix:* early-return/skip when `tree == NULL` at both sites.

**TS-14 · LOW · 📖 — `actionToChangeDescriptor` returns an uninitialized descriptor for `ACTION_NONE`; `doReverseAction` bypasses the early-return.** `src/data-management/state_control.c:606-681` (`:607` uninit `edit_local`; `:677-679` default case only asserts), `:73-101` (`saveAction` filters ACTION_NONE at `:77-79`), `:103-158` (`doReverseAction` invokes the callback **directly**); consumer `tree_manager.c:209-232` has no ACTION_NONE check → `ts_tree_edit` on stack garbage in release (abort on assert in debug). Trigger: undo/redo an INSERT whose recorded range no longer exists (buffer truncated/replaced under the history) — mechanism proven, degenerate-reverse scenario SUSPECT. *Fix:* early-return in `onStateChangeTS` for ACTION_NONE; zero-init `edit_local`.

**TS-15 · LOW · 📖 — Search: `getLineString` sizes the buffer from cached `byte_count` but writes per-char UTF-8 sizes; O(n²) scans; no multi-byte case folding.** `src/advanced/intelligence/search.c:86-113` (`:90` cache sum → `:94` malloc; `:102-108` write Σ `sizeChar_U8`): if the caches under-count (DM-10 drift class), the allocation is too small → heap overflow on the next search (SUSPECT pending drift-direction confirmation). `ilj_findNext`/`ilj_findPrev` (`:149`/`:275`) re-reach every line from the base cursor → O(n²) full-file scan; `local_strcasestr` (`:16-34`) folds byte-wise (é vs É never matches). Wrap logic re-verified correct. *Fix:* size by actual Σ `sizeChar_U8`; keep the previous `LineNode*`; document/fold properly.

**TS-16 · LOW · 📖 — Comment toggle: `isspace` on signed `char` (UB ≥ 0x80); selection ending at column 0 over-comments the trailing line.** `src/advanced/intelligence/comments.c:71` and `:128` (`isspace(line->ch[i].t[0])`, DM-15 class); row loop `:89` runs to `end_row` unconditionally, so a multi-line selection ending at column 0 of line N comments/uncomments line N entirely. Cursor/selection adjustments verified correct. *Fix:* `(unsigned char)` cast; skip `end_row` when the end column is 0 (half-open end).

**TS-17 · LOW · 📖 — Auto-pairs: `char combined[9]` + unbounded `strcat` overflows with user-edited pair lengths.** `src/advanced/intelligence/auto_pairs.c:37-39` (bounds `LF_PAIR_MAX_LENGTH 8` ×2 = 17 bytes written into 9); bundled config verified single-char across all 22 languages (safe as shipped). *Trigger:* user configures a pair totaling ≥9 chars, types the opener. *Fix:* validate `strlen(open)+strlen(close) < sizeof(combined)` at config load, or `snprintf` with rejection.

**TS-18 · LOW · 📖 — `whd_insertDescriptor` reallocs to exact size + memmove per insert → O(k²) per frame.** `src/terminal/highlight.c:252-261` (`:256-259` capacity = size), `:279-288`; memmoves `:263-266`/`:292-295`; the `TODO implement a cache system` at `:257` acknowledges it; `maximum_size_history`/`last_resize` (`highlight.h:64-65`) written but never used for pre-sizing. Dense-highlight scrolling shows measurable frame-time growth. *Fix:* geometric capacity growth seeded from history.

**TS-19 · LOW · 📖 — `strncpy` leaves `injection->lang_id` non-terminated for ≥99-char `#set! injection.language` overrides.** `src/advanced/tree-sitter/tree_query.c:209-214` (`:213`), `:300-304` (`injection_init` zeroes only `lang_id[0]`); later `strcmp(list->list[i].lang_id, language)` (`tree_manager.c:44`) reads out of bounds. Bundled queries use short names; the capture path NUL-terminates correctly (`tree_manager.c:318`). *Fix:* `lang_id[LANG_ID_LENGTH - 1] = '\0'` after the strncpy (or zero-init the array).

**TS-20 · LOW · 📖 — No injection recursion depth cap; `uint16_t` priority overflows at depth ≥ 66.** `src/advanced/tree-sitter/tree_sitter_highlighter.c:14-15` (mutual recursion), `:55-93` → `:88-89` (depth+1), `:95-120` → `:116-118`; priority `:110` wraps at depth ≥66 (66 000 > 65 535) → attribute layering errors. Bundled chains bounded (≤2–3); crafted/self-referential content or cyclic user queries recurse arbitrarily deep → stack overflow. *Fix:* cap depth (e.g. ≤8); clamp priority.

**TS-22 · LOW · ⚡DYNAMIC-PROVEN — Bundled `highlights-go.scm` fails `ts_query_new` → Go highlighting dead.** `assets/queries/highlights-go.scm:8` uses the `@function.builtin` capture in a `#match?` predicate, but the capture is never registered in the query's capture list → `symbol_table_id_for_name` returns -1 → `TSQueryErrorCapture` at offset 136 → the whole go query fails to load; go files render unhighlighted + a warning (the `tree_manager.c` graceful-failure notify path fires — proven live). *Discovered by:* batch-D re-verification (`fixlog/ANALYSIS-batchD-reverification.md`, tgo transcript, tgo_query.c probe). *Fix:* register/rename the capture so the query compiles (user-approved: new item, fixed in batch D).

#### Low — terminal / UI (TM)

**TM-10 · LOW · 📖 · DORMANT (Rev. 3: dead branch, zero user impact) — Dead `#else` branch does not compile (arch lead #2 CONFIRMED); `move_physical_cursor` dead; SIMULATED_CURSOR unconditional.** `src/terminal/windows/edw.c:314-320`: the `#else` references `cursor`/`screen_x`/`screen_y`/`tab_size`, which are undeclared in `gui_repaintEDW`'s scope — anyone undefining `SIMULATED_CURSOR` (`src/environnement/constants.h:7`, defined unconditionally) gets a build error; `move_physical_cursor` (`edw.c:256-269`) is consequently dead. The simulated cursor costs a `wchgat` per visible char per repaint (`edw.c:251`) — correct but wasteful. *Fix:* fix the `#else` to use `fc->cursor`/`fc->screen_*`/`LF_tab_size(fc->feature)`, or delete it.

**TM-12 · LOW · 📖 — Status bar: char-count width, negative/overflowing `wmove`, unbounded left string.** `src/terminal/windows/edw.c:484-519` (`countStringFrame` with NULL width at `:487` counts chars — wide chars count 1; `wmove(context->sbw, 0, width - str_len)` at `:518` can go negative on narrow terminals → status overwrites the left text at the stuck cursor; left path `:515` unbounded → long filenames overwrite the right-aligned status). Render-only — `mvw*` fail gracefully. *Fix:* measure display cells, clamp the target column, truncate `left_str`.

**TM-13 · LOW · ⚡ — 20 ms per-byte `getch` timeout splits multibyte/escape input on fragmented links (comment promises 100 ms).** `src/terminal/term_handler.h:20` (`TIME_OUT_DELAY 20`); `src/core/editor_input.c:307-340` (`manualUtf8Decode`) + `:414-418` (ERR fallback → `normalize_legacy` re-inserts the lead byte as mojibake); `src/terminal/kitty_protocol.c:26-27/:56-58` (comments claim "up to 100ms") + `:71-77` (split CSI → swallow). High-latency SSH/multiplexers with >20 ms gaps mid-sequence corrupt input. *Evidence (was SUSPECT in report 05):* `scripts/repro_tm13_co07_fragmentation.py` → `transcripts/tm13_co07_results.json`: fragmented `0xC3`…60 ms…`0xA9` produced `'\u00c3\u00a9'` (mojibake) while an atomic write produced a correct `'\u00e9'`. *Fix:* use 100 ms during sequence assembly, or re-queue partial sequences.

**TM-14 · LOW · 📖 · DORMANT (Rev. 3: latent-only on supported toolchain) — Mouse buttons 8/9 (side buttons) rest on undefined behavior; 32-bit `bstate` cannot represent them.** `src/terminal/key_management.h:151-156` (64-bit fallbacks are dead code — ncurses defines `BUTTON8_PRESSED` first so the `#ifndef` never fires); `/usr/include/ncurses.h:237-240` (`mmask_t` 32-bit), `:1970` (mask cast to `mmask_t` **before** shifting by `(b-1)*5`); `kitty_protocol.c:124-129`, `click_handler.c:55-56/:130-137`. Bits ≥35 needed; on gcc/x86 the shift count is masked to 5 bits so side buttons *happen to work* by aliasing unused BUTTON1-2 bits; other toolchains can be always-false or alias live bits. *Fix:* track side-button state outside `bstate`, or drop the feature.

**TM-15 · LOW · 📖 — Gutter (line-number) click with no diagnostic marker jumps the cursor to the viewport's left edge.** `src/terminal/click_handler.c:357-366` (falls through to `handle_editor_cursor_action` unless a marker was hit); `src/terminal/term_handler.c:250-271` (`getLineIdForScreenX` with `x_click < 0` returns `tryToReachAbsColumn(line, screen_x - 2)` → leftmost visible column). *Fix:* consume/ignore `lnw` clicks unconditionally.

**TM-16 · LOW · 📖 — Wide-char edge replacement accounting off by one.** `src/terminal/windows/edw.c:147-151`: the 1-cell `_` replacement for a wide char at line end keeps `size = 2` (`// size = 1;` commented out at `:150`) → `column += size` (`:192`) overshoots by one column, the loop exits one column early, `wchgat(size=2)` (`:251`) recolors the adjacent stale cell, and the `>` continuation marker (`:209-212`) is misplaced on lines ending in a wide char. Cosmetic. *Fix:* uncomment `size = 1;`.

**TM-17 · LOW · 📖 · DORMANT (Rev. 3; outside-click popup-close sub-item stays a live REAL-LOW UX nit) — Dead code leftovers: synthesized BUTTON4/5 releases, debug prints, commented-out popup close.** `src/terminal/key_management.c:126-142` (`tmp_event` built and discarded — scroll release never synthesized; harmless, handlers only test `*_PRESSED`), `:66-70` (per-event `fprintf(stderr)`); `src/terminal/click_handler.c:373-376` (commented-out popup close — DIAGNOSTICS/HOVER popups never close on outside click); `edw.c:276`, `tpw.c:50`, `ofw.c:33` (per-repaint stderr noise in normal operation). *Fix:* delete or implement.

**TM-18 · LOW · 📖 — Popup height computes to 0 when the cursor is on the last visible editor row → popup silently missing.** `src/terminal/windows/pow.c:95-110` (`height = min(getmaxy(ftw) - y, prefered_height)` = 0 at `:97`); `src/terminal/windows/edw.c:338-350` (`gui_showEDWPopup` with height 0 → `newwin(0, ...)` defaults to remaining rows → fail-or-empty). Hover/completion/signature/goto-choice popups silently do not appear (or appear empty but "open") when the cursor is on the last row. *Fix:* clamp `height ≥ 1` and anchor above the cursor when there's no room below.

#### Low — core / io / config / utils / build / tests (CO)

**CO-06 · LOW-MED · 📖 — Packed key stored into the raw-byte `peek_c` slot → keystroke after a mouse drag silently dropped.** `src/core/editor_input.c:381-384` (store; `peek_c` is consumed as a raw byte by `getRawByte` `:282-289` and fed to `readNextInput`'s decoder tiers `:396-431`); `src/terminal/key_management.c:214-277` (`normalize_legacy` mis-decodes the packed value → default → ignored). In the drag-coalescing loop, a queued ESC-starting byte parses as a non-mouse kitty event and is stored **pre-packed** (`K_SPECIAL(0,27)` = 0x1000001B): hold left button, drag, press Escape/arrow/function key → swallowed (selection not cancelled, popup not closed). The other three `peek_c` writes store genuine raw bytes. *Fix:* re-inject through a proper queue, or store only raw bytes, or drop the coalesced key.

**CO-08 · LOW-MED · 📖 · TOOLING (Rev. 3: build system, affects users) — Makefile mode tracking: `make install` on a fresh tree ships debug+ASAN; silent release→debug downgrades; DATADIR never tracked.** `Makefile:7-9` (`ifeq ($(MAKECMDGOALS),release)` exact-match misses `make release install`), `:16-21` (install inherits `build/.mode`, empty on fresh clone → debug), `:24-28` (debug = `-g -D_SHOW_ERROR -fsanitize=address`), `:59-64` (TRACK_FILE written at parse time with `$(DATADIR)` still empty → `PREFIX` changes never rebuild; parse-time writes make `sudo make` create root-owned `build/`), `:243-245`. README recommends `sudo make install` without `make release` first → a system install of an ASAN-instrumented debug binary; any non-install goal after `make release` silently downgrades + fully rebuilds. *Fix:* refuse/force explicit `MODE=release` on install; `$(filter release,$(MAKECMDGOALS))`; only rewrite tracking when a build target runs; compute TRACK_FILE after all variables are defined.

**CO-09 · LOW-MED · 📖 · TOOLING (Rev. 3: test harness, dev-facing) — E2E harness: sanitizer assertions are dead code; broad coverage gaps; CI never tests release.** `tests/e2e/harness.py:317-319` (scans PTY `output_text` only); `src/environnement/setup.c:15-25` (debug builds redirect stderr → `$XDG_STATE_HOME/alwide/alwide.log`, so ASan/LSan reports never appear in the scanned text; `runtime error:` doubly dead — UBSan never compiled in); `harness.py:208-209` (all tests pass `--no-lsp`). Crashes are caught only indirectly via exit status, so leaks/ASAN diagnostics pass silently. Coverage gaps vs. this catalog: no CLI-error/`--dump-state` (CO-02), save-failure (CO-03), workspace/nav-history (CO-01/CO-11), fragmented-paste (CO-07), resize/mouse/popup, config-generation tests; the entire LSP path (CO-05 auto-spawn) untested; in-tree C harnesses excluded and broken (CO-14); CI builds/tests debug only. Corroborated: `analysis/repro/transcripts/e2e_suite_output.txt` — 15/15 pass on a binary where every ⚡-proven bug is live. *Fix:* scan `alwide.log` for sanitizer markers too; add the missing test classes; test the release configuration.

**CO-10 · LOW-MED · 📖 — `saveFile` read-only-dir fallback follows symlinks (`O_TRUNC` without `O_NOFOLLOW`); EXIST saves replace symlink targets.** `src/io-management/io_manager.c:359-372` (fallback `open(file->path_abs, O_WRONLY | O_TRUNC)` — no `O_NOFOLLOW`), `:343-352` (pre-save `stat` follows the link, so `rename(tmp, path_abs)` replaces the symlink itself with a regular file). Exploit (SUSPECT): file in a read-only dir whose path was swapped for a symlink to a victim the user can write (`~/.ssh/authorized_keys`) → fallback truncates/overwrites the victim. Benign case: user-maintained symlinks silently destroyed on save. *Fix:* add `O_NOFOLLOW` to the fallback (fail closed); `lstat` first in the EXIST path and refuse or write through explicitly with a warning.

**CO-11 · LOW · 📖 — Workspace settings saved non-atomically; untitled buffers persist as phantom `./untitled` refs.** `src/io-management/workspace_settings.c:78-95` (`fopen(abs_dir_path, "w")` truncates immediately; `cJSON_Print` failure or kill between fopen/fclose leaves the file empty → all tabs/UI/nav state lost silently on next start; no temp+rename, no `O_NOFOLLOW`, no dir fsync — unlike the file-save path); `src/io-management/io_manager.c:421-426` (`path_abs = "untitled"` persisted by `editor_destroy.c:41-49`) → next session opens a buffer referencing `./untitled`; a later Ctrl+S **creates a file named `untitled`** in the project directory. *Fix:* mkstemp+rename for settings; skip `status==NONE` buffers in persistence.

**CO-12 · LOW · 📖 — `tabulation.size` from `languages-features.json` unvalidated → Tab/file-open/clipboard loops hang or OOM.** `src/config/language_feature.c:164` (no bounds); consumers `io_manager.c:151-153` (loadFile tab expansion), `editor_input.c:476-479` (`handleTabInsertion`), `clipboard_manager.c:305-308`, `editor_state.c:41`. A config with `"size": 1000000000` (user-customizable per README, or repo-shipped via CO-05) makes pressing Tab / opening a file with tabs / pasting a tab enter effectively infinite insertion loops (no cap; `MAX_SIZE_FILE_LOGIC` is dead code). *Fix:* clamp at parse: `max(1, min(size, 16))`; reject non-integer/NaN.

**CO-13 · LOW · ❓ — `last_clip` truncate race between consecutive copies corrupts clipboard content.** `src/utils/clipboard_manager.c:125-133` (second `saveToClipBoard` opens the same file `O_TRUNC` while the first detached grandchild still reads it), `:69-108` (fully detached reader — no synchronization possible), `:163-170` (spawn). Copy twice before the first detached child finishes reading → the first child feeds a truncated/interleaved buffer to the real clipboard. SUSPECT (timing-dependent; reproduce by adding `sleep` to a mock wl-copy and issuing two rapid Ctrl+C copies). *Fix:* unique temp file per copy (`last_clip.<pid>.<seq>`), unlink after the child exits; or serialize via a long-lived helper.

**CO-14 · LOW · 📖 · TOOLING (Rev. 3: dead harness, dev-facing) — `test_file.c`/`test_line.c` include the pre-rename `io_management/` path → Makefile targets broken; 598 LOC dead harness.** `src/test_file.c:15-16`, `src/test_line.c:12` (`#include "io_management/..."`; directory is now `io-management/` — verified absent); `Makefile:220-224` (targets cannot compile); `src/lsp_test.c` (121 LOC, current includes, wired to no target). Arch-pass lead CONFIRMED. Nothing detects the rot because `make test` runs only the Python suite. *Fix:* repair includes and wire into `make test`, or delete the files and targets.

**CO-15 · LOW · 📖 · TOOLING (Rev. 3: CI/release, affects users) — Release workflow: assets zip x86_64-only; an arm64-only release breaks `install.sh` for everyone.** `.github/workflows/release.yml:92-94` (zip built only on x86_64), `:100-106` (`fail_on_unmatched_files: false` swallows the miss), `:8-26` (two matrix jobs publishing to the same tag); `install.sh:56-62` (hard dependency on `alwide-assets.zip`). An x86_64-job failure + arm64 success → release without the zip → installer fails for **all** users; both jobs racing the same tag leaves assets present only if x86_64 completed. `install.sh` performs no checksum/signature verification. *Fix:* publish assets from a job that must succeed; `fail_on_unmatched_files: true` where appropriate; ship SHA256SUMS and verify.

**CO-16 · LOW · ❓ · TOOLING (Rev. 3: nix packaging, dev/packaging) — flake.nix: `make release` inside the nix sandbox runs 21 `cargo build`s with no network → `nix build` fails.** `flake.nix:39-46` (buildPhase shells out to `make release`, which compiles 21 Rust grammar submodules via cargo, `Makefile:210-211`); `:21` (`cargoSetupHook` listed but inert — no `fetchCargoVendor`/`cargoDeps`); default nix sandbox blocks network → first cargo build fails fetching crates. Also `version = "0.1.0"` hardcoded (stale), no `checkPhase`, `src = ../.` needs populated submodules. SUSPECT (mechanism certain; README itself says Nix "Not fully tested"; the nixpkgs `26.05` ref itself verified valid). *Fix:* proper cargo dependency fetching, derive version from tag, add checkPhase.

**CO-17 · LOW · 📖 — `isDir()` reads uninitialized `stat` buffer on failure; explorer/workspace root from spoofable `$PWD`.** `src/utils/tools.c:192-196` (`stat` return ignored; `file_info` uninitialized on failure → `S_ISDIR` on stack garbage is UB; a garbage-true result misdirects `setupWorkspace`); `src/core/editor_init.c:60-67` (`setupFileExplorer` prefers `getenv("PWD")` over `getcwd` — stale/spoofed `PWD` shows a different directory than the real cwd, inconsistent with realpath-keyed workspace hashing); `workspace_settings.c:336` (`isDir(NULL)` reachable when `PWD` unset — glibc `snprintf("%s", NULL)` prints "(null)", benign there, SUSPECT elsewhere). *Fix:* zero-init + check `stat`; use `getcwd` with validated `$PWD` fallback.

**CO-18 · LOW · 📖 — Navigation history records keys consumed by popups → back-stack pollution.** `src/core/editor_input.c:47-75` (`handleNavigationHistoryEvent` called unconditionally after the dispatch pipeline); `src/core/features/navigation_history.c:214-338` (typing sessions push `typing_start_location`). Typing in the search popup or a rename text box starts a typing session at the **file cursor's** position and pushes phantom back-stack entries (Ctrl+U/P later produce no-op/jarring jumps); only Ctrl+U/Ctrl+P are excluded (`:219-221`). *Fix:* skip when `handlePopupInput` consumed the key (propagate which stage handled it), or require actual cursor movement.

**CO-19 · LOW · 📖 — Clipboard paste reader: signed-char `EOF` check truncates on 0xFF bytes; no size cap; signed `iscntrl`.** `src/utils/clipboard_manager.c:259` (`char c` — signed), `:287-291` (`c == EOF` break: byte `0xFF` reads as -1 → paste silently stops mid-stream), `:294` (`iscntrl(c)` UB class, cf. DM-15), `:312-315` (no size limit — pasting a multi-hundred-MB clipboard via `wl-paste` allocates straight into the unrolled buffer → OOM; distinct from DM-06's invalid-UTF-8 issue). *Fix:* `unsigned char` read byte; EOF only from `read()`'s return; paste size cap consistent with the file cap.

**CO-20 · LOW · 📖 · DESIGN-CHOICE (Rev. 3: README documents the debug logging workflow; harden, don't "fix") — Debug builds log every keystroke and LSP packet to `alwide.log` (secrets at rest, unbounded per session).** `src/main.c:82` (`logInput(key)` unconditional); `src/terminal/key_management.c:283-338` (per-key dump); `src/environnement/setup.c:15-25` (stderr → `$XDG_STATE_HOME/alwide/alwide.log`, 0600, O_TRUNC); `src/utils/logger.c:42-49`. In the default (debug) configuration, passwords/tokens typed into the editor are written to disk, together with full LSP packet dumps; the log grows without limit per session (no rotation/cap). Release builds redirect stderr to `/dev/null` (`setup.c:36-42`), so debug-only — but debug is the documented default. *Fix:* gate `logInput`/packet dumps behind an explicit `--verbose`/env flag; cap log size. (Note: this redirection is also why the e2e harness misses ASAN reports — CO-09 — and why TS-02's ASAN trace had to be read from the log.)

---

## 4. Cross-Cutting Themes

Recurring root-cause patterns across the 94 findings — fixing the pattern prevents whole bug classes:

1. **Missing input validation at trust boundaries.** The editor trusts: config/asset JSON (CO-01, CO-05, CO-12, TS-17), LSP server output (LSP-09, LSP-10, LSP-11, LSP-12, TM-01), clipboard bytes (DM-06, DM-17, CO-19), raw terminal bytes (DM-07, TM-13), and persisted state files (DM-05, DM-16, CO-11). A validating reader already exists for file loads (`readChar_U8FromUntrustedArray`) and for `file_count` in workspace settings — the pattern is simply not applied at the other boundaries. *Exemplars: DM-05, DM-06, DM-07, CO-01, CO-05, LSP-10, LSP-11, TM-01.*
2. **Stale state after events.** Shared resources are not reset after use (TS-01 `included_ranges`, TS-02 parser/regex containers), buffers/history are not synced after filesystem or lifecycle events (TM-04 folder delete/rename, LSP-14 no `didClose`, LSP-04 responses applied without staleness checks), and caches outlive their data (DM-10 stale `lines_byte_count`, TS-15, TM-11 stale window pixels). *Exemplars: TS-01, TS-02, TM-04, LSP-04, LSP-08.*
3. **No deadlines / cancellation / timeouts on blocking paths.** Every long-running wait is either unbounded or per-step only: LSP reads (LSP-02), formatting/completion responses (LSP-04, no `$/cancelRequest`, no dedup), recursion on log messages (LSP-06), clipboard polling (CO-04), bracketed-paste idle detection (CO-07), sequence assembly (TM-13), tab expansion (CO-12). The UI thread blocks inside these paths because the architecture is a single-threaded event loop. *Exemplars: LSP-02, LSP-04, CO-04, CO-07.*
4. **Char-vs-byte / display-width / signed-char confusion.** The buffer mixes hand-maintained byte caches with char counts: `TSPoint.column` is bytes but edit descriptors carry chars (TS-05, TS-04), `countStringFrame` returns chars-not-cells and never resets on wrap (TM-09, TM-12), allocation sizes come from caches while writes use per-char sizes (DM-10 → TS-15), and `char` signedness leaks into ctype calls and EOF checks (DM-15, TS-16, CO-19, LSP-11-adjacent). DM-04's overflow is the memory-safety endpoint of this family. *Exemplars: TS-05, TS-04, TM-09, DM-15, TS-16, CO-19.*
5. **Assert/exit as error handling; no cleanup on abnormal exit.** `assert(false)` on malformed packets (LSP-01), `assert(status == EXIST)` after a failed save (CO-03), asserts on corrupted persisted data (DM-05, DM-16), `exit(0)` on a theme typo (TS-09), `exit(-1)` on clipboard poll errors (CO-04) — and no `atexit`/signal handlers anywhere (TM-08), so every one of these paths either kills the editor on a recoverable error or leaves the terminal broken. Debug is the default build, so asserts are live for the documented workflow. *Exemplars: LSP-01, CO-03, TS-09, CO-04, TM-08.*
6. **Fixed-size buffers without bounds.** `strncpy` without guaranteed NUL (LSP-11, TS-19), unbounded `strcat`/`%s`/VLAs (TS-10, TS-12, TS-17), fixed arrays copied from unbounded sources (CO-01), exact-size caller buffers feeding a per-char-bounded writer (DM-04). *Exemplars: LSP-11, TS-10, TS-12, CO-01.*
7. **Unchecked allocations.** `malloc`/`realloc` results used without NULL checks across data-management (DM-13), LSP (pending packets, response contexts, feature arrays — report 03 Notes), and config restore (CO-01 secondary). OOM-only, but the failure mode is NULL-deref instead of graceful error. *Exemplars: DM-13, CO-01.*
8. **Dead/broken harnesses and coverage gaps.** The e2e suite's sanitizer scan can never fire (stderr redirected to a log file — CO-09), the in-tree C harnesses don't compile (CO-14), CI never tests release (CO-08/CO-09/CO-15), and dead code carries landmines (TM-10 uncompilable `#else`, TM-14 dead fallback constants, DM-08/DM-09/DM-11 incorrect-when-wired, TM-17 discarded events). The 15/15-green suite on a binary with every proven bug live is the headline evidence. *Exemplars: CO-09, CO-14, TM-10, DM-08.*

---

## 5. Refuted / Cleared Leads

Investigated and **not** bugs — recorded so future analysts don't re-chase them. (Sources: reports 03/05/06 refutation sections, report 04 Appendix A, report 02 Appendix A.)

| # | Lead | Source | Verdict / reason |
|---|------|--------|------------------|
| 1 | LSP init-handshake thread vs main loop race (pipe writes / `response_contexts`) | 03 | **REFUTED.** Pipe writes serialized: init thread is sole writer until `is_init_done` flips (after queue drain); other senders buffer into `pending_packets` under `pending_lock`; contexts touched only from main thread; close SIGKILLs before join. |
| 2 | "Blocking byte-wise pipe reads hang the UI forever" | 03 | **DOWNGRADED.** Every read has a 1–2 s `poll` timeout (worst ≈3–4 s per malformed packet). What remains real: LSP-02 (no *overall* deadline) and LSP-05 (desync). |
| 3 | Stale pointers into realloc'd `FileContainer` array | 03 | **MOSTLY MITIGATED.** Address-of accessors (`filesStateOf`), payload rebuilt after every dispatch, arrays re-fetched per iteration. Remaining defect is LSP-03 (active-vs-target mix-up), not realloc staleness. |
| 4 | UTF-16 position conversion walking across lines | 03 | **Correct.** `LineNode` chains are per line (`checkFileIntegrity` enforces); the walk stays inside the target line. (Surrogate-pair inaccuracy noted under DM-07/A.10.) |
| 5 | Diagnostics beyond EOF / negative positions | 03 | **Clamped.** `tryToReachAbsPosition` clamps rows ≥1 and columns; NaN/INT_MIN collapse to row 1; closed-file diagnostics dropped. |
| 6 | SIGPIPE / child fd hygiene / cJSON NULL tolerance in LSP | 03 | **Verified OK.** SIGPIPE ignored process-wide and `EPIPE` handled; fd redirection correct incl. `O_NOFOLLOW` log; cJSON 1.7.19 NULL-tolerant (except `GetNumberValue(non-number)→NaN`, which matters only for LSP-16). |
| 7 | "Fast edits leave stale tree-sitter node ranges" (DM-04 desync theory) | 04 | **REJECTED.** Every mutation synchronously records + applies `ts_tree_edit`; single-threaded loop; reparse precedes render. DM-04's desync is reachable via invalid UTF-8 (DM-06/07), TS-05, TS-01 instead. |
| 8 | `ts_tree_delete`/`ts_language_delete` double-free on static grammars; tree leak on file close; language-switch mismatch window; `notifyUser(NULL)`; missing `default_path` | 04 | **Cleared.** `ts_language_delete` no-op for non-wasm; `ts_tree_delete` NULL-safe and frees `TS_Data.tree`; language popup deletes tree then resets datas; `notifyUser` falls back to `active_context`; missing config path degrades gracefully with a warning. |
| 9 | `whd_tphd_forCursorWithOffsetIndex` offset runaway; empty/inverted descriptors; search wrap logic; `getCharAtCursor` at col 0; `byteCursorToCursor` char/byte mismatch | 04 | **Cleared.** Offset bounded by `size` at entry and loop; inverted descriptors exit immediately; wrap-around re-verified correct both directions; col-0 returns `'\n'` as callers expect; navigation uses byte semantics matching `TSPoint.column`. |
| 10 | DM-03 double-record also corrupts the syntax tree | 04 | **No.** The second `saveAction` passes `onEachStateChange = NULL` — tree edited once; history-only corruption. |
| 11 | "Kitty graphics protocol in `kitty_protocol.c`" (architecture doc claim) | 05 | **REJECTED.** The file is 573 lines of keyboard/mouse escape-sequence parsing; no graphics/base64/image code. The architecture doc's claim is wrong. |
| 12 | "`NO_EVENT_MOUSE` never matches motion → tab-drag reorder and drag coalescing are dead" | 05 | **REFUTED.** `NO_EVENT_MOUSE` == `REPORT_MOUSE_POSITION` (0x10000000) in ncurses v2; the manual SGR parser ORs it for motion buttons 32–35, so plain left-drag matches and both features are live. (Modified drags skip via the `==` test — arguably intended.) |
| 13 | `delwin(NULL)` at startup; `getbegy(NULL)`/`getmaxx(NULL)` crash; `mvwchgat`/`mvwprintw` OOB writes; goto-choice 0-item OOB; `notifyUser` NULL msg; search-popup text-box cursor OOB; `LF_tab_size(NULL)` | 05 | **Cleared.** All `mv*`/`wmove` fail safely out-of-window; NULL getters return `ERR`; goto `size==0` handled earlier; messages never NULL; popup text boxes guarded by `max_line_number == 1`; `feature` never NULL. The real write hazard is TM-01 (stuck-cursor wrap), not direct OOB. |
| 14 | Shell injection in LSP launch / clipboard helpers | 06 | **REFUTED.** No `system(`/`popen`/`/bin/sh` anywhere (only commented-out debug code); LSP launch is `whereis` + `fork` + `execvp`; clipboard uses `execv`/`execl` on resolved absolute paths. (The real exec risk is CO-05's *repo-chosen* binary.) |
| 15 | Repo-planting `.workspace_settings` attack | 06 | **REFUTED.** Settings live in `~/.config/alwide/.workspace_settings/<FNV-1a-64-hash-of-realpath(cwd)>` — cloning a repo cannot plant workspace state; 64-bit hash collision-infeasible. Residual risks are CO-01 (restore) and CO-11 (non-atomic save). |
| 16 | `assert(codepoint == key)` reachable via modifier keys | 06 | **REFUTED.** Kitty translate marks ctrl/alt/super `K_FLAG_SPECIAL` and filters ordinary releases; legacy/UTF-8 paths return bare codepoints. |
| 17 | `appendPasteByte` capacity overflow; Ctrl+S eaten by tty (IXON); clipboard double-fork zombies; `setupOpenedFiles` NULL index; `history_root` NULL | 06 | **Cleared.** Capacity math correct (NUL always fits); `raw()` disables IXON so Ctrl+S reaches the app (consistent with TM-02 live); intermediate child `_exit(0)`s and parent `waitpid`s (grandchild intentionally detached — remaining issues CO-04/13/19); ≥1 buffer always exists; `history_root` always malloc'd. |
| 18 | `make test` not run in CI; nixpkgs `26.05` ref invalid; `parseCliArgs` argv compaction clobbering | 06 | **Cleared/nuanced.** CI *does* run `make test` (debug binary only → CO-09); the nixpkgs tag exists; write index ≤ read index so compaction is safe. |
| 19 | `mergeDeleteActions` stale `byte_end` | 02 (A.1) | **RETRACTED.** `canMergeDeletes` requires `current` to be the rightmost action, so `current->byte_end` is already the correct merged right edge; `byte_end` isn't even persisted for DELETE actions. (Genuine nits at the site folded into DM-13.) |
| 20 | `insertCharInLine` ignoring slide-right return; `bulkDelete` cursor-line UAF; `undo`/`redo` prev/next derefs; nav-history buffer pointers; `loadFile` byte_count overflow; dead EOF checks; unused `Cursor test`; `ACTION_NONE` uninit `ch`; state-file format robustness | 02 (A.2–A.11) | **Cleared.** Slide only moves chars at/after the insertion point; cursor segment never freed; root always `ACTION_NONE` guards derefs; nav history stores flat locations; load capped at 256 MB; no-ops are harmless; uninit `ch` never consumed; format-level corruption handled cleanly (residual risk is descriptor *values* → DM-05). `getUTF16Length` is declared-but-undefined with no callers (link error if ever called). |
| 21 | **DM-02** — "undo history auto-restores after restart; Ctrl+Z on fresh open deletes saved content" (was cataloged HIGH ⚡) | User review, Rev. 2 | **RECLASSIFIED: WORKS-AS-INTENDED.** Persistent undo is advertised (README) and deliberately engineered: mtime integrity gate (`state_control.c:375`), `saved_state_id` synced to restored frame (`file_management.c:125`), cross-session undo flips `isFileEdited` → quit popup warns, state file only written after successful save (`editor_input.c:726`, `quit_popup.c:56`), redo (Ctrl+Y) recovers. The repro's "disk loss" required a forced Ctrl+S after Ctrl+Z — i.e. undo-then-save, standard editor semantics (cf. Vim undofile). Design note only: surprising vs session-scoped-undo editors; second-granularity mtime guard. Real related issues remain DM-12/DM-05. |
| 22 | **LSP-09** — "No workspace confinement: malicious server can open + modify ANY absolute file" (was cataloged MEDIUM security) | User review, Rev. 5 | **RECLASSIFIED: WORKS-AS-INTENDED.** User ruling: the editor mainly trusts its LSP servers (they are user-configured via `languages-features.json` — a user-trust element, not a hostile boundary); apply-edit/goto to absolute paths is intended behavior. The batch-A confinement fix (`a2caca2`: realpath + boundary-respecting prefix + symlink-escape refusal + deny/notify) was reverted by `c501c18` on `fix/lsp-stack`; its regression test removed with it; LSP-13's comparator and all other sibling fixes preserved byte-exact (suite 39→38/38). Entry kept as a record. |

---

## 6. Fix Priority Roadmap

Effort legend: **S** = < 1 day (localized, few lines) · **M** = ≈ 1 day (localized redesign) · **L** = multi-day (architectural). Quick wins first within each group. IDs refer to §3.

### (a) Data-loss / crash must-fix

| IDs | Fix | Effort |
|-----|-----|--------|
| DM-03 | Delete the duplicate `saveAction` in `tb_handleKey` (`file_management.c:824-825`) — one line. | S |
| TM-02/C-01 | Replace `EVENT_QUIT` on `status == NONE` with a save-as/notification flow; never quit from a save action. | S |
| DM-01 | Gate `closeFile` on `isFileEdited`; reuse the quit-popup save/discard prompt. | S |
| CO-02 | Require `--dump-state=<path>`; refuse to dump onto a file opened as a buffer; add `--help`; dedup CLI file args. | S |
| CO-03 | Move `setlastFilePosition`/`saveCurrentStateControl` inside the save-success branch; delete the assert. | S |
| TM-05 | Check `saveFileContainer`'s return in the quit popup; prompt save-as for untitled edited buffers. | S |
| LSP-01 | `LSP_PACKET_UNKNOWN` sentinel instead of `assert(false)`; zero-init `context`; return on pop failure. | S |
| LSP-10 | NULL-check `newText` (use `""` or skip the edit); validate `range` presence. | S |
| TS-06 | `if (source == NULL) return NULL;` before `ts_query_new`; init `length = 0`; **+ user notification on missing/unusable query (Rev. 6 scope)**. | S |
| DM-04 | Bound the inner loop (`buff_length + utf8_size > length` → stop/clamp), or callers allocate `length + 4`. | S |
| DM-10 | Destroy lines *before* zeroing `element_number`; zero `lines_byte_count[]`. | S |
| CO-01 | Clamp `nav_back/forward` size to `MAX_NAV_HISTORY` + NULL-check the heap array. | S |
| LSP-06 | `while` loop instead of recursion on `window/logMessage`; answer server requests during init. | S |
| CO-04 | Real poll timeout + overall deadline (~2 s) in clipboard paste; kill child + break on expiry; remove `exit(-1)`. | S |
| DM-16 | Check `fscanf` count in `getLastFilePosition`; clamp instead of asserting in `fetchSavedCursorPosition`. | S |
| TS-13 / TS-14 | NULL-tree guards at `tree_manager.c:231` + `tree_sitter_highlighter.c:150`; ACTION_NONE early-return + zero-init descriptor. | S |
| DM-12 | Check `stat()` in `saveCurrentStateControl`; skip save on failure. | S |
| TM-08 | `atexit` + signal handlers running `finalizeTerminal`/`endwin` + terminal mode reset. | S |
| DM-05 | Validate restored descriptors against buffer bounds; drop history on invalid; store/verify path hash. | M |
| TS-02 | Re-fetch the parser container after parser-loading calls, or make `ParserList` address-stable. | M |
| LSP-03 | Refuse to apply text edits when target ≠ active file (or rebuild context bound to the target). | M |
| LSP-02 | Absolute deadline across all `LSP_readPacket` phases; cap max packet size; pre-poll first read. | M |
| TM-01 | Drop the `0 → INT_MAX` sentinel; abort on `wmove` failure; size popups at the final clamped width. | M |
| DM-13 | Check every `malloc`/`realloc` in file_management/state_control; return errors on OOM. | M |

### (b) Security

| IDs | Fix | Effort |
|-----|-----|--------|
| CO-05 | Always honor `ALWIDE_ASSETS_PATH` (env overrides persisted config); gate CWD `./assets` behind an explicit opt-in flag, not build mode. | S |
| CO-07 | Keep draining bracketed paste until the `\033[201~` end marker / queue quiescence; warn on >4 MB truncation. | M |
| CO-10 | Add `O_NOFOLLOW` to the save fallback; `lstat` before EXIST-path rename (refuse or warn on symlink targets). | S |
| DM-06 | Route clipboard readers through the validating `readChar_U8FromUntrustedArray`; delete unused variants. | S |
| DM-07 | Reject `> 0x10FFFF` and surrogates in `unicode_to_utf8`; ceiling `manualUtf8Decode`; reject surrogate/overlong leads. | S |
| LSP-11 | `snprintf(dst, sizeof(dst), "%s", src)` for all signature label/doc copies. | S |
| ~~LSP-09~~ | ~~Confine apply-edit/goto targets to the workspace root (realpath prefix check); confirm before touching outside files; refuse symlink escapes.~~ **REVERTED — Rev. 5: WORKS-AS-INTENDED (the editor trusts its LSP servers)** | — |
| CO-12 | Clamp `tabulation.size` at parse (`max(1, min(size, 16))`); reject NaN/non-integer. | S |
| CO-20 | Gate `logInput`/LSP packet dumps behind an explicit verbose flag; cap log size. | S |
| TM-01 | (see (a)) — server-controlled popup content crossing into unbounded writes. | M |
| LSP-02 | (see (a)) — server-controlled UI freeze. | M |

### (c) Correctness

| IDs | Fix | Effort |
|-----|-----|--------|
| TS-01 | `ts_parser_set_included_ranges(parser, NULL, 0)` after each injected parse (or dedicated parser instance). | S |
| ~~TS-03~~ | ~~Drop `moveRight(begin)`~~ — **REFUTED (Rev. 6)**: 1-based columns, rendered range already correct. No fix. | — |
| TS-07 | Initialize `color_n`/`color_hover_n` to `DEFAULT_COLOR_PAIR` in `getThemeFromFile`. | S |
| TS-09 | Warn + skip unknown theme attribute chars instead of `exit(0)`; report truncated attrs. *(MEDIUM since Rev. 3 — moved up from hygiene.)* | S |
| TM-03 | Re-queue the key before `continue` (`ctx.peek_c = key;`) in the refresh_local_vars branch. | S |
| TM-06 | Don't register a popup when `newwin` fails; clamp popup geometry to the screen. | S |
| TM-07 | Cap `few_width` (≤ COLS − 20); re-clamp on `KEY_RESIZE`. | S |
| TM-09 | Reset `*current_column = 0` on soft wrap in `countStringFrame`; accumulate display cells. | S |
| TM-13 | Use 100 ms timeout during sequence assembly (as the comments promise); re-queue partial sequences. | S |
| LSP-04 | Revision-tag formatting requests; discard stale responses; cancel/drop on timeout; dedup pending requests. | M |
| LSP-05 | Line-buffer headers until `\r\n\r\n` (tolerate order/BOM); retry short reads; drain rejected bodies. | M |
| LSP-07 | Coalesce pending `didChange`s per URI; cap queue length; skip changes until `initialized`. | M |
| LSP-08 | Respawn dead servers (notify user); `waitpid` on death; clear response contexts in `markServerDead`. | M |
| LSP-12 | Read `detail` from the item root; replace label assert with default/skip; fix `description` truncation. | S |
| LSP-14 | Send `didClose` in `closeFile`; track per-document versions instead of hardcoded 1. | M |
| LSP-16 | Compare request ids as cJSON items (stringify both sides). | S |
| LSP-17 | NULL-check workspace path in `sendInit`/`getLocalURI`. | S |
| LSP-18 | In-memory URI scheme for untitled buffers (or disable LSP requests until a real path exists). | S |
| LSP-19 | Respond `-32601` for unsupported requests; ack `registerCapability`/`showMessageRequest`. | S |
| TM-04 | On folder delete/rename, sync/close every buffer sharing the path prefix. | M |
| CO-06 | Keep `peek_c` raw-bytes-only (proper re-injection queue) in the drag-coalescing loop. | S |
| CO-11 | mkstemp+rename workspace settings; skip `status==NONE` buffers in persistence. | S |
| CO-18 | Skip `handleNavigationHistoryEvent` when a popup consumed the key. | S |
| CO-19 | `unsigned char` clipboard read byte; EOF only via `read()` return; paste size cap. | S |
| DM-14 | Keep `tmp` at line start in `selectLine`'s clamp branch. | S |
| TS-05 | Convert char→byte columns when building `TSInputEdit` points (both branches). | M |
| TS-08 | `can_change_color()` guard + fixed-palette fallback; reuse/clip color indices. | M |
| TS-21 | Treat valueless `#set!` as boolean property; implement or drop `#offset!`; implement combined injections. | M |
| TS-04 | Exclusive viewport end row; byte-convert (or generously widen) viewport columns. | S |
| TS-15 | Size `getLineString` by actual Σ `sizeChar_U8`; keep previous `LineNode*` (O(n) scan); document/fold case. | M |
| TS-16 | `(unsigned char)` cast for `isspace`; treat selection end as half-open (skip `end_row` at column 0). | S |
| TM-11 | Pad drawn lines with spaces or `werase(ftw)` at repaint start. | S |
| TM-12 | Measure display cells; clamp status target column; truncate left string. | S |
| TM-15 | Consume gutter clicks unconditionally. | S |
| TM-16 | Uncomment `size = 1;` in the wide-char edge replacement. | S |
| TM-18 | Clamp popup `height ≥ 1`; anchor above the cursor when there's no room below. | S |
| CO-13 | Unique temp file per clipboard copy; unlink after child exit (or serialize via a long-lived helper). | M |

### (d) Hygiene (dead code, build, tests, perf)

| IDs | Fix | Effort |
|-----|-----|--------|
| CO-09 | Scan `alwide.log` for sanitizer markers in the harness; add CLI/workspace/save-failure/fragmented-paste/LSP-mock tests; test release in CI. | M |
| CO-14 | Repair `test_file.c`/`test_line.c` includes and wire into `make test`, or delete them + their targets. | S |
| CO-08 | `make install` refuses/forces explicit `MODE=release`; `$(filter release,...)` goal matching; TRACK_FILE computed after all variables; no parse-time writes. | M |
| CO-15 | Publish assets zip from a must-succeed job; `fail_on_unmatched_files: true`; ship + verify SHA256SUMS. | S |
| CO-16 | Nix: proper cargo dependency fetching, version from tag, `checkPhase` running `make test`. | M |
| CO-17 | `isDir`: zero-init + check `stat`; use `getcwd` (validated `$PWD` fallback). | S |
| DM-08 / DM-09 / DM-11 | Fix the convention/cache/wrong-node defects or delete the dead functions + declarations. | S |
| TM-10 | Fix the dead `#else` scope (use `fc->*`) or delete it; drop `move_physical_cursor`. | S |
| TM-14 | Track side-button state outside `bstate` or drop the feature. | M |
| TM-17 | Delete dead synthesized-release code and per-frame stderr prints; implement outside-click close for diagnostics/hover popups. | S |
| TS-10 | `%255s`/`%9s` field widths; report malformed theme lines. | S |
| TS-11 | Check `regcomp`; skip + warn on failure; replace `\d` with `0-9` in bundled queries. | S |
| TS-12 | Heap-allocate (or cap at 64 KiB) predicate content buffers. | S |
| TS-17 | Validate pair lengths at config load (`strlen(open)+strlen(close) < sizeof(combined)`). | S |
| TS-18 | Geometric descriptor-array capacity growth seeded from `maximum_size_history`. | M |
| TS-19 | NUL-terminate `injection->lang_id` after `strncpy` (or zero-init the array). | S |
| TS-20 | Cap injection depth (≤ 8); clamp the priority computation. | S |
| LSP-13 | Return 0 for equal positions in `compareTextEdit`; stable secondary key. | S |
| LSP-15 | `free(context.payload)` on all early-return response paths. | S |
| DM-15 | `iscntrl((unsigned char)c)` in `insertCharArrayAtCursor`. | S |
| DM-17 | Strict lead-byte classification (reject stray continuations/overlongs) or error-return `utf8_size`. | S |
| DM-16 root | (listed under (a) via DM-16) also fix `viewport_history.c` unchecked `fscanf`. | S |

**Suggested sequencing:** the (a) group's S-effort items (~19 fixes, mostly one-to-few-line changes) eliminate every dynamically-proven data-loss path and the most obvious crash primitives in days of work; TS-02/LSP-03/LSP-02/TM-01 are the M-effort crash/corruption fixes; (b) closes the repo-RCE and boundary-validation gaps; (c) restores highlighting/input correctness; (d) makes the test harness able to *keep* it fixed (CO-09 first among hygiene items — it's the only defense against regression).

---

*End of consolidated report. Per-bug full proofs, verbatim ASAN traces, and runnable repros: `analysis/reports/07_bug_verification.md` and `analysis/repro/`. Module-level detail: `analysis/reports/02..06`.*
