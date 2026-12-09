# LSP-15 fixlog — Error/orphan/unknown-method response paths leak the popped context's payload

- **Status:** DONE
- **Commit:** `484ed9c` on `fix/lsp-stack` (on top of `ae4f070` / LSP-13) — exactly one commit,
  2 files, +414/-0.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-15 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN both
  ways: BASE leaks per LSAN-at-exit, fixed build clean).
- **Expected-file note:** source change confined to the expected
  `src/advanced/lsp/lsp_response_dispatcher.c` (+12 lines: `<stdlib.h>` include + three
  `free(context.payload)` with comments). New committed test:
  `tests/e2e/test_lsp_error_response_leak.py`.

## Systematic audit of ALL early-return paths in the CURRENT dispatcher

Payload-carrying push sites (all 8 `LSP_addResponseContext` call sites audited,
`lsp_client.c`): hover → `LSP_Position*` (`:2507-2509`), goto (5 methods) → `GotoContext*`
(`:2555-2558`); completion (`:2486`), executeCommand (`:1882`), formatting (`:2584`),
onTypeFormatting (`:2615`), signatureHelp (`:2630`), codeAction (`:2667`) all push **NULL**.

| Path | Verdict | Why |
|---|---|---|
| Orphan pop-failed (`:26-32`, LSP-01) | **already safe — untouched** | `context` is zero-init `{0}` and `LSP_popResponseContext` writes `*context` ONLY on the found=true branches (`lsp_client.c:1039,1049`); on failure the out-param is untouched → `payload == NULL`. LSP-01's "nothing to free there" claim verified. |
| File-not-found (`:34-38`) | **FIXED — `free(context.payload)` added** | context popped; payload can be hover `LSP_Position*` / goto `GotoContext*` → leaked on every such response. |
| Server `error` response (`:42-52`) | **FIXED — `free(context.payload)` added** | the catalog's core leak: every errored hover/goto dropped the malloc'd payload. Completion-error sub-branch payload is NULL anyway (free is a no-op there). |
| LSP-03 formatting refuse-drop (`:68-73`) | **already safe — untouched** | formatting/onTypeFormatting contexts are pushed with NULL payload (`lsp_client.c:2584,2615`) → payload provably NULL. LSP-03's fixlog claim **verified** (audited, not assumed). |
| Unknown method (`:98-100`) | **FIXED — `free(context.payload)` added** | defense-in-depth: currently UNREACHABLE from the wire (every method string pushed into a context is handled by the dispatch chain — `LSP_getMethodForGotoType` returns only the 5 handled goto methods), so no payload-carrying context can land here today; the free is free(NULL)-safe and closes the surface if a future push site adds an unhandled method (the catalog's original claim). |
| Success paths (`:54-97`) | no change (correct) | ownership transfers to `receiveHoverData`/`receiveGotoData`, which free the payload themselves (`lsp_hover.c:19,44`; `lsp_goto.c:87,103`) — no double-free introduced. |

No refactor; the orphan and LSP-03 paths deliberately left untouched per the minimal-change rule.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` after the change — clean; transcript filtered for `warning|error`
   (excluding `-D_SHOW_ERROR`) = **0** lines.
2. **Leak discrimination (gate 5a):** the pre-fix build needed no git-archive swap — HEAD's
   `al` was already up to date (`make: Nothing to be done`), so the repo binary WAS the BASE
   build; snapshot copied to `/tmp/opencode/lsp15/al_base_snapshot` before the fix. Probe
   (`/tmp/opencode/lsp15/base_probe.py`, same scenario as the committed test, keeps the tmpdir):
   - **BASE:** `exit_code=1`; `alwide.log` LSAN report: `Direct leak of 48 byte(s) in 6
     object(s)` ← malloc in `LSP_requestHover` (`lsp_client.c:2507`) + `Direct leak of 36
     byte(s) in 3 object(s)` ← malloc in `LSP_requestGoto` (`lsp_client.c:2555`) — exactly the
     catalog's `LSP_Position*`/`GotoContext*`. Transcript: `base_probe.txt`, `base_test.txt`
     (the committed test itself FAILs on BASE: `Alwide exited with non-zero code 1` in
     `quit_discarding`).
   - **FIXED:** `exit_code=0`; **NO LeakSanitizer report** in `alwide.log`; identical server
     traffic (6 hover-error + 3 definition-error + 1 orphan-error answers). Transcript:
     `fix_probe.txt`.
3. **New test on fix:** `timeout 120 python3 -m unittest tests.e2e.test_lsp_error_response_leak
   -v` → **OK** (3.157 s); two further consecutive runs: OK / OK (no flakes).
4. **`make test`:** **30/30 OK** (29 previous — including the thirteen existing `test_lsp_*` —
   plus the 1 new), `Ran 30 tests in 46.211s / OK` (`make_test.txt`).
5. **ASAN/LSAN gate:** the test asserts no `AddressSanitizer`/`LeakSanitizer`/`runtime error:`
   markers in `alwide.log` AND in the PTY stream (`quit_discarding`), and exit 0 (LSAN runs at
   exit). All runs clean on the fixed build.

## Test design notes (for siblings)

- **Mouse event decomposition:** one physical Ctrl+click (SGR press+release in one write) yields
  TWO editor events: the bare press fires a **hover** request; the release — promoted to
  `BUTTON1_CLICKED` when within `TIME_BETWEEN_EVENT` (200 ms) of the press at the same position
  (`key_management.c:detectComplexMouseEvents`) — fires **goto (definition) AND another hover**
  (`click_handler.c:handle_editor_content_interaction`). Consecutive clicks MUST be spaced
  ≥ 2*TIME_BETWEEN_EVENT (400 ms) apart, else the next release promotes to `DOUBLE_CLICKED` and
  **goto is gated out** (the first BASE run hit exactly this: clicks 300 ms apart produced only
  hovers). The test spaces clicks 0.9 s apart and its assertions are decomposition-agnostic
  (counts derived from the server log; `ERROR RECEIVED` lines == error responses sent).
- **Error-response shape:** any packet with `id` and no `method` is `LSP_RESPONSE`
  (`LSP_getPacketType`, `lsp_client.c:985-990`) — `{"id":N,"error":{...}}` reaches
  `responseDispatcher`'s error branch. The branch's `fprintf(stderr, "LSP : ERROR RECEIVED ...")`
  lands in `alwide.log` (debug-build stderr dup2, `setup.c:20`) — greppable marker.
- **Unknown-method branch is NOT dynamically reachable** (every pushed method is handled) — the
  committed test covers the hover/goto error paths (the catalog's dynamic proof) plus one orphan
  error response (LSP-01 path); the file-not-found and unknown-method frees are static defense,
  verified by audit.
- **Orphan invariant:** `LSP_popResponseContext` does not write the out-param on failure — keep
  it that way (or free defensively) if it is ever changed; the orphan path's safety rests on it.

## Caveats / notes for siblings (LSP-16..19 next)

- **Line shifts in `lsp_response_dispatcher.c`:** +12 lines; the function is now ~`:19-113`.
  Relocate by symbol. The LSP-03 comment block (`:59-67` region) is unchanged.
- **Payload ownership contract:** hover/goto contexts own malloc'd payloads; the dispatcher
  frees them on EARLY returns only — success paths transfer ownership to `receiveHoverData` /
  `receiveGotoData` (they free). Any new dispatch branch that returns early WITHOUT consuming
  the payload must free it (LSP-15 pattern).
- **`free(context.payload)` is safe everywhere** (free(NULL)): completion/formatting/etc.
  contexts carry NULL payloads.
- **LSP-08 contract untouched:** no response-context/lock interaction — the dispatcher pops
  without holding `pending_lock` (unchanged); the frees run after the pop returns.
- **Markers:** `grep "ERROR RECEIVED" alwide.log` counts processed error responses; the test's
  server-side markers are `SENT_ERROR_RESPONSE` / `INJECTED_ORPHAN_ERROR` in the fake-server log.
- **Tree hygiene:** the commit contains exactly `src/advanced/lsp/lsp_response_dispatcher.c` and
  `tests/e2e/test_lsp_error_response_leak.py`; the pre-existing dirty submodules
  (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), the `analysis/` noise (`PIPELINE_PLAN.md`,
  `STATUS.md`, `lsp03_*` transcripts), `tests/e2e/__pycache__/`, and this untracked fixlog were
  never staged. Scratch (outside the repo): `/tmp/opencode/lsp15/` (BASE binary snapshot,
  probes, transcripts).