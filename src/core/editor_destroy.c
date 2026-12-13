#include "editor_destroy.h"

#include <cjson/cJSON.h>
#include <fcntl.h>
#include <limits.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "../advanced/tree-sitter/tree_manager.h"
#include "../config/language_feature.h"
#include "../data-management/file_management.h"
#include "../environnement/constants.h"
#include "../environnement/global_variables.h"
#include "../io-management/io_explorer.h"
#include "../io-management/workspace_settings.h"
#include "../terminal/highlight.h"
#include "../terminal/kitty_protocol.h"
#include "../terminal/term_control.h"
#include "../terminal/windows/tpw.h"

static void finalizeTerminal() {
  /// --- Teardown Terminal ---
  // Restore terminal state (cursor and mouse) and disable Kitty Keyboard Protocol
  term_disableInputModes();
  fflush(stdout);
  kitty_disable();

  // End ncurses and clean input buffer
  usleep(30000);
  flushinp();
  endwin();
}

static void finalizeWorkspace(EditorContext* ctx) {
  /// --- Teardown Workspace ---
  // Free highlight descriptor
  whd_free(&ctx->highlight_descriptor);

  // Save workspace settings if they were used
  if (workspace_settings.is_used == true) {
    WorkspaceSettings new_settings;
    getWorkspaceSettingsForCurrentDir(&new_settings, ctx->files, ctx->file_count, ctx->current_file_index,
                                      ctx->gui_context.ofw_context.ofw_height != 0,
                                      ctx->gui_context.few_context.few_width != 0, FILE_EXPLORER_WIDTH);
    saveNavigationHistoryToSettings(&new_settings, &ctx->nav_history);
    saveWorkspaceSettings(workspace_settings.dir_path, &new_settings);
    destroyWorkspaceSettings(&new_settings);
  }
}

static void finalizeFileData(EditorContext* ctx) {
  /// --- Teardown File Data ---
  // Destroy all file containers
  for (int i = 0; i < ctx->file_count; i++) {
    destroyFileContainer(ctx->files + i);
  }

  // Destroy explorer folder and pwd
  destroyFolder(&ctx->pwd);

  // Free the files array
  free(ctx->files);
}

static void finalizeGlobalSystems() {
  /// --- Teardown Global Systems ---
  // Delete global configuration
  cJSON_Delete(config);

  // Free language features
  destroyLanguageFeatureList(&language_features);

  // Destroy global parser list
  destroyParserList(&parsers);

  // Destroy global LSP server list
  destroyLSPServerList(&lsp_servers);
}

static const char* fileStatusToString(FILE_STATUS status) {
  switch (status) {
    case DONT_EXIST:
      return "DONT_EXIST";
    case EXIST:
      return "EXIST";
    case NONE:
    default:
      return "NONE";
  }
}

static cJSON* cursorToJsonObject(Cursor cursor) {
  cJSON* obj = cJSON_CreateObject();
  if (obj == NULL) {
    return NULL;
  }
  if (cursor_is_disabled(cursor)) {
    cJSON_AddNumberToObject(obj, "row", -1);
    cJSON_AddNumberToObject(obj, "col", -1);
  }
  else {
    cJSON_AddNumberToObject(obj, "row", cursor_row(cursor));
    cJSON_AddNumberToObject(obj, "col", cursor_col(cursor));
  }
  return obj;
}

bool dumpEditorStateToJson(const EditorContext* ctx, const char* out_path) {
  if (ctx == NULL || out_path == NULL || out_path[0] == '\0') {
    return false;
  }

  cJSON* root = cJSON_CreateObject();
  if (root == NULL) {
    return false;
  }

  cJSON_AddNumberToObject(root, "file_count", ctx->file_count);
  cJSON_AddNumberToObject(root, "active_file_index", ctx->current_file_index);
  cJSON_AddBoolToObject(root, "quit_popup_active", ctx->quit_popup_active);
  cJSON_AddBoolToObject(root, "force_quit", ctx->force_quit);

  cJSON* files_arr = cJSON_AddArrayToObject(root, "files");
  if (files_arr == NULL) {
    cJSON_Delete(root);
    return false;
  }

  for (int i = 0; i < ctx->file_count; i++) {
    FileContainer* fc = &ctx->files[i];
    cJSON* item = cJSON_CreateObject();
    if (item == NULL) {
      cJSON_Delete(root);
      return false;
    }

    const char* path = (fc->io_file.path_abs[0] != '\0') ? fc->io_file.path_abs : fc->io_file.path_args;
    cJSON_AddStringToObject(item, "path", path);
    cJSON_AddStringToObject(item, "status", fileStatusToString(fc->io_file.status));
    cJSON_AddBoolToObject(item, "edited", isFileEdited(fc));

    cJSON* cursor_obj = cursorToJsonObject(fc->cursor);
    cJSON* select_obj = cursorToJsonObject(fc->select_cursor);
    if (cursor_obj == NULL || select_obj == NULL) {
      cJSON_Delete(cursor_obj);
      cJSON_Delete(select_obj);
      cJSON_Delete(item);
      cJSON_Delete(root);
      return false;
    }
    cJSON_AddItemToObject(item, "cursor", cursor_obj);
    cJSON_AddBoolToObject(item, "selection_active", !cursor_is_disabled(fc->select_cursor));
    cJSON_AddItemToObject(item, "select_cursor", select_obj);

    if (fc->root != NULL && !cursor_is_disabled(fc->cursor)) {
      Cursor start = tryToReachAbsPosition(fc->cursor, 1, 0);
      Cursor end = tryToReachAbsPosition(fc->cursor, INT_MAX, INT_MAX);
      char* content = dumpSelection(start, end);
      cJSON_AddStringToObject(item, "content", content != NULL ? content : "");
      free(content);
    }
    else {
      cJSON_AddStringToObject(item, "content", "");
    }

    cJSON_AddItemToArray(files_arr, item);
  }

  char* serialized = cJSON_Print(root);
  cJSON_Delete(root);
  if (serialized == NULL) {
    return false;
  }

  int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    free(serialized);
    return false;
  }

  FILE* f = fdopen(fd, "w");
  if (f == NULL) {
    close(fd);
    free(serialized);
    return false;
  }

  bool ok = fputs(serialized, f) != EOF;
  if (fclose(f) != 0) {
    ok = false;
  }
  free(serialized);
  return ok;
}

void finalizeEditor(EditorContext* ctx) {
  gui_closeAllTPW(&ctx->gui_context);
  finalizeWorkspace(ctx);
  finalizeFileData(ctx);
  finalizeGlobalSystems();
  finalizeTerminal();
}
