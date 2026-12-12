// CO-17 discriminator (C-probe contract pin + guard proof):
//
// isDir() ignored the stat() return and S_ISDIR'd an UNINITIALIZED st_mode on
// failure (UB; a garbage-true result misdirects setupWorkspace), and a NULL
// path -- reachable from setupWorkspace's getenv("PWD") when PWD is unset --
// reached stat(NULL) the same way. Fix: NULL guard + stat return check.
//
// The getcwd-over-$PWD wiring (setupFileExplorer in editor_init.c,
// setupWorkspace in workspace_settings.c) is proven at CODE level (getcwd is
// now the primary source in both; $PWD only as a validated fallback) plus the
// existing LSP-17 e2e (env -u PWD session stays alive) -- the UB read itself
// is non-deterministic pre-fix, so this probe pins the post-fix contract:
//   NULL / nonexistent / empty / non-dir -> false, real dir -> true.
//
// Build/run: make test_co17 && ./build/test_co17   (exit 0 = PASS)

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "config/config.h"
#include "config/language_feature.h"
#include "io-management/workspace_settings.h"
#include "utils/tools.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as test_co12_tab_size.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {
  int failures = 0;

  // NULL path: setupWorkspace used to pass getenv("PWD") (= NULL with PWD
  // unset) straight into isDir -> stat(NULL) on an uninitialized buffer.
  if (isDir(NULL)) {
    printf("FAIL: isDir(NULL) must be false (PWD-unset path)\n");
    failures++;
  }

  // stat() failure paths: must be false (pre-fix: uninitialized st_mode).
  if (isDir("/nonexistent_alwide_co17_xyz")) {
    printf("FAIL: isDir(nonexistent) must be false\n");
    failures++;
  }
  if (isDir("")) {
    printf("FAIL: isDir(\"\") must be false\n");
    failures++;
  }
  // Character device: not a directory.
  if (isDir("/dev/null")) {
    printf("FAIL: isDir(/dev/null) must be false\n");
    failures++;
  }

  // Positive control: a real directory is still true.
  char tmpl[] = "/tmp/alwide_co17_XXXXXX";
  char* dir = mkdtemp(tmpl);
  if (dir == NULL) {
    perror("mkdtemp");
    return 1;
  }
  if (!isDir(dir)) {
    printf("FAIL: isDir(real dir) must be true\n");
    failures++;
  }
  // A regular file inside it is not a directory.
  char file_path[512];
  snprintf(file_path, sizeof(file_path), "%s/f.txt", dir);
  FILE* f = fopen(file_path, "w");
  if (f == NULL) {
    perror("fopen");
    return 1;
  }
  fputs("x", f);
  fclose(f);
  if (isDir(file_path)) {
    printf("FAIL: isDir(regular file) must be false\n");
    failures++;
  }

  unlink(file_path);
  rmdir(dir);

  if (failures > 0) {
    printf("FAIL: %d case(s)\n", failures);
    return 1;
  }
  printf("PASS: isDir guards NULL/stat-failure; real dirs still true\n");
  return 0;
}