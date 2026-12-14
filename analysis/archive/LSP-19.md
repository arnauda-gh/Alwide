# LSP-19 fixlog — Server-originated requests answered incorrectly or ignored

- **Status:** DONE
- **Commit:** `114c260` on `fix/lsp-stack` (on top of `522e2c3` / LSP-18) — exactly one commit,
  5 files, +413/-24.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-19 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Expected-file exceptions:** `src/advanced/lsp/lsp_client.h` (header declaration for the new
  shared helper) — the catalog's "as needed" clause. New test:
  `tests/e2e/test_lsp_server_requests.py`.

## What changed and why

Catalog line numbers were stale (LSP-16 moved `handleServerRequest` to `lsp_dispatcher.c:16-45`;
relocated by symbol).

### `src/advanced/lsp/lsp_client.c` — NEW `LSP_buildServerRequestAnswer` (before `LSP_sendResponse`)

Single source of truth for the canonical answer to a server-originated REQUEST
(method+id packet; `workspace/applyEdit` excluded — the dispatcher owns it):

- `"id"`: the request's id **item echoed verbatim** (LSP-16 contract — string and numeric ids
  both survive, so the server can match its own request).
- `window/showMessageRequest` → `"result": null`: the sanctioned minimal ack (no TUI choice
  popup — the editor has no modal prompt infrastructure; erroring instead would stall servers
  that await a pick).
- `client/registerCapability` / `client/unregisterCapability` → `"result": null`:
  **ack-and-ignore** — the editor implements no dynamic capability registration, so there is
  no bookkeeping to do (documented in code + here).
- anything else → `"error": {"code": -32601, "message": "MethodNotFound"}` per JSON-RPC 2.0.
  Pre-fix unknown requests got `result: null` — a *success* the editor never performed.
- Returns a NEW cJSON object (caller prints/sends/deletes); NULL only on OOM. No persistent
  allocations.

### `src/advanced/lsp/lsp_client.c` — `LSP_initializeServer` init wait loop

Upgraded LSP-06's blanket `result: null` stop-gap to the same proper per-method answers via
`LSP_buildServerRequestAnswer`. Still sent **directly** via `_LSP_sendPacketInternal(...,
LSP_RESPONSE, 0)` — routing through `LSP_sendPacket`/`LSP_sendResponse` while `is_init_done`
is false would queue the answer and recreate the stall LSP-06 removed. Notifications (incl.
`$/progress`) are still consumed unanswered — correct per spec.

### `src/advanced/lsp/lsp_dispatcher.c` — `handleServerRequest`

`workspace/applyEdit` branch untouched. The old else-branch (`fprintf "NOT SUPPORTED"` +
`LSP_sendResponse(lsp, id_item, NULL)` for *everything*) is replaced: build the answer with
`LSP_buildServerRequestAnswer`, print, send via `LSP_sendPacket(lsp, NULL, text,
LSP_RESPONSE)` (same path `LSP_sendResponse` uses internally — pending-lock/closing checks),
free. Logs an `LSP-19:` stderr marker. Post-init this is the dispatcher path; the init window
is covered above, so **no server request can stall or die waiting** in either window.

### `src/advanced/lsp/lsp_notification_dispatcher.c` — `notificationDispatcher`

`$/progress` is a NOTIFICATION per the LSP spec (no id → nothing to answer; answering it would
be a protocol violation). Added an explicit consume-and-drop branch **before** the file lookup
(its params carry no `textDocument` uri, so the lookup could never resolve it — pre-fix it fell
through to a misleading "no file"/"NOT SUPPORTED" debug log). The editor does not consume
progress reports; ack-and-ignore is the sanctioned behavior.

### `src/advanced/lsp/lsp_client.h`

Declaration + doc comment for `LSP_buildServerRequestAnswer`.

### `tests/e2e/test_lsp_server_requests.py` (new committed regression test)

PTY e2e, harness pattern of `test_lsp_log_message_flood.py` / `test_lsp_workspace_confinement.py`
(O_NONBLOCK PTY master, `/proc/<pid>/stat` liveness, select()-bounded fake-server waits, no
test modifies existing tests). Fake server:

- **Phase A (during `initialize`, before the init result):** unknown request `window/fooBarBaz`
  (id 919001), `window/showMessageRequest` (919002), `client/registerCapability` (919003),
  `client/unregisterCapability` (919004) — each sent, then a bounded (8 s) `select()` wait that
  records the answer's exact shape; then a `$/progress` notification (nothing to answer).
- **Phase B (right after `initialized`, dispatcher path):** unknown request (919005) +
  `window/showMessageRequest` (919006) + `$/progress`.

