#include "few_action_popup.h"
#include <dirent.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../../advanced/lsp/lsp_handler.h"
#include "../../../data-management/file_management.h"
#include "../../../environnement/constants.h"
#include "../../../environnement/global_variables.h"
#include "../../../utils/logger.h"
#include "../../click_handler.h"
#include "../../key_management.h"
#include "../../term_handler.h"
#include "../few.h"
#include "../tpw.h"
#include "../widgets/text_box.h"

// Types of operations
typedef enum { EXPLORER_ACTION_NEW_FILE, EXPLORER_ACTION_NEW_FOLDER, EXPLORER_ACTION_RENAME } ExplorerActionType;

typedef enum {
  POPUP_BUTTON_NONE,
  POPUP_BUTTON_CONFIRM,
  POPUP_BUTTON_CANCEL
} PopupButton;

// Context Menu State
typedef struct {
  EditorContext* ctx;
  ExplorerFolder* target_folder;
  int target_file_idx;
  int selected_option; // 0: New File, 1: New Folder, 2: Rename, 3: Delete
} ExplorerContextPopupState;

// Input Box State
typedef struct {
  EditorContext* ctx;
  ExplorerFolder* target_folder;
  int target_file_idx;
  ExplorerActionType action_type;
  TextBuffer input_buffer;
  PopupButton hovered_button;
} ExplorerInputPopupState;

// Delete Confirmation State
typedef struct {
  EditorContext* ctx;
  ExplorerFolder* target_folder;
  int target_file_idx;
  PopupButton hovered_button;
} ExplorerConfirmPopupState;

// Declarations of sub-popups
static void gui_openExplorerInputPopup(EditorContext* ctx, ExplorerFolder* folder, int file_idx,
                                       ExplorerActionType action_type);
static void gui_openExplorerConfirmPopup(EditorContext* ctx, ExplorerFolder* folder, int file_idx);

/* -------------------------------------------------------------------------- */
/*                          Helper Sync Functions                            */
/* -------------------------------------------------------------------------- */

static void syncFileDeleted(EditorContext* ctx, const char* deleted_path) {
  for (int i = 0; i < ctx->file_count; i++) {
    if (strcmp(ctx->files[i].io_file.path_abs, deleted_path) == 0) {
      if (ctx->file_count == 1) {
        ctx->files[i].io_file.status = DONT_EXIST;
      }
      else {
        int index_to_close = i;
        // LSP-14: the file was deleted on disk and its buffer is closed for
        // good — notify the server (didClose) before the LSP datas are freed.
        // file_count > 1 here (the ==1 branch above only marks DONT_EXIST),
        // so closeFile will actually destroy the container.
        LSP_notifyLspFileDidCloseForBuffer(&ctx->files[i].lsp_datas, ctx->files[i].io_file.path_abs);
        closeFile(&ctx->files, &ctx->file_count, &index_to_close, &ctx->refresh_local_vars);
        if (ctx->current_file_index >= ctx->file_count) {
          ctx->current_file_index = ctx->file_count - 1;
        }
        i--;
      }
    }
  }
}

static void syncFileRenamed(EditorContext* ctx, const char* old_path, const char* new_path) {
  for (int i = 0; i < ctx->file_count; i++) {
    if (strcmp(ctx->files[i].io_file.path_abs, old_path) == 0) {
      snprintf(ctx->files[i].io_file.path_abs, sizeof(ctx->files[i].io_file.path_abs), "%s", new_path);
      snprintf(ctx->files[i].io_file.path_args, sizeof(ctx->files[i].io_file.path_args), "%s", new_path);
      ctx->files[i].feature = LF_getFeatureForFile(new_path);
      if (ctx->files[i].lsp_datas.is_enable) {
        snprintf(ctx->files[i].lsp_datas.path_abs, sizeof(ctx->files[i].lsp_datas.path_abs), "%s", new_path);
      }
      ctx->gui_context.ofw_context.refresh_ofw = true;
    }
  }
}

/* TM-04: prefix variants of the two sync helpers above. Deleting or renaming a
 * folder invalidates EVERY buffer under it, not just one exact path — the old
 * code only synced single files, so open buffers inside a removed/renamed tree
 * survived with stale EXIST paths (a later Ctrl+S resurrects them as ghost
 * files once the directory reappears, no LSP didClose is sent, and the dead
 * paths are persisted by the workspace restore). Per-buffer semantics mirror
 * syncFileDeleted / syncFileRenamed exactly, including the "always keep one
 * buffer" DONT_EXIST rule. */
