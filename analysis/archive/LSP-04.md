# LSP-04 fixlog — No cancellation/staleness checks: late formatting overwrites typed edits; Ctrl+S saves before formatting lands

- **Status:** DONE
- **Commit:** `3fa4503` on `fix/lsp-stack` (on top of `b7a9503` / LSP-03) — exactly one commit,
  8 files, +724/-0 (purely additive).
- **Catalog:** `analysis/02_bugs.md` §3 LSP-04 (HIGH, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Scope:** core requirements (a) staleness discard + (b) de-dup. Completion staleness
  (`$/cancelRequest` / per-keystroke sequence guard) deliberately NOT built — documented as
  follow-up below, per the scope ruling ("do NOT build cancellation infrastructure").
- **Rev. 4:** N/A — `editor_input.c` was NOT touched at all (the CO-03 `assert(io_file->status
  == EXIST)` at :724 and the whole Ctrl+S handler are byte-identical; `git diff` = 0 lines).

## Mechanism chosen and why

Three composing pieces, all on the formatting path (the catalog's proven data-loss path):

1. **Per-file monotonic edit counter + request-time snapshot (staleness guard).**
   `LSP_Data` gains `edit_count` (bumped on EVERY buffer mutation — the single chokepoint
   `saveAction`/`undo`/`redo` → `globalOnStateChange` → `onStateChangeLSP` funnels typing,
   deletion, paste, undo/redo, auto-pairs, comment toggle AND LSP-applied edits through it)
   and `formatting_guard` (snapshot of `edit_count` taken when a formatting request is sent).
   `receiveFormattingData` discards the response (LOG_DEBUG marker, before any allocation)
   when the snapshot no longer matches the counter: the buffer changed after the request, so
   the server's edits were computed against an older state and applying them would silently
   discard the newer text. This covers the **async Ctrl+R path where nobody waits**
   (type-during-latency → discard) and any other edit-during-latency sequence, on BOTH
   Ctrl+S and Ctrl+R flows. Chosen over a content fingerprint (O(buffer) per request/arrival)
   and over hooking every edit site (invasive); the counter is the catalog's own suggestion.
2. **De-dup of pending formatting-family requests.** `askFormatting` / `askOnTypeFormatting`
   skip sending when a `textDocument/formatting` OR `textDocument/onTypeFormatting` context
   for the same file is already pending (new `LSP_hasPendingRequestForFile`, pure list scan,
   no `LSP_isServerReady` gate so de-dup stays conservative). The de-dup is deliberately
   shared across BOTH methods: the guard is a single per-file slot, so at most one
   formatting-family request may be in flight per file — otherwise a response could be
   checked against another request's snapshot (stale overwrite would return). Consequence:
   repeated Ctrl+R mashing sends exactly one request (verified: 5 presses → 1 request).
3. **Ctrl+S wait-timeout context drop.** `waitForLspResponse` now tracks whether it timed
   out; on timeout it unregisters the active file's pending formatting-family response
   contexts (new `LSP_dropResponseContexts`, unlink + free payload + free context). The
   server may still answer; the late response then hits **LSP-01's orphan-drop** naturally
   ("dropped orphan response for id N") instead of being applied over the just-saved buffer.
   This fixes the "Ctrl+S saves the *unformatted* buffer, response lands later" case even
   when the user typed nothing (guard alone would pass there): saved state stays consistent
   with the buffer. No `$/cancelRequest` is sent (scope: no cancellation infrastructure) —
   the drop is purely client-side.

Design notes / edge semantics:
- `formatting_guard` initializes to `ULLONG_MAX` (sentinel "no request recorded for this
  buffer generation"): a response arriving without a matching recording (e.g. a stale context
  surviving a file close + reopen within the response latency) is discarded, not applied.
- The guard check runs in `receiveFormattingData` (AFTER the dispatcher popped the context
  and AFTER LSP-03's wrong-file refuse) — it composes with LSP-01 orphan-drop, LSP-03
  refuse-drop and LSP-10 skip-chokepoint; none of them were touched.
- Undo/redo during latency bumps the counter → discard (correct: buffer changed). A redo
  that restores the exact requested state also discards (conservative, safe direction).
- The formatting application itself bumps the counter via `saveAction` — after the guard
  check for that response, so no self-conflict; the next request re-snapshots.

## Changes per file:function

- `src/advanced/lsp/lsp_handler.h` — `LSP_Data`: + `unsigned long long edit_count`,
  `formatting_guard` (+ comment block). **Exception to expected-files list** (struct home).
- `src/advanced/lsp/lsp_handler.c` — `setLspDatas`: init `edit_count = 0`,
  `formatting_guard = ULLONG_MAX` (+ `<limits.h>`). **Exception** (init site).
- `src/advanced/lsp/lsp_emitter.c` — `onStateChangeLSP`: `data->edit_count++` at the very
  top, before the `!is_enable` / server-not-ready early returns (the counter must track
  edits regardless of LSP state). **Exception** (the bump site — audited: every mutation
  path funnels through `saveAction`/`undo`/`redo` → `globalOnStateChange` → here;
  `ctx->payload_state_change` is initialized by `initDefaultContext`'s `refresh_local_vars`
  + first `runPostProcessing` before any edit can occur).
- `src/advanced/lsp/lsp_client.h` / `.c` — new `LSP_hasPendingRequestForFile` (:942) and
  `LSP_dropResponseContexts` (:960), placed next to `LSP_hasPendingRequest`/
  `LSP_clearResponseContext`. **Expected file.**
- `src/advanced/lsp/lsp-features/lsp_formatting.c` — new static helper
  `hasPendingFormattingForFile` (:15); `receiveFormattingData` (:20): staleness discard at
  the top (before any allocation → no leak site); `askFormatting` (:66): de-dup + guard
  snapshot; `askOnTypeFormatting` (:99): de-dup + guard snapshot inside `if (is_trigger)`.
  **Expected file.**
- `src/core/editor_lsp.c` — `waitForLspResponse` (:52): `timed_out` tracking + on-timeout
  drop of the active file's formatting-family contexts (all servers) + LOG_DEBUG marker
  "dropped %d pending formatting request context(s) for '%s' after the %d ms wait timed
  out." **Expected file.** The Ctrl+S handler itself (`editor_input.c:708-729`) is UNTOUCHED
  — the drop lives entirely inside the wait function (clean seam for batch B, see below).
- `tests/e2e/test_lsp_stale_formatting.py` — new committed regression test (568 lines).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` — clean; forced recompile of all 7 changed files produced **0** lines
   matching `warning|error` (both fixed and BASE-swap builds).
2. **`make test`:** **22/22 OK** (21 previous incl. the six `test_lsp_*` — plus the new
   `test_lsp_stale_formatting`), `Ran 22 tests in 27.7s / OK` pre-commit and post-commit.
   New test run 4× consecutively: OK, OK, OK, OK (~8 s each).
3. **Test discrimination (BASE fails, fix passes):** with the pre-fix HEAD sources of ALL
   7 changed files temporarily swapped in (`git show HEAD:…`, `git diff -- src/` = 0) and
   rebuilt, the new test **FAILED** (`Ran 1 test in 32.8s / FAILED (failures=1)`) — the
   failure message carries the catalog's data-loss proof:
   `AssertionError: 'TYPED_DURING_LATENCY' not found in 'ALWIDE_LSP04_EVIL_STALE\n' :
   LSP-04 data loss: the typed text typed during the formatting latency was overwritten`.
   Fixed sources restored + rebuilt: **PASS** in 7.9 s. Working tree verified afterwards
   (commit contains exactly the 8 intended files; `analysis/` transcript noise and the two
   dirty submodules never staged).
4. **Behavioral proof (gate 5a)** — `/tmp/opencode/lsp04/evidence_lsp04.py` (scratch,
   uncommitted) runs the same scenario and prints the evidence bundle. Fake formatter
   delays 1.5 s (≫ the 200 ms Ctrl+S budget); whole-document replacement edits keyed by
   target file. **Fixed build:**
   - server saw exactly **3** formatting requests (a×1, b×1 despite 5 mashed Ctrl+R, c×1);
   - markers: `dropped stale formatting edits for '.../a_lsp04.c' (buffer edited since the
     request).` + `dropped 1 pending formatting request context(s) for '.../c_lsp04.c'
     after the 200 ms wait timed out.` + `dropped orphan response for id 24 (no matching
     request context).` (LSP-01 composition);
   - buffers: `a='TYPED_DURING_LATENCYORIGINAL_LINE\n'` (typed text intact, no stale
     marker), `b='ALWIDE_LSP04_FORMAT_ONCE\n'` (exactly one edit set), `c='C_ORIGINAL_LINE\n'`
     `edited=False` (late response never landed; save state consistent);
   - disk: a/b untouched (never saved), c = the saved pre-response state.
   **BASE build (same scenario):** **7** requests (b×5 stacked), **zero** drop markers,
   buffers `a='ALWIDE_LSP04_EVIL_STALE\n'` (typed text overwritten — the catalog's data
   loss), `c='ALWIDE_LSP04_LATE_EVIL\n'` (response applied over the saved buffer), all
   three files marked edited. Transcripts: `/tmp/opencode/lsp04/`.
5. **ASAN gate:** debug+ASAN build; the test asserts no `AddressSanitizer`/`LeakSanitizer`/
   `runtime error:` in `alwide.log` and scans the PTY stream; editor exits 0 (LSAN-clean).
   No new leak sites: the stale-drop returns BEFORE any allocation; `LSP_dropResponseContexts`
   frees each dropped context's payload + the context itself (formatting payloads are NULL;
   `free(NULL)` safe); the guard fields are value members (no allocation).

## Caveats / notes for sibling agents

- **Batch B (DM-01/TM-02) — Ctrl+S region seams:** `editor_input.c` is byte-identical to
  BASE (the CO-03 assert and the whole handler untouched). The LSP-04 behavior lives in
  `waitForLspResponse` (editor_lsp.c:52): it now (1) reports timeout via the `timed_out`
  flag and (2) on timeout unregisters the ACTIVE file's formatting-family contexts before
  returning. If DM-01/TM-02 rework the save prompt/closeFile flow or change WHEN the save
  happens relative to the wait, keep the drop inside the wait (or re-home it somewhere that
  runs before the save) — the invariant is "after a timed-out wait, no late formatting
  response may mutate the buffer that was just saved". The LOG_DEBUG markers
  ("pending formatting request context(s)", "dropped orphan response") are asserted by
  `tests/e2e/test_lsp_stale_formatting.py` phase 3 — renaming them breaks that test.
- **LSP-01/LSP-03/LSP-10 composition (all intact):** orphan-drop (LSP-01) is the late
  response's fate after the timeout drop; LSP-03's wrong-file refuse runs BEFORE my stale
  guard in the dispatcher (both drop markers can appear in one session — different reasons);
  LSP-10's skip-chokepoint is downstream of the guard (stale responses never reach it).
- **Line shifts (this commit):** `lsp_client.c` +43 lines inserted after `LSP_hasPendingRequest`
  (old :938) → everything below shifts +43: `LSP_requestFormatting` :2313→:2356,
  `LSP_requestOnTypeFormatting` :2339→:2382 (catalog's stale `lsp_client.c:1955-1973`
  reference is long gone; relocated by symbol). `lsp_handler.h` +11 in the `LSP_Data`
  struct; `lsp_formatting.c` +48 (now: helper :15, `receiveFormattingData` :20,
  `askFormatting` :66, `askOnTypeFormatting` :99); `editor_lsp.c` +27 (`waitForLspResponse` :52);
  `lsp_emitter.c` +9 (`onStateChangeLSP` :26); `lsp_handler.c` +7. `editor_input.c`,
  `lsp_response_dispatcher.c`, `lsp_tools.c`, `lsp_completion.c` UNTOUCHED — their catalog
  line numbers remain valid.
- **Behavior change to be aware of (intended):** on-type formatting is now suppressed while
  ANY formatting-family request is in flight for the same file (single-slot guard invariant,
  see mechanism #2). With real servers this means at most one onType request per file in
  flight; the next trigger after resolution works normally.
- **Known residual edge (documented, not fixed — out of catalog scope):** if an onType
  request is in flight when Ctrl+S is pressed, `askFormatting` de-dups (skips the full
  request) and `waitForLspResponse`'s `hasPendingFormatting()` only tracks
  `textDocument/formatting`, so the wait can exit immediately and the onType response may
  land AFTER the save (guard still protects it against typing-during-latency). Pre-existing
  wait semantics; restructuring the Ctrl+S flow is explicitly out of scope (batch B zone).
- **Dedup is conservative on server transitions:** a lingering context (server just died)
  keeps de-dup active until `LSP_clearResponseContext` runs (server close/reset at
  `lsp_client.c:242`) — a hung formatter blocks further Ctrl+R for that file until it
  answers or the server resets. Safe direction (no stacking), self-healing.
- **FOLLOW-UP (not built, per scope ruling): completion staleness.** Per-keystroke
  completions are still never cancelled (`$/cancelRequest` never sent); out-of-order
  completion responses can repopulate the popup with stale results. Cheapest sound approach
  if someone picks it up: the same pattern as formatting — a `completion_guard` snapshot in
  `LSP_Data` set in `askCompletion` (lsp_completion.c:69, the single `LSP_requestCompletion`
  caller) and checked in `receiveCompletionData` (the single completion-response sink)
  against `edit_count`; responses arriving after further edits are dropped. Needs its own
  test coverage (note `test_lsp_oversized_signature.py` types `f(` into an LSP file —
  completion/signature interactions there must stay green). Do NOT bundle with other fixes.
- **LSP-15 (payload leaks):** untouched; my drop function frees payloads generically, but
  the pre-existing LSP-15 sites (dispatcher file-not-found / error / unknown-method
  returns) remain. Note the dispatcher's file-not-found return still leaks a popped
  context's payload for hover/goto (pre-existing; formatting payloads are NULL there).
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp04/` — fixed-source backups
  used for the discrimination swap (`*.fixed`), `commit_msg.txt`, `evidence_lsp04.py`,
  build transcript. `analysis/fixlog/` remains untracked/unstaged; the commit contains
  exactly the 7 source files + `tests/e2e/test_lsp_stale_formatting.py`.