#include "quit_popup.h"
#include <stdlib.h>
#include <string.h>

#include "../../../data-management/file_management.h"
#include "../../../data-management/file_structure.h"
#include "../../../data-management/state_control.h"
#include "../../../advanced/lsp/lsp_handler.h"
#include "../../../environnement/constants.h"
#include "../../../io-management/viewport_history.h"
#include "../../../utils/logger.h"
#include "../../key_management.h"
#include "../../term_handler.h"
#include "../tpw.h"
#include "save_as_popup.h"

static void paint_quit_popup(gui_TPW* popup, void* payload) {
  WINDOW* w = popup->tpw;
  int width = popup->width;

  werase(w);
  box(w, 0, 0);

  // Centered Title
  wattron(w, A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));
  mvwprintw(w, 0, (width - 20) / 2, " [ Unsaved Changes ] ");
  wattroff(w, A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));

  // Message
  mvwprintw(w, 2, (width - 37) / 2, "You have at least one file not saved.");

  // Footer Options
  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  mvwprintw(w, 4, 4, "[Ctrl + S] Save and quit");
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));

  wattron(w, A_BOLD | COLOR_PAIR(ERROR_COLOR_PAIR));
  mvwprintw(w, 4, 30, "[Ctrl + Q] Quit without saving");
  wattroff(w, A_BOLD | COLOR_PAIR(ERROR_COLOR_PAIR));
}

// Save-as continuation for the quit popup (user-approved save-as flow, which
// supersedes the TM-05 dead-end refusal). On success the quit proceeds exactly
// like the quit popup's own "Save and quit": any other edited untitled buffer
// gets its own save-as first (chain), then every remaining edited on-disk
// buffer is saved, then the editor quits. On cancel the quit aborts with the
// TM-05 notification and every buffer stays intact.
static void quit_save_as_done(EditorContext* ctx, int file_index, bool saved) {
  if (!saved) {
    notifyUser(ctx, LOG_WARNING, "Save-as cancelled; quit aborted. The untitled work stays in the buffer.");
    return;
  }

  for (int i = 0; i < ctx->file_count; i++) {
    FileContainer* fc = &ctx->files[i];
    if (isFileEdited(fc) && fc->io_file.status == NONE) {
      gui_openSaveAsPopup(ctx, i, quit_save_as_done);
      return;
    }
  }

  for (int i = 0; i < ctx->file_count; i++) {
    FileContainer* fc = &ctx->files[i];
    if (isFileEdited(fc) && fc->io_file.status != NONE) {
      if (!saveFileContainer(fc)) {
        notifyUser(ctx, LOG_ERROR, "Failed to save file!");
        return; // Quit aborted (TM-05): editor stays alive, buffers intact.
      }
      setlastFilePosition(fc->io_file.path_abs, cursor_row(fc->cursor), cursor_col(fc->cursor), fc->screen_x,
                          fc->screen_y);
      saveCurrentStateControl(*fc->history_root, fc->history_frame, fc->io_file.path_abs);
    }
  }
  ctx->force_quit = true;
  gui_updateGUI(&ctx->gui_context);
}

