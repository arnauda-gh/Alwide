# REVIEW-save-as-flow — Save-as flow for untitled buffers (DONE)

- **Date:** 2026-12-09
- **Branch:** `fix/save-flow` · on top of `762c144` (batch B fixes + R1 refactor)
- **Type:** USER-APPROVED FEATURE (supersedes the TM-02/TM-05/DM-01 "no save-as flow exists" deferrals)
- **Trigger:** user review of batch B — refusal of untitled buffers was correct, "But don't provide any solution to the user to rename it or others thing like that." The dead end is gone: every refusal path now offers a filename-input popup.

## Design

### New module: `src/terminal/windows/popups/save_as_popup.c/.h`

Strong-focus, centered filename-input popup (height=7, width=62, same family/geometry as the quit/close popups), built on the existing text-entry idiom (`TextBuffer` + `renderTextBuffer` + `tb_handleKey`, exactly like `few_action_popup.c`'s explorer input popup and `search_popup.c`).

- **Paint:** title `[ Save As ]`; explanation lines carry the TM-02 notification text ("No file specified: untitled buffer has no path yet." / "Your work is kept in the buffer until you name it.") — the spec allowed the notification to remain as the popup's rationale, and the TM-02 marker is preserved for the regression tests; `File name:` + text entry; footer `[Enter/Ctrl+S] Save  [Esc/Ctrl+Q] Cancel`.
- **Key handling:** Enter / `K_SPECIAL(0,'\r')` / Ctrl+S → confirm; Esc / Ctrl+Q / Ctrl+[ → cancel; everything else delegated to `tb_handleKey` (text editing, navigation, undo, clipboard) and consumed (strong focus). `popup->closable = false` is set after creation: the generic dispatcher's Esc/click-outside auto-close (`dispatchInputToTPW`) would bypass the cancel callback, which the quit/close continuations depend on — Esc/Ctrl+Q are therefore handled inside the popup's input handler. No mouse buttons (kept simple, per spec).
- **State:** `save_as_popup.c` owns `ctx->save_as_popup_active` (new `EditorContext` field, owner-module accessor `gui_isSaveAsPopupActive`, same pattern as DM-01's `close_popup_active`); raw init added in `editor_init.c` next to the legacy `quit_popup_active`/`force_quit` inits.
- **Lifecycle:** the confirm/cancel handlers copy `on_done`/`file_index` out of the state *before* `gui_closeTPW` (which frees it), then invoke the callback. The callback contract (`SaveAsDoneFn`, documented in the header): invoked exactly once on resolve (`saved=true` after a successful commit, `saved=false` on cancel); NOT invoked while the user keeps retrying — the popup stays open on empty names or failed saves so the user can fix the name in place.

### High-level commit: `inputActionSaveAsCommit` (`src/core/input_actions.c`)

Per the R1 architectural ruling, all save mechanics live in `input_actions.c`, not inline in `editor_input.c`:

1. Defensive guards (valid index, buffer must still be `NONE`).
2. `setupFile(path, &fc->io_file)` — the *same primitive the open path uses* (`setupFileContainer`): relative paths resolve against the editor CWD (consistent with how the app opens files), `path_args`/`path_abs` filled (`realpath` of the parent dir + basename for new files), status becomes `EXIST` (target on disk) or `DONT_EXIST` (new file). The buffer then looks exactly like a normal file buffer.
3. `saveFileContainer(fc)` — the existing save primitive; no duplicated save logic. On success status is `EXIST` (set by `saveFile`), so **CO-03's `assert(io_file->status == EXIST)` (editor_input.c:707, untouched) holds naturally** for any later Ctrl+S on the buffer.
4. Post-save wiring identical to the Ctrl+S saved-file body: `setlastFilePosition` + `saveCurrentStateControl` (undo-history state) + `notifyUser("File saved successfully.")`.
5. **LSP:** nothing extra — the normal save path engages no LSP (`didOpen` only happens at file open; the Ctrl+S body's `askFormatting` is conditional on an already-enabled LSP, which an untitled buffer never has). No more, no less, per spec.
6. **Failure policy:** on `saveFileContainer` failure → notify `"Failed to save file!"` and return false; if the target never reached `EXIST` on disk (the `DONT_EXIST` case), `io_file` is **reverted to the untitled state** (`NONE` + `"untitled"`). This is deliberate: a `DONT_EXIST` buffer with a failed save would trip CO-03's assert on the *next* Ctrl+S (the saved-file body asserts `EXIST` even after a failed save — pre-existing behavior for DONT_EXIST buffers, out of scope to fix here), so the revert keeps the fail-fast invariant safe and lets the user retry or cancel. An `EXIST`-target failure (e.g. read-only file) leaves status `EXIST` (assert-safe, retryable via normal Ctrl+S).
7. **Overwrite policy (documented decision):** saving over an existing file is **allowed without confirmation** — the user typed the name explicitly in a dedicated save-as dialog (vim/nano save-as behavior). The alternative (refuse like the explorer's "New File") would make it impossible to ever save an untitled buffer onto an existing path. Covered by `test_save_as_over_existing_file_is_allowed`.
8. Empty filename → rejected in the popup (`"Empty file name: ..."` warning, popup stays open); no filesystem contact.

### Wiring scope: ALL THREE paths done

1. **Ctrl+S on untitled** — `inputActionSaveNoneStatus` (the R1-designated seam): keeps its contract (`true` = caller skips the normal save body; saved buffers still return `false` → regular save path, CO-03 body byte-identical) but now opens the save-as popup instead of the dead-end notification. `on_done = NULL` (no continuation).
2. **Quit popup "Save and quit"** (`quit_popup.c`) — the TM-05 refusal loop now closes the quit popup and opens the save-as popup for the first edited untitled buffer with continuation `quit_save_as_done`: on cancel → TM-05 notification ("Save-as cancelled; quit aborted…", marker `"quit aborted"` preserved) and quit aborted; on success → chain (any *other* edited untitled buffer gets its own save-as), then the quit popup's own save-all-edited loop (failed save aborts the quit, TM-05 semantics), then `force_quit`. Multiple-untitled chaining is defensive (the PTY harness cannot easily produce two untitled buffers).
3. **Close popup (DM-01)** (`quit_popup.c`) — the "Cannot save an untitled buffer; discard it to close" refusal now closes the close popup and opens save-as with continuation `close_save_as_done`: on success the buffer closes (mirrors `close_buffer_popup_finish`, incl. the defensive `file_index == current_file_index` check); on cancel → "Close aborted…" notification, buffer stays open.

**Ctrl+Q guard:** `inputActionQuit` returns false while the save-as popup is focused (same DM-01 pattern as the close-popup guard) so the popup handles Ctrl+Q as cancel instead of opening the quit popup on top.

### PTY testability note (path 3)

The close-popup save-as path is wired and mirrors the fully-tested quit path, but its **precondition is unreachable in the PTY harness**: an untitled buffer with `file_count > 1` can only be created by opening a file from the file explorer, and explorer focus/clicks require mouse reporting, which the app runs with disabled (`mousemask(0, NULL)` in `term_handler.c`; the harness sends no mouse events). Coverage strategy: the save-as commit mechanics are fully PTY-tested through paths 1+2 (shared code), the close-then-save behavior for on-disk buffers is covered by the existing DM-01 `test_edited_buffer_save_then_close`, and `close_save_as_done` is a thin mirror of `close_buffer_popup_finish`. This is the only seam not directly exercised end-to-end; stated per the spec's "state clearly what you did" clause.

## Changes per file:function

| File | Change |
|---|---|
| `src/terminal/windows/popups/save_as_popup.h` (new) | `SaveAsDoneFn` callback type + contract; `gui_openSaveAsPopup`, `gui_isSaveAsPopupActive`. |
| `src/terminal/windows/popups/save_as_popup.c` (new) | `paint_save_as_popup`, `input_save_as_popup` (confirm/cancel/`tb_handleKey` delegation), `destroy_save_as_popup` (frees TextBuffer + state, clears active flag), `gui_openSaveAsPopup` (double-open + bounds guards, `closable=false`), `gui_isSaveAsPopupActive`, `get_input_text` (same dumpSelection idiom as few_action/search popups). |
| `src/core/input_actions.h` | Module doc updated (R2 built); `inputActionSaveNoneStatus` contract updated; new `inputActionSaveAsCommit` declared + documented; `inputActionQuit` doc notes the save-as guard. |
| `src/core/input_actions.c` | `inputActionSaveNoneStatus`: NONE-check kept, dead-end notification replaced by `gui_openSaveAsPopup(ctx, current, NULL)`. `inputActionQuit`: added `gui_isSaveAsPopupActive` guard. New `inputActionSaveAsCommit` (above). New includes: stdio/string, state_control.h, viewport_history.h, save_as_popup.h. |
| `src/terminal/windows/popups/quit_popup.c` | New `quit_save_as_done` + `close_save_as_done` continuations; quit-popup Ctrl+S refusal loop → save-as wiring; close-popup Ctrl+S NONE branch → save-as wiring. Includes save_as_popup.h. TM-05/DM-01 comments updated. |
| `src/core/editor_context.h` | New field `bool save_as_popup_active` (owner: save_as_popup.c). |
| `src/core/editor_init.c` | One init line `ctx->save_as_popup_active = false;` (legacy raw-init pattern, next to `quit_popup_active`). |
| `Makefile` | `src/terminal/windows/popups/save_as_popup.c` added to `SRC_MODULES` (after quit_popup.c). |
| `tests/e2e/test_save_as.py` (new) | 5 new-feature tests (see below). |
| `tests/e2e/test_save_untitled.py` (adapted — exception, see below) | Untitled case now asserts the save-as popup + explanation marker + Esc-cancel keeps work/disk empty; saved-file case untouched. |
| `tests/e2e/test_quit_save.py` (adapted — exception, see below) | Untitled case renamed `..._offers_save_as`: save-as popup offered, Esc cancel → "quit aborted" notification (TM-05 marker preserved) + intact dump; the two on-disk-file cases untouched. |

**Untouched (verified):** `src/core/editor_input.c` (zero diff; CO-03 `assert(io_file->status == EXIST)` byte-identical at line 707), persistence (`io_manager.c` setup/save), LSP, `lib/`, `analysis/` staging.

## Test adaptations (explicit exceptions to "do not modify existing tests")

Two existing tests encoded the *refused* behavior the user-approved feature supersedes (the spec itself states the notification may be replaced by the popup). Keeping them green was impossible without either dropping the feature or editing them; both were adapted **minimally, preserving the original regression intent** (editor never force-quits on these paths; work never lost; disk never written without an explicit save):

- `test_save_untitled.py::test_untitled_buffer_ctrl_s_keeps_editor_and_work` — the old flow typed `_STILL_HERE` after Ctrl+S and expected it in the *editor* buffer; with a modal strong-focus popup those keystrokes belong to the popup. The test now: asserts popup + "No file specified" marker (kept as popup rationale) + raw-printf marker gone → Esc cancel → disk empty → quit dump shows NONE/edited/work intact. The raw-printf BASE regression guard and the saved-file guard are unchanged.
- `test_quit_save.py::test_untitled_save_and_quit_refused` → `test_untitled_save_and_quit_offers_save_as` — asserts the save-as popup opens (instead of a bare refusal), Esc-cancel still produces the TM-05 `"quit aborted"` notification (message reworded to stay truthful: "Save-as cancelled; quit aborted…"), disk empty, dump intact. The positive quit-path save-as flow is covered by the new `test_quit_popup_save_as_then_quit_continues`; the unsaveable-file and happy-path TM-05 cases are untouched.

All other 23 pre-existing tests pass byte-for-byte unchanged.

## New-feature tests (`tests/e2e/test_save_as.py`) — no BASE to discriminate against

These are NEW-feature tests: the save-as flow did not exist before this change, so there is no BASE build where they fail for the right reason. Coverage:

1. `test_ctrl_s_untitled_save_as_writes_file_and_saves_normally_after` — gate (i): popup + explanation → typed name → file on disk with buffer content → "File saved successfully." → editor alive → subsequent Ctrl+S saves normally with **no popup** (CO-03 body path) → dump: status EXIST, path endswith typed name, unedited.
2. `test_ctrl_s_untitled_cancel_keeps_work_and_disk_empty` — gate (ii): Esc → nothing on disk, NONE/edited/work intact, editor alive.
3. `test_quit_popup_save_as_then_quit_continues` — gate (iii) quit path: quit popup → Ctrl+S → save-as → Enter → editor exits on its own (clean exit code, no sanitizer output) with the file on disk and dump EXIST/unedited.
4. `test_save_as_failure_readonly_dir_keeps_editor_and_work` — gate (iv): target in a 0555 dir → "Failed to save file" notified, editor alive, no file/temp on disk, Ctrl+Q cancel → dump NONE (revert), work intact.
5. `test_save_as_over_existing_file_is_allowed` — documented overwrite policy.

## Verification

- **Build:** `make` clean (clang, debug+ASAN), zero warnings on all changed/new files (recompiled touched files, grepped for diagnostics).
- **`make test`: 30/30 OK** (22.4s) — 25 pre-existing (2 adapted above) + 5 new feature tests.
- **Behavioral proof (PTY):** gates (i), (ii), (iv) and the quit path (iii) covered by the new tests above; close path (iii) = wired seam, precondition unreachable in the harness (documented above).
- **ASAN/LSAN:** binary built with `-fsanitize=address`; every test run's PTY output is checked for sanitizer markers by the harness (`quit()`) and by `check_clean_exit` (quit-path test); all 30 pass → allocation-heavy popup paths (open/confirm/cancel/failure, TextBuffer + state alloc/free) are leak-clean at exit.
- **Self-audit:** `git diff src/core/editor_input.c` empty; CO-03 assert present at `editor_input.c:707` untouched; staging limited to the 8 source/Makefile files + 3 test files by explicit path; `analysis/fixlog/FIXLOG.md` (pre-existing dirty) and `lib/` submodules untouched; this report left untracked/unstaged.
- **Bug caught by the gate during development:** the first rewrite of `inputActionSaveNoneStatus` dropped the NONE-status check and reopened the popup for *saved* buffers; gate test (i)'s "subsequent Ctrl+S saves normally" assertion caught it (popup reappeared, `_MORE` unsaved); fixed by restoring the `status != NONE → return false` contract. Recorded here per the fail-fast spirit.

## Notes for R3 (persistence) and future batches

1. **R3/persistence:** `io_file.path_abs` is now a real resolved path after a successful save-as (`realpath`), and `path_args` holds the typed name — persistence of open buffers should treat saved-as buffers exactly like buffers opened with a path argument. The `"untitled"` sentinel remains only for status-NONE buffers (reverted-failure case included). `setlastFilePosition`/`saveCurrentStateControl` are wired per successful save-as, so viewport/undo-state persistence works for these buffers already.
2. **Language feature:** save-as deliberately does NOT re-detect `fc->feature`/LSP from the new extension (the normal save path doesn't; spec: "no more, no less"). A future batch may want `LF_getFeatureForFile` + LSP `didOpen` on save-as (the explorer's rename does update `feature`); that would be a behavior addition, not a fix.
3. **CO-03 pre-existing sharp edge (out of scope, do not regress):** the Ctrl+S saved-file body asserts `io_file->status == EXIST` *even after a failed save*, so a `DONT_EXIST` buffer (opened via `al newfile.txt`) whose save fails on a read-only target would trip the assert on the next Ctrl+S. The save-as commit avoids creating that state (revert-to-NONE on failure), but the underlying assert-after-failed-save behavior in `editor_input.c` is pre-existing and untouched per CO-03's WORKS-AS-INTENDED ruling.
4. **Quit-popup chain:** multiple simultaneous edited untitled buffers chain save-as popups one after another (`quit_save_as_done` re-scans); defensive code, not PTY-covered (harness cannot easily create two untitled buffers).
5. **Mouse support:** the save-as popup is keyboard-only by design (spec: keep it simple); Confirm/Cancel mouse buttons could be added later following `few_action_popup.c`'s hover-button pattern.