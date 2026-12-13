#ifndef ALWIDE_EDITOR_CLI_H
#define ALWIDE_EDITOR_CLI_H
#include <stdbool.h>
#include <stdio.h>

typedef struct {
  bool disable_lsp;
  bool dev_assets; /* CO-05: explicit opt-in to load assets from CWD ./assets. */
  bool show_help;  /* CO-02: --help given; print usage and exit 0. */
  bool cli_error;  /* CO-02: invalid usage; print error_msg + usage, exit 2. */
  const char* error_msg;
  const char* dump_state_path;
  char** files;
  int file_count;
} CliOptions;

/**
 * Parses CLI flags (--no-lsp, --dev-assets, --dump-state[=<path>], --help, --)
 * and compacts file arguments in place (CO-02: directory guard + dedup).
 */
CliOptions cli_parseArgs(int argc, char** argv);

/** CO-02: prints the usage summary (stdout for --help, stderr for errors). */
void cli_printUsage(FILE* out);

/**
 * CO-02: handles --help (usage on stdout, exit(0)) and usage errors (error
 * message + usage on stderr, exit(2)) BEFORE any terminal/config setup —
 * exits the process directly, so main stays free of CLI-specific logic.
 * Returns only when normal startup must continue.
 */
void cli_handleUsage(CliOptions* cli);

#endif // ALWIDE_EDITOR_CLI_H
