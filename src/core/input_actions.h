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
 * R2 (save-as flow) will build on this module: inputActionSaveNoneStatus is
 * the seam where an untitled buffer is currently refused — a save-as
 * implementation should hook in here (or next to it) rather than back in the
 * Ctrl+S switch case.
 */

// Ctrl+Q quit decision. Returns true when the action is handled (*out_action
// is set); returns false when the buffer-close confirmation popup is focused
// and must handle the key itself (DM-01), so input falls through to the
// popup dispatcher instead of the quit flow.
bool inputActionQuit(EditorContext* ctx, EventLoopAction* out_action);

// Ctrl+W buffer close. Edited buffers with other buffers open get the
// save/discard/cancel confirmation popup first (DM-01); unedited buffers (or
// the only buffer) close instantly. Always consumes the key.
void inputActionCloseBuffer(EditorContext* ctx);

// Ctrl+S untitled-buffer guard (TM-02). Returns true when the active buffer
// has no path yet (status NONE): the user is notified and the editor keeps
// running with the buffer + its unsaved work intact; the caller must skip the
// normal save body. Returns false for saved buffers, which follow the regular
// save path.
bool inputActionSaveNoneStatus(EditorContext* ctx);

#endif // ALWIDE_INPUT_ACTIONS_H
