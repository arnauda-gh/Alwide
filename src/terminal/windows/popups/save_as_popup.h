#ifndef ALWIDE_SAVE_AS_POPUP_H
#define ALWIDE_SAVE_AS_POPUP_H

#include "../../../core/editor_context.h"

// Save-as completion callback, invoked exactly once when the popup resolves: saved=true — saved under the typed
// name (status EXIST); saved=false — cancelled, buffer untouched. NOT invoked while the user keeps retrying.
typedef void (*SaveAsDoneFn)(EditorContext* ctx, int file_index, bool saved);

// Opens the strong-focus filename-input popup for the buffer at file_index
// (an untitled buffer; the commit enforces that defensively). on_done may be
// NULL for the plain Ctrl+S flow, which needs no continuation.
void gui_openSaveAsPopup(EditorContext* ctx, int file_index, SaveAsDoneFn on_done);
bool gui_isSaveAsPopupActive(EditorContext* ctx);

#endif // ALWIDE_SAVE_AS_POPUP_H