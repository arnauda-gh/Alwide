#ifndef ALWIDE_INPUT_ACTIONS_H
#define ALWIDE_INPUT_ACTIONS_H

#include "editor_context.h"

/**
 * High-level input actions for editor commands.
 *
 * Extracted from the switch cases of editor_input.c (user review 2026-12-09):
 * the low-level decision logic (guards, scans, popup wiring) lives here, so
 * editor_input.c only dispatches keys to single high-level calls.
 *
 * The save-as flow for untitled buffers (user-approved feature, 2026-12-09,
 * superseding the TM-02/TM-05/DM-01 deferral notes) builds on this module:
 * inputActionSaveNoneStatus offers the filename popup, and
 * inputActionSaveAsCommit is the single high-level save-as entry point used
 * by the popup and by the quit/close popup continuations.
 */

// Ctrl+Q quit decision. Returns true when the action is handled (*out_action
// is set); returns false when the buffer-close confirmation popup is focused
// and must handle the key itself (DM-01), so input falls through to the
// popup dispatcher instead of the quit flow. Also returns false while the
// save-as filename popup is focused (it handles Ctrl+Q as cancel itself).
bool inputActionQuit(EditorContext* ctx, EventLoopAction* out_action);

// Ctrl+W buffer close. Edited buffers with other buffers open get the
// save/discard/cancel confirmation popup first (DM-01); unedited buffers (or
// the only buffer) close instantly. Always consumes the key.
void inputActionCloseBuffer(EditorContext* ctx);

// Ctrl+S untitled-buffer action. Returns true when the active buffer has no
// path yet (status NONE): the save-as filename popup is opened and the caller
// must skip the normal save body. TM-02 (notify-and-keep-running) is
// superseded by the approved save-as flow: the popup carries the "No file
// specified" explanation, and on cancel the buffer + its unsaved work stay
// intact; a save action still never returns EVENT_QUIT. Returns false for
// saved buffers, which follow the regular save path.
bool inputActionSaveNoneStatus(EditorContext* ctx);

// Save-as commit (high-level save-as entry point). Turns the untitled buffer
// at file_index into a real file buffer and saves it with the existing save
// primitives — no duplicated save logic: setupFile() (the same primitive the
// open path uses) resolves a relative path against the editor CWD, fills
// path_args/path_abs and sets status EXIST/DONT_EXIST, then
// saveFileContainer() writes it like any normal file. On success the buffer
// is EXIST (so CO-03's assert in the Ctrl+S saved-file body holds naturally
// for any later save) and gets the same post-save wiring as that body
// (viewport position + undo-history state control). On failure it notifies
// and returns false; a buffer whose target never reached EXIST on disk is
// reverted to the untitled state so a later Ctrl+S can never trip CO-03 on a
// half-saved DONT_EXIST file. Returns false for invalid indices or buffers
// that are not untitled (defensive).
bool inputActionSaveAsCommit(EditorContext* ctx, int file_index, char* path);

#endif // ALWIDE_INPUT_ACTIONS_H