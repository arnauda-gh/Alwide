#include "editor_init.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../environnement/global_variables.h"
#include "../terminal/windows/popups/quit_popup.h"
#include "../utils/tools.h"

void initDefaultContext(int file_count, EditorContext* ctx) {
  ctx->file_count = file_count;
  ctx->current_file_index = 0;
  ctx->refresh_local_vars = true;
  ctx->old_history_frame = NULL;
  ctx->mouse_drag = false;
  ctx->peek_c = -1;
  ctx->quit_popup_active = false;
  ctx->force_quit = false;
  gui_resetClosePopupState(ctx);
  ctx->save_as_popup_active = false;
  initNavigationHistory(&ctx->nav_history);
}

void setupFileExplorer(EditorContext* ctx) {
  /* CO-17: trust the real cwd over $PWD (stale/spoofable); $PWD only when
   * getcwd fails and it validates as a directory. */
  char cwd[PATH_MAX];
  char* dir_path = (getcwd(cwd, sizeof(cwd)) != NULL) ? cwd : NULL;
  if (dir_path == NULL) {
    char* pwd = getenv("PWD");
    if (pwd != NULL && isDir(pwd)) {
      dir_path = pwd;
    }
  }
  if (dir_path == NULL) {
    dir_path = getenv("HOME");
  }
  initFolder(workspace_settings.is_used == true ? workspace_settings.dir_path : dir_path, &ctx->pwd);
  ctx->pwd.open = true;
}