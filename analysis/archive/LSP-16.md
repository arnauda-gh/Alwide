# LSP-16 fixlog — String request ids (JSON-RPC-legal) break id matching

- **Status:** DONE
- **Commit:** `42c6a95` on `fix/lsp-stack` (on top of `484ed9c` / LSP-15) — exactly one commit,
  5 files, +575/-39.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-16 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN both
  ways: BASE never matches a string id and answers a string-id request with the UB garbage
  `9.223372036854776e+18`; fixed build matches/echoes at all four sites).

## Mechanism chosen: canonical decimal-string comparison ("stringify both sides")

The catalog sanctions two options: (a) compare ids as cJSON items (numeric-equal when both
numbers, string-equal when both strings, no match when types differ) or (b) stringify both sides.
**Chose (b)** — option (a) would FAIL the scope's explicit requirement that a server echoing our
numeric id as a string (`"5"` vs internal `5`, spec-legal) must match: under (a) the types differ →
no match. Stringify-both-sides gives exactly the required semantics:

- numeric id item → `"%lu"` of its value; string id item → as-is; internal context id (always
  numeric — Alwide only sends numeric ids) → same `"%lu"` rendering; compared with `strcmp`.
- numeric `5` == internal `5` ✓; string `"5"` == internal `5` ✓ (echo case); string `"abc"` == no
  numeric internal id → orphan-drop (correct: it can never be one of ours); ids with no canonical
  form (null/bool/object/array, negative, ≥ 2^64, > `ULONG_MAX`, strings ≥ 32 chars — a truncated
  comparison must never match) never match anything.
- **Server-originated requests** (where the server owns the id): the id ITEM is echoed verbatim
  (`cJSON_Duplicate`), type preserved — no comparison needed, the server matches its own request.

No id-scheme redesign: Alwide keeps sending numeric ids (`request_id` counter untouched, LSP-07
refuse-new-queue-overflow still returns 0, `LSP_addResponseContext` still refuses id 0 — the
sentinel semantics are preserved; `LSP_getPacketID` now returns 0 — never UB garbage — for
non-numeric ids, and no context ever holds 0, so a string-echoed *unrecognized* id can never
collide with a real context).

## Changes per file:function

### `src/advanced/lsp/lsp_client.c` (primary)
- **NEW `lspCanonicalIdString()` + `lspPacketIdMatches()` + `#define LSP_CANONICAL_ID_BUF 32`**
  (inserted before `LSP_getPacketType`): the canonical id rendering + packet-vs-expected match.
- **`LSP_popResponseContext()`** — signature `LSP_PacketID id` → `cJSON* id_item`. Canonicalizes
  the wire id once, then walks `response_contexts` comparing each context id's `"%lu"` rendering
  (was: direct `==` on two head/list branches). Ownership contract UNCHANGED: payload pointer is
  copied into `*context`, only the list node is freed (LSP-15 contract preserved). Locking
  unchanged (takes `pending_lock` internally; caller must not hold it — LSP-08).
- **`LSP_initializeServer()` init loop** — (1) response match
  `LSP_getPacketID(content) == tmp_id` → `lspPacketIdMatches(content, tmp_id)` (string-echoed
  initialize answer now matches); (2) LSP-06 server-request answer: `LSP_getPacketID` +
  `cJSON_AddNumberToObject` → `cJSON_Duplicate` of the request's id item (verbatim echo, string
  ids preserved).
- **`LSP_getPacketID()`** — killed the `(unsigned long)cJSON_GetNumberValue(id_obj)` UB path:
  non-number → 0 (LSP-07 sentinel); number → range-guarded (`0 ≤ v < 2^64`, `v ≤ ULONG_MAX`)
  exact conversion. Kept public (API) with the new contract documented in the header.
- **`LSP_sendResponse()`** — signature `LSP_PacketID id` → `cJSON* id_item`; echoes the item
  verbatim (`cJSON_Duplicate`) instead of `cJSON_AddNumberToObject`.

### `src/advanced/lsp/lsp_client.h`
- `LSP_popResponseContext` / `LSP_sendResponse` signature changes + `LSP_getPacketID` contract
  comment. **Exception to the "primarily lsp_client.c" expectation:** the header had to follow.

### `src/advanced/lsp/lsp_response_dispatcher.c` (**exception file**)
- `responseDispatcher()`: `LSP_getPacketID(packet)` + numeric pop → pass
  `cJSON_GetObjectItem(packet, "id")` to the new item-based pop. The orphan-drop log no longer
  prints the numeric id (ids may be strings): message is now `"LSP Response: dropped orphan
  response (no matching request context)."` — the grep marker `"dropped orphan response"`
  (LSP-01 test) is preserved.

