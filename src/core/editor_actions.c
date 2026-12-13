#include "editor_actions.h"

#include <assert.h>
#include <limits.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../advanced/intelligence/auto_pairs.h"
#include "../advanced/intelligence/comments.h"
#include "../advanced/intelligence/indentation.h"
#include "../advanced/lsp/lsp-features/lsp_completion.h"
#include "../advanced/lsp/lsp-features/lsp_formatting.h"
#include "../advanced/lsp/lsp-features/lsp_signature_help.h"
#include "../advanced/lsp/lsp_dispatcher.h"
#include "../advanced/lsp/lsp_handler.h"
#include "../data-management/file_management.h"
#include "../data-management/state_control.h"
#include "../data-management/utf_8_extractor.h"
#include "../environnement/constants.h"
#include "../environnement/global_variables.h"
#include "../io-management/io_manager.h"
#include "../io-management/viewport_history.h"
#include "../terminal/click_handler.h"
#include "../terminal/key_management.h"
#include "../terminal/term_handler.h"
#include "../terminal/windows/few.h"
#include "../terminal/windows/ofw.h"
#include "../terminal/windows/popups/notification_popup.h"
#include "../terminal/windows/popups/quit_popup.h"
#include "../terminal/windows/popups/save_as_popup.h"
#include "../terminal/windows/popups/search_popup.h"
#include "../terminal/windows/pow.h"
#include "../terminal/windows/tpw.h"
#include "../utils/clipboard_manager.h"
#include "../utils/logger.h"
#include "../utils/tools.h"
#include "editor_lsp.h"

// ---------------------------------------------------------------------------
// Shared static helpers (moved with the actions that use them)
// ---------------------------------------------------------------------------

/* CO-07: the paste cap was previously silent — a >4 MB paste lost its tail
 * without any user-visible signal. Now file-scope so act_BracketedPaste can
 * warn with the bound quoted, and appendPasteByte counts what it rejects. */
static const size_t MAX_PASTE_BYTES = 4U * 1024U * 1024U;

static void appendPasteByte(char** buf, size_t* len, size_t* cap, size_t* dropped, char c) {
  if (*len + 1 >= MAX_PASTE_BYTES) {
    if (dropped != NULL) {
      (*dropped)++;
    }
    return;
  }
  if (*len + 2 > *cap) {
    size_t new_cap = (*cap == 0) ? 4096 : (*cap * 2);
    if (new_cap > MAX_PASTE_BYTES) {
      new_cap = MAX_PASTE_BYTES;
    }
    char* grown = realloc(*buf, new_cap);
    if (grown == NULL) {
      if (dropped != NULL) {
        (*dropped)++;
      }
      return;
    }
    *buf = grown;
    *cap = new_cap;
  }
  (*buf)[(*len)++] = c;
}

/* Ignore non-blocking notifications/toasts so pastes still reach the editor. */
static bool hasFocusedTPW(gui_Context* gui) {
  if (gui == NULL) {
    return false;
  }
  gui_TPW* curr = gui->toplevel_popups;
  while (curr != NULL) {
    if (curr->visible && curr->strong_focus) {
      return true;
    }
    curr = curr->next;
  }
  return false;
}

static void handleTabInsertion(FileContainer* fc, Cursor* cursor) {
  if (!LF_tab_use_space(fc->feature)) {
    *cursor = insertCharInLineC(*cursor, unicode_to_utf8('\t'));
  }
  else {
    int tab_size = LF_tab_size(fc->feature);
    for (int i = 0; i < tab_size; i++) {
      *cursor = insertCharInLineC(*cursor, unicode_to_utf8(' '));
    }
  }
}

// ---------------------------------------------------------------------------
// Quit / close / save (R1 + R2, renamed to the act_* API)
// ---------------------------------------------------------------------------

