#ifndef ALWIDE_EDITOR_ACTIONS_H
#define ALWIDE_EDITOR_ACTIONS_H

#include "editor_context.h"

/**
 * High-level editor actions — the act_* API.
 *
 * Every multi-line action body of the editor_input.c input switches
 * (runInternalLogic + runSpecialKeyHandler) lives here: the switches only
 * dispatch keys to single act_* calls (user directive 2026-12-10, pure
 * refactor — behavior identical to the pre-refactor switch bodies).
 *
 * This module started as the R1 input-action wrappers (762c144: quit/close/
 * save) plus the R2 save-as flow (e87cfe9); this batch renamed it to
 * editor_actions and put every extracted switch-case action behind a
 * uniform act_NameOfTheAction API.
 *
 * The save-as flow for untitled buffers (user-approved feature, 2026-12-09,
 * superseding the TM-02/TM-05/DM-01 deferral notes) builds on this module:
 * act_SaveNoneStatus offers the filename popup, and act_SaveAsCommit is the
 * single high-level save-as entry point used by the popup and by the
 * quit/close popup continuations.
 */

// ---------------------------------------------------------------------------
// Quit / close / save (R1 + R2, renamed to the act_* API)
// ---------------------------------------------------------------------------

// Ctrl+Q quit decision. Returns true when the action is handled (*out_action
// is set); returns false when the buffer-close confirmation popup is focused
// and must handle the key itself (DM-01), so input falls through to the
// popup dispatcher instead of the quit flow. Also returns false while the
// save-as filename popup is focused (it handles Ctrl+Q as cancel itself).
bool act_Quit(EditorContext* ctx, EventLoopAction* out_action);

// Ctrl+W buffer close. Edited buffers with other buffers open get the
// save/discard/cancel confirmation popup first (DM-01); unedited buffers (or
// the only buffer) close instantly. Always consumes the key.
void act_CloseBuffer(EditorContext* ctx);

// Ctrl+S untitled-buffer action. Returns true when the active buffer has no
// path yet (status NONE): the save-as filename popup is opened and the caller
// must skip the normal save body (act_Save). TM-02 (notify-and-keep-running)
// is superseded by the approved save-as flow: the popup carries the "No file
// specified" explanation, and on cancel the buffer + its unsaved work stay
// intact; a save action still never returns EVENT_QUIT. Returns false for
// saved buffers, which follow the regular save path.
bool act_SaveNoneStatus(EditorContext* ctx);

// Save-as commit (high-level save-as entry point). Turns the untitled buffer
// at file_index into a real file buffer and saves it with the existing save
// primitives — no duplicated save logic: setupFile() (the same primitive the
// open path uses) resolves a relative path against the editor CWD, fills
// path_args/path_abs and sets status EXIST/DONT_EXIST, then
// saveFileContainer() writes it like any normal file. On success the buffer
// is EXIST (so CO-03's assert in act_Save holds naturally for any later
// save) and gets the same post-save wiring as that body (viewport position +
// undo-history state control). On failure it notifies and returns false; a
// buffer whose target never reached EXIST on disk is reverted to the untitled
// state so a later Ctrl+S can never trip CO-03 on a half-saved DONT_EXIST
// file. Returns false for invalid indices or buffers that are not untitled
// (defensive).
bool act_SaveAsCommit(EditorContext* ctx, int file_index, char* path);

// Ctrl+S saved-file save body: optional LSP formatting wait, the file save,
// the success/failure notification, CO-03's assert(io_file->status == EXIST)
// (intentional fail-fast — preserved byte-identical from the original switch
// body), viewport position persistence and undo-history state control.
void act_Save(EditorContext* ctx);

// ---------------------------------------------------------------------------
// Extracted switch-case actions (bodies moved verbatim from editor_input.c)
// ---------------------------------------------------------------------------

