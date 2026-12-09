#include "input_actions.h"

#include <stdio.h>
#include <string.h>

#include "../data-management/file_management.h"
#include "../data-management/state_control.h"
#include "../io-management/io_manager.h"
#include "../io-management/viewport_history.h"
#include "../terminal/term_handler.h"
#include "../terminal/windows/popups/quit_popup.h"
#include "../terminal/windows/popups/save_as_popup.h"
#include "../utils/logger.h"

bool inputActionQuit(EditorContext* ctx, EventLoopAction* out_action) {
  // DM-01: while the buffer-close confirmation popup is focused, let the popup
  // handle Ctrl+Q (cancel) instead of hijacking it into the quit flow, which
  // would bypass the close prompt and destroy unsaved work.
  if (gui_isClosePopupActive(ctx)) {
    return false;
  }

  // Save-as flow: while the save-as filename popup is focused, let it handle
  // Ctrl+Q (cancel) instead of opening the quit popup on top of it.
  if (gui_isSaveAsPopupActive(ctx)) {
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
  // TM-02 superseded by the user-approved save-as flow: an untitled buffer is
  // no longer a dead end. Open the filename-input popup so the user can name
  // and save the buffer; the popup carries the "No file specified"
  // explanation. On cancel the buffer + its unsaved work stay intact and the
  // editor keeps running — a save action still never returns EVENT_QUIT.
  // Saved buffers (status != NONE) keep following the regular save path.
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  if (fc->io_file.status != NONE) {
    return false;
  }
  gui_openSaveAsPopup(ctx, ctx->current_file_index, NULL);
  return true;
}

bool inputActionSaveAsCommit(EditorContext* ctx, int file_index, char* path) {
  if (ctx == NULL || path == NULL || file_index < 0 || file_index >= ctx->file_count) {
    return false;
  }
  FileContainer* fc = &ctx->files[file_index];
  if (fc->io_file.status != NONE) {
    return false; // Defensive: save-as only renames untitled buffers.
  }

  // Make the io_file look like a normal file buffer BEFORE invoking the
  // existing save: setupFile() is the same primitive the open path uses —
  // relative paths resolve against the editor CWD, path_args/path_abs are
  // filled and status becomes EXIST (target on disk) or DONT_EXIST (new file).
  setupFile(path, &fc->io_file);

  if (!saveFileContainer(fc)) {
    // Keep the buffer in a safe state: if the target never reached EXIST on
    // disk, revert to the untitled state so a later Ctrl+S (normal save body)
    // can never trip CO-03's assert(io_file->status == EXIST) on a half-saved
    // DONT_EXIST file. The user can retry with another name or cancel.
    if (fc->io_file.status != EXIST) {
      fc->io_file.status = NONE;
      snprintf(fc->io_file.path_args, sizeof(fc->io_file.path_args), "untitled");
      snprintf(fc->io_file.path_abs, sizeof(fc->io_file.path_abs), "untitled");
    }
    notifyUser(ctx, LOG_ERROR, "Failed to save file!");
    return false;
  }

  // Post-save wiring identical to the Ctrl+S saved-file body (minus the LSP
  // formatting step: an untitled buffer has no LSP engaged, and the normal
  // save path engages no LSP either — didOpen only happens at file open).
  setlastFilePosition(fc->io_file.path_abs, cursor_row(fc->cursor), cursor_col(fc->cursor), fc->screen_x,
                      fc->screen_y);
  if (!saveCurrentStateControl(*fc->history_root, fc->history_frame, fc->io_file.path_abs)) {
    notifyUser(ctx, LOG_WARNING, "Failed to save undo history state.");
  }
  notifyUser(ctx, LOG_INFO, "File saved successfully.");
  return true;
}