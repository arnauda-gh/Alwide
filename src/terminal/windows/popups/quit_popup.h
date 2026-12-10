#ifndef ALWIDE_QUIT_POPUP_H
#define ALWIDE_QUIT_POPUP_H

#include "../../../core/editor_context.h"

void gui_openQuitPopup(EditorContext* ctx);
bool gui_isQuitPopupActive(EditorContext* ctx);

// DM-01: confirmation popup shown before a buffer with unsaved changes is closed
// (Ctrl+W). Offers save-then-close / discard-and-close / cancel.
void gui_openClosePopup(EditorContext* ctx, int file_index);
bool gui_isClosePopupActive(EditorContext* ctx);
// DM-01: reset the buffer-close popup state at context init — owner-module
// entry point so other modules never touch close_popup_active raw.
void gui_resetClosePopupState(EditorContext* ctx);

#endif // ALWIDE_QUIT_POPUP_H
