# LSP-11 fixlog — Unterminated fixed-size buffers from oversized server strings

- **Status:** DONE
- **Commit:** `9ca6ab8` on `fix/lsp-stack` (on top of `9d268b6` / LSP-10, `8627bef` / LSP-01, `70454cb` / LSP-02, `088f2b0` / LSP-05)
- **Catalog:** `analysis/02_bugs.md` §3 LSP-11 (MEDIUM, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN)

## What changed and why

The catalog's line numbers (`lsp_client.c:1809, 1814, 1817, 1834, 1853, 1856`) were
stale; every site was relocated by content (the LSP-10 shift map applies). All six
catalog sites plus **three more sites of the same pattern** found by content
verification were converted from `strncpy(dst, src, n)` (no NUL guarantee) to
`snprintf(dst, sizeof(dst), "%s", src)` — the catalog's suggested fix. The fix is
line-count-neutral (no line shifts for siblings).

### `src/advanced/lsp/lsp_client.c` — 9 conversions

**`LSP_getSignatureHelpFromJSON`** (the six catalog sites, `char[4092]` buffers,
`strncpy(dst, src, MESSAGE_LENGTH - 1)` = 4091 into 4092):

| line (post-fix) | function | old → new |
|---|---|---|
| 2075 | `LSP_getSignatureHelpFromJSON` (sig label) | `strncpy(sig->label, label->valuestring, MESSAGE_LENGTH - 1)` → `snprintf(sig->label, sizeof(sig->label), "%s", label->valuestring)` |
| 2080 | (sig documentation, string form) | `strncpy(sig->documentation, doc->valuestring, MESSAGE_LENGTH - 1)` → `snprintf(sig->documentation, sizeof(sig->documentation), "%s", doc->valuestring)` |
| 2083 | (sig documentation, `{"value": …}` form) | `strncpy(sig->documentation, cJSON_GetStringValue(…), MESSAGE_LENGTH - 1)` → `snprintf(sig->documentation, sizeof(sig->documentation), "%s", cJSON_GetStringValue(…))` |
| 2100 | (param label, string form) | `strncpy(param->label, p_label->valuestring, MESSAGE_LENGTH - 1)` → `snprintf(param->label, sizeof(param->label), "%s", p_label->valuestring)` |
| 2119 | (param documentation, string form) | `strncpy(param->documentation, p_doc->valuestring, MESSAGE_LENGTH - 1)` → `snprintf(param->documentation, sizeof(param->documentation), "%s", p_doc->valuestring)` |
| 2122 | (param documentation, `{"value": …}` form) | `strncpy(param->documentation, cJSON_GetStringValue(…), MESSAGE_LENGTH - 1)` → `snprintf(param->documentation, sizeof(param->documentation), "%s", cJSON_GetStringValue(…))` |

**Same-pattern sites found by content verification** (scope note: "there may be
more of the same pattern"; sources are server-controlled via
`LSP_getTextDocumentItemFromJSON` / workspace-edit parsing):

| line | function | old → new |
|---|---|---|
| 1286 | `LSP_getTextDocumentItemOf` | `strncpy(text_document_item.file_name, file_name, PATH_MAX)` → `snprintf(text_document_item.file_name, sizeof(text_document_item.file_name), "%s", file_name)` |
| 1287 | `LSP_getTextDocumentItemOf` | `strncpy(text_document_item.languageId, languageId, LANGUAGE_ID_LENGTH)` → `snprintf(…, sizeof(…), "%s", languageId)` |
| 1319 | `LSP_getTextDocumentIdentifierOf` | `strncpy(text_id.file_name, file_name, PATH_MAX)` → `snprintf(text_id.file_name, sizeof(text_id.file_name), "%s", file_name)` |

### Sites deliberately NOT changed (verified safe by content)