bool act_Quit(EditorContext* ctx, EventLoopAction* out_action) {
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

void act_CloseBuffer(EditorContext* ctx) {
  // DM-01: never destroy an edited buffer silently — confirm first with the
  // save/discard/cancel popup; unedited buffers still close instantly.
  if (ctx->file_count > 1 && isFileEdited(&ctx->files[ctx->current_file_index])) {
    gui_openClosePopup(ctx, ctx->current_file_index);
    return;
  }
  // LSP-14: tell the buffer's LSP server the document is going away
  // (textDocument/didClose) BEFORE closeFile destroys the buffer.
  // closeFile always keeps one buffer — mirror that guard so the last
  // buffer never sends a close it will never honor. The DM-01 popup path
  // sends its own didClose from close_buffer_popup_finish, so the
  // cancel => neither-runs seam holds (batch B→A merge handoff).
  if (ctx->file_count > 1) {
    FileContainer* fc = &ctx->files[ctx->current_file_index];
    LSP_notifyLspFileDidCloseForBuffer(&fc->lsp_datas, fc->io_file.path_abs);
  }
  closeFile(&ctx->files, &ctx->file_count, &ctx->current_file_index, &ctx->refresh_local_vars);
  gui_updateOFW(&ctx->gui_context);
  gui_updateEDW(&ctx->gui_context);
}

bool act_SaveNoneStatus(EditorContext* ctx) {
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

bool act_SaveAsCommit(EditorContext* ctx, int file_index, char* path) {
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

  // Post-save wiring identical to the Ctrl+S saved-file body (act_Save; minus
  // the LSP formatting step: an untitled buffer has no LSP engaged, and the
  // normal save path engages no LSP either — didOpen only happens at file
  // open).
  setlastFilePosition(fc->io_file.path_abs, cursor_row(fc->cursor), cursor_col(fc->cursor), fc->screen_x,
                      fc->screen_y);
  if (!saveCurrentStateControl(*fc->history_root, fc->history_frame, fc->io_file.path_abs)) {
    notifyUser(ctx, LOG_WARNING, "Failed to save undo history state.");
  }
  notifyUser(ctx, LOG_INFO, "File saved successfully.");
  return true;
}

// Ctrl+S saved-file save body, moved verbatim from the editor_input.c switch
// (the untitled-buffer guard stays in the switch via act_SaveNoneStatus).
void act_Save(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  int* screen_x = &fc->screen_x;
  int* screen_y = &fc->screen_y;
  History** history_root = &fc->history_root;
  History** history_frame = &fc->history_frame;
  IO_FileID* io_file = &fc->io_file;
  LSP_Data* lsp_data = &fc->lsp_datas;

  if (lsp_data->is_enable) {
    askFormatting(fc);
    waitForLspResponse(ctx, 200);
  }
  if (saveFileContainer(fc)) {
    gui_updateEDW(&ctx->gui_context);
    notifyUser(ctx, LOG_INFO, "File saved successfully.");
  }
  else {
    notifyUser(ctx, LOG_ERROR, "Failed to save file!");
  }
  assert(io_file->status == EXIST);
  setlastFilePosition(io_file->path_abs, cursor_row(*cursor), cursor_col(*cursor), *screen_x, *screen_y);
  if (!saveCurrentStateControl(**history_root, *history_frame, io_file->path_abs)) {
    notifyUser(ctx, LOG_WARNING, "Failed to save undo history state.");
  }
}

// ---------------------------------------------------------------------------
// Terminal-level paste / resize
// ---------------------------------------------------------------------------

/* Consume bracketed paste as plain text, stripping control sequences (anti-pastejacking).
 *
 * CO-07: the drain used to abort on a 100 ms idle gap (timeout(100) + break on
 * ERR). A paste fragmented by more than 100 ms (large paste over SSH, flow
 * control, busy multiplexer) then left residual bytes in the tty queue for the
 * NORMAL pipeline, where normalize_legacy maps control bytes 1-31 to commands
 * (a residual 0x13/0x03/0x11 fires save/copy/quit) — the pastejacking class
 * this stripping was added to stop. The drain now continues until the end
 * marker or a PROGRESS deadline: every received byte refreshes it; only a
 * fully idle paste for PASTE_STALL_DEADLINE_MS gives up (mirrors CO-04's
 * clipboard stall deadline — bounded freeze, fragmented pastes stay atomic).
 * Truncation at the cap and a missing end marker warn instead of passing
 * silently; a paste while the file explorer is focused notifies instead of
 * dropping silently. */
#define PASTE_STALL_DEADLINE_MS 2000

void act_BracketedPaste(EditorContext* ctx) {
  static const char end_seq[] = "\033[201~";
  const size_t end_len = sizeof(end_seq) - 1;

  char* paste_buf = NULL;
  size_t paste_len = 0;
  size_t paste_cap = 0;
  size_t match_len = 0;
  size_t dropped = 0;
  bool prev_cr = false;
  bool saw_end_marker = false;

  timeout(100);
  time_val last_byte = timeInMilliseconds();
  while (true) {
    int raw = getch();
    if (raw == ERR) {
      /* CO-07: idle is not the end of a paste — keep draining until the
       * progress deadline expires (fragmented links split pastes). */
      if (diff2Time(timeInMilliseconds(), last_byte) >= PASTE_STALL_DEADLINE_MS) {
        break;
      }
      continue;
    }
    last_byte = timeInMilliseconds();
    if (raw < 0 || raw > 255) {
      /* Skip ncurses multi-byte keycodes (e.g. KEY_RESIZE) before casting to byte. */
      continue;
    }
    unsigned char uc = (unsigned char)raw;

    if (uc == (unsigned char)end_seq[match_len]) {
      match_len++;
      if (match_len == end_len) {
        saw_end_marker = true;
        break;
      }
      continue;
    }

    if (match_len > 0) {
      for (size_t i = 1; i < match_len; i++) {
        appendPasteByte(&paste_buf, &paste_len, &paste_cap, &dropped, end_seq[i]);
      }
      match_len = 0;
      prev_cr = false;
      if (uc == (unsigned char)end_seq[0]) {
        match_len = 1;
        continue;
      }
    }

    if (uc == '\r') {
      appendPasteByte(&paste_buf, &paste_len, &paste_cap, &dropped, '\n');
      prev_cr = true;
    }
    else if (uc == '\n') {
      if (!prev_cr) {
        appendPasteByte(&paste_buf, &paste_len, &paste_cap, &dropped, '\n');
      }
      prev_cr = false;
    }
    else {
      prev_cr = false;
      if (uc == '\t' || (uc >= 0x20 && uc != 0x7F)) {
        appendPasteByte(&paste_buf, &paste_len, &paste_cap, &dropped, (char)uc);
      }
    }
  }
  timeout(TIME_OUT_DELAY);

  if (!saw_end_marker) {
    notifyUser(ctx, LOG_WARNING,
               "Bracketed paste ended without its end marker (idle past the %d ms stall "
               "deadline); bytes arriving after this point may be read as commands.",
               PASTE_STALL_DEADLINE_MS);
  }
  if (dropped > 0) {
    notifyUser(ctx, LOG_WARNING, "paste truncated: %zu byte(s) dropped at the %zu byte limit.",
               dropped, MAX_PASTE_BYTES);
  }

  if (paste_buf == NULL || paste_len == 0) {
    free(paste_buf);
    return;
  }
  paste_buf[paste_len] = '\0';

  if (hasFocusedTPW(&ctx->gui_context)) {
    size_t pos = 0;
    while (pos < paste_len) {
      size_t consumed = 0;
      Char_U8 u8 = readChar_U8FromUntrustedArray(paste_buf + pos, paste_len - pos, &consumed);
      pos += (consumed > 0) ? consumed : 1;
      Unicode cp = utf8_to_unicode(u8);
      if (cp >= 0x20 && cp != 0x7F) {
        dispatchInputToTPW(ctx, (int)cp);
      }
    }
  }
  else if (ctx->gui_context.focused_panel == PANEL_EDITOR) {
    gui_closeEDWPopup(&ctx->gui_context);
    FileContainer* fc = &ctx->files[ctx->current_file_index];
    deleteSelectionWithState(&fc->history_frame, &fc->cursor, &fc->select_cursor, &ctx->payload_state_change);
    fc->cursor = insertCharArrayAtCursorWithState(&fc->history_frame, fc->cursor, paste_buf,
                                                  &ctx->payload_state_change, LF_tab(fc->feature));
    setDesiredColumn(fc->cursor, &fc->desired_column);
    gui_updateEDW(&ctx->gui_context);
  }
  else {
    /* CO-07: the file explorer (the only other panel) has no paste target —
     * say so instead of swallowing the paste silently. */
    notifyUser(ctx, LOG_WARNING, "Paste ignored: the file explorer is focused, not the editor.");
  }

  free(paste_buf);
}

void act_Resize(EditorContext* ctx) {
  // TM-07: a terminal shrink can leave few_width >= COLS, which pushes the
  // editor windows (placed right of few_width) fully off-screen. Re-clamp via
  // gui_resizeFEW(-1), which also re-lays out OFW/EDW as part of its work.
  gui_FEW* few = &ctx->gui_context.few_context;
  if (few->few != NULL && few->few_width > COLS - FILE_EXPLORER_WIDTH_RESERVE) {
    gui_resizeFEW(&ctx->gui_context, -1);
  }
  gui_resizeOFW(&ctx->gui_context);
  gui_resizeEDW(&ctx->gui_context, -1);
  gui_updateNotificationsPosition(&ctx->gui_context);
  gui_updateGUI(&ctx->gui_context);
}

// ---------------------------------------------------------------------------
// Navigation
// ---------------------------------------------------------------------------

void act_MoveRight(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  if (cursor_is_disabled(*select_cursor)) {
    *cursor = moveRight(*cursor);
    if (areChar_U8Equals(getCharAtCursor(*cursor), readChar_U8FromCharArray(")")) &&
        ctx->gui_context.edw_context.pow_owner == SIGNATURE_HELP) {
      gui_closeEDWPopup(&ctx->gui_context);
    }
  }
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_RIGHT);
  setDesiredColumn(*cursor, desired_column);
  askCompletion(&ctx->gui_context, fc, false, false);
}

void act_MoveLeft(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  if (cursor_is_disabled(*select_cursor)) {
    if (areChar_U8Equals(getCharAtCursor(*cursor), readChar_U8FromCharArray("(")) &&
        ctx->gui_context.edw_context.pow_owner == SIGNATURE_HELP) {
      gui_closeEDWPopup(&ctx->gui_context);
    }
    *cursor = moveLeft(*cursor);
  }
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  setDesiredColumn(*cursor, desired_column);
  askCompletion(&ctx->gui_context, fc, false, false);
}

void act_MoveUp(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  *cursor = moveUp(*cursor, *desired_column);
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_MoveDown(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  *cursor = moveDown(*cursor, *desired_column);
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_RIGHT);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_SelectRight(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveRight(*cursor);
  setDesiredColumn(*cursor, desired_column);
}

void act_SelectLeft(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveLeft(*cursor);
  setDesiredColumn(*cursor, desired_column);
}

void act_SelectUp(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveUp(*cursor, *desired_column);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_SelectDown(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveDown(*cursor, *desired_column);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_MoveWordRight(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_RIGHT);
  *cursor = moveToNextWord(*cursor);
  if (areChar_U8Equals(getCharAtCursor(*cursor), readChar_U8FromCharArray(")")) &&
      ctx->gui_context.edw_context.pow_owner == SIGNATURE_HELP) {
    gui_closeEDWPopup(&ctx->gui_context);
  }
  setDesiredColumn(*cursor, desired_column);
  askCompletion(&ctx->gui_context, fc, true, false);
}

void act_MoveWordLeft(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  if (areChar_U8Equals(getCharAtCursor(*cursor), readChar_U8FromCharArray("(")) &&
      ctx->gui_context.edw_context.pow_owner == SIGNATURE_HELP) {
    gui_closeEDWPopup(&ctx->gui_context);
  }
  *cursor = moveToPreviousWord(*cursor);
  setDesiredColumn(*cursor, desired_column);
  askCompletion(&ctx->gui_context, fc, true, false);
}

void act_SelectWordRight(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveToNextWord(*cursor);
  setDesiredColumn(*cursor, desired_column);
}

void act_SelectWordLeft(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveToPreviousWord(*cursor);
  setDesiredColumn(*cursor, desired_column);
}

void act_PrevFile(EditorContext* ctx) {
  if (ctx->current_file_index != 0) {
    ctx->current_file_index--;
  }
  ctx->refresh_local_vars = true;
  gui_updateOFW(&ctx->gui_context);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_NextFile(EditorContext* ctx) {
  if (ctx->current_file_index != ctx->file_count - 1) {
    ctx->current_file_index++;
  }
  ctx->refresh_local_vars = true;
  gui_updateOFW(&ctx->gui_context);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_GoToBegin(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  *cursor = goToBegin(*cursor);
  setDesiredColumn(*cursor, desired_column);
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_RIGHT);
  *cursor = moveToNextWord(*cursor);
  setDesiredColumn(*cursor, desired_column);
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  *cursor = moveToPreviousWord(*cursor);
  setDesiredColumn(*cursor, desired_column);
  gui_closeEDWPopup(&ctx->gui_context);
}

void act_GoToEnd(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_RIGHT);
  *cursor = goToEnd(*cursor);
  setDesiredColumn(*cursor, desired_column);
}

void act_SelectToEnd(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = goToEnd(*cursor);
  setDesiredColumn(*cursor, desired_column);
  gui_closeEDWPopup(&ctx->gui_context);
}

// ---------------------------------------------------------------------------
// Editing: undo/redo, selection, clipboard, comments, new line, deletions,
// indentation
// ---------------------------------------------------------------------------

void act_Undo(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  *cursor =
    undo(history_frame, *cursor, globalOnStateChange, (long*)&ctx->payload_state_change, LF_tab(fc->feature));
  ctx->old_history_frame = NULL;
  setDesiredColumn(*cursor, desired_column);
  gui_updateEDW(&ctx->gui_context);
  askCompletion(&ctx->gui_context, fc, true, false);
}

void act_Redo(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_LEFT);
  *cursor =
    redo(history_frame, *cursor, globalOnStateChange, (long*)&ctx->payload_state_change, LF_tab(fc->feature));
  ctx->old_history_frame = NULL;
  setDesiredColumn(*cursor, desired_column);
  gui_updateEDW(&ctx->gui_context);
  askCompletion(&ctx->gui_context, fc, true, false);
}

void act_SelectAll(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;

  *select_cursor = tryToReachAbsPosition(*cursor, 1, 0);
  *cursor = tryToReachAbsPosition(*cursor, INT_MAX, INT_MAX);
}

void act_Search(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;

  char* query = dumpSelection(*cursor, *select_cursor);
  gui_openSearchPopup(ctx, query);
  free(query);
}

void act_Cut(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  saveToClipBoard(*cursor, *select_cursor);
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  gui_updateEDW(&ctx->gui_context);
}

void act_Paste(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  CursorDescriptor tmp = cursor_to_desc(*cursor);
  bool clip_error = false;
  *cursor = loadFromClipBoard(fc, &clip_error);
  if (clip_error) {
    /* User ruling 2026-12-13: notify on ANY paste error (reader unavailable,
     * broken descriptor, stall deadline), silence when everything succeeds.
     * Policy lives here (core, where notifyUser + the CO-07 paste warning
     * precedent are); clipboard_manager only reports the fact via paste_error.
     * The textbox path (getClipboardText, data-management) has no
     * EditorContext and stays stderr-only. */
    notifyUser(ctx, LOG_WARNING,
               "Clipboard paste failed or stalled — pasted content may be incomplete.");
  }
  saveAction(history_frame, createInsertAction(*cursor, tmp), globalOnStateChange, cursor,
             (long*)&ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
}

void act_ToggleComment(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  History** history_frame = &fc->history_frame;

  ilj_toggleComments(fc, history_frame, &ctx->payload_state_change);
  gui_updateEDW(&ctx->gui_context);
}

void act_NewLine(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;
  ModuleContext lsp_ctx = buildModuleContext(ctx);

  gui_closeEDWPopup(&ctx->gui_context);
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  CursorDescriptor tmp = cursor_to_desc(*cursor);
  *cursor = insertNewLineInLineC(*cursor);
  saveAction(history_frame, createInsertAction(*cursor, tmp), globalOnStateChange, cursor,
             (long*)&ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  askOnTypeFormatting(fc, "\n", &lsp_ctx);
}

void act_DeleteWordBackward(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;
  LSP_Data* lsp_data = &fc->lsp_datas;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveToPreviousWord(*cursor);
  bool need_reask_signature = adaptSignatureHelpOnDelete(*cursor, *select_cursor, lsp_data, ctx);
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  if (need_reask_signature) {
    askSignatureHelp(getActiveFile(ctx), cursor);
  }
  askCompletion(&ctx->gui_context, fc, false, false);
}

void act_DeleteBackward(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;
  LSP_Data* lsp_data = &fc->lsp_datas;

  if (cursor_is_disabled(*select_cursor)) {
    if (ilj_handleAutoPairDelete(fc, history_frame, ctx->payload_state_change)) {
      setDesiredColumn(*cursor, desired_column);
      askCompletion(&ctx->gui_context, fc, false, false);
      return;
    }
    *select_cursor = moveLeft(*cursor);
  }
  bool need_reask_signature = adaptSignatureHelpOnDelete(*cursor, *select_cursor, lsp_data, ctx);
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  if (need_reask_signature) {
    askSignatureHelp(getActiveFile(ctx), cursor);
  }
  askCompletion(&ctx->gui_context, fc, false, false);
}

void act_DeleteForward(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  if (cursor_is_disabled(*select_cursor)) {
    *select_cursor = moveRight(*cursor);
  }
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  askCompletion(&ctx->gui_context, fc, false, false);
  gui_updateEDW(&ctx->gui_context);
}

void act_DeleteWordForward(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  setSelectCursorOn(*cursor, select_cursor);
  *cursor = moveToNextWord(*cursor);
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  askCompletion(&ctx->gui_context, fc, false, false);
  gui_updateEDW(&ctx->gui_context);
}

void act_DeleteLine(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  if (cursor_is_disabled(*select_cursor) == true) {
    selectLine(cursor, select_cursor);
  }
  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  setDesiredColumn(*cursor, desired_column);
  gui_closeEDWPopup(&ctx->gui_context);
  gui_updateEDW(&ctx->gui_context);
}

void act_Indent(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;
  ModuleContext lsp_ctx = buildModuleContext(ctx);

  if (!cursor_is_disabled(*select_cursor) && cursor->file_id.absolute_row != select_cursor->file_id.absolute_row) {
    ilf_indentSelectedLines(fc, history_frame, &ctx->payload_state_change);
    gui_updateEDW(&ctx->gui_context);
  }
  else {
    deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
    CursorDescriptor tmp = cursor_to_desc(*cursor);
    handleTabInsertion(fc, cursor);
    saveAction(history_frame, createInsertAction(*cursor, tmp), globalOnStateChange, cursor,
               (long*)&ctx->payload_state_change);
    setDesiredColumn(*cursor, desired_column);
    askOnTypeFormatting(fc, "\t", &lsp_ctx);
  }
}

void act_Deindent(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  History** history_frame = &fc->history_frame;

  ilf_deindentSelectedLines(fc, history_frame, &ctx->payload_state_change);
  gui_updateEDW(&ctx->gui_context);
}

// ---------------------------------------------------------------------------
// Panels / misc
// ---------------------------------------------------------------------------

void act_ToggleSidebar(EditorContext* ctx) {
  gui_switchSBW(&ctx->gui_context);
  gui_updateGUI(&ctx->gui_context);
}

void act_Dismiss(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;

  gui_closeEDWPopup(&ctx->gui_context);
  setSelectCursorOff(cursor, select_cursor, SELECT_OFF_RIGHT);
}