static bool input_quit_popup(gui_TPW* popup, int key, MEVENT* m_event, void* payload) {
  EditorContext* ctx = (EditorContext*)payload;

  // q : quit
  if (key == 'q') {
    gui_closeTPW(&ctx->gui_context, popup);
    return true;
  }

  // Ctrl+S: Save and quit
  if (key == K_SPECIAL(K_MOD_CTRL, 's')) {
    // Save-as flow: an edited untitled buffer is named first via the save-as
    // popup; the quit continues from quit_save_as_done once it is saved (TM-05:
    // never silently discard an untitled buffer's work against the user's
    // explicit save choice).
    for (int i = 0; i < ctx->file_count; i++) {
      FileContainer* fc = &ctx->files[i];
      if (isFileEdited(fc) && fc->io_file.status == NONE) {
        gui_closeTPW(&ctx->gui_context, popup);
        gui_openSaveAsPopup(ctx, i, quit_save_as_done);
        return true;
      }
    }

    // Save all edited files. A failed save aborts the quit (TM-05: same check
    // as the close popup) — the editor stays alive with every buffer intact.
    for (int i = 0; i < ctx->file_count; i++) {
      FileContainer* fc = &ctx->files[i];
      if (isFileEdited(fc) && fc->io_file.status != NONE) {
        if (!saveFileContainer(fc)) {
          gui_closeTPW(&ctx->gui_context, popup);
          notifyUser(ctx, LOG_ERROR, "Failed to save file!");
          return true;
        }
        setlastFilePosition(fc->io_file.path_abs, cursor_row(fc->cursor), cursor_col(fc->cursor), fc->screen_x, fc->screen_y);
        saveCurrentStateControl(*fc->history_root, fc->history_frame, fc->io_file.path_abs);
      }
    }
    ctx->force_quit = true;
    gui_closeTPW(&ctx->gui_context, popup);
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  // Ctrl+Q: Quit without saving
  if (key == K_SPECIAL(K_MOD_CTRL, 'q')) {
    ctx->force_quit = true;
    gui_closeTPW(&ctx->gui_context, popup);
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  // Consume any other key inputs so they do not fall back into the editor
  return true;
}

static void destroy_quit_popup(gui_TPW* popup, void* payload) {
  EditorContext* ctx = (EditorContext*)payload;
  ctx->quit_popup_active = false;
}

void gui_openQuitPopup(EditorContext* ctx) {
  if (ctx->quit_popup_active) {
    return;
  }

  // Position at center: height=6, width=62
  gui_TPW* popup = gui_showTPWPositioned(&ctx->gui_context, 6, 62, GUI_TPW_POS_CENTER,
                                                     paint_quit_popup, input_quit_popup,
                                                     destroy_quit_popup, ctx);
  if (popup) {
    ctx->quit_popup_active = true;
    gui_updateGUI(&ctx->gui_context);
  }
}

bool gui_isQuitPopupActive(EditorContext* ctx) {
  return ctx->quit_popup_active;
}

//// -------------- CLOSE-BUFFER POPUP (DM-01) --------------
// Shown when closing a buffer (Ctrl+W) would destroy unsaved changes.
// Mirrors the quit popup's save/discard interaction for a single buffer.

static void paint_close_popup(gui_TPW* popup, void* payload) {
  WINDOW* w = popup->tpw;
  int width = popup->width;

  werase(w);
  box(w, 0, 0);

  // Centered Title
  wattron(w, A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));
  mvwprintw(w, 0, (width - 20) / 2, " [ Unsaved Changes ] ");
  wattroff(w, A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));

  // Message
  mvwprintw(w, 2, (width - 48) / 2, "This file has unsaved changes. Close it anyway?");

  // Footer Options
  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  mvwprintw(w, 4, 2, "[Ctrl + S] Save and close");
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));

  wattron(w, A_BOLD | COLOR_PAIR(ERROR_COLOR_PAIR));
  mvwprintw(w, 4, 28, "[D] Discard and close");
  wattroff(w, A_BOLD | COLOR_PAIR(ERROR_COLOR_PAIR));

  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  mvwprintw(w, 4, 50, "[Q] Cancel");
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
}

// Actually close the targeted buffer. Only reached after the user chose save or
// discard; mirrors the post-close updates of the Ctrl+W handler.
static void close_buffer_popup_finish(gui_TPW* popup, EditorContext* ctx) {
  gui_closeTPW(&ctx->gui_context, popup);
  if (ctx->close_popup_file_index != ctx->current_file_index) {
    return; // Defensive: target moved; never destroy the wrong buffer.
  }
  // LSP-14 (batch B→A merge handoff): the popup path mirrors the Ctrl+W hook —
  // didClose BEFORE closeFile destroys the buffer. Cancel never reaches here,
  // so a cancelled prompt sends no close (the seam DM-01 required).
  if (ctx->file_count > 1) {
    FileContainer* fc = &ctx->files[ctx->current_file_index];
    LSP_notifyLspFileDidCloseForBuffer(&fc->lsp_datas, fc->io_file.path_abs);
  }
  closeFile(&ctx->files, &ctx->file_count, &ctx->current_file_index, &ctx->refresh_local_vars);
  gui_updateOFW(&ctx->gui_context);
  gui_updateEDW(&ctx->gui_context);
}

