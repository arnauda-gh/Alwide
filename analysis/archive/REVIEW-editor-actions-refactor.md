# REVIEW — editor_actions refactor (R4 batch): rename + full switch-case extraction

- **Branch:** `fix/save-flow` · **Commit:** `513d4c0` (single commit, on top of `3497345`)
- **Status:** DONE · pure refactor, zero behavior change
- **Directive:** rename `input_actions` → `editor_actions`; fill the module with ALL
  multi-line actions from the editor_input.c input switches; every public function
  named `act_NameOfTheAction()`.

## Files changed

| File | Change |
|---|---|
| `src/core/input_actions.c/h` → `src/core/editor_actions.c/h` | renamed (old paths staged as explicit deletions, new paths as additions); module rewritten around the `act_*` API |
| `src/core/editor_input.c` | 828 → 497 lines; both input switches are now dispatch-only; paste helpers + `handleTabInsertion` moved out; unused-after-move locals dropped (`desired_column`, `screen_x/y`, `history_frame`, `history_root`, `io_file`, `lsp_data`, `lsp_ctx`, `tmp`) |
| `Makefile` | `SRC_MODULES`: `src/core/input_actions.c` → `src/core/editor_actions.c` (position kept) |
| `src/terminal/windows/popups/save_as_popup.c/h` | only caller of the old API: include + `act_SaveAsCommit` call + comment references updated |

`analysis/fixlog/FIXLOG.md` left dirty/unstaged as instructed. No `lib/` changes. No
branches switched/created, no resets, nothing pushed.

## New module API surface (41 public functions, all `act_*`)

### Renamed from R1+R2 (bodies verbatim)
| Function | Absorbed |
|---|---|
| `bool act_Quit(ctx, out_action)` | ex-`inputActionQuit` — DM-01 close-popup guard, save-as-popup guard, quit-popup confirm, edited-buffer quit popup wiring |
| `void act_CloseBuffer(ctx)` | ex-`inputActionCloseBuffer` — DM-01 gate + close path |
| `bool act_SaveNoneStatus(ctx)` | ex-`inputActionSaveNoneStatus` — TM-02-superseded untitled-buffer guard (opens save-as popup) |
| `bool act_SaveAsCommit(ctx, idx, path)` | ex-`inputActionSaveAsCommit` — R2 save-as commit primitive (setupFile → saveFileContainer → post-save wiring; revert-to-untitled on failure) |

