# REVIEW-refactor-input-actions — Batch B review refactor (DONE)

- **Date:** 2026-12-09
- **Branch:** `fix/save-flow` · **Commit:** `762c144` on top of `07bc1a3` (TM-05)
- **Type:** PURE REFACTOR (user-requested code quality, zero behavior change)
- **Trigger:** user review of batch B — "low level logic in the editor_input file … we should have a high level wrapper that does all logics (if etc…) inside another module"; plus raw `close_popup_active` field check at `editor_input.c:228` instead of the existing `gui_isClosePopupActive()` accessor.

## New module: `src/core/input_actions.c/.h`

High-level input actions extracted from the `editor_input.c` dispatch path. API (documented in the header):

| Function | Key | Contract |
|---|---|---|
| `bool inputActionQuit(EditorContext* ctx, EventLoopAction* out_action)` | Ctrl+Q | Returns `true` when handled (`*out_action` set: `EVENT_QUIT` on clean quit or quit-popup confirm, `EVENT_CONTINUE` when the edited-buffer quit popup was opened). Returns `false` when the buffer-close confirmation popup is focused (DM-01) so input falls through to the popup dispatcher — behavior-identical to the old `return false`. |
| `void inputActionCloseBuffer(EditorContext* ctx)` | Ctrl+W | Edited buffer + `file_count > 1` → `gui_openClosePopup` (DM-01 gate); otherwise instant `closeFile` + OFW/EDW refresh. Always consumes the key. |
| `bool inputActionSaveNoneStatus(EditorContext* ctx)` | Ctrl+S | `true` when active buffer `io_file.status == NONE` (TM-02): notifies (`LOG_WARNING`, exact message preserved) and the caller must skip the normal save body. `false` otherwise → regular save path. Resolves the buffer via `&ctx->files[ctx->current_file_index]`, the same file the old inline check used via `io_file`. |

Makefile: `src/core/input_actions.c` added to `SRC_MODULES` next to the other `src/core/` files (before `editor_input.c`).

## What moved where

- **Ctrl+Q branch** (`runInternalLogic`): close-popup guard (now via `gui_isClosePopupActive()` — the review's accessor fix), quit-popup re-entry check, `any_edited` scan loop, quit-popup wiring → all inside `inputActionQuit`. The DM-01 comment moved with the logic. `editor_input.c` keeps a 2-line pointer comment + single `return inputActionQuit(ctx, out_action);`.
- **Ctrl+W case** (`runSpecialKeyHandler`): DM-01 gate + close path → `inputActionCloseBuffer`. Switch case is now a single call + `break`.
- **Ctrl+S case**: ONLY the TM-02 NONE-status branch (notify + break) → `inputActionSaveNoneStatus`. Switch case: `if (inputActionSaveNoneStatus(ctx)) { break; }` followed by the untouched saved-file body. TM-02 comment moved into the wrapper.

## Deliberately stayed (exceptions)

- **BASE saved-file save body stays byte-identical in the switch** (LSP formatting wait, `saveFileContainer`, success/fail notify, CO-03 `assert(io_file->status == EXIST)`, `setlastFilePosition`, `saveCurrentStateControl`). It is original app structure, not a batch-B addition; CO-03 is WORKS-AS-INTENDED (Rev. 4 ruling) — assert untouched, not moved, not reworded (verified: `git diff` shows no `±` line touching it).
- **TM-05 quit-popup logic stays in `quit_popup.c`** — untouched apart from the addition below.
- **Exception to the expected file list:** `editor_init.c` + `quit_popup.c/.h` also changed. DM-01 had added raw `ctx->close_popup_active = false; ctx->close_popup_file_index = -1;` writes in `initDefaultContext` (`editor_init.c:57-58`). The review spec requires *no raw `close_popup_active` field access outside `quit_popup.c`*, so the state init was routed through a new owner-module entry point `gui_resetClosePopupState(ctx)` (declared `quit_popup.h`, sets the same two fields to the same values in the same order). Zero behavior change; this also removes the last raw writes besides the field declaration itself.
- Pre-existing raw init of `quit_popup_active`/`force_quit` in `editor_init.c` left alone (older fields, out of scope of this review feedback).

## Verification

- **Build:** `make` clean (clang, debug+ASAN), zero new warnings.
- **`make test`: 25/25 OK** (14.8s) — includes DM-01 `test_close_buffer.py` ×5 (Ctrl+W edited → popup; unedited → instant close; Ctrl+Q with close-popup open → popup cancel handles it, quit not hijacked), TM-02 `test_save_untitled.py` ×2 (untitled Ctrl+S → notification, editor alive; saved Ctrl+S still saves), TM-05 `test_quit_save.py` ×3. Spot-check flows all covered by the suite; no extra PTY checks needed.
- **ASAN:** binary built with `-fsanitize=address`; all 25 PTY e2e tests pass without ASAN reports.
- **Self-audit:** `grep -c close_popup_active src/core/editor_input.c` = **0**; repo-wide `grep -rn close_popup_active src/` shows only the `editor_context.h` field declaration and `quit_popup.c` internal uses (owner module, incl. new `gui_resetClosePopupState`); CO-03 assert line untouched in diff and present at `editor_input.c:707`; no moved ifs remain in the switch cases (only the single high-level calls).
- **Staging:** only the 7 source files + Makefile staged by explicit path; `analysis/fixlog/FIXLOG.md` (pre-existing dirty) untouched/unstaged; lib/ submodules untouched.

## Notes for future tasks (R2 save-as)

R2 (save-as flow for untitled buffers, FIXLOG queued item) should build on `input_actions.h`:

1. `inputActionSaveNoneStatus` is the designated seam: today it refuses the save and notifies. A save-as flow hooks in **here or immediately next to it** (e.g. a prompt → choose path → status becomes EXIST), NOT back in the Ctrl+S switch case.
2. The same untitled-buffer refusal is duplicated in two popup save paths that R2 must keep consistent: the quit popup and the close-buffer popup (both in `quit_popup.c`, save option branch). Keep all three entry points in sync when save-as lands.
3. `inputActionQuit`/`inputActionCloseBuffer` take only `EditorContext*` — new save paths must not require extra call-site state, or the high-level wrapper contract breaks.
4. CO-03's `assert(io_file->status == EXIST)` in the switch's save body stays: any R2 path that reaches the saved-file body must have already transitioned status to EXIST (fail-fast is intentional).
