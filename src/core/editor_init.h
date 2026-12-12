#ifndef ALWIDE_EDITOR_FILE_EXPLORER_H
#define ALWIDE_EDITOR_FILE_EXPLORER_H
#include <stdbool.h>
#include "editor_context.h"

typedef struct {
  bool disable_lsp;
  bool dev_assets; /* CO-05: explicit opt-in to load assets from CWD ./assets. */
  const char* dump_state_path;
  char** files;
  int file_count;
} CliOptions;

/**
 * Parses CLI flags (--no-lsp, --dev-assets, --dump-state, --) and compacts
 * file arguments in place.
 */
CliOptions parseCliArgs(int argc, char** argv);

void initDefaultContext(int file_count, EditorContext* ctx);
void setupFileExplorer(EditorContext* ctx);

#endif // ALWIDE_EDITOR_FILE_EXPLORER_H
