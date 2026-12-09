#ifndef ALWIDE_QUIT_POPUP_H
#define ALWIDE_QUIT_POPUP_H

#include "../../../core/editor_context.h"

void gui_openQuitPopup(EditorContext* ctx);
bool gui_isQuitPopupActive(EditorContext* ctx);

// DM-01: confirmation popup shown before a buffer with unsaved changes is closed
// (Ctrl+W). Offers save-then-close / discard-and-close / cancel.
void gui_openClosePopup(EditorContext* ctx, int file_index);
bool gui_isClosePopupActive(EditorContext* ctx);

#endif // ALWIDE_QUIT_POPUP_H