// Save-as continuation for the close popup: close the buffer once it has been
// saved under a real name (mirrors close_buffer_popup_finish's post-save
// close). On cancel the buffer stays open with its unsaved work.
static void close_save_as_done(EditorContext* ctx, int file_index, bool saved) {
  if (!saved) {
    notifyUser(ctx, LOG_WARNING, "Close aborted: the untitled buffer stays open with its unsaved work.");
    return;
  }
  if (file_index != ctx->current_file_index) {
    return; // Defensive: target moved; never destroy the wrong buffer.
  }
  closeFile(&ctx->files, &ctx->file_count, &ctx->current_file_index, &ctx->refresh_local_vars);
  gui_updateOFW(&ctx->gui_context);
  gui_updateEDW(&ctx->gui_context);
}

static bool input_close_popup(gui_TPW* popup, int key, MEVENT* m_event, void* payload) {
  EditorContext* ctx = (EditorContext*)payload;

  int index = ctx->close_popup_file_index;
  bool valid_index = (index >= 0 && index < ctx->file_count);
  FileContainer* fc = valid_index ? &ctx->files[index] : NULL;

  // Ctrl+S: save the file, then close the buffer.
  if (key == K_SPECIAL(K_MOD_CTRL, 's')) {
    if (!valid_index) {
      gui_closeTPW(&ctx->gui_context, popup);
      return true;
    }
    if (fc->io_file.status == NONE) {
      // Save-as flow (DM-01 dead end removed): name the untitled buffer first;
      // the close continues from close_save_as_done once it is saved.
      gui_closeTPW(&ctx->gui_context, popup);
      gui_openSaveAsPopup(ctx, index, close_save_as_done);
      return true;
    }
    if (!saveFileContainer(fc)) {
      gui_closeTPW(&ctx->gui_context, popup);
      notifyUser(ctx, LOG_ERROR, "Failed to save file!");
      return true;
    }
    setlastFilePosition(fc->io_file.path_abs, cursor_row(fc->cursor), cursor_col(fc->cursor), fc->screen_x, fc->screen_y);
    saveCurrentStateControl(*fc->history_root, fc->history_frame, fc->io_file.path_abs);
    close_buffer_popup_finish(popup, ctx);
    return true;
  }

  // 'd': discard the unsaved changes and close the buffer.
  if (key == 'd') {
    if (!valid_index) {
      gui_closeTPW(&ctx->gui_context, popup);
      return true;
    }
    close_buffer_popup_finish(popup, ctx);
    return true;
  }

  // 'q' / 'Q' / Ctrl+Q: cancel — keep the buffer open with its unsaved changes.
  if (key == 'q' || key == 'Q' || key == K_SPECIAL(K_MOD_CTRL, 'q')) {
    gui_closeTPW(&ctx->gui_context, popup);
    return true;
  }

  // Consume any other key inputs so they do not fall back into the editor
  return true;
}

static void destroy_close_popup(gui_TPW* popup, void* payload) {
  EditorContext* ctx = (EditorContext*)payload;
  ctx->close_popup_active = false;
}

void gui_openClosePopup(EditorContext* ctx, int file_index) {
  if (ctx->close_popup_active) {
    return;
  }

  // Position at center: height=6, width=62 (same geometry as the quit popup)
  ctx->close_popup_file_index = file_index;
  gui_TPW* popup = gui_showTPWPositioned(&ctx->gui_context, 6, 62, GUI_TPW_POS_CENTER,
                                         paint_close_popup, input_close_popup,
                                         destroy_close_popup, ctx);
  if (popup) {
    ctx->close_popup_active = true;
    gui_updateGUI(&ctx->gui_context);
  }
}

bool gui_isClosePopupActive(EditorContext* ctx) {
  return ctx->close_popup_active;
}

void gui_resetClosePopupState(EditorContext* ctx) {
  ctx->close_popup_active = false;
  ctx->close_popup_file_index = -1;
}
