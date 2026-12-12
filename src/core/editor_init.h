#ifndef ALWIDE_EDITOR_FILE_EXPLORER_H
#define ALWIDE_EDITOR_FILE_EXPLORER_H
#include <stdbool.h>
#include <stdio.h>
#include "editor_context.h"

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
CliOptions parseCliArgs(int argc, char** argv);

/** CO-02: prints the usage summary (stdout for --help, stderr for errors). */
void printCliUsage(FILE* out);

void initDefaultContext(int file_count, EditorContext* ctx);
void setupFileExplorer(EditorContext* ctx);

#endif // ALWIDE_EDITOR_FILE_EXPLORER_H