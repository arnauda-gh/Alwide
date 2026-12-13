// DM-14 discriminator (C-probe level — the selection range is exactly
// observable here; the e2e equivalent would need a delete + dump-state scrape).
//
// selectLine (src/data-management/file_management.c, Ctrl+D -> act_DeleteLine):
// on the LAST line there is no next line; the clamp branch did
// `tmp = moveLeft(tmp)` with tmp at the line start, which walks onto the
// PREVIOUS line's last column — the selection became
// [prev-line-end, line-end] (spanning the newline boundary) instead of the
// current line.
//
// Scenario: 2-line file 'ab\ncd'.
//   (1) cursor at (2,0) (last line start) + selectLine:
//       pre-fix : cursor ends at (1,2), selection dumps "\ncd" -> FAIL
//       post-fix: cursor stays (2,0), selection dumps "cd" -> PASS
//   (2) non-clamp guard (line 1 of 2): selection [line1-start, line2-start]
//       dumps "ab\n" — unchanged pre/post.
//   (3) single-line file guard: selection is the whole line — unchanged.
//
// Build/run: make test_dm14 && ./build/test_dm14   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_dm04_read_bounds.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

static void insert_single_byte(Cursor* c, char b) {
  Char_U8 ch = {{0, 0, 0, 0}};
  ch.t[0] = b;
  *c = insertCharInLineC(*c, ch);
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  // (1) The DM-14 site: last line of a 2-line file.
  Cursor c = initNewWrittableFile();
  insert_single_byte(&c, 'a');
  insert_single_byte(&c, 'b');
  c = insertNewLineInLineC(c);
  insert_single_byte(&c, 'c');
  insert_single_byte(&c, 'd');

  Cursor cur = tryToReachAbsPosition(c, 2, 0); // last line, start
  Cursor sel = cursor_disable(cur);
  selectLine(&cur, &sel);

  char* dump = dumpSelection(cur, sel);
  printf("[DM-14] last line: cursor=(%d,%d) selection='%s'\n", cursor_row(cur), cursor_col(cur), dump);

  bool fail = false;
  if (cursor_row(cur) != 2 || cursor_col(cur) != 0) {
    printf("FAIL: cursor walked off the last line start to (%d,%d), expected (2,0)\n", cursor_row(cur),
           cursor_col(cur));
    fail = true;
  }
  if (strcmp(dump, "cd") != 0) {
    printf("FAIL: selection dumps '%s', expected 'cd' (newline boundary included pre-fix)\n", dump);
    fail = true;
  }
  free(dump);
  if (fail) {
    destroyFullFile(c.file_id.file);
    return 1;
  }

  // (2) Non-clamp guard: line 1 of the same file.
  Cursor cur2 = tryToReachAbsPosition(c, 1, 0);
  Cursor sel2 = cursor_disable(cur2);
  selectLine(&cur2, &sel2);
  char* dump2 = dumpSelection(cur2, sel2);
  printf("[DM-14] line 1: cursor=(%d,%d) selection='%s'\n", cursor_row(cur2), cursor_col(cur2), dump2);
  bool guard1_ok = (cursor_row(cur2) == 1 && cursor_col(cur2) == 0 && strcmp(dump2, "ab\n") == 0);
  free(dump2);
  if (!guard1_ok) {
    printf("FAIL: non-clamp selectLine regressed\n");
    destroyFullFile(c.file_id.file);
    return 1;
  }
  destroyFullFile(c.file_id.file);

  // (3) Single-line file guard.
  Cursor c3 = initNewWrittableFile();
  insert_single_byte(&c3, 'x');
  insert_single_byte(&c3, 'y');
  Cursor cur3 = tryToReachAbsPosition(c3, 1, 0);
  Cursor sel3 = cursor_disable(cur3);
  selectLine(&cur3, &sel3);
  char* dump3 = dumpSelection(cur3, sel3);
  printf("[DM-14] single line: cursor=(%d,%d) selection='%s'\n", cursor_row(cur3), cursor_col(cur3), dump3);
  bool guard2_ok = (cursor_row(cur3) == 1 && cursor_col(cur3) == 0 && strcmp(dump3, "xy") == 0);
  free(dump3);
  if (!guard2_ok) {
    printf("FAIL: single-line selectLine regressed\n");
    destroyFullFile(c3.file_id.file);
    return 1;
  }
  destroyFullFile(c3.file_id.file);

  printf("PASS: selectLine keeps the clamp-branch cursor at the line start (selection = the current line)\n");
  return 0;
}