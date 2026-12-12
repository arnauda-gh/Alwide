#include "editor_input.h"

#include <assert.h>
#include <limits.h>
#include <ncurses.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../advanced/intelligence/auto_pairs.h"
#include "../advanced/intelligence/comments.h"
#include "../advanced/intelligence/indentation.h"
#include "../advanced/lsp/lsp-features/lsp_completion.h"
#include "../advanced/lsp/lsp-features/lsp_formatting.h"
#include "../advanced/lsp/lsp-features/lsp_signature_help.h"
#include "../advanced/lsp/lsp_dispatcher.h"
#include "../data-management/state_control.h"
#include "../data-management/utf_8_extractor.h"
#include "../environnement/global_variables.h"
#include "../io-management/io_manager.h"
#include "../terminal/click_handler.h"
#include "../terminal/key_management.h"
#include "../terminal/kitty_protocol.h"
#include "../terminal/windows/few.h"
#include "../terminal/windows/ofw.h"
#include "../terminal/windows/popups/notification_popup.h"
#include "../terminal/windows/popups/quit_popup.h"
#include "../terminal/windows/popups/search_popup.h"
#include "../terminal/windows/pow.h"
#include "../terminal/windows/tpw.h"
#include "../utils/clipboard_manager.h"
#include "../utils/logger.h"
#include "../utils/tools.h"
#include "editor_lsp.h"
#include "features/navigation_history.h"
#include "editor_actions.h"

/* TM-13: per-byte wait for the BODY of a sequence in assembly (CSI/SS3
 * parameters, SGR mouse bytes, UTF-8 continuations). The global
 * TIME_OUT_DELAY (20 ms, term_handler.h) is for idle polling; a fragmented
 * link (high-latency SSH/multiplexers) can split a sequence by more than
 * 20 ms, which used to abort manualUtf8Decode mid-sequence (normalize_legacy
 * then re-inserted the raw bytes as Latin-1 mojibake) and swallow split CSI
 * bodies in kitty_parse_sequence — whose comments already claimed "100ms". */
#define SEQUENCE_ASSEMBLY_TIMEOUT 100

EventLoopAction dispatchInput(EditorContext* ctx, int key) {
  if (ctx->force_quit) {
    return EVENT_QUIT;
  }

  // if input is empty, execute nothing and read again
  if (key == ERR) {
    return EVENT_READ_INPUT;
  }

  // navigation history setup
  NavigationLocation prev_loc;
  bool valid_prev = getActiveNavigationLocation(ctx, &prev_loc);


  // Dispatcher pipeline fallback.
  EventLoopAction ret_action = EVENT_READ_INPUT;

  /* CO-18: track which stage handled the key — a key CONSUMED by a popup must
   * not feed the nav history: typing in the search popup / a rename text box
   * used to start a typing session at the FILE CURSOR's position and push a
   * phantom back-stack entry (Ctrl+U/P later produced no-op/jarring jumps). */
  bool popup_consumed = false;

  EventLoopAction tmp;
  if (runInternalLogic(ctx, key, &tmp)) {
    ret_action = tmp;
  }
  else if (handlePopupInput(ctx, key)) {
    popup_consumed = true;
    ret_action = ctx->force_quit ? EVENT_QUIT : EVENT_READ_INPUT;
  }
  else if (gui_handleFEWKeyboardInput(ctx, key)) {
    ret_action = EVENT_READ_INPUT;
  }
  else if (K_IS_SPECIAL(key)) {
    ret_action = runSpecialKeyHandler(ctx, key);
  }
  else {
    handleCharInsertion(ctx, key);
    ret_action = EVENT_CONTINUE;
  }

  if (valid_prev && !popup_consumed) {
    handleNavigationHistoryEvent(ctx, &prev_loc, key);
  }

  return ret_action;
}


bool handlePopupInput(EditorContext* ctx, int key) {
  // Route keyboard input to the focused active toplevel popup first
  if (dispatchInputToTPW(ctx, key)) {
    return true;
  }

  // Next route input to the edw internal popup system
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  ModuleContext payload = buildModuleContext(ctx);
  bool result = gui_handlePopupInput(&ctx->gui_context, fc, key, &ctx->payload_state_change, &payload, &ctx->m_event);

  return result;
}

