// CO-11a discriminator (guard probe + code-level proof):
//
// saveWorkspaceSettings wrote NON-ATOMICALLY: fopen(abs, "w") truncated the
// settings file IMMEDIATELY and cJSON_Print ran afterwards -- a print failure
// (or a kill between fopen/fclose) left the file EMPTY, so all tabs/UI/nav
// state were silently lost on the next start. No temp+rename, no O_NOFOLLOW,
// no dir fsync -- unlike the file-save path (io_manager.c writeBufferToTempFile
// + rename). Fix: serialize first; mkstemp (0600, O_EXCL|O_NOFOLLOW by
// construction) in the same private 0700 state dir; write+fsync; rename; fsync
// dir; every failure path unlinks the temp and leaves the previous file intact.
//
// A cJSON_Print failure cannot be injected through the public API, so the
// atomicity property itself is a CODE-LEVEL proof (commit body + fixlog);
// this probe pins the observable guards, including one that DISCRIMINATES the
// failure path:
//   1. save -> load round-trip (files + nav) still exact;
//   2. no .alwide_tmp_* leftovers after a successful save;
//   3. failed save with the target replaced by a directory (rename EISDIR):
//      no crash, no temp leftovers, target still a directory;
//   4. failed save with a MID-WRITE failure (RLIMIT_FSIZE + SIGXFSZ ignored)
//      while the payload CHANGED: the PREVIOUS settings file must stay
//      byte-identical. Pre-fix this FAILS -- fopen("w") truncates the target
//      BEFORE the write fails, destroying the old state (the CO-11a scenario);
//      post-fix the temp write fails, the temp is removed, the target is never
//      opened.
//
// Build/run: make test_co11a && ./build/test_co11a   (exit 0 = PASS)

#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "config/config.h"
#include "config/language_feature.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as test_co12_tab_size.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

static int failures = 0;

#define CHECK(cond, ...)       \
  do {                        \
    if (!(cond)) {            \
      printf("FAIL: ");       \
      printf(__VA_ARGS__);    \
      printf("\n");           \
      failures++;             \
    }                         \
  } while (0)

static int count_temp_leftovers(const char* dir) {
  DIR* d = opendir(dir);
  if (d == NULL) {
    return -1;
  }
  int n = 0;
  struct dirent* e;
  while ((e = readdir(d)) != NULL) {
    if (strncmp(e->d_name, ".alwide_tmp_", 13) == 0) {
      n++;
    }
  }
  closedir(d);
  return n;
}

static long file_size(const char* path) {
  struct stat st;
  if (stat(path, &st) != 0) {
    return -1;
  }
  return (long)st.st_size;
}

static long read_file_bytes(const char* path, char* buf, long cap) {
  FILE* f = fopen(path, "rb");
  if (f == NULL) {
    return -1;
  }
  long n = (long)fread(buf, 1, (size_t)cap, f);
  fclose(f);
  return n;
}

