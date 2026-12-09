# CO-11b — never persist untitled buffers (phantom ./untitled refs)

- **Date:** 2026-12-09
- **Branch:** `fix/save-flow` · commit `3497345` on top of `e87cfe9`
- **Catalog:** `analysis/02_bugs.md` CO-11 — **second half only** (persistence). **First half (atomic mkstemp+rename settings writes, O_NOFOLLOW, fsync) is STILL QUEUED for batch F** — see note at the bottom.
- **Trigger:** user report 2026-12-09 (pulled forward from batch F as batch-B review feedback): quit `./al` with an untitled buffer → relaunch → the workspace loads a buffer named `untitled` that is not an unnamed buffer; a later Ctrl+S creates a real file named `untitled` in the project directory.

## Root cause

`io_manager.c:421-426` (`setupFile`) gives untitled buffers the sentinel `path_abs = path_args = "untitled"` with `status = NONE`. `finalizeWorkspace` (`editor_destroy.c:41-49`) calls `getWorkspaceSettingsForCurrentDir`, which copied `path_abs` of **every** buffer — including NONE ones — into the persisted workspace settings (`$HOME/.config/alwide/.workspace_settings/<hash(dir)>`). On restore, `setupWorkspace` → `JSONToWorkspaceSettings` → `setupOpenedFiles` → `setupFileContainer("untitled")` → `setupFile`: `access("untitled")` fails → **`DONT_EXIST`** with `path_abs = "<cwd>/untitled"` — a phantom file buffer. Ctrl+S on it takes the regular save body (status != NONE, CO-03 path) and **creates a real `./untitled` file**.

## Writers audited (all of them)

| Writer | Verdict |
|---|---|
| `getWorkspaceSettingsForCurrentDir` + `saveWorkspaceSettings` (`workspace_settings.c`) — the workspace file-list persistence the user's repro hits | **FIXED (write side):** skips `status == NONE` buffers; `current_opened_file` remapped to the kept index (fallback: first kept buffer, 0 if none; the loader clamps out-of-range). `saveWorkspaceSettings` itself just serializes the struct — clean once the struct is clean. |
| `dumpEditorStateToJson` (`editor_destroy.c:109`, via `--dump-state`) | **Audited, deliberately NOT changed.** It is a write-only diagnostic artifact: nothing in the app ever reads it back (only `main.c:119` writes; the e2e harness consumes it), so it is not a persistence/restore source. Existing tests assert `files[0].status == "NONE"` visibility in the dump (test_save_as.py, test_save_untitled.py, test_quit_save.py) — filtering NONE there would break the 30/30 gate and require modifying existing tests (forbidden). The catalog's "skip status==NONE in persistence" is implemented on the actual restore source (workspace settings) above. |
| `saveCurrentStateControl` (`state_control.c:273`) | **Audited, clean:** called only after a successful save (status already `EXIST`) — `editor_input.c:709` (CO-03 body), `input_actions.c:113` (save-as commit), `quit_popup.c:70/112/244` (all inside `status != NONE` save loops). No NONE-status write path. |
| `setlastFilePosition` (`viewport_history.c:55`) | **Audited, clean:** callers are EXIST-guarded (`destroyFileContainer` checks `status == EXIST`; save paths run after `saveFile`/save-as sets EXIST). `fetchSavedCursorPosition`/`loadCurrentStateControl` both early-return for non-EXIST. |
| `saveNavigationHistoryToSettings` (`navigation_history.c:352`) | **Audited:** nav locations are recorded from the active buffer's `path_abs`, so an untitled buffer *can* contribute an `"untitled"` nav entry. Covered by the read-side defense below (entries skipped, never jumped to). |

## Restore-side defenses (`JSONToWorkspaceSettings`, `workspace_settings.c`)

1. **Files array:** literal `"untitled"` entries are skipped. Safe discriminator: real buffers always persist as **absolute** paths (`realpath` in `setupFile`), so a bare `untitled` sentinel can only be a phantom from an older version. This is the upgrade path — a user who already reproduced the bug has such a state file right now.
2. **Nav stacks (`nav_back`/`nav_forward`):** entries whose `file_path` is the sentinel are skipped (a restored nav jump would otherwise resurrect the phantom via `perform_navigation_jump` → open).
3. **Absence handling:** if the filtered list is empty (e.g. old state contained only the phantom), `file_count = 0` / `files = NULL` flow through `setupWorkspace` into `setupOpenedFiles`, which hits its normal "If no args setup first untitled file" path (`file_management.c:180-188`) — a fresh untitled buffer, no crash, no phantom. `current_opened_file` is clamped to 0 when the count is 0 (pre-existing logic).
4. **Incidental hardening on touched lines:** the `else` branches of the nav parsing now set `nav_back_size`/`nav_forward_size = 0` when the arrays are absent from the JSON (previously left uninitialized on that path → `restoreNavigationHistory` could read a garbage size).