### `src/advanced/lsp/lsp_dispatcher.c` (**exception file**)
- `handleServerRequest()`: `LSP_PacketID id = LSP_getPacketID(packet)` → keep the id item and
  pass it to `LSP_sendResponse` (both the applyEdit and unknown-method branches). Post-init
  server-originated string ids now echo verbatim.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`). Scratch: `/tmp/opencode/lsp16/` (+ transcripts copied to gitignored
`analysis/repro/work/lsp16/`).

1. **Build:** `make` after the change — clean; build log filtered for `warning|error`
   (excluding `-D_SHOW_ERROR`) = **0** lines (`build_fixed.txt`).
2. **BASE snapshot:** HEAD's `al` was the pre-fix build (`make` = nothing to be done before the
   edit); snapshotted to `/tmp/opencode/lsp16/al_base` BEFORE modifying sources.
3. **Discrimination (gate 5a):** the new test run against each binary —
   - **BASE** (`ALWIDE_BIN=/tmp/opencode/lsp16/al_base`): **FAIL** in 14.1 s at the handshake
     assertion. Server log proves it: `SENT_STRING_ECHO_INITIALIZE id=1` was sent, the client
     never answered with `initialized` (init loop never matched the string id → LSP-02 read
     deadline → server marked dead), and the string-id request `"alwide-lsp16-init-req"` was
     answered with **`{"id": 9.223372036854776e+18}`** — `(unsigned long)NaN` =
     `0x8000000000000000` rendered as a double: the UB conversion, captured live (`base_test.txt`).
   - **FIXED:** **OK** in 0.55 s — `INITIALIZED_RECV` (string-echoed initialize matched),
     `ECHO_INIT_OK` + `ECHO_POST_OK` (both server-request echoes verbatim), `SENT_HOVER_STRING_ID`
     answered → `Last position saved` + hover marker rendered in PTY (response matched +
     dispatched), `ERROR RECEIVED` (string-echoed definition error matched), **no** `dropped
     orphan response`, exit 0 (`fix_test.txt`).
4. **Flakes:** 2 further consecutive runs of the new test on the fixed build: OK / OK (0.55 s).
5. **`make test`:** **31/31 OK** (30 previous + 1 new), `Ran 31 tests in 46.795s / OK`
   (`make_test.txt`).
6. **ASAN gate:** the test asserts no `AddressSanitizer`/`LeakSanitizer`/`runtime error:` markers
   in `alwide.log` AND in the PTY stream (harness `quit()`), exit 0. The UB conversion itself is
   not ASAN-detectable (no `-fsanitize=undefined` in the build) — it is gone statically (grep:
   the only `(unsigned long)cJSON_GetNumberValue` site was `LSP_getPacketID`, rewritten; no other
   id conversion remains) and BASE-vs-fixed behavior above proves the fix dynamically.

## Test design notes (for siblings)

- **New test:** `tests/e2e/test_lsp_string_request_ids.py` — one fake-server session drives all
  four id sites (init-loop echo, init-loop match, handleServerRequest echo, response match).
- **Do NOT answer a `textDocument/definition` with an empty/null result to avoid work:** an empty
  location array triggers the goto FALLBACK CASCADE in `receiveGotoData`
  (`lsp_goto.c:83-103`: definition → references → declaration → implementation → ... — each an
  extra request). The test answers definitions with an `error` result instead (matches + dispatches
  through the error branch, `ERROR RECEIVED` marker, no cascade). Same trap applies to any test
  exercising goto success paths.
- **Hover dispatch marker:** `receiveHoverData` → `gui_resumeHoverInformation` prints
  `"Last position saved (...)"` (`pow.c:32`) UNCONDITIONALLY (before the mouse-in-range popup
  gate) — deterministic log proof that a hover response matched and dispatched. The popup-rendered
  hover contents marker in the PTY stream is asserted too (hover popup is sized to the content,
  so no wrap).
- **Handshake-completion marker:** the client sends `initialized` only after a matching
  initialize response — `"initialized"` in the server log == handshake done.
- **Click geometry:** Ctrl+click press+release at row 4 / col 10 of a 6-line file (LSP-15/09
  notes: one write, press → hover, CLICKED-promoted release → definition + hover).

## Caveats / notes for siblings (LSP-17..19, LSP-14 next)

- **Signature changes (header):** `LSP_popResponseContext(server, cJSON* id_item, ctx)` and
  `LSP_sendResponse(server, cJSON* id_item, result)` now take the id ITEM. `LSP_getPacketID`
  returns **0** for non-numeric ids (LSP-07 sentinel; no context holds 0). Do not reintroduce
  blind `(unsigned long)cJSON_GetNumberValue(...)` anywhere on an id path.
- **LSP-07 contract intact:** `request_id` counter, queue overflow refuse-new (returns 0), and
  `addResponseContext(id==0)` refusal all untouched; canonical matching can never produce 0 from
  a real id and never match id 0 (contexts never hold it).
- **LSP-08 contract intact:** `LSP_popResponseContext` still takes `pending_lock` internally;
  `responseDispatcher` calls it WITHOUT holding the lock. The new helper functions are pure
  (no locking, no globals).
- **Orphan log message changed** (no `%lu` id): tests/siblings grepping the old
  `"dropped orphan response for id %lu"` text must use the stable prefix `"dropped orphan
  response"` (unchanged).
- **LSP-19 context:** the init-loop LSP-06 answer now echoes the id item verbatim; LSP-19
  (method-specific handling: `-32601`, `showMessageRequest`, `registerCapability`) builds on
  exactly that branch (`lsp_client.c` init loop, `type == LSP_REQUEST`) and on
  `handleServerRequest`/`LSP_sendResponse` — both now id-item-based.
- **LSP-14 context:** `closeFile`/didClose + version tracking — `lsp_client.c` line numbers
  shifted (+~120 lines before `LSP_initializeServer` region; the hardcoded-version site noted in
  the catalog is now ~`:2030` — relocate by symbol `LSP_getJSONTextDocumentIdentifierVersionned`
  call sites).
- **LSP-17/18 context:** untouched by this fix; `getLocalURI`/`buildInitPacket` unchanged.
- **Tree hygiene:** the commit contains exactly the 4 source files + the new test; pre-existing
  dirty submodules (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), `analysis/` noise
  (`PIPELINE_PLAN.md`, `STATUS.md`, `lsp03_*` transcripts), `tests/e2e/__pycache__/`, and this
  untracked fixlog were never staged. Scratch (outside the repo): `/tmp/opencode/lsp16/`.
