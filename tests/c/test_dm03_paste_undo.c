// DM-03 discriminator (C-probe level — the defect lives in tb_handleKey's
// Ctrl+V branch, reached from the search/rename/save-as popups; an e2e gate
// would have to scrape the popup's query text out of the raw PTY stream, so
// the probe drives the exact production entry point tb_handleKey instead).
//
// The Ctrl+V branch of tb_handleKey (src/data-management/file_management.c)
// recorded the paste TWICE in the undo history: once inside
// insertCharArrayAtCursorWithState (saveAction + globalOnStateChange) and
// once more as an identical second saveAction with onEachStateChange == NULL.
// undo() coalesces actions whose timestamps are < TIME_CONSIDER_UNIQUE_UNDO
// (300 ms, state_control.c:40) — the two paste actions share a timestamp, so
// ONE Ctrl+Z applies BOTH reversals: the pasted range is deleted twice and
// the second deletion eats original text after the paste point.
// (optimizeHistory cannot mask this: canMergeInserts requires the actions to
// be horizontally contiguous — two IDENTICAL insert ranges never merge.)
//
// Scenario (mirrors the search-popup usage: tb_handleKey with NULL payload):
//   type 'a'            (t0)
//   sleep 400 ms        (undo window boundary)
//   type "bcde"         (t0+eps, own coalescing window)
//   sleep 400 ms
//   move to col 1, paste "XY"  -> buffer "aXYbcde"
//   ONE Ctrl+Z:
//     pre-fix : undo P2 (delete "XY") + undo P1 (delete cols 1..2 again,
//               eating "bc") -> buffer "ade"   -> FAIL
//     post-fix: single paste action undone      -> buffer "abcde" -> PASS
//
// Build/run: make test_dm03 && ./build/test_dm03   (exit 0 = PASS)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "data-management/utf_8_extractor.h"
#include "io-management/workspace_settings.h"
#include "terminal/key_management.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_ts15_search_buffer.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {
  // Clipboard fallback setup: no wl-paste/xclip on PATH -> getClipboardText
  // reads $XDG_RUNTIME_DIR/alwide/clipboard/last_clip (clipboard_manager.c).
  char runtime_tmpl[] = "/tmp/alwide_dm03_XXXXXX";
  char* runtime = mkdtemp(runtime_tmpl);
  if (runtime == NULL) {
    printf("FAIL: mkdtemp failed\n");
    return 1;
  }
  char alwide_dir[512];
  snprintf(alwide_dir, sizeof(alwide_dir), "%s/alwide", runtime);
  char clip_dir[512];
  snprintf(clip_dir, sizeof(clip_dir), "%s/alwide/clipboard", runtime);
  char empty_dir[512];
  snprintf(empty_dir, sizeof(empty_dir), "%s/empty_bin", runtime);
  if (mkdir(alwide_dir, 0700) != 0 || mkdir(clip_dir, 0700) != 0 || mkdir(empty_dir, 0700) != 0) {
    printf("FAIL: mkdir failed\n");
    return 1;
  }
  char clip_path[600];
  snprintf(clip_path, sizeof(clip_path), "%s/last_clip", clip_dir);
  FILE* f = fopen(clip_path, "wb");
  if (f == NULL) {
    printf("FAIL: cannot create %s\n", clip_path);
    return 1;
  }
  fwrite("XY", 1, 2, f);
  fclose(f);

  setenv("XDG_RUNTIME_DIR", runtime, 1);
  unsetenv("WAYLAND_DISPLAY");
  setenv("PATH", empty_dir, 1);

  LF_LanguageFeature feature;
  memset(&feature, 0, sizeof(feature));
  TextBuffer tb;
  initTextBuffer(&tb, &feature);

  // Type 'a', then wait out the 300 ms undo-coalescing window.
  if (!tb_handleKey(&tb, 'a', NULL)) {
    printf("FAIL: typing 'a' was not handled\n");
    return 1;
  }
  usleep(400 * 1000);

  // Type "bcde" (its own coalescing window, still far from the paste).
  for (const char* p = "bcde"; *p != '\0'; p++) {
    if (!tb_handleKey(&tb, (int)(unsigned char)*p, NULL)) {
      printf("FAIL: typing '%c' was not handled\n", *p);
      return 1;
    }
  }
  usleep(400 * 1000);

  // Move to col 1 (before 'b') and paste "XY" there -> "aXYbcde".
  tb.cursor = tryToReachAbsPosition(tb.cursor, 1, 1);
  if (!tb_handleKey(&tb, K_SPECIAL(K_MOD_CTRL, 'v'), NULL)) {
    printf("FAIL: Ctrl+V was not handled\n");
    return 1;
  }

  // ONE Ctrl+Z must remove exactly the paste.
  if (!tb_handleKey(&tb, K_SPECIAL(K_MOD_CTRL, 'z'), NULL)) {
    printf("FAIL: Ctrl+Z was not handled\n");
    destroyTextBuffer(&tb);
    return 1;
  }

  char buf[64];
  memset(buf, 0, sizeof(buf));
  Cursor start = tryToReachAbsPosition(tb.cursor, 1, 0);
  int n = readNBytesAtPosition(&start, 0, 0, buf, (int)sizeof(buf) - 1);
  printf("[DM-03] buffer after one Ctrl+Z: '%s' (%d bytes, expect 'abcde'/5)\n", buf, n);

  destroyTextBuffer(&tb);

  if (n != 5 || memcmp(buf, "abcde", 5) != 0) {
    printf("FAIL: the coalesced undo applied the paste reversal twice "
           "(original text after the paste point was eaten)\n");
    return 1;
  }

  printf("PASS: one Ctrl+Z undoes the popup paste exactly once\n");
  return 0;
}