- **`:1905/:1913/:1921`** (`LSP_getCompletionItemFromJSON`: `strncpy(item->sortText/filterText/insertText, item->label, METHOD_MAX_LENGTH)`): the source `item->label` (`char[200]`) is set two statements earlier via `snprintf(item->label, METHOD_MAX_LENGTH, "%s", …)` → always NUL-terminated with `strlen ≤ 199 < 200 = n`, so these `strncpy`s always terminate. Not vulnerable; left untouched (minimal scope). The LSP-10 fixlog's note that `executeLSPCompletion`'s fallback "benefits automatically" from LSP-11 hardening: it didn't need hardening — this path was already bounded.
- **`:2112`** (param label from `[start, end]` offsets): explicitly terminated by `param->label[len] = '\0';` on the next line, with `len` clamped to `MESSAGE_LENGTH - 1` → in bounds. (It also relies on `sig->label` being terminated for the `strlen(sig->label)` guard at `:2107` — now guaranteed by the `:2075` fix.)
- **Consumers** (`lsp_signature_help.c`, `pow.c`, `countStringFrame`, `printToWindow`): untouched per scope (TM-01 is a later batch's bug).

### Behavioral note (consequence of the catalog-suggested fix, not a refactor)

At the two `{"value": …}` sites (2083/2122), `cJSON_GetStringValue` can return
NULL when `"value"` is missing/non-string. Pre-fix: `strncpy(dst, NULL, n)` →
SIGSEGV. Post-fix: `snprintf(dst, n, "%s", NULL)` → glibc prints `(null)`
(no crash). This matches the file's existing unguarded `snprintf` idiom
(e.g. `LSP_getCompletionItemFromJSON` `:1892/:1896/:1902`).

### `tests/e2e/test_lsp_oversized_signature.py` (new committed regression test)

PTY e2e, same pattern as the four sibling LSP tests (embedded fake `clangd` in
the mock bin dir; O_NONBLOCK PTY master + `/proc/<pid>/stat` liveness checks
before every send; death grace + log reload; sanitizer-marker scans of
`alwide.log` and the PTY output via `quit()`). The fake server completes the
handshake, then answers `textDocument/signatureHelp` (triggered by typing `(`)
with a result whose label (~5 KB, carries a `(` and a `probe` parameter for the
strchr/strstr popup paths), documentation (~5 KB) and parameter documentation
(`{"value": ~5 KB}`) are all ≥ 4 KB, followed by a `window/logMessage` MARKER
(liveness proof sent right AFTER the oversized response).

**IMPORTANT — this test is a SURVIVAL + NO-SANITIZER-OUTPUT regression guard,
not a BASE-fail discriminator.** Verified: against a BASE rebuild the test
PASSES (the editor survives) — the pre-fix unterminated-buffer reads are UB
whose unbounded scans stop at in-allocation zero bytes on this machine's heap
layout (see the heap-layout finding below). Per the gate rules, the
BASE-fail evidence is the parse-level C harness (5a below), and this is said
so here explicitly. Assertions: handshake; injection happened; MARKER
processed (dispatch loop survived parse + popup render); editor alive; clean
quit exit 0; no sanitizer markers anywhere.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang
`-g -D_SHOW_ERROR -fsanitize=address`).

1. **Build:** `make` — clean; forced recompile of `lsp_client.c` produced
   **0** lines matching `warning:|error:`.
2. **`make test`:** **20/20 OK** (19 previous — incl. `test_lsp_resync`,
   `test_lsp_deadline`, `test_lsp_orphan_response`, `test_lsp_null_newtext` —
   plus the new `test_lsp_oversized_signature`), `Ran 20 tests in 17.896s / OK`
   pre-commit and `Ran 20 tests in 17.906s / OK` post-restore. New test run 4×
   standalone: OK, OK, OK, OK (~0.4 s each).
3. **Discrimination proof (BASE fails, fix passes)** — scratch C harness
   `analysis/repro/work/lsp11/repro_lsp11.c` (gitignored), linked against the
   real `lsp_client.o` + `cJSON.o` (5 link-only stubs, same set as the LSP-10
   harness), `timeout 30` per scenario. It feeds 5000-char strings through the
   real parse entry points and asserts NUL termination within bounds, truncated
   prefix correctness, and in-bounds `strlen`/`strchr` consumer emulation:
   - **BASE** (snapshot of the pre-fix HEAD object `lsp_client_base.o`, taken
     before editing): `sig` → **exit 1** (3 termination FAILs: `sig[0].label`,
     `sig[0].parameters[0].label`, `sig[1].parameters[0].label` not NUL-terminated
     within 4092); `sig_consumer` → **exit 1** (2 over-read FAILs:
     `strlen(sig[0].label) = 8183` — ran **4092 bytes past the field** into
     adjacent heap; `strlen(sig[0].parameters[0].label) = 8191` — 4100 past);
     `tdi` → **exit 1** (3 FAILs: `TextDocumentItem.file_name`/`languageId`,
     `TextDocumentIdentifier.file_name`); `valid` → exit 0 (regression guard
     sound on both builds).
   - **FIXED:** `sig`, `sig_consumer`, `tdi`, `valid` → all **exit 0**; every
     buffer NUL-terminated at index 4091 (cap 4092) / 4095 (cap 4096) / 99
     (cap 100); consumer `strlen` = 4091 everywhere; **ASAN+LSAN clean** (0
     markers). Transcripts: `/tmp/opencode/lsp11/base_*.txt`,
     `/tmp/opencode/lsp11/fixed_*.txt`.
   - **e2e on BASE** (BASE source swapped in, rebuilt, test run, fixed source
     restored, rebuilt): the new e2e **PASSES on BASE** (`Ran 1 test in 0.414s
     / OK`, transcript `/tmp/opencode/lsp11/base_e2e_run.txt`) — the survival
     guard above. Working tree verified clean afterwards (commit contains
     exactly the 2 intended files).
