# LSP-01 fixlog — Orphan/duplicate server responses: release-path UB + debug abort in `responseDispatcher`

- **Status:** DONE
- **Commit:** `8627bef` on `fix/lsp-stack` (on top of `70454cb` / LSP-02, `088f2b0` / LSP-05)
- **Catalog:** `analysis/02_bugs.md` §3 LSP-01 (HIGH, ⚡DYNAMIC-PROVEN)
- **Scope ruling applied:** Rev. 4 — debug-build asserts are intentional fail-fast tripwires.
  The catalog fix's first half (return `LSP_PACKET_UNKNOWN` instead of `assert(false)` in
  `LSP_getPacketType`) is **OUT OF SCOPE and untouched**. Only the release-path UB half was fixed:
  graceful orphan-response drop + zero-init dispatcher context.

## What changed and why

### `src/advanced/lsp/lsp_response_dispatcher.c` (only source file touched; `lsp_client.c` NOT touched)

In `responseDispatcher()`, a server response whose id matches no pending request context
(orphan / late duplicate) made `LSP_popResponseContext` fail; the code then:

- **debug/ASAN:** hit `assert(pop_result)` → SIGABRT, one bogus packet kills the editor;
- **release (`NDEBUG`):** kept dispatching through a **stack-garbage `LSP_ResponseContext`** —
  `strcmp` over 4096 uninitialized `file_name` bytes (plus `method`/`payload` pointers) ran
  until segfault or silently misrouted the response to another handler/file.

Fix (release-path safety / graceful orphan-response drop):

- **`LSP_ResponseContext context = {0};`** — zero-init, so even if a future path dispatched
  without a successful pop, nothing could ever run on stack garbage.
- **Early return when `pop_result == false`, BEFORE any `strcmp`/dispatch**: the orphan is
  dropped and logged via `notifyUser(NULL, LOG_DEBUG, "LSP Response: dropped orphan response
  for id %lu (no matching request context).", id)` (stderr → `alwide.log` in debug builds;
  no popup: LOG_DEBUG is below the notification threshold).
- The former `assert(pop_result)` became unreachable dead code once the early return was
  introduced; per the scope ruling ("keeping it or removing it are BOTH acceptable") it was
  replaced by the graceful check. The commit is framed strictly as release-path safety /
  graceful drop — the **intentional** `assert(false)` in `LSP_getPacketType`
  (`lsp_client.c` ~:878, packets with neither id nor method) is **untouched** and still aborts
  debug builds by design.

Matched responses are unaffected: successful pop → identical dispatch path as before.

### `tests/e2e/test_lsp_orphan_response.py` (new committed regression test)

PTY e2e test, same pattern as `test_lsp_resync.py` / `test_lsp_deadline.py` (embedded fake
`clangd` in the harness mock bin dir). The fake server completes the `initialize` handshake,
then right after `initialized` injects the catalog's orphan shape — a response with an id no
request ever used (`{"jsonrpc": "2.0", "id": 999999, "result": null}`; real request ids start
at 1 and increment) — followed by a `window/logMessage` notification carrying a unique marker.

Assertions:
1. server log shows `INJECTED ORPHAN` (handshake survived, orphan injected);
2. `"dropped orphan response"` appears in `alwide.log` (graceful drop executed) **and** the
   marker appears (the dispatch loop survived the orphan and still processed the packet sent
   right after it — liveness proof);
3. clean quit: exit code 0, file untouched (cursor keys only);
4. ASAN gate: no `AddressSanitizer`/`LeakSanitizer`/`runtime error:` in `alwide.log`
   (the harness's `quit()` additionally scans the PTY output).

**Test-robustness note (harness hazard found during development):** after the editor SIGABRTs,
the harness's `os.write()` to the PTY master can **block forever** on this machine (observed
live: gdb stack `os_write → write`, `/proc/<pid>/syscall` = `write(3, ..., 3)` on the pts fd,
child `[al] <defunct>`; a plain `sleep`-child PTY experiment did NOT reproduce it — it is
ncurses/raw-mode-session-state dependent). The first version of the test hung on BASE because
of this. The committed test is guarded:
- `O_NONBLOCK` on the PTY master right after start → a write that would block raises
  `BlockingIOError` (caught) instead of hanging;
