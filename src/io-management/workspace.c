#include "workspace.h"

#include <assert.h>

#include "../config/config.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../environnement/constants.h"
#include "../terminal/windows/few.h"
#include "../utils/tools.h"


void getWorkspaceForCurrentDir(Workspace* ws, FileContainer* files, int file_count, int current_file,
                               bool showing_opened_file_window, bool showing_file_explorer_window,
                               int file_explorer_size) {
  // CO-11b: untitled buffers (status NONE) must NEVER be persisted. Their
  // sentinel path "untitled" (io_manager.c setupFile) would be restored on the
  // next session as a phantom file buffer, and a later Ctrl+S on it would
  // create a real file named "untitled" in the project directory. Only real
  // buffers (EXIST/DONT_EXIST) are saved; on restore a fresh untitled buffer
  // comes from the normal startup path (file_management.c setupOpenedFiles).
  ws->files = malloc(file_count * sizeof(char*));
  int kept_count = 0;
  int kept_current = 0;
  for (int i = 0; i < file_count; i++) {
    if (files[i].io_file.status == NONE) {
      continue;
    }
    int size = strlen(files[i].io_file.path_abs) + 1;
    ws->files[kept_count] = malloc(size * sizeof(char));
    memcpy(ws->files[kept_count], files[i].io_file.path_abs, size);
    ws->files[kept_count][size - 1] = '\0';
    if (i == current_file) {
      kept_current = kept_count;
    }
    kept_count++;
  }
  ws->file_count = kept_count;
  // If the active buffer was skipped (untitled) fall back to the first kept
  // buffer; JSONToWorkspace clamps out-of-range indices on restore.
  ws->current_opened_file = (kept_count > 0) ? kept_current : 0;
  ws->file_explorer_size = file_explorer_size;
  ws->showing_file_explorer_window = showing_file_explorer_window;
  ws->showing_opened_file_window = showing_opened_file_window;

  ws->nav_back_size = 0;
  ws->nav_back_items = NULL;
  ws->nav_forward_size = 0;
  ws->nav_forward_items = NULL;
}

void destroyWorkspace(Workspace* ws) {
  for (int i = 0; i < ws->file_count; i++) {
    free(ws->files[i]);
  }
  free(ws->files);

  if (ws->nav_back_items != NULL) {
    free(ws->nav_back_items);
  }
  if (ws->nav_forward_items != NULL) {
    free(ws->nav_forward_items);
  }
}

void touchDirWorkspaceFolder() {
  char dir_path[PATH_MAX];
  // getAlwideStateDir resolves the state dir and creates the subdir privately (0700).
  (void)getAlwideStateDir(dir_path, sizeof(dir_path), DIR_WORKSPACE_NAME);
}

void saveWorkspace(char* dir_path, Workspace* ws) {
  touchDirWorkspaceFolder();

  char abs_dir_path[PATH_MAX];
  if (realpath(dir_path, abs_dir_path) == NULL) {
    return;
  }

  unsigned long long hash_dir_path = hashFileName(abs_dir_path);

  char ws_dir[PATH_MAX];
  if (!getAlwideStateDir(ws_dir, sizeof(ws_dir), DIR_WORKSPACE_NAME)) {
    return;
  }

  int n = snprintf(abs_dir_path, sizeof(abs_dir_path), "%s/%llu", ws_dir, hash_dir_path);
  if (n < 0 || (size_t)n >= sizeof(abs_dir_path)) {
    return;
  }

  /* CO-11a: serialize BEFORE touching the target -- the old fopen("w")
   * truncated the ws file immediately, so a cJSON_Print failure (or a
   * kill between fopen/fclose) left it EMPTY: all tabs/UI/nav state silently
   * lost on the next start. Mirror the proven file-save path (io_manager.c
   * writeBufferToTempFile + rename): mkstemp (O_EXCL|O_NOFOLLOW by
   * construction, 0600 inside the private 0700 state dir) in the same dir,
   * write+fsync, rename over the target, fsync the dir. Every failure path
   * removes the temp and leaves the previous ws file intact. */
  cJSON* json_ws = WorkspaceToJSON(ws);
  char* json_text = (json_ws != NULL) ? cJSON_Print(json_ws) : NULL;
  if (json_ws != NULL) {
    cJSON_Delete(json_ws);
  }
  if (json_text == NULL) {
    fprintf(stderr, "Unable to save dir workspace.\r\n");
    return;
  }

  char tmp_path[PATH_MAX];
  int tn = snprintf(tmp_path, sizeof(tmp_path), "%s/.alwide_tmp_XXXXXX", ws_dir);
  if (tn < 0 || (size_t)tn >= sizeof(tmp_path)) {
    free(json_text);
    fprintf(stderr, "Unable to save dir workspace.\r\n");
    return;
  }
  int tmp_fd = mkstemp(tmp_path);
  if (tmp_fd < 0) {
    free(json_text);
    fprintf(stderr, "Unable to save dir workspace.\r\n");
    return;
  }

  bool ok = false;
  FILE* f = fdopen(tmp_fd, "w");
  if (f != NULL) {
    ok = (fputs(json_text, f) != EOF);
    if (ok) {
      ok = (fflush(f) == 0);
    }
    if (ok) {
      ok = (fsync(fileno(f)) == 0);
    }
    if (fclose(f) != 0) {
      ok = false;
    }
  }
  free(json_text);

  if (ok && rename(tmp_path, abs_dir_path) == 0) {
    int dir_fd = open(ws_dir, O_RDONLY | O_DIRECTORY);
    if (dir_fd >= 0) {
      (void)fsync(dir_fd);
      close(dir_fd);
    }
    return;
  }
  unlink(tmp_path);
  fprintf(stderr, "Unable to save dir ws.\r\n");
}