bool runInternalLogic(EditorContext* ctx, int key, EventLoopAction* out_action) {
  if (key == K_SPECIAL(K_MOD_CTRL, 'q')) {
    // Quit decision logic lives in editor_actions.c (DM-01 close-popup guard,
    // quit-popup confirm, edited-buffer confirmation popup wiring).
    return act_Quit(ctx, out_action);
  }

  switch (key) {
    case H_KEY_PASTE_START:
      act_BracketedPaste(ctx);
      *out_action = EVENT_CONTINUE;
      return true;

    case H_KEY_PASTE_END:
      *out_action = EVENT_READ_INPUT;
      return true;

    case ONLY_REPAINT_INPUT:
      gui_updateGUI(&ctx->gui_context);
      *out_action = EVENT_CONTINUE;
      return true;

    case BEGIN_MOUSE_LISTEN:
    case MOUSE_IN_OUT:
    case H_KEY_RESIZE:
      act_Resize(ctx);
      *out_action = EVENT_CONTINUE;
      return true;

    default:
      return false;
  }
}

/**
 * --- Static Helpers for Input Processing ---
 */

static int getRawByte(EditorContext* ctx) {
  if (ctx->peek_c == -1) {
    return getch();
  }
  int c = ctx->peek_c;
  ctx->peek_c = -1;
  return c;
}

static int parseEscapeSequence(EditorContext* ctx, int first_char) {
  KittyKeyEvent kitty_event;
  int unread = ERR;
  int key = ERR;

  /* TM-13: wait up to SEQUENCE_ASSEMBLY_TIMEOUT per byte DURING assembly —
   * the idle TIME_OUT_DELAY would split sequences on fragmented links. */
  timeout(SEQUENCE_ASSEMBLY_TIMEOUT);
  bool parsed = kitty_parse_sequence(first_char, &kitty_event, &ctx->m_event, &unread);
  timeout(TIME_OUT_DELAY);

  if (parsed) {
    if (unread != ERR) {
      ctx->peek_c = unread;
    }
    if (!kitty_translate_event(&kitty_event, &key)) {
      return ERR;
    }
  }
  return key;
}

static int manualUtf8Decode(int first_byte) {
  unsigned char first = (unsigned char)first_byte;
  int codepoint = 0;
  int bytes_to_read = 0;

  if ((first & 0xE0) == 0xC0) {
    bytes_to_read = 1;
    codepoint = first & 0x1F;
  }
  else if ((first & 0xF0) == 0xE0) {
    bytes_to_read = 2;
    codepoint = first & 0x0F;
  }
  else if ((first & 0xF8) == 0xF0) {
    bytes_to_read = 3;
    codepoint = first & 0x07;
  }

  if (bytes_to_read > 0) {
    bool valid = true;
    /* TM-13: the continuation reads are part of sequence assembly — a
     * fragmented link can split a multibyte char by more than the idle
     * TIME_OUT_DELAY (20 ms), which used to fail the decode and let
     * normalize_legacy re-insert the raw bytes as Latin-1 mojibake. */
    timeout(SEQUENCE_ASSEMBLY_TIMEOUT);
    for (int i = 0; i < bytes_to_read; i++) {
      int next_byte = getch();
      if (next_byte == ERR || (next_byte & 0xC0) != 0x80) {
        valid = false;
        break;
      }
      codepoint = (codepoint << 6) | (next_byte & 0x3F);
    }
    timeout(TIME_OUT_DELAY);
    if (valid) {
      /* DM-07: value-level rejection. Lead 0xF0-0xF7 with overflow continuations
         decoded past U+10FFFF (e.g. F7 BF BF BF -> 0x1FFFFF) and surrogates /
         overlong forms decoded "happily"; unicode_to_utf8 then turned the
         out-of-range values into a literal NUL byte (inserted, saved to disk,
         unundoable delete actions, buffer/file divergence on reload). Reject
         them here; the caller falls through to normalize_legacy()'s Tier-3
         fallback, which re-inserts each raw byte as its Latin-1 codepoint —
         the pipeline's designed behavior for undecodable bytes (a stray high
         byte already took that path). No phantom NUL, buffer stays valid UTF-8. */
      if (codepoint > 0x10FFFF) {
        return ERR;
      }
      if (codepoint >= 0xD800 && codepoint <= 0xDFFF) {
        return ERR;
      }
      if ((bytes_to_read == 1 && codepoint < 0x80) ||   /* overlong 2-byte form */
          (bytes_to_read == 2 && codepoint < 0x800) ||  /* overlong 3-byte form */
          (bytes_to_read == 3 && codepoint < 0x10000)) { /* overlong 4-byte form */
        return ERR;
      }
      return codepoint;
    }
  }
  return ERR;
}

