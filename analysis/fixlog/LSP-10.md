# LSP-10 fixlog — `strdup(NULL)` crash: server TextEdits without `newText`

- **Status:** DONE
- **Commit:** `9d268b6` on `fix/lsp-stack` (on top of `8627bef` / LSP-01, `70454cb` / LSP-02, `088f2b0` / LSP-05)
- **Catalog:** `analysis/02_bugs.md` §3 LSP-10 (MEDIUM, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN)
- **Scope:** core fix on ALL four reachable edit paths + the catalog's secondary
  suggestion (validate `range` presence) in the same commit. Nothing else touched.

## What changed and why

The catalog's line numbers for `lsp_client.c` were stale (LSP-05 rewrote the read
path); every site was relocated by symbol. All four reachable paths funnel through
ONE parse entry point — `LSP_getTextEditFromJSON` — and ONE application chokepoint
chain — `applyTextEditsArray` → `applyTextEdit`:

- completion item `textEdit` + `additionalTextEdits` (`LSP_getCompletionItemFromJSON`)
- formatting (`receiveFormattingData`, `lsp_formatting.c:29`)
- workspace/code-action edits (`LSP_getTextDocumentEditFromJSON` — documentChanges
  and code actions — and the `changes` map branch of `LSP_getWorkspaceEditFromJSON`)

### `src/advanced/lsp/lsp_client.c`

- **`LSP_getTextEditOf` (:1385)** — the catalog's `strdup(new_text)` site: now
  `new_text ? strdup(new_text) : NULL`. A NULL `new_text` is the **skip marker**
  for a malformed edit; glibc `strdup(NULL)` dereferences the pointer (SIGSEGV).
- **`lspTextEditRangeIsValid` (new static helper, :1418)** — catalog's secondary
  suggestion: a `range` is only valid when it is an object with numeric
  `start.line`/`start.character`/`end.line`/`end.character`. Pre-fix a missing
  range degraded through `cJSON_GetNumberValue(NULL)` → NaN → int conversion
  (an edit that effectively writes at (0, 0) — an unintended document change).
- **`LSP_getTextEditFromJSON` (:1433)** — validates `newText` is a string
  (`cJSON_IsString`; a non-string `newText` made `cJSON_GetStringValue` return
  NULL → same crash) and the range well-formed. Malformed payload (missing
  `newText` — the catalog's `{"range": …}` placeholder — broken range, NULL json
  item) now parses into a **skip marker** `{range = (0,0)-(0,0), new_text = NULL}`
  and logs `LSP : Malformed TextEdit from server (missing "newText" or "range"):
  skipping it.` to stderr (→ `alwide.log` in debug builds; observable in tests).
- **`LSP_getCompletionItemFromJSON` (:1931)** — a completion item's `textEdit`
  that parses into a skip marker no longer sets `is_text_edit = true`;
  `executeLSPCompletion` then falls back to the plain `insertText`/label
  replacement (its well-defined fixed-buffer path) instead of "apply a broken
  edit" or "apply nothing". Valid `additionalTextEdits` still parse/apply
  normally; malformed ones are skipped at apply time (below).

### `src/advanced/lsp/lsp-features/lsp_tools.c`

- **`applyTextEdit` (:19)** — skips edits with `new_text == NULL` entirely (no
  range deletion, no insertion). This is the single document-mutating chokepoint
  for all four paths (completion main+additional, formatting, workspace/code
  action).
- **`applyTextEditsArray` (:47)** — `continue` on `new_text == NULL` BEFORE the
  cursor-tracker arithmetic: a skipped edit is not applied, so the cursor must
  not shift for it either. (`calculateEndPos` was already NULL-safe.)

### Chosen semantics: SKIP the malformed edit (not `""` substitution)

The catalog offered both; **skip** is safer:

- Substituting `""` would apply an empty replacement → **silently delete the
  range** — a malformed server packet would destroy user text. Skip leaves the
  document byte-identical: a bad packet can never change the document.
- The missing-`range` variant is skipped for the same reason (pre-fix it wrote
  at (0, 0) via NaN degradation).
- For a completion item whose MAIN `textEdit` is malformed, the item degrades
  gracefully to `insertText` insertion (standard completion behavior) rather
  than becoming a dead entry — still no crash, no unintended deletion.

### `tests/e2e/test_lsp_null_newtext.py` (new committed regression test)

PTY e2e, same pattern as the three sibling LSP tests (embedded fake `clangd` in
the harness mock bin dir; **O_NONBLOCK PTY master + `/proc/<pid>/stat` liveness
checks before every send + death grace/final log reload**, per the LSP-01
hazard note). The fake server completes the handshake, then:

1. answers every `textDocument/completion` with one item whose
   `additionalTextEdits` carry the catalog's placeholder shape
   `{"range": {…}}` (no `newText`);
2. answers `textDocument/formatting` (triggered by Ctrl+R, `0x12`) with the same
   placeholder edit, followed by a `window/logMessage` MARKER notification
   (liveness proof sent right AFTER the malformed packet).

Assertions: handshake completed; both malformed packets injected; the skip log
marker present in `alwide.log` (documented semantics executed); MARKER present
(dispatch loop survived both packets); clean quit exit 0; **file content
byte-identical** (skip semantics — no empty-replacement deletion, no (0,0)
write); no sanitizer markers in `alwide.log` (plus the harness's PTY scan).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang
`-g -D_SHOW_ERROR -fsanitize=address`).

1. **Build:** `make` — clean; forced recompile of both changed files produced
   **0** lines matching `warning|error`.
