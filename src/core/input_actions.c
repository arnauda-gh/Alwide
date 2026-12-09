#include "input_actions.h"

#include "../data-management/file_management.h"
#include "../io-management/io_manager.h"
#include "../terminal/term_handler.h"
#include "../terminal/windows/popups/quit_popup.h"
#include "../utils/logger.h"

bool inputActionQuit(EditorContext* ctx, EventLoopAction* out_action) {
  // DM-01: while the buffer-close confirmation popup is focused, let the popup
  // handle Ctrl+Q (cancel) instead of hijacking it into the quit flow, which
  // would bypass the close prompt and destroy unsaved work.
  if (gui_isClosePopupActive(ctx)) {
    return false;
  }

  if (gui_isQuitPopupActive(ctx)) {
    *out_action = EVENT_QUIT;
    return true;
  }

  bool any_edited = false;
  for (int i = 0; i < ctx->file_count; i++) {
    if (isFileEdited(&ctx->files[i])) {
      any_edited = true;
      break;
    }
  }

  if (any_edited) {
    gui_openQuitPopup(ctx);
    *out_action = EVENT_CONTINUE;
    return true;
  }

  *out_action = EVENT_QUIT;
  return true;
}

void inputActionCloseBuffer(EditorContext* ctx) {
  // DM-01: never destroy an edited buffer silently — confirm first with the
  // save/discard/cancel popup; unedited buffers still close instantly.
  if (ctx->file_count > 1 && isFileEdited(&ctx->files[ctx->current_file_index])) {
    gui_openClosePopup(ctx, ctx->current_file_index);
    return;
  }
  closeFile(&ctx->files, &ctx->file_count, &ctx->current_file_index, &ctx->refresh_local_vars);
  gui_updateOFW(&ctx->gui_context);
  gui_updateEDW(&ctx->gui_context);
}

bool inputActionSaveNoneStatus(EditorContext* ctx) {
  // TM-02: a save action must never return EVENT_QUIT. An untitled buffer has
  // no file path yet (no save-as flow exists): notify the user and keep the
  // editor running with the buffer + its unsaved work intact.
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  if (fc->io_file.status == NONE) {
    notifyUser(ctx, LOG_WARNING, "No file specified: untitled buffer has no path yet; your work is kept in the buffer.");
    return true;
  }
  return false;
}
