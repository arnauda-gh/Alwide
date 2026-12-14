# LSP-06 fixlog — Unbounded `window/logMessage` recursion; server requests during init dropped

- **Status:** DONE
- **Commit:** `858e90d` on `fix/lsp-stack` (on top of `2cf0315` / LSP-12) — exactly one commit,
  2 files, +331/-26.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-06 (MEDIUM, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Expected-file exceptions:** none. The source change is confined to
  `src/advanced/lsp/lsp_client.c`; the new regression test is
  `tests/e2e/test_lsp_log_message_flood.py`.

## What changed and why

Catalog line numbers were stale (relocated by symbol: `LSP_readPacketAsJSON` is now at
`:673-710`; the init wait loop is inside `LSP_initializeServer` at `:1178-1214`).

### `src/advanced/lsp/lsp_client.c` — `LSP_readPacketAsJSON`

- Replaced the self-call that consumed each `window/logMessage` by recursing with
  `return LSP_readPacketAsJSON(server, block)` with an iterative `while (true)` drain.
- The old chain kept one stack frame per queued log message. A 50,000-message burst
  under the debug+ASAN build overflowed the init thread's stack and killed the editor
  (BASE proof below). The new loop parses, logs, frees, and continues in constant stack
  space; the only stack growth is per packet read/parse call, which returns before the
  next iteration.
- Semantics are otherwise unchanged: non-log packets, parse failures, pipe EOF/errors,
  and the existing non-blocking `poll` behavior are preserved. The `block` argument is
  still honored on every iteration, exactly as the recursive call did.

### `src/advanced/lsp/lsp_client.c` — `LSP_initializeServer` init wait loop

- Server-originated requests arriving before the `initialize` response are no longer
  deleted unanswered. The loop now sends the smallest legal JSON-RPC answer:
  `{"jsonrpc":"2.0","id":<request-id>,"result":null}`.
- The answer is sent through `_LSP_sendPacketInternal(..., LSP_RESPONSE, 0)`, **not**
  `LSP_sendPacket`/`LSP_sendResponse`: those queue non-`initialize` packets until
  `is_init_done`, which is precisely the stall this stop-gap prevents.
- This is deliberately a minimal stop-gap, not protocol support. It does **not** implement
  `-32601 MethodNotFound`, `window/showMessageRequest`, or real
  `client/registerCapability` registration handling; those remain LSP-19's job. The code
  comment says so explicitly.
- Notifications during init are still consumed without a response (correct: notifications
  have no id and must not be answered).

### `tests/e2e/test_lsp_log_message_flood.py` (new committed regression test)

PTY e2e using the existing harness pattern (embedded fake `clangd` in the mock bin dir,
O_NONBLOCK PTY master, `/proc/<pid>/stat` liveness checks, bounded deadlines). The fake
server:

1. sends `client/registerCapability` (id `900006`) during `initialize` and waits for an
   answer with a 5 s `select()` deadline;
2. streams 50,000 `window/logMessage` packets (built as one byte stream so the test stays
   fast; the client still parses every packet);
3. only then sends the `initialize` result.

The test asserts the editor survives, the flood completed, the server observed the
init-time request answer, no wait timeout occurred, the handshake finished, the document
is unchanged, quit exits cleanly, and no sanitizer marker appears in the PTY stream or
`alwide.log`.

**Discrimination:** on BASE (`2cf0315`) the editor dies during the flood and the test
fails at the liveness assertion; on the fix it passes in ~2.4-2.5 s. The same scenario
also proves the init-answer path: BASE never answers the request (the server would time
out if it survived the flood), while the fixed build logs `GOT_INIT_REQUEST_RESPONSE`.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` after the change and after restoring the fix from the temporary BASE
   swap — clean. Filtering the build transcript for `warning|error` while excluding the
   `-D_SHOW_ERROR` flag itself produced **0** lines.
2. **BASE-vs-fix discrimination (gate 5a):**
   - Temporarily replaced `src/advanced/lsp/lsp_client.c` with `git show 2cf0315:...`
     (the pre-fix HEAD), rebuilt, and ran the new test:
     `Ran 1 test in 6.682s / FAILED (failures=1)` —
     `AssertionError: False is not true : editor died during the window/logMessage flood
     (LSP-06 stack overflow).`
   - A scratch 50,000-message probe against the same BASE build copied
     `alwide.log`, which contains:
     `ERROR: AddressSanitizer: stack-overflow ... in LSP_readPacketAsJSON`
     with hundreds of repeated frames at the old recursion line, ending in
     `SUMMARY: AddressSanitizer: stack-overflow ... ABORTING`.
     Process exit was code 1 after the ASAN abort report (not a plain signal number).
   - Restored the fixed source, rebuilt, and reran the probe: editor stayed alive,
     server logged `SENT FLOOD 50000`, `GOT REQUEST RESPONSE`, `SENT INIT RESULT`, and
     quit exited cleanly.
   - Transcripts: `/tmp/opencode/lsp06_new_test_base.txt`,
     `/tmp/opencode/lsp06_base_alwide_50000.log`,
     `/tmp/opencode/lsp06_probe_base_50k.txt`,
     `/tmp/opencode/lsp06_probe_fixed_50k.txt`.
3. **New test on fix:** `timeout 120 python3 -m unittest
   tests.e2e.test_lsp_log_message_flood -v` → **OK** in 2.504 s. Repeated 3× consecutively:
   OK (2.450 s / 2.403 s / 2.398 s).
4. **`make test`:** **24/24 OK** (23 previous — including the eight existing
   `test_lsp_*` — plus the new `test_lsp_log_message_flood`),
   `Ran 24 tests in 30.839s / OK`.
5. **ASAN gate:** the new test asserts no `AddressSanitizer`/`LeakSanitizer`/
   `runtime error:` markers in `alwide.log`, and the harness `quit()` scans the PTY
   stream; the editor exits 0. Greps of the full-suite and repeated-test transcripts for
   sanitizer markers returned nothing. The fix adds no persistent allocations: every log
   packet's cJSON object and string buffer are freed before the next loop iteration, and
   the init answer's cJSON object/text are freed immediately after the direct send.
6. **Tree hygiene:** the commit contains exactly `src/advanced/lsp/lsp_client.c` +
   `tests/e2e/test_lsp_log_message_flood.py`; the pre-existing dirty submodules
   (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), `analysis/repro/transcripts/lsp03_*`
   noise, and this untracked fixlog were never staged.

## Caveats / notes for sibling agents

- **LSP-19 overlap (intentional stop-gap):** the init loop now answers *any* server
  request with `result: null`. LSP-19 should replace/augment this with proper method
  handling: `-32601 MethodNotFound` for unsupported requests, a null response for
  `window/showMessageRequest`, and an ack (plus real registration bookkeeping if decided)
  for `client/registerCapability`. Do **not** route the init answer through
  `LSP_sendPacket`/`LSP_sendResponse` while `is_init_done` is false — they would queue it
  and recreate the stall.
- **Numeric request ids only:** the stop-gap uses `LSP_getPacketID`, which assumes the
  codebase's numeric `unsigned long` ids. String ids remain LSP-16's problem; a string-id
  request would currently be answered with id 0.
- **No whole-drain deadline:** the iterative loop removes the stack overflow, but a server
  that streams `window/logMessage` forever can still keep the caller inside
  `LSP_readPacketAsJSON` until a non-log packet arrives or a per-packet read fails. The
  existing LSP-02 deadlines bound individual packet reads, not the total number of log
  packets. Bounding/coalescing log flooding is outside LSP-06's catalog scope.
- **Line shifts in `lsp_client.c`:** net **+24** lines. `LSP_readPacketAsJSON` is now
  `:673-710` (+5 inside the function region); `_LSP_sendPacketInternal` shifts +5 to
  `:712`; everything below the init-loop change shifts +24 (e.g.
  `LSP_dispatchOnReceive` `:2201`→`:2225`). Relocate by symbol, as always.
- **Composition:** the eight sibling LSP e2e tests remain green. The change does not touch
  the dispatcher, response contexts, pending-packet queue, formatting/completion paths, or
  server lifecycle. LSP-01's orphan-drop, LSP-02's deadlines, LSP-04's formatting guards,
  and LSP-12's completion parsing are byte-identical outside these two localized hunks.
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp06_*` (probe, BASE/fixed
  transcripts, BASE alwide log, commit message). `analysis/fixlog/` remains untracked and
  unstaged.