static void processMouseInput(EditorContext* ctx) {
  detectComplexMouseEvents(&ctx->m_event);

  // Coalesce mouse drag/movement events to prevent input queue lag
  if (ctx->m_event.bstate == NO_EVENT_MOUSE && ctx->mouse_drag == true) {
    while (true) {
      timeout(0); // Non-blocking peek
      int next_c = getch();
      timeout(TIME_OUT_DELAY); // Restore normal timeout

      if (next_c == ERR) {
        break;
      }

      if (next_c == 27) {
        KittyKeyEvent kitty_event;
        int unread = ERR;
        MEVENT tmp_event;
        if (kitty_parse_sequence(next_c, &kitty_event, &tmp_event, &unread)) {
          if (unread != ERR) {
            ctx->peek_c = unread;
          }
          int key = ERR;
          if (kitty_translate_event(&kitty_event, &key)) {
            if (key == H_KEY_MOUSE) {
              // Overwrite current m_event with the newly parsed mouse event
              ctx->m_event = tmp_event;
              detectComplexMouseEvents(&ctx->m_event);

              if (tmp_event.bstate == NO_EVENT_MOUSE) {
                notifyUser(ctx, LOG_DEBUG, "Mouse event skipped !\n");
                // It is a drag/move event: we can continue coalescing
                continue;
              }
              else {
                // It is a press or release event: stop coalescing immediately so it gets processed
                break;
              }
            }
            else if (key != ERR) {
              ctx->peek_c = key;
              break;
            }
          }
        }
      }
      else {
        ctx->peek_c = next_c;
        break;
      }
    }
  }
}

int readNextInput(EditorContext* ctx) {
  int c = getRawByte(ctx);
  if (c == ERR) {
    return ERR;
  }

  int key = ERR;

  /* Tier 1: Kitty/ANSI Escape sequences */
  if (c == 27) {
    key = parseEscapeSequence(ctx, c);
  }

  /* Tier 2: Legacy Fallback (UTF-8 or Normalization) */
  if (key == ERR) {
    if (c == KEY_MOUSE) {
      key = H_KEY_MOUSE;
    }
    else if ((c & 0x80) != 0 && c <= 255) {
      key = manualUtf8Decode(c);
      if (key == ERR) {
        key = normalize_legacy(c);
      }
    }
    else {
      key = normalize_legacy(c);
    }
  }

  /* Mouse Event Handling */
  if (key == H_KEY_MOUSE) {
    processMouseInput(ctx);
  }

  return key;
}

void handleCharInsertion(EditorContext* ctx, int key) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];

  /* Extract printable codepoint (Bits 0-23) */
  int codepoint = K_CODE(key);
  assert(codepoint == key);

  /* Ignore control characters, except Tab and Newline (though those are usually Special keys) */
  if (codepoint == ERR || (codepoint < 32 && codepoint != '\t' && codepoint != '\n') || codepoint == 127) {
    return;
  }

  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  int* desired_column = &fc->desired_column;
  History** history_frame = &fc->history_frame;

  deleteSelectionWithState(history_frame, cursor, select_cursor, &ctx->payload_state_change);
  CursorDescriptor tmp = cursor_to_desc(*cursor);
  Char_U8 u8 = unicode_to_utf8(codepoint);

  if (!ilj_handleAutoPairs(fc, u8, history_frame, ctx->payload_state_change)) {
    *cursor = insertCharInLineC(*cursor, u8);
    saveAction(history_frame, createInsertAction(*cursor, tmp), globalOnStateChange, cursor,
               (long*)&ctx->payload_state_change);
  }

  setDesiredColumn(*cursor, desired_column);

  if (ctx->gui_context.edw_context.pow_owner == DIAGNOSTICS) {
    gui_closeEDWPopup(&ctx->gui_context);
  }

  ModuleContext lsp_ctx = buildModuleContext(ctx);
  askOnTypeFormatting(fc, u8.t, &lsp_ctx);
  askOnCharTypeLspInfos(ctx, key, fc, cursor);
}