bool loadWorkspace(char* dir_path, Workspace* ws) {
  char abs_dir_path[PATH_MAX];
  if (realpath(dir_path, abs_dir_path) == NULL) {
    return false;
  }

  unsigned long long hash_dir_path = hashFileName(abs_dir_path);

  bool have_candidate = false;
  char ws_dir[PATH_MAX];
  if (getAlwideStateDir(ws_dir, sizeof(ws_dir), DIR_WORKSPACE_NAME)) {
    int n = snprintf(abs_dir_path, sizeof(abs_dir_path), "%s/%llu", ws_dir, hash_dir_path);
    if (n >= 0 && (size_t)n < sizeof(abs_dir_path)) {
      have_candidate = true;
    }
  }

  FILE* f = NULL;
  if (have_candidate) {
    f = fopen(abs_dir_path, "r");
  }

  if (f == NULL) {
    // init default values.
    ws->file_count = 0;
    ws->files = NULL;
    ws->showing_file_explorer_window = false;
    ws->showing_opened_file_window = false;
    ws->file_explorer_size = 0;
    ws->nav_back_size = 0;
    ws->nav_back_items = NULL;
    ws->nav_forward_size = 0;
    ws->nav_forward_items = NULL;
    return false;
  }

  struct stat st;
  if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 16L * 1024L * 1024L) {
    fclose(f);
    return false;
  }
  long fsize = (long)st.st_size;

  char* file_content = malloc((size_t)fsize + 1);
  if (!file_content) {
    fclose(f);
    return false;
  }
  size_t read_bytes = fread(file_content, 1, (size_t)fsize, f);
  fclose(f);

  file_content[read_bytes] = 0;

  cJSON* json_ws = cJSON_Parse(file_content);

  free(file_content);
  if (!json_ws) {
    return false;
  }

  JSONToWorkspace(ws, json_ws);

  cJSON_Delete(json_ws);

  return true;
}

