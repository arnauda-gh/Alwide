#include "editor_init.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../environnement/global_variables.h"
#include "../terminal/windows/popups/quit_popup.h"

CliOptions parseCliArgs(int argc, char** argv) {
  CliOptions opts = {
    .disable_lsp = false,
    .dev_assets = false,
    .dump_state_path = NULL,
    .files = (argc > 1 && argv != NULL) ? (argv + 1) : NULL,
    .file_count = 0,
  };

  if (argc <= 1 || argv == NULL) {
    return opts;
  }

  /* Compact file arguments in place inside argv + 1; stop option parsing after "--". */
  bool stop_opts = false;
  for (int i = 1; i < argc; i++) {
    if (!stop_opts && strcmp(argv[i], "--") == 0) {
      stop_opts = true;
      continue;
    }
    if (!stop_opts && strcmp(argv[i], "--no-lsp") == 0) {
      opts.disable_lsp = true;
      continue;
    }
    /* CO-05: CWD ./assets is an explicit developer opt-in, never a build-mode
     * default (an untrusted repo must not be able to pin its own assets). */
    if (!stop_opts && strcmp(argv[i], "--dev-assets") == 0) {
      opts.dev_assets = true;
      continue;
    }
    if (!stop_opts && strcmp(argv[i], "--dump-state") == 0) {
      if (i + 1 < argc) {
        opts.dump_state_path = argv[++i];
      }
      continue;
    }
    if (!stop_opts && strncmp(argv[i], "--dump-state=", 13) == 0) {
      opts.dump_state_path = argv[i] + 13;
      continue;
    }
    opts.files[opts.file_count++] = argv[i];
  }

  return opts;
}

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
  char* dir_path = getenv("PWD");
  if (dir_path == NULL) {
    dir_path = getenv("HOME");
  }
  initFolder(workspace_settings.is_used == true ? workspace_settings.dir_path : dir_path, &ctx->pwd);
  ctx->pwd.open = true;
}
