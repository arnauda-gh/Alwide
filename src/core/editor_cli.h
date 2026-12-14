#ifndef ALWIDE_EDITOR_CLI_H
#define ALWIDE_EDITOR_CLI_H
#include <stdbool.h>
#include <stdio.h>

typedef struct {
  bool disable_lsp;
  bool dev_assets; /* Explicit opt-in to load assets from CWD ./assets. */
  bool show_help;  /* --help given; print usage and exit 0. */
  bool cli_error;  /* Invalid usage; print error_msg + usage, exit 2. */
  const char* error_msg;
  const char* dump_state_path;
  char** files;
  int file_count;
} CliOptions;

/** Parses CLI flags (--no-lsp, --dev-assets, --dump-state[=<path>], --help, --)
 * And compacts file arguments in place (directory guard + dedup). */
CliOptions cli_parseArgs(int argc, char** argv);

/** Prints the usage summary (stdout for --help, stderr for errors). */
void cli_printUsage(FILE* out);

/** Handle --help / usage errors (exit directly, before terminal setup);
 * Returns only when startup must continue. */
void cli_handleUsage(CliOptions* cli);

#endif // ALWIDE_EDITOR_CLI_H