cJSON* WorkspaceToJSON(Workspace* ws) {
  cJSON* json_ws = cJSON_CreateObject();
  cJSON_AddNumberToObject(json_ws, "file_count", ws->file_count);
  cJSON_AddNumberToObject(json_ws, "current_opened_file", ws->current_opened_file);
  cJSON* file_array = cJSON_AddArrayToObject(json_ws, "files");
  for (int i = 0; i < ws->file_count; i++) {
    cJSON_AddItemToArray(file_array, cJSON_CreateString(ws->files[i]));
  }
  cJSON_AddBoolToObject(json_ws, "showing_opened_file_window", ws->showing_opened_file_window);
  cJSON_AddBoolToObject(json_ws, "showing_file_explorer_window", ws->showing_file_explorer_window);
  cJSON_AddNumberToObject(json_ws, "file_explorer_size", ws->file_explorer_size);

  cJSON* nav_back_array = cJSON_AddArrayToObject(json_ws, "nav_back");
  for (int i = 0; i < ws->nav_back_size; i++) {
    cJSON* loc_json = cJSON_CreateObject();
    cJSON_AddStringToObject(loc_json, "file_path", ws->nav_back_items[i].file_path);
    cJSON_AddNumberToObject(loc_json, "row", ws->nav_back_items[i].row);
    cJSON_AddNumberToObject(loc_json, "column", ws->nav_back_items[i].column);
    cJSON_AddNumberToObject(loc_json, "screen_x", ws->nav_back_items[i].screen_x);
    cJSON_AddNumberToObject(loc_json, "screen_y", ws->nav_back_items[i].screen_y);
    cJSON_AddItemToArray(nav_back_array, loc_json);
  }

  cJSON* nav_forward_array = cJSON_AddArrayToObject(json_ws, "nav_forward");
  for (int i = 0; i < ws->nav_forward_size; i++) {
    cJSON* loc_json = cJSON_CreateObject();
    cJSON_AddStringToObject(loc_json, "file_path", ws->nav_forward_items[i].file_path);
    cJSON_AddNumberToObject(loc_json, "row", ws->nav_forward_items[i].row);
    cJSON_AddNumberToObject(loc_json, "column", ws->nav_forward_items[i].column);
    cJSON_AddNumberToObject(loc_json, "screen_x", ws->nav_forward_items[i].screen_x);
    cJSON_AddNumberToObject(loc_json, "screen_y", ws->nav_forward_items[i].screen_y);
    cJSON_AddItemToArray(nav_forward_array, loc_json);
  }

  return json_ws;
}