int main(void) {
  char tmpl[] = "/tmp/alwide_co11a_XXXXXX";
  char* root = mkdtemp(tmpl);
  if (root == NULL) {
    perror("mkdtemp");
    return 1;
  }
  char state_dir_root[512];
  char work_dir[512];
  snprintf(state_dir_root, sizeof(state_dir_root), "%s/state", root);
  snprintf(work_dir, sizeof(work_dir), "%s/work", root);
  mkdir(state_dir_root, 0700);
  mkdir(work_dir, 0700);
  setenv("XDG_STATE_HOME", state_dir_root, 1);
  setenv("HOME", root, 1);

  char settings_dir[512];
  if (!getAlwideStateDir(settings_dir, sizeof(settings_dir), FOLDER_DIR_SETTINGS_NAME)) {
    printf("FAIL: getAlwideStateDir failed\n");
    return 1;
  }

  // Build a settings payload: 2 files + 2 nav-back entries.
  WorkspaceSettings out;
  memset(&out, 0, sizeof(out));
  out.is_used = true;
  out.file_count = 2;
  out.files = malloc(2 * sizeof(char*));
  out.files[0] = strdup("/proj/a.c");
  out.files[1] = strdup("/proj/b.c");
  out.current_opened_file = 1;
  out.showing_opened_file_window = true;
  out.file_explorer_size = 30;
  out.nav_back_size = 2;
  out.nav_back_items = calloc(2, sizeof(NavigationLocation));
  snprintf(out.nav_back_items[0].file_path, sizeof(out.nav_back_items[0].file_path), "%s", "/proj/a.c");
  out.nav_back_items[0].row = 5;
  snprintf(out.nav_back_items[1].file_path, sizeof(out.nav_back_items[1].file_path), "%s", "/proj/b.c");
  out.nav_back_items[1].row = 7;

  // Case 1: round-trip.
  saveWorkspaceSettings(work_dir, &out);
  WorkspaceSettings in;
  memset(&in, 0, sizeof(in));
  if (!loadWorkspaceSettings(work_dir, &in)) {
    CHECK(0, "loadWorkspaceSettings failed after save (round-trip broken)");
  }
  else {
    CHECK(in.file_count == 2, "round-trip file_count = %d, expected 2", in.file_count);
    CHECK(in.files != NULL && in.file_count == 2 && strcmp(in.files[0], "/proj/a.c") == 0 &&
              strcmp(in.files[1], "/proj/b.c") == 0,
          "round-trip files mismatch");
    CHECK(in.current_opened_file == 1, "round-trip current_opened_file = %d, expected 1", in.current_opened_file);
    CHECK(in.nav_back_size == 2, "round-trip nav_back_size = %d, expected 2", in.nav_back_size);
    if (in.nav_back_size == 2) {
      CHECK(in.nav_back_items[0].row == 5 && in.nav_back_items[1].row == 7, "round-trip nav rows mismatch");
    }
    destroyWorkspaceSettings(&in);
  }

  // Case 2: no temp leftovers after the successful save.
  CHECK(count_temp_leftovers(settings_dir) == 0, "temp leftovers after successful save: %d",
        count_temp_leftovers(settings_dir));

  // Target path for the failure cases: <settings_dir>/<hash(realpath(work_dir))>.
  char real_work[512];
  char target[600];
  if (realpath(work_dir, real_work) == NULL) {
    printf("FAIL: realpath(work_dir)\n");
    return 1;
  }
  snprintf(target, sizeof(target), "%s/%llu", settings_dir, hashFileName(real_work));

  // Case 3: failed save -- target replaced by a directory (rename hits EISDIR).
  unlink(target);
  mkdir(target, 0700);
  saveWorkspaceSettings(work_dir, &out); // must fail safely
  struct stat st;
  CHECK(stat(target, &st) == 0 && S_ISDIR(st.st_mode), "target directory must survive the failed save");
  CHECK(count_temp_leftovers(settings_dir) == 0, "temp leftovers after dir-target save: %d",
        count_temp_leftovers(settings_dir));
  rmdir(target);

  // Case 4: failed save leaves the PREVIOUS file byte-identical.
  // Recreate the target (case 3 removed it), record its bytes, then force a
  // MID-WRITE failure: RLIMIT_FSIZE (64) + SIGXFSZ ignored, payload changed.
  // Pre-fix: fopen("w") truncates the target first, the write then fails ->
  // old state destroyed (the CO-11a scenario) -> FAIL. Post-fix: the temp
  // write fails, the temp is removed, the target is never opened -> PASS.
  saveWorkspaceSettings(work_dir, &out);
  static char old_bytes[8192];
  long old_len = read_file_bytes(target, old_bytes, (long)sizeof(old_bytes));
  CHECK(old_len > 0, "settings target missing/empty before the failure case (size %ld)", old_len);
  signal(SIGXFSZ, SIG_IGN);
  struct rlimit rl_small = {.rlim_cur = 64, .rlim_max = 64};
  setrlimit(RLIMIT_FSIZE, &rl_small);
  out.current_opened_file = 100; // changed payload -> pre-fix writes it partially, post-fix must not
  saveWorkspaceSettings(work_dir, &out);
  struct rlimit rl_unlimited = {.rlim_cur = RLIM_INFINITY, .rlim_max = RLIM_INFINITY};
  setrlimit(RLIMIT_FSIZE, &rl_unlimited);
  static char new_bytes[8192];
  long new_len = read_file_bytes(target, new_bytes, (long)sizeof(new_bytes));
  CHECK(new_len == old_len && (old_len <= 0 || memcmp(old_bytes, new_bytes, (size_t)old_len) == 0),
        "failed mid-write save changed the settings file (%ld -> %ld bytes); "
        "the previous state must survive a failed save",
        old_len, new_len);
  CHECK(count_temp_leftovers(settings_dir) == 0, "temp leftovers after failed save: %d",
        count_temp_leftovers(settings_dir));

  // Best-effort cleanup (LSAN checks the heap, not /tmp; failures ignored).
  unlink(target);
  rmdir(settings_dir);
  // settings_dir parent chain: <state>/alwide
  char alwide_dir[600];
  snprintf(alwide_dir, sizeof(alwide_dir), "%s/alwide", state_dir_root);
  rmdir(alwide_dir);
  rmdir(state_dir_root);
  free(out.files[0]);
  free(out.files[1]);
  free(out.files);
  free(out.nav_back_items);
  rmdir(work_dir);
  rmdir(root);

  if (failures > 0) {
    printf("FAIL: %d case(s)\n", failures);
    return 1;
  }
  printf("PASS: settings save is atomic (round-trip exact; failed saves leave the previous file intact)\n");
  return 0;
}