// H_KEY_PASTE_START: consume a bracketed paste as plain text, stripping
// control sequences (anti-pastejacking); routes the text to the focused
// toplevel popup or inserts it in the editor buffer.
void act_BracketedPaste(EditorContext* ctx);

// BEGIN_MOUSE_LISTEN / MOUSE_IN_OUT / H_KEY_RESIZE: resize the editor
// windows and reposition the notifications.
void act_Resize(EditorContext* ctx);

// Character navigation (Ctrl+K/J/I/N, arrows), with signature-help popup
// dismissal when stepping over/into a bracket.
void act_MoveRight(EditorContext* ctx);
void act_MoveLeft(EditorContext* ctx);
void act_MoveUp(EditorContext* ctx);
void act_MoveDown(EditorContext* ctx);

// Selection extension by one character (Ctrl+Shift+K/J/I/N, Shift+arrows).
void act_SelectRight(EditorContext* ctx);
void act_SelectLeft(EditorContext* ctx);
void act_SelectUp(EditorContext* ctx);
void act_SelectDown(EditorContext* ctx);

// Word navigation (Ctrl+Left/Right), with signature-help popup dismissal.
void act_MoveWordRight(EditorContext* ctx);
void act_MoveWordLeft(EditorContext* ctx);

// Selection extension by one word (Ctrl+Shift+Left/Right).
void act_SelectWordRight(EditorContext* ctx);
void act_SelectWordLeft(EditorContext* ctx);

// Buffer switch (Ctrl+Shift+Up/Down: previous/next open file).
void act_PrevFile(EditorContext* ctx);
void act_NextFile(EditorContext* ctx);

// Line start/end (H_KEY_BEGIN skips leading whitespace; H_KEY_END and
// Ctrl+; go to the line end; Shift+End extends the selection to the end).
void act_GoToBegin(EditorContext* ctx);
void act_GoToEnd(EditorContext* ctx);
void act_SelectToEnd(EditorContext* ctx);

// Undo/redo (Ctrl+Z / Ctrl+Y) with EDW refresh and completion re-ask.
void act_Undo(EditorContext* ctx);
void act_Redo(EditorContext* ctx);

// Ctrl+A: select the whole buffer.
void act_SelectAll(EditorContext* ctx);

// Ctrl+F: open the search popup prefilled with the current selection.
void act_Search(EditorContext* ctx);

// Ctrl+X: cut the selection to the clipboard.
void act_Cut(EditorContext* ctx);

// Ctrl+V: paste the clipboard content at the cursor (selection replaced).
void act_Paste(EditorContext* ctx);

// Ctrl+Shift+: / Ctrl+_: toggle line comments.
void act_ToggleComment(EditorContext* ctx);

// H_KEY_ENTER (and H_KEY_SHIFT_ENTER after its goToEnd fallthrough): insert
// a new line, with on-type formatting.
void act_NewLine(EditorContext* ctx);

// Deletions: Ctrl+H / Ctrl+Delete (word backward), H_KEY_DELETE (backward
// char, auto-pair aware), H_KEY_SUPPR (forward char), Ctrl+Suppr (word
// forward), Ctrl+D (line).
void act_DeleteWordBackward(EditorContext* ctx);
void act_DeleteBackward(EditorContext* ctx);
void act_DeleteForward(EditorContext* ctx);
void act_DeleteWordForward(EditorContext* ctx);
void act_DeleteLine(EditorContext* ctx);

// H_KEY_TAB: indent the selection (or insert a tab/spaces at the cursor);
// H_KEY_SHIFT_TAB: de-indent the selected lines.
void act_Indent(EditorContext* ctx);
void act_Deindent(EditorContext* ctx);

// Ctrl+B: toggle the sidebar window.
void act_ToggleSidebar(EditorContext* ctx);

// H_KEY_ESCAPE / Ctrl+[: dismiss the editor popups and clear the selection.
void act_Dismiss(EditorContext* ctx);

#endif // ALWIDE_EDITOR_ACTIONS_H