EventLoopAction runSpecialKeyHandler(EditorContext* ctx, int key) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];

  Cursor* cursor = &fc->cursor;
  Cursor* select_cursor = &fc->select_cursor;
  FileNode** root = &fc->root;

  switch (key) {
    case H_KEY_MOUSE:
      handleClick(ctx);
      return EVENT_READ_INPUT;
    case K_SPECIAL(K_MOD_CTRL, 'k'):
    case H_KEY_RIGHT:
      act_MoveRight(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'j'):
    case H_KEY_LEFT:
      act_MoveLeft(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'i'):
    case H_KEY_UP:
      act_MoveUp(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'n'):
    case H_KEY_DOWN:
      act_MoveDown(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL | K_MOD_SHIFT, 'k'):
    case H_KEY_MAJ_RIGHT:
      act_SelectRight(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL | K_MOD_SHIFT, 'j'):
    case H_KEY_MAJ_LEFT:
      act_SelectLeft(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL | K_MOD_SHIFT, 'i'):
    case H_KEY_MAJ_UP:
      act_SelectUp(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL | K_MOD_SHIFT, 'n'):
    case H_KEY_MAJ_DOWN:
      act_SelectDown(ctx);
      break;
    case H_KEY_CTRL_RIGHT:
      act_MoveWordRight(ctx);
      break;
    case H_KEY_CTRL_LEFT:
      act_MoveWordLeft(ctx);
      break;
    case H_KEY_CTRL_DOWN:
    case H_KEY_CTRL_UP:
      selectWord(cursor, select_cursor);
      break;
    case H_KEY_CTRL_MAJ_RIGHT:
      act_SelectWordRight(ctx);
      break;
    case H_KEY_CTRL_MAJ_LEFT:
      act_SelectWordLeft(ctx);
      break;
    case H_KEY_CTRL_MAJ_DOWN:
      act_PrevFile(ctx);
      break;
    case H_KEY_CTRL_MAJ_UP:
      act_NextFile(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'r'):
      askFormatting(fc);
      break;

    case H_KEY_BEGIN:
      act_GoToBegin(ctx);
      break;
    case H_KEY_CTRL_SEMICOLON:
    case H_KEY_END:
      act_GoToEnd(ctx);
      break;
    case H_KEY_MAJ_END:
      act_SelectToEnd(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'z'):
      act_Undo(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'y'):
      act_Redo(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'u'):
      navigateBack(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'p'):
      navigateForward(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'c'):
      saveToClipBoard(*cursor, *select_cursor);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'a'):
      act_SelectAll(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'f'):
      act_Search(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'x'):
      act_Cut(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'v'):
      act_Paste(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL | K_MOD_SHIFT, ':'):
    case K_SPECIAL(K_MOD_CTRL, '_'):
      act_ToggleComment(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'q'):
      return EVENT_QUIT;
    case K_SPECIAL(K_MOD_CTRL, 'w'):
      // DM-01 gate + LSP-14 didClose + close path live in editor_actions.c.
      act_CloseBuffer(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 's'):
      // TM-02: the untitled-buffer guard lives in editor_actions.c; the
      // saved-file save body (CO-03 assert included) lives in act_Save.
      if (act_SaveNoneStatus(ctx)) {
        break;
      }
      act_Save(ctx);
      break;
    case H_KEY_CTRL_DELETE:
    case K_SPECIAL(K_MOD_CTRL, 'h'):
      act_DeleteWordBackward(ctx);
      break;
    case H_KEY_SHIFT_ENTER:
      *cursor = goToEnd(*cursor);
    case H_KEY_ENTER:
      act_NewLine(ctx);
      break;
    case H_KEY_DELETE:
      act_DeleteBackward(ctx);
      break;
    case H_KEY_SUPPR:
      act_DeleteForward(ctx);
      break;
    case H_KEY_CTRL_SUPPR:
      act_DeleteWordForward(ctx);
      break;
    case H_KEY_TAB:
      act_Indent(ctx);
      break;
    case H_KEY_SHIFT_TAB:
      act_Deindent(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'd'):
      act_DeleteLine(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'e'):
      gui_switchFEW(&ctx->gui_context);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'b'):
      act_ToggleSidebar(ctx);
      break;
    case K_SPECIAL(K_MOD_CTRL, 'l'):
      gui_switchOFW(&ctx->gui_context);
      break;
    case K_SPECIAL(K_MOD_CTRL, ' '):
      askCompletion(&ctx->gui_context, fc, true, true);
      break;
    case H_KEY_ESCAPE:
    case K_SPECIAL(K_MOD_CTRL, '['):
      act_Dismiss(ctx);
      break;
    default:
      /* Unmapped command, release, or hotkey sequence: safely ignore it */
      logInput(key);
      return EVENT_READ_INPUT;
      break;
  }
  return EVENT_CONTINUE;
}
