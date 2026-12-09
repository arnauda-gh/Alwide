#include "save_as_popup.h"

#include <limits.h>
#include <stdlib.h>

#include "../../../core/input_actions.h"
#include "../../../data-management/file_management.h"
#include "../../../environnement/constants.h"
#include "../../../environnement/global_variables.h"
#include "../../../utils/logger.h"
#include "../../key_management.h"
#include "../../term_handler.h"
#include "../tpw.h"
#include "../widgets/text_box.h"

// Filename-input popup for the save-as flow (user-approved feature). Strong
// focus, text entry via the shared TextBuffer widget (same pattern as the
// explorer input popup / search popup). The high-level save mechanics live in
// input_actions.c (inputActionSaveAsCommit); this module only owns the entry
// UI and the cancel/confirm key contract.

typedef struct {
  EditorContext* ctx;
  int file_index;
  TextBuffer input_buffer;
  SaveAsDoneFn on_done; // May be NULL (plain Ctrl+S save-as: no continuation).
} SaveAsPopupState;

static void paint_save_as_popup(gui_TPW* popup, void* payload) {
  SaveAsPopupState* state = (SaveAsPopupState*)payload;
  WINDOW* w = popup->tpw;
  int width = popup->width;

  werase(w);
  box(w, 0, 0);

  // Centered Title
  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  mvwprintw(w, 0, (width - 11) / 2, " [ Save As ] ");
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));

  // Explanation: the TM-02 notification kept as the popup's rationale.
  mvwprintw(w, 1, 2, "No file specified: untitled buffer has no path yet.");
  mvwprintw(w, 2, 2, "Your work is kept in the buffer until you name it.");

  // Filename entry
  mvwprintw(w, 3, 2, "File name: ");
  renderTextBuffer(w, &state->input_buffer, 13, 3, width - 15, 1);

  // Footer Options
  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  mvwprintw(w, 5, 2, "[Enter/Ctrl+S] Save");
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));

  wattron(w, A_BOLD | COLOR_PAIR(ERROR_COLOR_PAIR));
  mvwprintw(w, 5, 24, "[Esc/Ctrl+Q] Cancel");
  wattroff(w, A_BOLD | COLOR_PAIR(ERROR_COLOR_PAIR));
}

static char* get_input_text(TextBuffer* tb) {
  Cursor start = tryToReachAbsPosition(tb->cursor, 1, 0);
  Cursor end = tryToReachAbsPosition(tb->cursor, INT_MAX, INT_MAX);
  return dumpSelection(start, end);
}

static bool input_save_as_popup(gui_TPW* popup, int key, MEVENT* m_event, void* payload) {
  SaveAsPopupState* state = (SaveAsPopupState*)payload;
  EditorContext* ctx = state->ctx;

  // Enter / Ctrl+S: confirm — commit through the high-level save-as action.
  if (key == H_KEY_ENTER || key == K_SPECIAL(0, '\r') || key == K_SPECIAL(K_MOD_CTRL, 's')) {
    char* name = get_input_text(&state->input_buffer);
    if (name == NULL || name[0] == '\0') {
      notifyUser(ctx, LOG_WARNING, "Empty file name: name the buffer to save it.");
      free(name);
      return true; // Popup stays open so the user can type a name.
    }

    bool saved = inputActionSaveAsCommit(ctx, state->file_index, name);
    free(name);
    if (!saved) {
      // The commit notified the failure; keep the popup open for a retry
      // (or cancel) — the buffer is back in a safe untitled/EXIST state.
      return true;
    }

    // Read the continuation out of the state before closing: gui_closeTPW
    // frees it (destroy callback).
    SaveAsDoneFn done = state->on_done;
    int file_index = state->file_index;
    gui_closeTPW(&ctx->gui_context, popup);
    if (done) {
      done(ctx, file_index, true);
    }
    return true;
  }

  // Esc / Ctrl+Q / Ctrl+[: cancel — buffer untouched, editor alive. Handled
  // here (popup->closable is false) so the generic dispatcher cannot close
  // the popup behind the continuation callback's back.
  if (key == H_KEY_ESCAPE || key == K_SPECIAL(K_MOD_CTRL, 'q') || key == K_SPECIAL(K_MOD_CTRL, '[')) {
    SaveAsDoneFn done = state->on_done;
    int file_index = state->file_index;
    gui_closeTPW(&ctx->gui_context, popup);
    if (done) {
      done(ctx, file_index, false);
    }
    return true;
  }

  // Delegate text editing, navigation and undo to the shared TextBuffer widget.
  if (tb_handleKey(&state->input_buffer, key, NULL)) {
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  // Consume any other key inputs so they do not fall back into the editor
  return true;
}

static void destroy_save_as_popup(gui_TPW* popup, void* payload) {
  SaveAsPopupState* state = (SaveAsPopupState*)payload;
  if (state) {
    destroyTextBuffer(&state->input_buffer);
    state->ctx->save_as_popup_active = false;
    free(state);
  }
}

void gui_openSaveAsPopup(EditorContext* ctx, int file_index, SaveAsDoneFn on_done) {
  if (ctx == NULL || ctx->save_as_popup_active) {
    return;
  }
  if (file_index < 0 || file_index >= ctx->file_count) {
    return;
  }

  SaveAsPopupState* state = malloc(sizeof(SaveAsPopupState));
  if (!state) {
    return;
  }
  state->ctx = ctx;
  state->file_index = file_index;
  state->on_done = on_done;
  initTextBuffer(&state->input_buffer, &default_feature);

  // Centered, same family/geometry as the quit/close popups: height=7, width=62
  gui_TPW* popup = gui_showTPWPositioned(&ctx->gui_context, 7, 62, GUI_TPW_POS_CENTER, paint_save_as_popup,
                                         input_save_as_popup, destroy_save_as_popup, state);
  if (popup) {
    // closable=false: the generic dispatcher's Esc/click-outside close would
    // bypass the cancel callback (quit/close continuations must know the popup
    // was cancelled). Esc/Ctrl+Q are handled in input_save_as_popup instead.
    popup->closable = false;
    ctx->save_as_popup_active = true;
    gui_updateGUI(&ctx->gui_context);
  }
  else {
    destroyTextBuffer(&state->input_buffer);
    free(state);
  }
}

bool gui_isSaveAsPopupActive(EditorContext* ctx) {
  return ctx != NULL && ctx->save_as_popup_active;
}