static void syncFilesDeletedUnderFolder(EditorContext* ctx, const char* deleted_folder) {
  size_t prefix_len = strlen(deleted_folder);
  while (prefix_len > 0 && deleted_folder[prefix_len - 1] == '/') {
    prefix_len--;
  }
  for (int i = 0; i < ctx->file_count; i++) {
    const char* path = ctx->files[i].io_file.path_abs;
    if (strncmp(path, deleted_folder, prefix_len) != 0 || path[prefix_len] != '/') {
      continue;
    }
    if (ctx->file_count == 1) {
      ctx->files[i].io_file.status = DONT_EXIST;
    }
    else {
      int index_to_close = i;
      // LSP-14 parity with syncFileDeleted: notify the server (didClose)
      // before the LSP datas are freed. file_count > 1 here (the ==1 branch
      // above only marks DONT_EXIST), so closeFile destroys the container.
      LSP_notifyLspFileDidCloseForBuffer(&ctx->files[i].lsp_datas, ctx->files[i].io_file.path_abs);
      closeFile(&ctx->files, &ctx->file_count, &index_to_close, &ctx->refresh_local_vars);
      if (ctx->current_file_index >= ctx->file_count) {
        ctx->current_file_index = ctx->file_count - 1;
      }
      i--;
    }
  }
}

static void syncFilesRenamedUnderFolder(EditorContext* ctx, const char* old_folder, const char* new_folder) {
  size_t prefix_len = strlen(old_folder);
  while (prefix_len > 0 && old_folder[prefix_len - 1] == '/') {
    prefix_len--;
  }
  for (int i = 0; i < ctx->file_count; i++) {
    const char* path = ctx->files[i].io_file.path_abs;
    if (strncmp(path, old_folder, prefix_len) != 0 || path[prefix_len] != '/') {
      continue;
    }
    char new_path[PATH_MAX];
    int n = snprintf(new_path, sizeof(new_path), "%s%s", new_folder, path + prefix_len);
    if (n < 0 || (size_t)n >= sizeof(new_path)) {
      notifyUser(ctx, LOG_ERROR, "Renamed path too long for an open buffer.");
      continue;
    }
    snprintf(ctx->files[i].io_file.path_abs, sizeof(ctx->files[i].io_file.path_abs), "%s", new_path);
    snprintf(ctx->files[i].io_file.path_args, sizeof(ctx->files[i].io_file.path_args), "%s", new_path);
    ctx->files[i].feature = LF_getFeatureForFile(new_path);
    if (ctx->files[i].lsp_datas.is_enable) {
      snprintf(ctx->files[i].lsp_datas.path_abs, sizeof(ctx->files[i].lsp_datas.path_abs), "%s", new_path);
    }
    ctx->gui_context.ofw_context.refresh_ofw = true;
  }
}

/* Restrict explorer inputs to single path components without '/' or control bytes. */
static bool isValidEntryName(const char* name) {
  if (name == NULL || name[0] == '\0') {
    return false;
  }
  if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
    return false;
  }
  for (const unsigned char* p = (const unsigned char*)name; *p != '\0'; p++) {
    if (*p == '/' || *p < 0x20 || *p == 0x7F) {
      return false;
    }
  }
  return true;
}

static int remove_directory_recursive(const char* path) {
  struct stat st;
  if (lstat(path, &st) != 0) {
    return -1;
  }
  /* Unlink symlinks directly instead of traversing into external directories. */
  if (S_ISLNK(st.st_mode)) {
    return unlink(path);
  }
  if (!S_ISDIR(st.st_mode)) {
    return -1;
  }

  DIR* d = opendir(path);
  size_t path_len = strlen(path);
  int r = -1;

  if (d) {
    struct dirent* p;
    r = 0;
    while (!r && (p = readdir(d))) {
      int r2 = -1;
      char* buf;
      size_t len;

      if (!strcmp(p->d_name, ".") || !strcmp(p->d_name, "..")) {
        continue;
      }

      len = path_len + strlen(p->d_name) + 2;
      buf = malloc(len);

      if (buf) {
        snprintf(buf, len, "%s/%s", path, p->d_name);
        struct stat child_st;
        if (lstat(buf, &child_st) != 0) {
          r2 = -1;
        }
        else if (S_ISDIR(child_st.st_mode)) {
          r2 = remove_directory_recursive(buf);
        }
        else {
          r2 = unlink(buf);
        }
        free(buf);
      }
      r = r2;
    }
    closedir(d);
  }

  if (!r) {
    r = rmdir(path);
  }
  return r;
}

