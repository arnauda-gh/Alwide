// DM-12 discriminator (C-probe level). saveCurrentStateControl persisted an
// UNINITIALIZED st_mtime whenever stat() failed (file deleted/unreadable
// race, or never-saved path): the state file's integrity guard became garbage,
// weakening the persistent-undo restore gate (DM-05 class).
//
// Scenario: call saveCurrentStateControl for a path that cannot be stat-ed.
//   pre-fix : returns true and CREATES the state file with a garbage mtime line
//   post-fix: returns false and writes NOTHING (stat is checked before the
//             state file is opened/truncated)
// Plus a positive control: a stat-able file still saves successfully with the
// file's real mtime as the first line (guards against over-blocking).
//
// Build/run: make test_dm12 && ./build/test_dm12   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/state_control.h"
#include "io-management/workspace_settings.h"
#include "utils/tools.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_dm04_read_bounds.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  // Isolate the state dir under a private temp dir.
  char tmpl[] = "/tmp/dm12_state_XXXXXX";
  char* state_root = mkdtemp(tmpl);
  if (state_root == NULL) {
    printf("FAIL: cannot create temp state root\n");
    return 1;
  }
  setenv("XDG_STATE_HOME", state_root, 1);

  History root;
  initHistory(&root);

  // (1) Negative control: unstatable source file.
  const char* missing = "/definitely/not/here/dm12_missing_file";
  bool ok = saveCurrentStateControl(root, &root, (char*)missing);
  printf("[DM-12] saveCurrentStateControl(unstatable) returned %s\n", ok ? "true" : "false");

  char state_dir[PATH_MAX];
  if (!getAlwideStateDir(state_dir, sizeof(state_dir), "state_control")) {
    printf("FAIL: cannot resolve state dir\n");
    return 1;
  }
  char state_file[PATH_MAX];
  snprintf(state_file, sizeof(state_file), "%s/%llu", state_dir, hashFileName((char*)missing));
  bool created = (access(state_file, F_OK) == 0);
  printf("[DM-12] state file created for unstatable source: %s\n", created ? "YES (garbage-mtime artifact)" : "no");

  if (ok || created) {
    printf("FAIL: state save must be skipped (and write nothing) when stat() fails; "
           "got return=%s created=%s\n",
           ok ? "true" : "false", created ? "true" : "false");
    unlink(state_file);
    return 1;
  }

  // (2) Positive control: stat-able file saves with its real mtime.
  char real_tmpl[] = "/tmp/dm12_real_XXXXXX";
  int real_fd = mkstemp(real_tmpl);
  if (real_fd < 0) {
    printf("FAIL: cannot create temp source file\n");
    return 1;
  }
  close(real_fd);

  ok = saveCurrentStateControl(root, &root, real_tmpl);
  struct stat st;
  stat(real_tmpl, &st);
  snprintf(state_file, sizeof(state_file), "%s/%llu", state_dir, hashFileName(real_tmpl));
  bool real_created = (access(state_file, F_OK) == 0);
  printf("[DM-12] saveCurrentStateControl(stat-able) returned %s, state file created: %s\n", ok ? "true" : "false",
         real_created ? "yes" : "no");

  bool mtime_ok = false;
  if (real_created) {
    FILE* f = fopen(state_file, "r");
    if (f != NULL) {
      long saved_mtime = 0;
      if (fscanf(f, "%ld", &saved_mtime) == 1) {
        mtime_ok = (saved_mtime == (long)st.st_mtime);
      }
      fclose(f);
    }
  }

  if (!ok || !real_created || !mtime_ok) {
    printf("FAIL: positive control regressed (return=%s created=%s mtime_ok=%s)\n", ok ? "true" : "false",
           real_created ? "true" : "false", mtime_ok ? "true" : "false");
    unlink(state_file);
    unlink(real_tmpl);
    return 1;
  }

  unlink(state_file);
  unlink(real_tmpl);
  printf("PASS: saveCurrentStateControl refuses unstatable sources (writes nothing) and saves stat-able ones\n");
  return 0;
}