2. **`make test`:** **19/19 OK** (18 previous — incl. `test_lsp_resync`,
   `test_lsp_deadline`, `test_lsp_orphan_response` — plus the new
   `test_lsp_null_newtext`), `Ran 19 tests in 17.491s / OK` pre-commit and
   `Ran 19 tests in 17.494s / OK` post-commit. New test run 3× consecutively:
   OK, OK, OK (0.5 s each).
3. **Test discrimination (BASE fails, fix passes):** with the pre-fix HEAD
   sources of BOTH changed files temporarily swapped in (`git show HEAD:…`) and
   rebuilt, the new test **FAILED** (`Ran 1 test in 0.516s / FAILED`) — the
   failure message carries the full dynamic proof: the fake server's malformed
   completion response dumped in `alwide.log` followed by
   `AddressSanitizer:DEADLYSIGNAL … SEGV on unknown address 0x000000000000 …
   #1 strdup #2 LSP_getTextEditOf lsp_client.c:1388 #3 LSP_getTextEditFromJSON
   :1406 #4 LSP_getCompletionItemFromJSON :1899 … #7 receiveCompletionData` —
   the editor died on the `additionalTextEdits` path exactly as cataloged.
   Fixed sources restored + rebuilt: **PASS** in 0.502 s. Working tree verified
   clean afterwards (commit contains exactly the 3 intended files).
4. **Behavioral proof — parse-level C harness** (scratch, gitignored):
   `analysis/repro/work/lsp10/repro_lsp10.c` runs the real
   `LSP_getTextEditFromJSON` against five payload shapes (linked against the
   real `lsp_client.o` + `cJSON.o`; the 5 cross-module externals are link-only
   stubs, never called; `timeout 30` per scenario):
   - **Fixed build:** `missing_newtext`, `missing_range`, `numeric_newtext`,
     `null_item` → skip marker (new_text == NULL), exit 0; `valid` → parses
     correctly (regression guard), exit 0. **ASAN+LSAN clean** (0 markers).
   - **BASE baseline** (`git show HEAD:…lsp_client.c` compiled into
     `lsp_client_base.o`, linked as `repro_lsp10_old`): `missing_newtext`,
     `numeric_newtext`, `null_item` → **SEGV in `strdup`** (ASAN DEADLYSIGNAL,
     exit 1); `missing_range` → no crash but parses into a real string with the
     NaN-degraded range (the catalog's "degrades" variant — now skipped by the
     fix); `valid` → exit 0 on both. Transcripts:
     `/tmp/opencode/lsp10_base_*.txt`, `/tmp/opencode/lsp10_fixed_*.txt`.
5. **ASAN gate:** new e2e test asserts no sanitizer markers in `alwide.log`;
   harness `quit()` scans PTY output; editor exits 0 (LSAN-clean); C harness
   exit 0 on all fixed scenarios with full leak detection. The skip-marker path
   allocates nothing (new_text = NULL, range by value), so no new leak sites.

## Caveats / notes for sibling agents

- **Line shifts in `lsp_client.c`** (this commit adds net +43 lines; measured
  current positions of the catalog's cited sites): `LSP_getTextEditOf` :1385
  (old :1158-1163 area), `LSP_getTextEditFromJSON` :1433 (old :1177-1180 area),
  `LSP_getTextDocumentEditFromJSON` edits loop :1456 (old :1194),
  `LSP_getWorkspaceEditFromJSON` changes loop :1502 (old :1240), completion
  item `textEdit` :1926 / `additionalTextEdits` loop :1938 (old :1664/:1672).
- **LSP-11 (fixed-buffer NUL termination):** untouched. Note the interaction: a
  completion item with a malformed main `textEdit` now takes the
  `!is_text_edit` fallback path in `executeLSPCompletion`, which reads
  `item->insertText` (fixed buffer, NUL-terminated via `snprintf` at parse). If
  LSP-11 hardens those buffers, that path benefits automatically.
- **LSP-15 (payload leaks):** no new leak sites — the skip marker owns no
  allocation; all destroy functions (`LSP_destroyTextEdit`,
  `LSP_destroyCompletionItem`, `LSP_destroyTextDocumentEdit`) handle
  `new_text == NULL` via `free(NULL)`. Pre-existing LSP-15 sites in
  `lsp_response_dispatcher.c` are unchanged.
- **LSP-16 (string request ids):** untouched.
- **Known cosmetic limitation (out of catalog scope, NOT changed):**
  `applyWorkspaceEditToFiles` still reports `applied_any = true` (and may notify
  "LSP modified open file(s)") when every edit of a document change was malformed
  and skipped — the document itself stays untouched. A follow-up could count
  applied edits instead.
- **Deliberately unchanged:** `LSP_getRangeFromJSON` itself (diagnostics/hover
  use it; they degrade without crashing and are not TextEdits),
  `LSP_getJSONTextEdit` (client-side serializer, currently unused by any caller),
  and the `assert(false)` in `LSP_getPacketType` (intentional fail-fast per the
  Rev. 4 ruling — the new validation happens before any packet-type dispatch).
- Scratch (gitignored, not committed): `analysis/repro/work/lsp10/` —
  `repro_lsp10.c`, `repro_lsp10`, `repro_lsp10_old`, `lsp_client_base.o`;
  `/tmp/opencode/lsp10/` — fixed/BASE source backups used for the discrimination
  swap, `base_test_run*.txt`, `fixed_test_run.txt`, `make_test_*.txt`,
  `lsp10_{base,fixed}_*.txt` harness transcripts.
- `analysis/fixlog/` remains untracked/unstaged; the commit contains exactly
  `src/advanced/lsp/lsp_client.c` + `src/advanced/lsp/lsp-features/lsp_tools.c`
  + `tests/e2e/test_lsp_null_newtext.py`.