## Exit-path coverage

The filter lives in the persistence layer (`getWorkspaceSettingsForCurrentDir`), not in any quit path, so it holds for **all** destroy paths: quit popup "Save and quit" (incl. the R2 save-as chain), quit-popup Ctrl+Q force quit, bare Ctrl+Q with no edited buffers, and any future path reaching `finalizeEditor` → `finalizeWorkspace`. R2's save-as revert-to-NONE on failed commit (`input_actions.c:101-102`) also lands in the skip.

## Verification

- **Build:** `make` clean, zero warnings (clang, debug+ASAN).
- **`make test`: 34/34 OK** (23.8s) = 30 pre-existing (untouched, byte-identical) + **4 new** in `tests/e2e/test_untitled_persistence.py`.
- **New regression test (two-session PTY flows, same isolated HOME across relaunch):**
  1. `test_untitled_buffer_is_never_persisted` — gate (i): quit with untitled buffer → persisted settings contain no `untitled`, `file_count == 0`.
  2. `test_relaunch_restores_no_phantom_untitled_buffer` — gate (ii): relaunch → exactly one buffer, `status == "NONE"`, `path == "untitled"` (fresh startup-path buffer); no `./untitled` on disk.
  3. `test_ctrl_s_after_relaunch_does_not_create_untitled_file` — gate (iii): relaunch + Ctrl+S → no file named `untitled` created (save-as popup instead); Esc; quit.
  4. `test_upgrade_path_crafted_untitled_entry_is_skipped` — gate (iv): hand-crafted OLD-version state (`files: ["untitled"]`, exactly what the pre-fix build writes) → loader skips it gracefully, fresh untitled restored, exit re-write stays clean.
- **BASE-vs-fix discrimination:** BASE built from a byte-identical HEAD snapshot (`rsync` copy + `git checkout HEAD -- src/`, `cmp`-verified against `git show HEAD:...`; built in `/tmp/opencode/base_repo`, main tree never mutated — post-experiment `sha256sum -c` OK on both changed files). **All 4 tests FAIL on BASE**, capturing the defect exactly:
  - gate (i): `AssertionError: 'untitled' unexpectedly found in ['untitled']` (phantom persisted);
  - gate (ii): `AssertionError: 'DONT_EXIST' != 'NONE'` (phantom buffer restored);
  - gate (iii): `AssertionError: '/tmp/alwide_e2e_93tjhg5l/work/untitled' is not None` (**BASE creates a real file named `untitled`** after relaunch + Ctrl+S — the user's report verbatim);
  - gate (iv): `AssertionError: 'DONT_EXIST' != 'NONE'` (crafted legacy state restores the phantom).
- **ASAN/LSAN:** both binaries built `-fsanitize=address`; every harness `quit()` scans PTY output for sanitizer markers and asserts exit code 0 — all 34 fixed-build runs clean (allocation-heavy nav/files reparse paths included).
- **Untouched (verified):** `src/core/editor_input.c` zero diff (CO-03 `assert(io_file->status == EXIST)` byte-identical at line 707); `io_manager.c` sentinel setup unchanged (the sentinel stays the in-memory contract — only persistence changed); `lib/`, `analysis/` staging (FIXLOG.md pre-existing dirty left alone).

## Note for the batch-F CO-11 agent

**CO-11 first half is STILL QUEUED and untouched by this fix:** the atomic `mkstemp`+`rename` settings writes, `O_NOFOLLOW` hardening, and `fsync` for the workspace-settings/state writes (`saveWorkspaceSettings` still uses plain `fopen(..., "w")` — see `workspace_settings.c:81`; `dumpEditorStateToJson`/`saveCurrentStateControl` already use `O_NOFOLLOW` but lack rename-atomicity). **This half (NONE-buffer persistence leak + phantom restore) is DONE** in commit `3497345` (`workspace_settings.c` write-side skip + read-side sentinel defense + regression test). When you do the first half, keep the `status == NONE` skip in `getWorkspaceSettingsForCurrentDir` and the sentinel skips in `JSONToWorkspaceSettings` — they are the regression boundary now covered by `tests/e2e/test_untitled_persistence.py`.
