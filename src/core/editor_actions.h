#ifndef ALWIDE_EDITOR_ACTIONS_H
#define ALWIDE_EDITOR_ACTIONS_H

#include "editor_context.h"

/** High-level editor actions (act_* API): the editor_input.c switches only
 * dispatch keys here; act_SaveNoneStatus/act_SaveAsCommit drive save-as. */

// ---------------------------------------------------------------------------
// Quit / close / save (R1 + R2, renamed to the act_* API)
// ---------------------------------------------------------------------------

// Ctrl+Q quit decision. True when handled (*out_action set); false while the
// close (DM-01) or save-as popup is focused — those handle Ctrl+Q themselves.
bool act_Quit(EditorContext* ctx, EventLoopAction* out_action);

// Ctrl+W buffer close: edited buffers (with others open) confirm first (DM-01);
// unedited/the-only buffer closes instantly. Always consumes the key.
void act_CloseBuffer(EditorContext* ctx);

// Ctrl+S untitled-buffer action: true (status NONE) opens the save-as popup and
// the caller must skip act_Save; false for saved buffers. Cancel keeps work intact.
bool act_SaveNoneStatus(EditorContext* ctx);

// Save-as commit: setupFile() + saveFileContainer() turn an untitled buffer into
// a saved one; failure reverts to untitled so act_Save's CO-03 assert never trips.
bool act_SaveAsCommit(EditorContext* ctx, int file_index, char* path);

// Ctrl+S saved-file save body: LSP formatting wait, save, CO-03's fail-fast
// assert(status == EXIST), viewport persistence, undo-history state control.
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
