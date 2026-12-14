# LSP-12 fixlog — Completion `detail` parsed from the wrong JSON object; `description` truncated at 200

- **Status:** DONE
- **Commit:** `2cf0315` on `fix/lsp-stack` (on top of `3fa4503` / LSP-04) — exactly one commit,
  2 files, +373/-2.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-12 (MEDIUM, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Scope (Rev. 4 ruling, BINDING):** IN SCOPE (a) parse `detail` from the completion item ROOT
  object (`json`) + (b) fix the `description` truncation (`char[MESSAGE_LENGTH]` copied with
  `METHOD_MAX_LENGTH`). OUT OF SCOPE and **deliberately untouched**: the
  `assert(cJSON_GetObjectItem(json, "label") != NULL)` at `lsp_client.c:1907` — intentional
  debug-build fail-fast tripwire; label-less items keep their current behavior (debug abort /
  release `(null)`). The commit is NOT framed as "remove the assert" (it isn't one).

## What changed and why

Catalog line numbers were stale (relocated by symbol: `LSP_getCompletionItemFromJSON`, now at
`:1893`; catalog `:1605-1620` → current `:1910-1932`). Both defects sit in that one function:

### `src/advanced/lsp/lsp_client.c` — `LSP_getCompletionItemFromJSON`

- **(a) root `detail` (:1930)** — the second "fill if present detail" block re-queried
  `tmp_item` (the `labelDetails` sub-object left over from the previous block, or NULL when the
  item has no `labelDetails`) instead of the item root `json`. Consequences pre-fix:
  - mainstream servers (gopls, rust-analyzer, pyright) that emit a **top-level `detail`** had it
    silently dropped — `item->detail` stayed empty;
  - with `labelDetails` present, the block double-copied `labelDetails.detail` (pointless);
  - with `labelDetails` absent, `cJSON_GetObjectItem(NULL, …)` returned NULL (cJSON is
    NULL-tolerant — verified `get_object_item` @ `lib/cjson/cJSON.c:1955`), so the block was a
    no-op. Fixed: `cJSON_GetObjectItem(json, "detail")`.
  - **Precedence semantics (documented consequence):** the root block runs after the
    `labelDetails` block, so when BOTH `labelDetails.detail` and root `detail` are present, the
    root value wins. This is exactly the catalog fix's semantics (root block = last writer);
    proven by harness scenario `root_wins_over_labeldetails` (BASE: labelDetails wins → exit 1;
    fixed: root wins → exit 0).
- **(b) `description` bound (:1921)** — `item->description` is `char[MESSAGE_LENGTH]` (4092) but
  the `labelDetails.description` copy used `METHOD_MAX_LENGTH` (200): gratuitous truncation of
  any description ≥ 200 chars. Fixed: `sizeof(item->description)` — copies up to 4091 chars,
  NUL-terminated at the field bound (snprintf guarantee). The `detail` copies keep
  `METHOD_MAX_LENGTH`, which IS `item->detail`'s real size (`char[METHOD_MAX_LENGTH]`) — no
  truncation there, nothing to change.
- **Untouched:** the label `assert` (:1907), the `labelDetails` sub-object parsing (still fills
  `detail`/`description` when present — regression-guarded), everything else in the file.

### `tests/e2e/test_lsp_completion_detail.py` (new committed regression test)

PTY e2e, same pattern as the sibling LSP tests (embedded fake `clangd` in the harness mock bin
dir; O_NONBLOCK PTY master + `/proc/<pid>/stat` liveness checks before every send; deadline
loops). The fake server completes the handshake, then answers every `textDocument/completion`
with gopls-style items: (1) top-level `detail`, NO `labelDetails`; (2) top-level `detail` +
`labelDetails.description` of 262 chars (> the 200 pre-fix bound), followed by a
`window/logMessage` MARKER sent right AFTER the first completion response (dispatch-loop
liveness proof).

**⚠️ Scope note (required by the gate): this committed test is a SURVIVAL + NO-SANITIZER guard,
not a detail-visibility assertion.** The completion popup renders item LABELS only (`pow.c:197`
prints `trim(item.label)`); `detail`/`description` are parsed into the item struct but not painted
anywhere in the UI, so the detail text is NOT observable in the PTY stream. The test therefore
asserts: handshake; injection of the gopls-style response; editor alive; MARKER processed
(dispatch loop survived); `receiveCompletionData` ran (`DEBUG Completion: Prefix identified` in
alwide.log); **both item labels rendered in the PTY stream** (end-to-end parse→sort→popup proof);
clean quit exit 0; document byte-identical; no `AddressSanitizer`/`LeakSanitizer`/`runtime error:`
in alwide.log (+ the harness's PTY scan in `quit()`). The **BASE-fail evidence is the scratch C
harness (5a) below** — pre-fix the editor also survives this well-formed payload (it silently
drops the detail), which is precisely why the parse-level proof is the discriminator.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` — clean; forced recompile of `lsp_client.c` produced **0** lines matching
   `warning|error` (the only 2 case-insensitive hits were the `-D_SHOW_ERROR` flags themselves).
2. **`make test`:** **23/23 OK** (22 previous — incl. the seven `test_lsp_*` — plus the new
   `test_lsp_completion_detail`), `Ran 23 tests in 28.392s / OK` pre-commit and
   `Ran 23 tests in 28.277s / OK` post-commit. New test run 3× consecutively: OK, OK, OK (~0.6 s).
3. **Discrimination proof (gate 5a)** — scratch harness `analysis/repro/work/lsp12/`
   (gitignored; `repro_lsp12.c` runs the real `LSP_getCompletionItemFromJSON` linked against the
   real `lsp_client.o` + `cJSON.o`, 5 link-only stubs, `timeout 30` per scenario, one process per
   scenario). BASE object built from a **temp-dir snapshot of the parent commit**
   (`git archive HEAD src/ | tar -x -C /tmp/opencode/lsp12/base_tree` — branch untouched; HEAD
   `3fa4503` = pre-fix; `-Ilib` resolves `<cjson/cJSON.h>` from the repo, headers identical).
   Results (transcripts `/tmp/opencode/lsp12_{base,fixed}_<scenario>.txt`):

   | scenario | BASE (`repro_lsp12_old`) | FIXED (`repro_lsp12`) |
   |---|---|---|
   | `gopls_style` (top-level detail + 300-char labelDetails.description) | exit 1: `detail=''` (len 0), description truncated at **199** | exit 0: detail `'func(ctx context.Context, s string) error'` (41), description **300/300** |
   | `oversized_description` (5000-char description) | exit 1: truncated at **199** | exit 0: **4091** chars, NUL at the field bound |
   | `root_wins_over_labeldetails` (both present) | exit 1: labelDetails wins (`ld_detail_value`) | exit 0: root wins (`root_detail_value`) |
   | `labeldetails_detail` (labelDetails path only) | exit 0 (regression guard — passes on both) | exit 0 |
   | `plain_item` (no detail/description) | exit 0 (defaults guard — passes on both) | exit 0 |

   Exactly the catalog's BASE behavior: detail NULL/empty for top-level-detail items, description
   truncated at 200; both parse fully on the fixed build.
4. **ASAN gate:** harness runs under ASAN+LSAN — **0** sanitizer markers in any of the 10
   transcripts, all fixed-scenario exits 0 (full leak detection at exit); e2e test asserts no
   sanitizer markers in alwide.log and the harness `quit()` scans the PTY stream; editor exits 0.
   No new leak sites: the fix changes only snprintf bounds/query targets — no allocation added or
   removed (`LSP_destroyCompletionItem` unchanged, `free(NULL)`-safe on the no-textEdit shapes).
5. **Tree hygiene:** commit contains exactly `src/advanced/lsp/lsp_client.c` +
   `tests/e2e/test_lsp_completion_detail.py`; `analysis/` transcript noise, the two dirty
   submodules (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`) and `analysis/fixlog/` never
   staged.

## Caveats / notes for sibling agents

- **Line shifts in `lsp_client.c`** (this commit adds net **+7** lines at :1917-1931): everything
  below the completion block shifts +7 — `LSP_destroyCompletionItem` :1986→**:1993**,
  `LSP_destroyCompletionList` →:2006, `LSP_getHoverFromJSON` →:2022, etc. Inside the function:
  label `assert` stays :1907 (untouched), description copy :1921, root-detail block :1930.
- **`detail`/`description` are still not rendered anywhere in the UI** (popup prints labels only,
  `pow.c:168-204`). This fix makes the PARSE correct (the fields now hold the mainstream
  servers' values); any future popup work that paints `item->detail`/`item->description` gets
  correct data automatically. Don't mistake "detail not visible in the PTY" for this fix not
  working — that's why the committed test is a survival guard.
- **Precedence:** root `detail` wins over `labelDetails.detail` when both are present (root block
  is the last writer — the catalog fix's semantics). `labelDetails`-only items parse exactly as
  before (regression-guarded).
- **Rev. 4 compliance:** the label `assert` (:1907) is byte-identical to BASE; label-less items
  keep debug-abort / release-`(null)` behavior by design. Do not "fix" it in a sibling commit.
- **LSP-16 (string request ids):** checked — NO interaction. This fix touches only the completion
  item parse (`LSP_getCompletionItemFromJSON`); it does not touch request-id matching, the
  dispatcher, or `receiveCompletionData`'s context lookup. LSP-16 remains open and untouched.
- **LSP-11 composition:** the completion parser already used bounded `snprintf` (unlike the
  signature `strncpy` sites LSP-11 fixed); this commit keeps `snprintf` and only corrects the
  bound for `description`. The `oversized_description` scenario proves NUL termination at
  `sizeof(item->description)` — no unterminated-buffer regression.
- **LSP-10/LSP-01/LSP-03/LSP-04 composition:** untouched and intact — the completion
  `textEdit`/`additionalTextEdits` parsing downstream of this block (skip markers, apply
  chokepoint, orphan/wrong-file/stale guards) is byte-identical; the seven sibling `test_lsp_*`
  tests stay green (verified in the 23/23 run).
- Scratch (gitignored / outside the repo, not committed): `analysis/repro/work/lsp12/` —
  `repro_lsp12.c`, `repro_lsp12`, `repro_lsp12_old`, `lsp_client_base.o`; `/tmp/opencode/` —
  `lsp12_build.txt`, `lsp12_make_test*.txt`, `lsp12_{base,fixed}_*.txt` transcripts,
  `lsp12_commit_msg.txt`, `base_tree/` (parent-commit src snapshot used for the BASE object).