### Newly extracted (bodies moved verbatim from the switches)
| Function | Key(s) | Absorbed body |
|---|---|---|
| `act_Save` | Ctrl+S | saved-file body: LSP formatting wait (`askFormatting`+`waitForLspResponse(200)`), `saveFileContainer`, success/fail notify, **CO-03 assert**, `setlastFilePosition`, `saveCurrentStateControl` |
| `act_BracketedPaste` | H_KEY_PASTE_START | ex-`handleBracketedPaste` (anti-pastejacking consumer) + statics `appendPasteByte`, `hasFocusedTPW` moved with it |
| `act_Resize` | BEGIN_MOUSE_LISTEN / MOUSE_IN_OUT / H_KEY_RESIZE | resizeOFW + resizeEDW + notifications reposition + GUI update |
| `act_MoveRight/Left/Up/Down` | Ctrl+K/J/I/N, arrows | char navigation incl. signature-help popup dismissal on brackets + completion re-ask |
| `act_SelectRight/Left/Up/Down` | Ctrl+Shift+K/J/I/N, Shift+arrows | selection extension |
| `act_MoveWordRight/Left` | Ctrl+Left/Right | word navigation + signature-help dismissal + completion |
| `act_SelectWordRight/Left` | Ctrl+Shift+Left/Right | word selection extension |
| `act_PrevFile/NextFile` | Ctrl+Shift+Down/Up | buffer switch (index clamp, refresh, OFW update, popup close) |
| `act_GoToBegin` | H_KEY_BEGIN | begin-of-line whitespace-skip idiom (goToBegin + word-skip pair, unchanged) |
| `act_GoToEnd` / `act_SelectToEnd` | Ctrl+; / End / Shift+End | line end (select variant closes popups) |
| `act_Undo` / `act_Redo` | Ctrl+Z / Ctrl+Y | undo/redo + `old_history_frame` reset + EDW refresh + completion |
| `act_SelectAll` | Ctrl+A | whole-buffer selection |
| `act_Search` | Ctrl+F | dump selection → search popup → free |
| `act_Cut` / `act_Paste` | Ctrl+X / Ctrl+V | clipboard cut / paste (selection replace + history action) |
| `act_ToggleComment` | Ctrl+Shift+: / Ctrl+_ | `ilj_toggleComments` + EDW refresh |
| `act_NewLine` | H_KEY_ENTER (and SHIFT_ENTER after its in-switch `goToEnd` fallthrough) | new line insert + history + `askOnTypeFormatting("\n")` |
| `act_DeleteWordBackward` | Ctrl+H / Ctrl+Delete | word-backward delete + signature re-ask + completion |
| `act_DeleteBackward` | H_KEY_DELETE | auto-pair-aware backward delete (the case's early `break` became a function `return`; remaining statements identical) + signature re-ask |
| `act_DeleteForward` | H_KEY_SUPPR | forward char delete + completion + EDW refresh |
| `act_DeleteWordForward` | Ctrl+Suppr | word-forward delete + completion + EDW refresh |
| `act_DeleteLine` | Ctrl+D | select-line-if-no-selection + delete + popup close + EDW refresh |
| `act_Indent` / `act_Deindent` | Tab / Shift+Tab | indent selection or insert tab/spaces (static `handleTabInsertion` moved here) / de-indent selection |
| `act_ToggleSidebar` | Ctrl+B | `gui_switchSBW` + GUI update |
| `act_Dismiss` | Esc / Ctrl+[ | close EDW popups + clear selection |

Static helpers moved with their only callers: `appendPasteByte`, `hasFocusedTPW`
(with `act_BracketedPaste`), `handleTabInsertion` (with `act_Indent`). Shared
primitives (`buildModuleContext` — verified pure: `filesStateOf`/`viewPortOf` only
pack pointers) are called per-action where used; the unconditional per-key call at
the top of `runSpecialKeyHandler` was removed with its only consumers (`lsp_ctx` for
`act_NewLine`/`act_Indent`), which is behavior-identical because the function is pure.

## What stayed in the switches, and why

Single-statement (or protocol-only) bodies, per the directive's "trivial
single-statement cases may stay" allowance:

- `runSpecialKeyHandler`: H_KEY_MOUSE (`handleClick`), H_KEY_CTRL_DOWN/UP
  (`selectWord`), Ctrl+R (`askFormatting`), Ctrl+U/P (`navigateBack/Forward`),
  Ctrl+C (`saveToClipBoard`), Ctrl+Q (`return EVENT_QUIT`), Ctrl+E
  (`gui_switchFEW`), Ctrl+L (`gui_switchOFW`), Ctrl+Space (`askCompletion` force),
  default (`logInput`), and H_KEY_SHIFT_ENTER's single `goToEnd` statement (the
  original implicit fallthrough into H_KEY_ENTER is preserved structurally).
- `runInternalLogic`: H_KEY_PASTE_END (`*out_action` protocol only),
  ONLY_REPAINT_INPUT (single `gui_updateGUI`).
- Ctrl+S keeps its 3-line guard shape (`if (act_SaveNoneStatus(ctx)) break;`
  then `act_Save(ctx)`) — the guard is a dispatch decision, not an action body.
- Pre-existing unused local `FileNode** root` in `runSpecialKeyHandler` left
  untouched (pre-existing dead code, not created by this extraction; clang with
  the project flags does not warn on unused locals).
- `handleCharInsertion`, `readNextInput`, escape/UTF-8 decoding, mouse coalescing,
  `dispatchInput`, `handlePopupInput` — not switch-case action bodies; untouched.

## CO-03 assert disposition

**Moved byte-identical.** `assert(io_file->status == EXIST);` was relocated from the
Ctrl+S switch body (old `editor_input.c:707`, 6-space indent) into `act_Save`
(`editor_actions.c:223`, 2-space function-body indent). The statement text is
byte-identical; only the leading indentation reflects the new context. Not removed,
reworded, or reframed. `git diff` of the commit shows exactly one `-` and one `+`
of that line. The debug-build fail-fast semantics (Rev. 4 ruling: WORKS-AS-INTENDED)
are unchanged, and `act_SaveAsCommit`'s revert-to-untitled guarantee (R2) still
protects it from half-saved DONT_EXIST buffers.

## Verification tails

- **Build:** `make` — clean compile, **zero warnings** (clang 22, debug+ASAN flags).
- **Suite:** `timeout 900 make test` → `Ran 34 tests in 23.761s` / `OK` — **34/34**
  (DM-01/TM-02/TM-05/R2/R3 + 14 baseline; PTY harnesses with bounded deadlines).
  ASAN build throughout: suite green ⇒ ASAN-clean.
- **Self-audit:**
  - `grep -rn "input_actions\|inputAction" src/ tests/ Makefile` → **zero hits**
    (one historical doc-comment mention was reworded to satisfy the gate; history
    remains traceable via commits `762c144`/`e87cfe9`).
  - All 41 public functions in `editor_actions.h` match `act_` prefix; no other
    declarations.
  - All 40 `act_*` functions dispatched exactly once from the switches (grep count).
  - Switch cases contain no multi-line bodies (only the documented single-statement
    ones remain).

## Notes for future batches

1. **Anything touching `editor_input.c` key handling must go through `act_*`.** The
   switches are dispatch-only; new editor actions belong in `editor_actions.c/h`
   with the `act_` name, not as new inline case bodies.
2. `act_Save` owns the CO-03 assert — do not add early returns before it inside
   `act_Save`, and keep the assert when touching that body (Rev. 4 ruling).
3. `buildModuleContext` is pure and is now called per-action (`act_NewLine`,
   `act_Indent`, plus `handleCharInsertion`/`handlePopupInput` as before). If a new
   action needs a `ModuleContext`, call it inside the action; do not re-add a
   per-key call in `runSpecialKeyHandler`.
4. The save-as entry point remains `act_SaveAsCommit` (used by `save_as_popup.c`);
   `act_SaveNoneStatus` remains the Ctrl+S untitled guard. Quit/close popup
   continuations keep using the same primitives — no redesign performed.
5. `act_DeleteBackward` converts the original in-case `break` (auto-pair delete
   path) into a function `return` — the only structural (not textual) change in any
   extracted body; semantics identical (skip remaining statements, EVENT_CONTINUE).