void JSONToWorkspace(Workspace* ws, cJSON* json) {
  if (!cJSON_IsObject(json)) {
    ws->file_count = 0;
    ws->current_opened_file = 0;
    ws->files = NULL;
    ws->showing_opened_file_window = false;
    ws->showing_file_explorer_window = false;
    ws->file_explorer_size = 0;
    ws->nav_back_size = 0;
    ws->nav_back_items = NULL;
    ws->nav_forward_size = 0;
    ws->nav_forward_items = NULL;
    return;
  }

  cJSON* file_array = cJSON_GetObjectItem(json, "files");
  int array_size = cJSON_IsArray(file_array) ? cJSON_GetArraySize(file_array) : 0;
  cJSON* fc_item = cJSON_GetObjectItem(json, "file_count");
  int requested_count = cJSON_IsNumber(fc_item) ? (int)cJSON_GetNumberValue(fc_item) : array_size;
  if (requested_count < 0) {
    requested_count = 0;
  }
  if (requested_count > array_size) {
    requested_count = array_size;
  }

  ws->files = (requested_count > 0) ? malloc(sizeof(char*) * (size_t)requested_count) : NULL;
  int actual_count = 0;
  if (ws->files != NULL) {
    for (int i = 0; i < requested_count; i++) {
      const char* value = cJSON_GetStringValue(cJSON_GetArrayItem(file_array, i));
      if (value == NULL) {
        continue;
      }
      // CO-11b upgrade-path defense: state files written by older versions may
      // contain the untitled-buffer sentinel "untitled" (io_manager.c). Real
      // buffers always persist as absolute paths, so a bare "untitled" entry
      // can only be a phantom — skip it instead of restoring it as a fake
      // file buffer (setupFile would resolve it to a nonexistent ./untitled).
      if (strcmp(value, "untitled") == 0) {
        continue;
      }
      size_t size = strlen(value) + 1;
      ws->files[actual_count] = malloc(size);
      if (ws->files[actual_count] != NULL) {
        memcpy(ws->files[actual_count], value, size);
        actual_count++;
      }
    }
  }
  ws->file_count = actual_count;

  cJSON* cof_item = cJSON_GetObjectItem(json, "current_opened_file");
  int cof = cJSON_IsNumber(cof_item) ? (int)cJSON_GetNumberValue(cof_item) : 0;
  if (cof < 0) {
    cof = 0;
  }
  if (ws->file_count > 0 && cof >= ws->file_count) {
    cof = ws->file_count - 1;
  }
  else if (ws->file_count == 0) {
    cof = 0;
  }
  ws->current_opened_file = cof;

  ws->showing_opened_file_window = cJSON_IsTrue(cJSON_GetObjectItem(json, "showing_opened_file_window"));
  ws->showing_file_explorer_window = cJSON_IsTrue(cJSON_GetObjectItem(json, "showing_file_explorer_window"));
  ws->file_explorer_size = cJSON_GetNumberValue(cJSON_GetObjectItem(json, "file_explorer_size"));

  cJSON* nav_back_array = cJSON_GetObjectItem(json, "nav_back");
  if (cJSON_IsArray(nav_back_array)) {
    int nav_back_capacity = cJSON_GetArraySize(nav_back_array);
    /* CO-01: clamp the parse capacity to the fixed restore target --
     * restoreNavigationHistory copies nav_back_size entries into
     * items[MAX_NAV_HISTORY] (100) on main's stack, so an unclamped size from
     * a crafted/corrupt ws file overflows it. The writer only ever emits
     * <= MAX_NAV_HISTORY; oversized arrays are malformed and keep their first
     * MAX entries. */
    if (nav_back_capacity > MAX_NAV_HISTORY) {
      nav_back_capacity = MAX_NAV_HISTORY;
    }
    if (nav_back_capacity > 0) {
      ws->nav_back_items = malloc(nav_back_capacity * sizeof(NavigationLocation));
      if (ws->nav_back_items == NULL) {
        // CO-01: unchecked malloc -> NULL-deref in the copy loop below.
        ws->nav_back_size = 0;
      }
      else {
        int kept = 0;
        for (int i = 0; i < nav_back_capacity; i++) {
          cJSON* item = cJSON_GetArrayItem(nav_back_array, i);
          cJSON* file_path = cJSON_GetObjectItem(item, "file_path");
          const char* path_str = cJSON_IsString(file_path) ? cJSON_GetStringValue(file_path) : NULL;
          cJSON* row = cJSON_GetObjectItem(item, "row");
          cJSON* column = cJSON_GetObjectItem(item, "column");
          cJSON* screen_x = cJSON_GetObjectItem(item, "screen_x");
          cJSON* screen_y = cJSON_GetObjectItem(item, "screen_y");
          // CO-11b: a nav entry pointing at the untitled sentinel would
          // resurrect the phantom buffer on a navigation jump — skip it.
          if (path_str != NULL && strcmp(path_str, "untitled") == 0) {
            continue;
          }
          if (path_str != NULL) {
            strncpy(ws->nav_back_items[kept].file_path, path_str, sizeof(ws->nav_back_items[kept].file_path) - 1);
            ws->nav_back_items[kept].file_path[sizeof(ws->nav_back_items[kept].file_path) - 1] = '\0';
          }
          else {
            ws->nav_back_items[kept].file_path[0] = '\0';
          }
          ws->nav_back_items[kept].row = cJSON_IsNumber(row) ? (int)cJSON_GetNumberValue(row) : 0;
          ws->nav_back_items[kept].column = cJSON_IsNumber(column) ? (int)cJSON_GetNumberValue(column) : 0;
          ws->nav_back_items[kept].screen_x = cJSON_IsNumber(screen_x) ? (int)cJSON_GetNumberValue(screen_x) : 0;
          ws->nav_back_items[kept].screen_y = cJSON_IsNumber(screen_y) ? (int)cJSON_GetNumberValue(screen_y) : 0;
          kept++;
        }
        ws->nav_back_size = kept;
        if (kept == 0) {
          free(ws->nav_back_items);
          ws->nav_back_items = NULL;
        }
      }
    }
    else {
      ws->nav_back_size = 0;
      ws->nav_back_items = NULL;
    }
  }
  else {
    ws->nav_back_size = 0;
    ws->nav_back_items = NULL;
  }

  cJSON* nav_forward_array = cJSON_GetObjectItem(json, "nav_forward");
  if (cJSON_IsArray(nav_forward_array)) {
    int nav_forward_capacity = cJSON_GetArraySize(nav_forward_array);
    /* CO-01: same clamp as nav_back -- restoreNavigationHistory copies into
     * items[MAX_NAV_HISTORY] on main's stack. */
    if (nav_forward_capacity > MAX_NAV_HISTORY) {
      nav_forward_capacity = MAX_NAV_HISTORY;
    }
    if (nav_forward_capacity > 0) {
      ws->nav_forward_items = malloc(nav_forward_capacity * sizeof(NavigationLocation));
      if (ws->nav_forward_items == NULL) {
        // CO-01: unchecked malloc -> NULL-deref in the copy loop below.
        ws->nav_forward_size = 0;
      }
      else {
        int kept = 0;
        for (int i = 0; i < nav_forward_capacity; i++) {
          cJSON* item = cJSON_GetArrayItem(nav_forward_array, i);
          cJSON* file_path = cJSON_GetObjectItem(item, "file_path");
          const char* path_str = cJSON_IsString(file_path) ? cJSON_GetStringValue(file_path) : NULL;
          cJSON* row = cJSON_GetObjectItem(item, "row");
          cJSON* column = cJSON_GetObjectItem(item, "column");
          cJSON* screen_x = cJSON_GetObjectItem(item, "screen_x");
          cJSON* screen_y = cJSON_GetObjectItem(item, "screen_y");
          // CO-11b: a nav entry pointing at the untitled sentinel would
          // resurrect the phantom buffer on a navigation jump — skip it.
          if (path_str != NULL && strcmp(path_str, "untitled") == 0) {
            continue;
          }
          if (path_str != NULL) {
            strncpy(ws->nav_forward_items[kept].file_path, path_str, sizeof(ws->nav_forward_items[kept].file_path) - 1);
            ws->nav_forward_items[kept].file_path[sizeof(ws->nav_forward_items[kept].file_path) - 1] = '\0';
          }
          else {
            ws->nav_forward_items[kept].file_path[0] = '\0';
          }
          ws->nav_forward_items[kept].row = cJSON_IsNumber(row) ? (int)cJSON_GetNumberValue(row) : 0;
          ws->nav_forward_items[kept].column = cJSON_IsNumber(column) ? (int)cJSON_GetNumberValue(column) : 0;
          ws->nav_forward_items[kept].screen_x = cJSON_IsNumber(screen_x) ? (int)cJSON_GetNumberValue(screen_x) : 0;
          ws->nav_forward_items[kept].screen_y = cJSON_IsNumber(screen_y) ? (int)cJSON_GetNumberValue(screen_y) : 0;
          kept++;
        }
        ws->nav_forward_size = kept;
        if (kept == 0) {
          free(ws->nav_forward_items);
          ws->nav_forward_items = NULL;
        }
      }
    }
    else {
      ws->nav_forward_size = 0;
      ws->nav_forward_items = NULL;
    }
  }
  else {
    ws->nav_forward_size = 0;
    ws->nav_forward_items = NULL;
  }
}

