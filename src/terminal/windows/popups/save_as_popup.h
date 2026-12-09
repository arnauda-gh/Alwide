#ifndef ALWIDE_SAVE_AS_POPUP_H
#define ALWIDE_SAVE_AS_POPUP_H

#include "../../../core/editor_context.h"

// Save-as completion callback (user-approved save-as flow for untitled buffers,
// 2026-12-09; supersedes the TM-02/TM-05/DM-01 dead-end deferrals).
// Invoked exactly once when the popup resolves:
//   saved=true  — the buffer was saved under the typed name (input_actions'
//                 inputActionSaveAsCommit succeeded; io_file.status is EXIST).
//   saved=false — the user cancelled (Esc/Ctrl+Q); the buffer is untouched.
// It is NOT invoked while the user keeps retrying (the popup stays open on
// empty names or failed saves), so a continuation may run later. file_index is
// the buffer the popup was opened for.
typedef void (*SaveAsDoneFn)(EditorContext* ctx, int file_index, bool saved);

// Opens the strong-focus filename-input popup for the buffer at file_index
// (an untitled buffer; the commit enforces that defensively). on_done may be
// NULL for the plain Ctrl+S flow, which needs no continuation.
void gui_openSaveAsPopup(EditorContext* ctx, int file_index, SaveAsDoneFn on_done);
bool gui_isSaveAsPopupActive(EditorContext* ctx);

#endif // ALWIDE_SAVE_AS_POPUP_H