- `/proc/<pid>/stat` liveness check (state `Z` = dead) **before every send**, with a 0.2 s
  grace + final log re-read on the death paths so the BASE failure message contains the
  assert evidence.
Sibling agents writing crash-scenario tests should use the same guards (or fix the harness).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` — clean; forced recompile of `lsp_response_dispatcher.o` produced
   **0** lines matching `warning|error`.
2. **`make test`:** **18/18 OK** (17 previous — incl. `test_lsp_resync`, `test_lsp_deadline` —
   plus the new `test_lsp_orphan_response`), `Ran 18 tests in 17.023s / OK`. Run twice
   (pre-commit and post-commit): both green.
3. **Test discrimination (BASE fails, fix passes):** with the pre-fix source
   (`git show 70454cb:src/advanced/lsp/lsp_response_dispatcher.c`, temporarily swapped in and
   rebuilt), the new test **FAILED** (`Ran 1 test in 0.275s / FAILED (failures=1)`) — the
   failure message carries the evidence: the orphan packet dump in `alwide.log` followed by
   `al: src/advanced/lsp/lsp_response_dispatcher.c:23: void responseDispatcher(...):
   Assertion 'pop_result' failed.` (SIGABRT — the editor died on the orphan). With the fixed
   source restored and rebuilt: **PASS** in 0.303 s. Working tree restored afterwards
   (`git diff` verified: only the intended fix + the new test in the commit).
4. **Behavioral proof (gate 5a):** the e2e test IS the proof — orphan dropped gracefully,
   editor stays alive (marker packet after the orphan is processed), no abort, clean quit
   with exit code 0, file untouched. The out-of-scope `repro_lsp01.c` getPacketType-abort
   scenario was deliberately NOT used/modified (intended behavior per the ruling).
5. **ASAN gate:** debug+ASAN build; no sanitizer markers in `alwide.log` (asserted by the
   test) and none in PTY output (harness `quit()`); editor exits 0 (LSAN-clean exit). The
   orphan-drop path leaks nothing: the pop failed, so there is no popped context/payload to
   free; the packet cJSON is freed by the caller (`LSP_dispatchOnReceive` →
   `cJSON_Delete(packet)`).
6. **Stability:** 3 consecutive runs of the new test: OK, OK, OK.

## Caveats / notes for sibling agents

- **LSP-15 overlap (payload leaks, `lsp_response_dispatcher.c`):** the NEW orphan-drop early
  return is **not** a leak site (nothing was popped — no context, no payload). The
  pre-existing LSP-15 leak sites are unchanged and still need `free(context.payload)`:
  the file-not-found return, the server-`error` response branch, and the unknown-method
  branch. Note my change shifts those lines by **+9** (old `:26-29`/`:33-43`/`:74-76` →
  old+9).
- **LSP-10 (`strdup(NULL)`, `lsp_client.c:1158-1163`):** untouched — `lsp_client.c` was not
  modified by this fix at all.
- **LSP-16 (string request ids):** string-id responses previously landed on this exact
  pop-failure path (crash/UB); with this fix they are now dropped gracefully as orphans.
  The id-matching defect itself (NaN→`(unsigned long)` UB) remains LSP-16's territory.
- **LSP-06 (init-phase requests dropped / `window/logMessage` recursion):** untouched.
- **Intentional assert kept:** `LSP_getPacketType`'s `assert(false)` for packets with neither
  `id` nor `method` (~`lsp_client.c:878`) still aborts debug builds — per the Rev. 4 ruling
  this is intended fail-fast; do not "fix" it in a later pass. The committed test deliberately
  uses a well-formed orphan (id present, method absent) so it never depends on that assert.
- **Duplicate-response semantics:** `LSP_popResponseContext` pops the first context matching
  the id; a duplicate arriving while the original context is still pending pops it normally
  (unchanged), and a duplicate arriving after the context was consumed — the catalog's
  "answers a request id twice" trigger — is now dropped gracefully by this fix.
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp01/` —
  `dispatcher_fixed.c` (backup used for the discrimination swap), `base_test_run*.txt`,
  `fixed_test_run.txt`, `make_test*.txt` transcripts, `pty_exp.py` (PTY-write-hang probe).
- `analysis/fixlog/` remains untracked/unstaged; the commit contains exactly
  `src/advanced/lsp/lsp_response_dispatcher.c` + `tests/e2e/test_lsp_orphan_response.py`.