void setupWorkspace(Workspace* loaded_ws, int* file_count, char*** file_names, gui_Context* gui_context,
                    int* current_file_index) {
  loaded_ws->is_used = false;
  if (*file_count == 1 || *file_count == 0) {
    /* CO-17: with no file args the workspace root is the REAL cwd (getcwd);
     * a stale/spoofed $PWD is trusted only when it validates as a directory
     * (isDir(NULL), reachable with PWD unset, is now safe in tools.c).
     * `cwd` is static: dir_path outlives this call (setupFileExplorer and
     * finalizeWorkspace read it); the editor is single-threaded. A stack
     * buffer here would be a stack-use-after-return (ASAN-proven). */
    static char cwd[PATH_MAX];
    char* dir_name;
    if (*file_count == 0) {
      if (getcwd(cwd, sizeof(cwd)) != NULL) {
        dir_name = cwd;
      }
      else {
        char* pwd = getenv("PWD");
        dir_name = (pwd != NULL && isDir(pwd)) ? pwd : NULL;
      }
    }
    else {
      dir_name = (*file_names)[0];
    }

    if (dir_name != NULL && isDir(dir_name)) {
      loaded_ws->dir_path = dir_name;
      loaded_ws->is_used = true;

      bool ws_exist = loadWorkspace(dir_name, loaded_ws);

      // consume dir name
      if (*file_count == 1) {
        (*file_count)--;
        (*file_names)++;
      }
      assert((*file_count) == 0);

      if (ws_exist) {
        // Setup opened files.
        *file_count = loaded_ws->file_count;
        *file_names = loaded_ws->files;


        // --- UI State ---

        // Current showed file.
        *current_file_index = loaded_ws->current_opened_file;

        // File Opened Window state.
        if (loaded_ws->showing_opened_file_window == true) {
          gui_context->ofw_context.ofw_height = OPENED_FILE_WINDOW_HEIGHT;
        }
        else {
          gui_context->ofw_context.ofw_height = 0;
        }

        // File Explorer Window state.
        if (loaded_ws->showing_file_explorer_window == true) {
          gui_switchFEW(gui_context);
          gui_context->focused_panel = PANEL_EDITOR;
        }
      }
    }
  }
}
