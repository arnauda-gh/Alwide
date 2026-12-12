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

static const char* DUMP_VALUE_ERROR = "--dump-state requires a value: use --dump-state=<path>";

/* CO-02: the space form of --dump-state consumes the next argument (the e2e
 * harness contract). To keep that from eating a user file into the O_TRUNC
 * dump writer, the consumed file must be absent or already look like an
 * alwide state dump; --dump-state=<path> is the explicit force form. */
static bool looks_like_state_dump(const char* path) {
  FILE* f = fopen(path, "rb");
  if (f == NULL) {
    return false;
  }
  char head[4096];
  size_t n = fread(head, 1, sizeof(head) - 1, f);
  fclose(f);
  head[n] = '\0';
  return strstr(head, "\"file_count\"") != NULL && strstr(head, "\"files\"") != NULL;
}

static bool samePath(const char* a, const char* b) {
  if (strcmp(a, b) == 0) {
    return true;
  }
  char ra[PATH_MAX];
  char rb[PATH_MAX];
  if (realpath(a, ra) == NULL || realpath(b, rb) == NULL) {
    return false;
  }
  return strcmp(ra, rb) == 0;
}

void printCliUsage(FILE* out) {
  fputs("Usage: al [options] [file ...]\n"
        "\n"
        "Options:\n"
        "  --no-lsp             disable LSP servers\n"
        "  --dev-assets         load assets from CWD ./assets (developer opt-in)\n"
        "  --dump-state=<path>  write the editor state JSON to <path> on exit\n"
        "                       (the space form '--dump-state <path>' is accepted\n"
        "                       only when <path> does not exist or is a previous\n"
        "                       alwide dump -- it refuses to overwrite other files)\n"
        "  --help               print this help and exit\n"
        "  --                   treat every following argument as a file\n",
        out);
}

CliOptions parseCliArgs(int argc, char** argv) {
  CliOptions opts = {
    .disable_lsp = false,
    .dev_assets = false,
    .show_help = false,
    .cli_error = false,
    .error_msg = NULL,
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
    if (!stop_opts && strcmp(argv[i], "--help") == 0) {
      opts.show_help = true;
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
      /* CO-02: a bare --dump-state at the end of argv used to silently no-op;
       * with a value it consumed ANY next arg -- `al --dump-state notes.c`
       * overwrote the user's file with the JSON dump at exit (O_TRUNC). The
       * value form stays (harness contract) but refuses to eat an existing
       * file that is not a previous alwide dump. */
      if (i + 1 >= argc) {
        opts.cli_error = true;
        opts.error_msg = DUMP_VALUE_ERROR;
        return opts;
      }
      const char* value = argv[++i];
      struct stat value_st;
      if (stat(value, &value_st) == 0 && (!S_ISREG(value_st.st_mode) || !looks_like_state_dump(value))) {
        opts.cli_error = true;
        opts.error_msg = "refusing to overwrite existing file with --dump-state (use --dump-state=<path> to force)";
        return opts;
      }
      opts.dump_state_path = value;
      continue;
    }
    if (!stop_opts && strncmp(argv[i], "--dump-state=", 13) == 0) {
      /* CO-02: explicit force form -- overwrites allowed, but never onto a
       * file opened as a buffer in the same run (checked after the loop). */
      const char* value = argv[i] + 13;
      if (value[0] == '\0') {
        opts.cli_error = true;
        opts.error_msg = DUMP_VALUE_ERROR;
        return opts;
      }
      opts.dump_state_path = value;
      continue;
    }
    opts.files[opts.file_count++] = argv[i];
  }

  /* CO-02: S_ISREG guard -- a directory argument is only meaningful as the
   * sole argument (setupWorkspace consumes it as the workspace root); in any
   * other position it became a buffer that loadFile rejects (silent empty
   * EXIST buffer). */
  if (opts.file_count > 1) {
    int kept = 0;
    for (int i = 0; i < opts.file_count; i++) {
      if (isDir(opts.files[i])) {
        fprintf(stderr, "al: ignoring directory argument '%s' (expected a regular file)\n", opts.files[i]);
        continue;
      }
      opts.files[kept++] = opts.files[i];
    }
    opts.file_count = kept;
  }

  /* CO-02: dedup file arguments -- `al a.c a.c` opened two independent buffers
   * for the same file. Key: realpath when resolvable (catches a.c ./a.c),
   * else the literal argument. First occurrence wins. */
  int kept = 0;
  for (int i = 0; i < opts.file_count; i++) {
    bool duplicate = false;
    for (int j = 0; j < kept; j++) {
      if (samePath(opts.files[i], opts.files[j])) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      opts.files[kept++] = opts.files[i];
    }
  }
  opts.file_count = kept;

  /* CO-02: never dump state onto a file opened as a buffer in the same run. */
  if (opts.dump_state_path != NULL) {
    for (int i = 0; i < opts.file_count; i++) {
      if (samePath(opts.dump_state_path, opts.files[i])) {
        opts.cli_error = true;
        opts.error_msg = "refusing to dump state onto a file opened as a buffer";
        return opts;
      }
    }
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
  /* CO-17: trust the real cwd over a stale/spoofed $PWD -- $PWD is used only
   * when getcwd fails and it validates as an actual directory (keeps the
   * explorer consistent with the realpath-keyed workspace settings). */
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