4. **ASAN gate:** harness transcripts contain no `AddressSanitizer`/
   `LeakSanitizer`/`runtime error` markers (grep-verified); the e2e asserts no
   sanitizer markers in `alwide.log` and the harness's `quit()` scans PTY
   output; editor exits 0 (LSAN-clean — `LSP_destroySignatureHelp` /
   `LSP_destroyTextDocumentItem` free everything the parse allocates).

### Heap-layout finding (context for the BASE results, worth knowing)

While building the discrimination proof I traced why SOME pre-fix buffers look
NUL-terminated on this machine despite the missing terminator: **ASAN's
`malloc_fill_byte=0xbe` fill only covers the head of a fresh chunk (≈ first
4 KB); the tail is untouched OS zero-pages.** So a buffer whose `[4091]` byte
sits at chunk offset < ~4096 (sig[0].label, param labels) stays `0xbe` →
genuinely unterminated (deterministic FAIL), while buffers ending beyond that
(sig docs, sig[1].label) happen to read a zero page → "terminated by luck".
The unbounded consumer scans always stop inside the allocation here because
the `parameters` pointer field following the doc buffers always contains zero
bytes (user-space addresses) — hence no deterministic ASAN heap-overflow report
from the consumers on this layout; the over-read LENGTH (8183/8191 vs cap
4092) is the deterministic evidence. Under different heap states the same scans
can run into the redzone → ASAN report, or into unmapped pages → segfault (the
catalog's impact range). Debug probes documenting this:
`analysis/repro/work/lsp11/dbg11–dbg14.c`, `dbg_strncpy.c` (glibc/ASAN
`strncpy` itself exonerated — it never writes `dst[n]`), `probe_ncurses.c`
(ncurses tolerates the popup's out-of-window writes).

## Caveats / notes for sibling agents

- **No line shifts:** the fix is line-count-neutral; `lsp_client.c` sites sit at
  the same lines the LSP-10 fixlog map predicts (signature parse block 2055–2134;
  the six catalog sites at 2075/2080/2083/2100/2119/2122).
- **LSP-15 (payload leaks):** no new leak sites — the conversions allocate
  nothing (snprintf is stack-framed); the parse's mallocs and the destroy
  functions are unchanged.
- **LSP-16 (string request ids):** untouched.
- **TM-01 (popup overflow):** untouched, but note for whoever fixes it: the
  signature popup prints the whole label via `printToWindow(pow, sig->label, -1,
  0, 0, width, 0, tab_size)` (`pow.c` ~:364/:374) with `max_line_number = 0` →
  INT_MAX, i.e. every wrapped row into a ≤ 15-row window (ncurses tolerates it —
  probe-verified); popup width comes from `countStringFrame`'s max-line tracking
  (initial 100, grows with observed width — unbounded for single-line labels).
  The new e2e payload keeps lines ≤ 60 chars to stay out of TM-01 territory.
- **Completion-item `strncpy`s (`:1905/:1913/:1921`) are safe by construction**
  (snprintf-bounded source ≤ 199 chars into `char[200]`) — do not "fix" them as
  LSP-11 residue; they are listed above as deliberately unchanged.
- **The `{"value": …}` NULL-source edge** (2083/2122) now degrades to `(null)`
  text instead of SEGV — consistent with the file's existing snprintf idiom.
- Scratch (gitignored, not committed): `analysis/repro/work/lsp11/` —
  `repro_lsp11.c`, `repro_lsp11`, `repro_lsp11_old`, `lsp_client_base.o`,
  `lsp_client_base.c` (== HEAD snapshot), debug probes; `/tmp/opencode/lsp11/` —
  harness transcripts (`base_*.txt`, `fixed_*.txt`), `base_e2e_run.txt`,
  `make_fixed.txt`, `make_test_final.txt`, `lsp_client_fixed.c` backup,
  `commit_msg.txt`.
- `analysis/fixlog/` remains untracked/unstaged; the commit contains exactly
  `src/advanced/lsp/lsp_client.c` + `tests/e2e/test_lsp_oversized_signature.py`.
