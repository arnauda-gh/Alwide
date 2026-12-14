# LSP-09 REVERT — user ruling Rev. 5 (2026-12-09)

**Status: DONE** · commit `c501c18` on `fix/lsp-stack` (on top of `4a35d28`)

## Ruling

LSP-09 (workspace confinement, `a2caca2`) was **NOT a defect** — it is INTENDED
behavior ("we mainly trust the lsp servers"). applyEdit/goto targets are not
treated as hostile. Reverted via a revert COMMIT (no history rewrite).

## What was done

`git revert --no-commit a2caca2` applied **cleanly — zero conflicts** (the
anticipated LSP-13 overlap did not materialize: `compareTextEdit` lives at
~line 243+, the LSP-09 hunks at ~115/168/202 — no textual overlap). Committed
as the single commit `c501c18` with the sanctioned message.

Files changed (exactly the 4 of `a2caca2`, 1 insertion / 636 deletions):

- `src/advanced/lsp/lsp-features/lsp_tools.c` — removed `LSP_isServerTargetInWorkspace`
  helper, the deny+notify check in `applyWorkspaceEditToFiles`, and the policy
  comment line; file now differs from BASE `dfd4d2d` by **only** the LSP-10
  (NULL newText guards) and LSP-13 (strict-weak-ordering comparator) additions.
- `src/advanced/lsp/lsp-features/lsp_tools.h` — declaration + doc comment removed;
  file now byte-identical to BASE.
- `src/advanced/lsp/lsp-features/lsp_goto.c` — confinement check + include removed;
  original comment "Allow jumping outside the workspace (e.g. system headers) but
  only to regular files." restored; file byte-identical to BASE.
- `tests/e2e/test_lsp_workspace_confinement.py` — deleted (556 lines; the only
  test of the reverted behavior).

## What was preserved (byte-exact)

- **LSP-13** (`ae4f070`) strict-weak-ordering comparator in `compareTextEdit` —
  intact (verified in `git diff dfd4d2d..HEAD -- lsp_tools.c`: only LSP-10 +
  LSP-13 deltas remain).
- LSP-15/16/17/18/19 and all earlier fixes untouched (different files / hunks).
- Left as-is per directive (historical records, orchestrator does the docs ripple):
  - `src/advanced/lsp/lsp_handler.c:318` comment (LSP-17 rationale referencing
    LSP-09) — outside the 4-file commit scope, no CODE dependency on the helper
    (grep-audited: helper had exactly 5 references, all inside the reverted files).
  - Sibling-test comments mentioning "LSP-09 harness note"
    (`test_lsp_error_response_leak.py`, `test_lsp_null_pwd.py`,
    `test_lsp_string_request_ids.py`) — no assertion depends on the reverted
    behavior (grep-audited: zero denial-marker references in surviving tests).
  - `analysis/fixlog/FIXLOG.md` rows — historical; untracked, never staged.

## Verification tails

- Baseline (pre-revert, this branch, full `make` rebuild): **39/39 OK** (59.0s).
- Post-revert build: clean, zero warnings (ASAN build, `-fsanitize=address`).
- Post-revert `make test`: **38/38 OK** (55.7s) — all 17 remaining `test_lsp_*`
  + non-LSP tests; `test_lsp_same_position_edits.py` (LSP-13) passes; the only
  removal is `test_lsp_workspace_confinement.py`.
- Spot behavioral: `test_lsp_wrong_file_format` OK (1.9s),
  `test_lsp_completion_detail` OK (0.6s) — in-workspace formatting/completion
  flows unaffected.
- Leftover audit: `LSP_isServerTargetInWorkspace` = **0 hits repo-wide**;
  no confinement references in `lsp_tools.c`/`lsp_tools.h`/`lsp_goto.c`.
- ASAN-clean: all 38 tests run the ASAN-instrumented binary; harnesses assert
  no sanitizer output (AddressSanitizer/LeakSanitizer markers) — none.
- `git show --stat c501c18` = exactly 4 files (3 modified + 1 deleted).

## Note for orchestrator

The Rev. 5 docs ripple on `dev` is pending: catalog reclassification of LSP-09
(→ intended behavior), FIXLOG/STATUS/SUMMARY updates, and optionally the stale
`lsp_handler.c:318` comment + sibling-test "LSP-09 harness note" comments.