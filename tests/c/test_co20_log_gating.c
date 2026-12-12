// CO-20 discriminator (C-probe level — the hardening is a logging-posture
// change, not a crash, so the gate/cap contracts are probed directly).
//
// Debug builds redirect stderr to $XDG_STATE_HOME/alwide/alwide.log
// (setup.c, _SHOW_ERROR), so the unconditional logInput(key) call in the main
// loop wrote EVERY keystroke — secrets included — to disk, and notifyUser
// lines grew the log without bound per session (CO-20, DESIGN-CHOICE:
// harden, don't remove the debug workflow).
//
// Hardened contract probed here:
//   A. logInput is OFF unless ALWIDE_LOG_INPUT is set (non-empty); when set,
//      the [INPUT] dump flows as before.
//   B. notifyUser-driven stderr growth is capped (16 MB): beyond the cap the
//      lines are suppressed with a one-shot note; visual popups are
//      unaffected. (Sanitizer reports write fd 2 directly and are NOT routed
//      through notifyUser — the harness's log contract is untouched.)
//
// The probe redirects its OWN stderr (fd 2) into a fresh temp file per case
// (dup2) and inspects the file. Expected strings are LITERALS so this probe
// also compiles against the PRE-fix source and fails there (no gate ->
// [INPUT] present with the env unset; no cap -> the full ~20 MB is logged).
//
// Build/run: make test_co20 && ./build/test_co20   (exit 0 = PASS)
//   pre-fix : A1/A2 + B1/B2 fail -> FAIL
//   post-fix: all cases hold -> PASS

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "io-management/workspace_settings.h"
#include "terminal/key_management.h"
#include "utils/logger.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as test_co12_tab_size.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
struct WorkspaceSettings workspace_settings;

static int failures = 0;

static void check(bool cond, const char* what) {
  if (!cond) {
    printf("FAIL: %s\n", what);
    failures++;
  }
}

// Point fd 2 (stderr) at a FRESH temp file; return its path (caller unlinks).
static char* redirect_stderr(void) {
  char* tmpl = malloc(strlen("/tmp/test_co20_XXXXXX") + 1);
  strcpy(tmpl, "/tmp/test_co20_XXXXXX");
  int fd = mkstemp(tmpl);
  if (fd < 0) {
    printf("FAIL: mkstemp\n");
    exit(1);
  }
  if (dup2(fd, STDERR_FILENO) < 0) {
    printf("FAIL: dup2\n");
    exit(1);
  }
  close(fd);
  return tmpl;
}

static char* read_all(const char* path, size_t* len_out) {
  FILE* f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  char* buf = malloc((size_t)size + 1);
  size_t n = buf ? fread(buf, 1, (size_t)size, f) : 0;
  fclose(f);
  if (buf) buf[n] = '\0';
  if (len_out) *len_out = (size_t)n;
  return buf;
}

int main(void) {
  // --- A1. logInput OFF by default -----------------------------------------
  char* path1 = redirect_stderr();
  unsetenv("ALWIDE_LOG_INPUT");
  // codepoint 27 -> the ": ESCAPE" branch; no keyname() call (KEY_MIN guard),
  // so no ncurses initialization is needed.
  logInput(K_SPECIAL(0, 27));
  fflush(stderr);
  size_t len1 = 0;
  char* txt1 = read_all(path1, &len1);
  check(txt1 == NULL || strstr(txt1, "[INPUT]") == NULL,
        "A: logInput logged with ALWIDE_LOG_INPUT unset (gate missing)");
  free(txt1);
  unlink(path1);
  free(path1);

  // --- A2. logInput ON with the explicit flag ------------------------------
  char* path2 = redirect_stderr();
  setenv("ALWIDE_LOG_INPUT", "1", 1);
  logInput(K_SPECIAL(0, 27));
  fflush(stderr);
  char* txt2 = read_all(path2, NULL);
  check(txt2 != NULL && strstr(txt2, "[INPUT]") != NULL,
        "A: logInput silent with ALWIDE_LOG_INPUT=1 (gate over-blocks)");
  free(txt2);
  unlink(path2);
  free(path2);

  // --- B. notifyUser stderr cap ---------------------------------------------
  char* path3 = redirect_stderr();
  unsetenv("ALWIDE_LOG_INPUT");
  // 20000 x ~1 KB = ~20 MB > the 16 MB cap. active_context is NULL (no
  // popup path); only the stderr lines are counted.
  char big[1024];
  memset(big, 'x', sizeof(big) - 1);
  big[sizeof(big) - 1] = '\0';
  for (int i = 0; i < 20000; i++) {
    notifyUser(NULL, LOG_INFO, "%s", big);
  }
  fflush(stderr);
  struct stat st;
  off_t size = (stat(path3, &st) == 0) ? (off_t)st.st_size : -1;
  check(size >= 0 && size < 17 * 1024 * 1024, "B: notifyUser stderr grew past the cap (cap missing)");
  char* txt3 = read_all(path3, NULL);
  check(txt3 != NULL && strstr(txt3, "cap") != NULL, "B: no one-shot cap note in the log");
  free(txt3);
  unlink(path3);
  free(path3);

  if (failures > 0) {
    printf("FAIL: %d case(s)\n", failures);
    return 1;
  }
  printf("PASS: logInput gated behind ALWIDE_LOG_INPUT; notifyUser stderr capped\n");
  return 0;
}