Assertions: all six answer shapes present (`ERROR_-32601` for the unknowns in BOTH windows,
`RESULT_NULL` for the three ack methods during init), no `WAIT_TIMEOUT`, no `UNEXPECTED`
shapes, handshake completed, editor alive, quit clean, document unchanged, no sanitizer markers
in `alwide.log` / PTY stream.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** clean. Rebuild after touching the three modified .c files and filtering the
   transcript for `warning|error` (excluding `-D_SHOW_ERROR`): **0** lines.
2. **BASE-vs-fix discrimination (gate 5a):** temporarily replaced the four modified source
   files with `git show 522e2c3:...` (parent = pre-fix HEAD), rebuilt, ran the new test:
   `Ran 1 test in 0.110s / FAILED (failures=1)` —
   `AssertionError: 'ANSWER INIT 919001 ERROR_-32601' not found in ...`. The BASE server log
   shows the cataloged behavior: unknown requests (919001 init-window, 919005 post-init)
   answered `RESULT_NULL` instead of `-32601`. (The catalog's "never answered / NOT SUPPORTED"
   state for showMessageRequest/registerCapability predates LSP-06, which null-answers them as
   a stop-gap — documented in `analysis/fixlog/LSP-06.md`; the residual BASE defect is the
   wrong success answer + no distinct handling.) Transcript: `/tmp/opencode/lsp19_base_test.txt`.
   Restored the fixed sources, `cmp`-verified all four byte-identical (`CMP OK` ×4), rebuilt.
3. **New test on fix:** `timeout 120 python3 -m unittest
   tests.e2e.test_lsp_server_requests` → **OK**, repeated 3× consecutively: OK / OK / OK.
   LSP-06's flood test (asserts the init-window answer this fix upgrades) re-run standalone:
   **OK**.
4. **`make test`:** **35/35 OK** (34 previous — incl. all seventeen `test_lsp_*` and the LSP-06
   flood test — plus the new `test_lsp_server_requests`), `Ran 35 tests in 49.475s / OK`.
5. **ASAN gate:** the new test asserts no `AddressSanitizer`/`LeakSanitizer`/`runtime error:`
   markers in `alwide.log` and the harness `quit()` scans the PTY stream; editor exits 0. The
   fix adds no persistent allocations: every answer's cJSON object and printed text are freed
   immediately after the send, in both windows.
6. **Tree hygiene:** the commit contains exactly the four source files + the new test; the
   pre-existing dirty submodules (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`),
   `analysis/repro/transcripts/lsp03_*` noise, `analysis/PIPELINE_PLAN.md`/`STATUS.md`, and
   this untracked fixlog were never staged.

## Caveats / notes for siblings

- **LSP-14 (NEXT and LAST):** this fix does **not** touch `closeFile`/`didClose`, server
  shutdown, `lsp_emitter.c`, the applyEdit path (`gui_updateGUI`), response contexts, the
  pending queue, or formatting/completion. The only behavioral changes are the answer *shape*
  for server-originated requests (both windows) and the `$/progress` early return in
  `notificationDispatcher` (placed BEFORE the uri lookup — `textDocument/publishDiagnostics`
  handling is byte-identical after it). If LSP-14 involves the emitter or buffer-close LSP
  teardown, note that `notificationDispatcher`'s stale-buffer guard (`computed_data == NULL`)
  is untouched and still sits after the uri lookup.
- **`window/workDoneProgress/create`** (mentioned in LSP-16's comment as a real
  server-originated request) is NOT in the catalog scope: it now gets `-32601` (valid JSON-RPC;
  servers may fall back to polling). Adding it to the ack list would be a one-line change in
  `LSP_buildServerRequestAnswer` if ever needed.
- **`$/cancelRequest`:** also a server-originated notification, not handled (falls to the
  "NOT SUPPORTED" debug log). The editor's own requests are answered by servers, not cancelled
  via this path in practice; out of LSP-19 scope.
- **Shared helper contract:** `LSP_buildServerRequestAnswer` must NOT be called for
  `workspace/applyEdit` packets (it would -32601 them); the dispatcher intercepts applyEdit
  first. Keep that ordering if the dispatcher is ever restructured.
- **Line shifts:** `lsp_client.c` net +60 (helper block before `LSP_sendResponse`, init loop
  slightly shorter); `lsp_dispatcher.c` +12; `lsp_notification_dispatcher.c` +9. Relocate by
  symbol.
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp19_base_test.txt`,
  `/tmp/opencode/lsp19_fixed_backup/`. `analysis/fixlog/` remains untracked and unstaged.