static char* get_input_text(TextBuffer* tb) {
  Cursor start = tryToReachAbsPosition(tb->cursor, 1, 0);
  Cursor end = tryToReachAbsPosition(tb->cursor, INT_MAX, INT_MAX);
  return dumpSelection(start, end);
}

/* -------------------------------------------------------------------------- */
/*                         Context Menu callbacks                             */
/* -------------------------------------------------------------------------- */

static void paint_explorer_context_popup(gui_TPW* popup, void* payload) {
  ExplorerContextPopupState* state = (ExplorerContextPopupState*)payload;
  WINDOW* w = popup->tpw;
  int width = popup->width;

  werase(w);
  box(w, 0, 0);

  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  mvwprintw(w, 0, (width - 8) / 2, " File ");
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));

  char* options[] = {"New File", "New Folder", "Rename", "Delete"};

  for (int i = 0; i < 4; i++) {
    bool is_selected = (i == state->selected_option);
    if (is_selected) {
      wattron(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
    }
    mvwprintw(w, i + 1, 2, "%-12s", options[i]);
    if (is_selected) {
      wattroff(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
    }
  }
}

static void execute_context_action(ExplorerContextPopupState* state) {
  if (state->selected_option == 0) {
    gui_openExplorerInputPopup(state->ctx, state->target_folder, state->target_file_idx, EXPLORER_ACTION_NEW_FILE);
  }
  else if (state->selected_option == 1) {
    gui_openExplorerInputPopup(state->ctx, state->target_folder, state->target_file_idx, EXPLORER_ACTION_NEW_FOLDER);
  }
  else if (state->selected_option == 2) {
    gui_openExplorerInputPopup(state->ctx, state->target_folder, state->target_file_idx, EXPLORER_ACTION_RENAME);
  }
  else if (state->selected_option == 3) {
    gui_openExplorerConfirmPopup(state->ctx, state->target_folder, state->target_file_idx);
  }
}

static bool input_explorer_context_popup(gui_TPW* popup, int key, MEVENT* m_event, void* payload) {
  ExplorerContextPopupState* state = (ExplorerContextPopupState*)payload;
  EditorContext* ctx = state->ctx;

  // q : quit
  if (key == 'q') {
    gui_closeTPW(&ctx->gui_context, popup);
    return true;
  }

  if (key == H_KEY_UP) {
    state->selected_option = (state->selected_option - 1 + 4) % 4;
    gui_updateTPW(&ctx->gui_context);
    return true;
  }

  if (key == H_KEY_DOWN) {
    state->selected_option = (state->selected_option + 1) % 4;
    gui_updateTPW(&ctx->gui_context);
    return true;
  }

  if (key == H_KEY_ENTER || key == K_SPECIAL(0, '\r')) {
    execute_context_action(state);
    gui_closeTPW(&ctx->gui_context, popup);
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  if (key == H_KEY_MOUSE) {
    int clicked_y = m_event->y - getbegy(popup->tpw);
    int index = clicked_y - 1;
    if (index >= 0 && index < 4) {

      if (state->selected_option != index) {
        state->selected_option = index;
        gui_updateTPW(&ctx->gui_context);
      }

      if ((m_event->bstate & BUTTON1_CLICKED || m_event->bstate & BUTTON1_PRESSED)) {
        execute_context_action(state);
        gui_closeTPW(&ctx->gui_context, popup);
        gui_updateGUI(&ctx->gui_context);
      }

      return true;
    }
  }

  return false;
}

static void destroy_explorer_context_popup(gui_TPW* popup, void* payload) {
  ExplorerContextPopupState* state = (ExplorerContextPopupState*)payload;
  if (state) {
    free(state);
  }
}

void gui_openExplorerContextPopup(EditorContext* ctx, int click_y, int click_x, ExplorerFolder* folder, int file_idx) {
  ExplorerContextPopupState* state = malloc(sizeof(ExplorerContextPopupState));
  if (!state) {
    return;
  }

  state->ctx = ctx;
  state->target_folder = folder;
  state->target_file_idx = file_idx;
  state->selected_option = 0;

  int popup_w = 16;
  int popup_h = 6;

  // Bound positioning
  int y = click_y;
  int x = click_x;
  if (y + popup_h >= LINES) {
    y = LINES - popup_h - 1;
  }
  if (x + popup_w >= COLS) {
    x = COLS - popup_w - 1;
  }

  gui_TPW* popup = gui_createToplevelPopup(&ctx->gui_context, y, x, popup_h, popup_w, paint_explorer_context_popup,
                                           input_explorer_context_popup, destroy_explorer_context_popup, state);
  if (popup == NULL) {
    // TM-06: creation failed; gui_createToplevelPopup leaves the payload to
    // the caller — release it.
    free(state);
  }
}

/* -------------------------------------------------------------------------- */
/*                         Input Dialog callbacks                             */
/* -------------------------------------------------------------------------- */

static void execute_input_action(ExplorerInputPopupState* state) {
  char* name = get_input_text(&state->input_buffer);
  if (!isValidEntryName(name)) {
    notifyUser(state->ctx, LOG_WARNING, "Invalid file or folder name.");
    free(name);
    return;
  }

  char parent_path[PATH_MAX];
  int pn = snprintf(parent_path, sizeof(parent_path), "%s", state->target_folder->path);
  if (pn < 0 || (size_t)pn >= sizeof(parent_path)) {
    notifyUser(state->ctx, LOG_ERROR, "Path too long.");
    free(name);
    return;
  }

  char target_path[PATH_MAX];
  int tn = snprintf(target_path, sizeof(target_path), "%s/%s", parent_path, name);
  if (tn < 0 || (size_t)tn >= sizeof(target_path)) {
    notifyUser(state->ctx, LOG_ERROR, "Target path too long.");
    free(name);
    return;
  }

  if (state->action_type == EXPLORER_ACTION_NEW_FILE) {
    /* Refuse overwriting existing files or following symlinks on creation. */
    int fd = open(target_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd >= 0) {
      close(fd);
      notifyUser(state->ctx, LOG_INFO, "File '%s' created.", name);
    }
    else {
      notifyUser(state->ctx, LOG_ERROR, "Failed to create file '%s' (already exists or error).", name);
    }
  }
  else if (state->action_type == EXPLORER_ACTION_NEW_FOLDER) {
    if (mkdir(target_path, 0755) == 0) {
      notifyUser(state->ctx, LOG_INFO, "Folder '%s' created.", name);
    }
    else {
      notifyUser(state->ctx, LOG_ERROR, "Failed to create folder '%s'.", name);
    }
  }
  else if (state->action_type == EXPLORER_ACTION_RENAME) {
    char old_path[PATH_MAX];
    if (state->target_file_idx == -1) {
      int on = snprintf(old_path, sizeof(old_path), "%s", state->target_folder->path);
      if (on < 0 || (size_t)on >= sizeof(old_path)) {
        notifyUser(state->ctx, LOG_ERROR, "Path too long.");
        free(name);
        return;
      }
      char old_path_copy[PATH_MAX];
      snprintf(old_path_copy, sizeof(old_path_copy), "%s", old_path);
      char* parent_dir = dirname(old_path_copy);
      int rn = snprintf(target_path, sizeof(target_path), "%s/%s", parent_dir, name);
      if (rn < 0 || (size_t)rn >= sizeof(target_path)) {
        notifyUser(state->ctx, LOG_ERROR, "Target path too long.");
        free(name);
        return;
      }
    }
    else {
      int on = snprintf(old_path, sizeof(old_path), "%s", state->target_folder->files[state->target_file_idx].path);
      if (on < 0 || (size_t)on >= sizeof(old_path)) {
        notifyUser(state->ctx, LOG_ERROR, "Path too long.");
        free(name);
        return;
      }
    }

    struct stat dst_st;
    if (lstat(target_path, &dst_st) == 0) {
      notifyUser(state->ctx, LOG_ERROR, "Target '%s' already exists.", name);
    }
    else if (rename(old_path, target_path) == 0) {
      notifyUser(state->ctx, LOG_INFO, "Renamed to '%s'.", name);
      if (state->target_file_idx != -1) {
        syncFileRenamed(state->ctx, old_path, target_path);
      }
      else {
        // TM-04: a folder rename rewrites the prefix of every buffer under it.
        syncFilesRenamedUnderFolder(state->ctx, old_path, target_path);
      }
    }
    else {
      notifyUser(state->ctx, LOG_ERROR, "Failed to rename.");
    }
  }

  free(name);

  // Reload tree structures
  if (state->action_type == EXPLORER_ACTION_RENAME && state->target_file_idx == -1) {
    reloadFolder(&state->ctx->pwd);
  }
  else {
    reloadFolder(state->target_folder);
  }
}

static void paint_explorer_input_popup(gui_TPW* popup, void* payload) {
  ExplorerInputPopupState* state = (ExplorerInputPopupState*)payload;
  WINDOW* w = popup->tpw;
  int width = popup->width;

  werase(w);
  box(w, 0, 0);

  wattron(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  if (state->action_type == EXPLORER_ACTION_NEW_FILE) {
    mvwprintw(w, 0, (width - 14) / 2, " [ New File ] ");
  }
  else if (state->action_type == EXPLORER_ACTION_NEW_FOLDER) {
    mvwprintw(w, 0, (width - 16) / 2, " [ New Folder ] ");
  }
  else if (state->action_type == EXPLORER_ACTION_RENAME) {
    mvwprintw(w, 0, (width - 12) / 2, " [ Rename ] ");
  }
  wattroff(w, A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));

  mvwprintw(w, 2, 2, "Name: ");
  renderTextBuffer(w, &state->input_buffer, 8, 2, width - 10, 1);

  // Draw Confirm Button
  bool is_confirm_hovered = (state->hovered_button == POPUP_BUTTON_CONFIRM);
  if (is_confirm_hovered) {
    wattron(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  }
  else {
    wattron(w, COLOR_PAIR(INFO_COLOR_PAIR));
  }
  mvwprintw(w, 4, 11, "[ Confirm ]");
  if (is_confirm_hovered) {
    wattroff(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  }
  else {
    wattroff(w, COLOR_PAIR(INFO_COLOR_PAIR));
  }

  // Draw Cancel Button
  bool is_cancel_hovered = (state->hovered_button == POPUP_BUTTON_CANCEL);
  if (is_cancel_hovered) {
    wattron(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  }
  else {
    wattron(w, COLOR_PAIR(INFO_COLOR_PAIR));
  }
  mvwprintw(w, 4, 28, "[ Cancel ]");
  if (is_cancel_hovered) {
    wattroff(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  }
  else {
    wattroff(w, COLOR_PAIR(INFO_COLOR_PAIR));
  }
}

static bool input_explorer_input_popup(gui_TPW* popup, int key, MEVENT* m_event, void* payload) {
  ExplorerInputPopupState* state = (ExplorerInputPopupState*)payload;
  EditorContext* ctx = state->ctx;

  if (key == H_KEY_ENTER || key == K_SPECIAL(0, '\r')) {
    execute_input_action(state);
    gui_closeTPW(&ctx->gui_context, popup);
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  if (key == H_KEY_MOUSE) {
    int relative_y = m_event->y - getbegy(popup->tpw);
    int relative_x = m_event->x - getbegx(popup->tpw);

    PopupButton hovered = POPUP_BUTTON_NONE;
    if (relative_y == 4) {
      if (relative_x >= 11 && relative_x < 22) {
        hovered = POPUP_BUTTON_CONFIRM;
      }
      else if (relative_x >= 28 && relative_x < 38) {
        hovered = POPUP_BUTTON_CANCEL;
      }
    }

    if (state->hovered_button != hovered) {
      state->hovered_button = hovered;
      gui_updateTPW(&ctx->gui_context);
    }

    if (hovered != POPUP_BUTTON_NONE && (m_event->bstate & (BUTTON1_CLICKED | BUTTON1_PRESSED))) {
      if (hovered == POPUP_BUTTON_CONFIRM) {
        execute_input_action(state);
        gui_closeTPW(&ctx->gui_context, popup);
      }
      else if (hovered == POPUP_BUTTON_CANCEL) {
        gui_closeTPW(&ctx->gui_context, popup);
      }
      return true;
    }
  }

  if (tb_handleKey(&state->input_buffer, key, NULL)) {
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  return true;
}

static void destroy_explorer_input_popup(gui_TPW* popup, void* payload) {
  ExplorerInputPopupState* state = (ExplorerInputPopupState*)payload;
  if (state) {
    destroyTextBuffer(&state->input_buffer);
    free(state);
  }
}

static void gui_openExplorerInputPopup(EditorContext* ctx, ExplorerFolder* folder, int file_idx,
                                       ExplorerActionType action_type) {
  ExplorerInputPopupState* state = malloc(sizeof(ExplorerInputPopupState));
  if (!state) {
    return;
  }

  state->ctx = ctx;
  state->target_folder = folder;
  state->target_file_idx = file_idx;
  state->action_type = action_type;
  state->hovered_button = POPUP_BUTTON_NONE;

  initTextBuffer(&state->input_buffer, &default_feature);

  if (action_type == EXPLORER_ACTION_RENAME) {
    char* old_name = (file_idx == -1) ? basename(folder->path) : basename(folder->files[file_idx].path);
    state->input_buffer.cursor =
      insertCharArrayAtCursor(state->input_buffer.cursor, old_name, &state->input_buffer.feature->tabulation);
    setDesiredColumn(state->input_buffer.cursor, &state->input_buffer.desired_column);
  }

  gui_showTPWPositioned(&ctx->gui_context, 6, 50, GUI_TPW_POS_CENTER, paint_explorer_input_popup,
                        input_explorer_input_popup, destroy_explorer_input_popup, state);
  gui_updateGUI(&ctx->gui_context);
}

/* -------------------------------------------------------------------------- */
/*                         Confirmation callbacks                            */
/* -------------------------------------------------------------------------- */

static void execute_delete_action(ExplorerConfirmPopupState* state) {
  char path[PATH_MAX];
  bool is_dir = (state->target_file_idx == -1);

  if (is_dir) {
    /* Protect the workspace root from accidental recursive deletion. */
    if (state->target_folder == &state->ctx->pwd) {
      notifyUser(state->ctx, LOG_WARNING, "Cannot delete workspace root folder.");
      return;
    }
    int n = snprintf(path, sizeof(path), "%s", state->target_folder->path);
    if (n < 0 || (size_t)n >= sizeof(path)) {
      notifyUser(state->ctx, LOG_ERROR, "Path too long.");
      return;
    }
    if (remove_directory_recursive(path) == 0) {
      notifyUser(state->ctx, LOG_INFO, "Deleted folder '%s'.", basename(path));
      // TM-04: close/sync every buffer that lived inside the removed tree.
      syncFilesDeletedUnderFolder(state->ctx, path);
    }
    else {
      notifyUser(state->ctx, LOG_ERROR, "Failed to delete folder.");
    }
  }
  else {
    int n = snprintf(path, sizeof(path), "%s", state->target_folder->files[state->target_file_idx].path);
    if (n < 0 || (size_t)n >= sizeof(path)) {
      notifyUser(state->ctx, LOG_ERROR, "Path too long.");
      return;
    }
    struct stat st;
    if (lstat(path, &st) != 0 || S_ISDIR(st.st_mode)) {
      notifyUser(state->ctx, LOG_ERROR, "Refused to delete non-file entry.");
    }
    else if (unlink(path) == 0) {
      notifyUser(state->ctx, LOG_INFO, "Deleted file '%s'.", basename(path));
      syncFileDeleted(state->ctx, path);
    }
    else {
      notifyUser(state->ctx, LOG_ERROR, "Failed to delete file.");
    }
  }

  reloadFolder(&state->ctx->pwd);
}

static void paint_explorer_confirm_popup(gui_TPW* popup, void* payload) {
  ExplorerConfirmPopupState* state = (ExplorerConfirmPopupState*)payload;
  WINDOW* w = popup->tpw;
  int width = popup->width;

  werase(w);
  box(w, 0, 0);

  char* name = (state->target_file_idx == -1) ? basename(state->target_folder->path)
                                              : basename(state->target_folder->files[state->target_file_idx].path);

  wattron(w, A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));
  mvwprintw(w, 0, (width - 18) / 2, " [ Confirm Delete ] ");
  wattroff(w, A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));

  mvwprintw(w, 2, 2, "Are you sure you want to delete:");
  wattron(w, A_BOLD);
  mvwprintw(w, 3, 2, "'%s'?", name);
  wattroff(w, A_BOLD);

  // Draw Confirm Button
  bool is_confirm_hovered = (state->hovered_button == POPUP_BUTTON_CONFIRM);
  if (is_confirm_hovered) {
    wattron(w, A_REVERSE | A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));
  }
  else {
    wattron(w, COLOR_PAIR(WARNING_COLOR_PAIR));
  }
  mvwprintw(w, 5, 11, "[ Confirm ]");
  if (is_confirm_hovered) {
    wattroff(w, A_REVERSE | A_BOLD | COLOR_PAIR(WARNING_COLOR_PAIR));
  }
  else {
    wattroff(w, COLOR_PAIR(WARNING_COLOR_PAIR));
  }

  // Draw Cancel Button
  bool is_cancel_hovered = (state->hovered_button == POPUP_BUTTON_CANCEL);
  if (is_cancel_hovered) {
    wattron(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  }
  else {
    wattron(w, COLOR_PAIR(INFO_COLOR_PAIR));
  }
  mvwprintw(w, 5, 28, "[ Cancel ]");
  if (is_cancel_hovered) {
    wattroff(w, A_REVERSE | A_BOLD | COLOR_PAIR(INFO_COLOR_PAIR));
  }
  else {
    wattroff(w, COLOR_PAIR(INFO_COLOR_PAIR));
  }
}

static bool input_explorer_confirm_popup(gui_TPW* popup, int key, MEVENT* m_event, void* payload) {
  ExplorerConfirmPopupState* state = (ExplorerConfirmPopupState*)payload;
  EditorContext* ctx = state->ctx;

  if (key == H_KEY_ESCAPE || key == 'n' || key == 'N' || key == K_SPECIAL(K_MOD_CTRL, '[')) {
    gui_closeTPW(&ctx->gui_context, popup);
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  if (key == H_KEY_ENTER || key == 'y' || key == 'Y' || key == K_SPECIAL(0, '\r')) {
    execute_delete_action(state);
    gui_closeTPW(&ctx->gui_context, popup);
    gui_updateGUI(&ctx->gui_context);
    return true;
  }

  if (key == H_KEY_MOUSE) {
    int relative_y = m_event->y - getbegy(popup->tpw);
    int relative_x = m_event->x - getbegx(popup->tpw);

    PopupButton hovered = POPUP_BUTTON_NONE;
    if (relative_y == 5) {
      if (relative_x >= 11 && relative_x < 22) {
        hovered = POPUP_BUTTON_CONFIRM;
      }
      else if (relative_x >= 28 && relative_x < 38) {
        hovered = POPUP_BUTTON_CANCEL;
      }
    }

    if (state->hovered_button != hovered) {
      state->hovered_button = hovered;
      gui_updateGUI(&ctx->gui_context);
    }

    if (hovered != POPUP_BUTTON_NONE && (m_event->bstate & (BUTTON1_CLICKED | BUTTON1_PRESSED))) {
      if (hovered == POPUP_BUTTON_CONFIRM) {
        execute_delete_action(state);
        gui_closeTPW(&ctx->gui_context, popup);
        gui_updateGUI(&ctx->gui_context);
      }
      else if (hovered == POPUP_BUTTON_CANCEL) {
        gui_closeTPW(&ctx->gui_context, popup);
        gui_updateGUI(&ctx->gui_context);
      }
      return true;
    }
  }

  return true;
}

static void destroy_explorer_confirm_popup(gui_TPW* popup, void* payload) {
  ExplorerConfirmPopupState* state = (ExplorerConfirmPopupState*)payload;
  if (state) {
    free(state);
  }
}

static void gui_openExplorerConfirmPopup(EditorContext* ctx, ExplorerFolder* folder, int file_idx) {
  ExplorerConfirmPopupState* state = malloc(sizeof(ExplorerConfirmPopupState));
  if (!state) {
    return;
  }

  state->ctx = ctx;
  state->target_folder = folder;
  state->target_file_idx = file_idx;
  state->hovered_button = POPUP_BUTTON_NONE;

  gui_showTPWPositioned(&ctx->gui_context, 7, 50, GUI_TPW_POS_CENTER, paint_explorer_confirm_popup,
                        input_explorer_confirm_popup, destroy_explorer_confirm_popup, state);
  gui_updateGUI(&ctx->gui_context);
}
