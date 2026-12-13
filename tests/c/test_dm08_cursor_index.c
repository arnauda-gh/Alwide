// DM-08 discriminator (C-probe level — getCursorForIndex is DORMANT: its only
// caller readNu8CharAtIndex has no callers, so no user-reachable gate exists).
//
// getCursorForIndex (src/data-management/file_structure.c) built 0-based rows
// (abs_row = 0, relative_row = i) while the whole codebase is 1-based
// (getLineForFileIdentifier resolves lines + relative_row - 1;
// tryToReachAbsPosition clamps row <= 0 to 1). It also stopped ONE LINE / ONE
// FILE NODE short at exact boundaries ('<' instead of '<='), so an index that
// lands on a line/node boundary resolved to the PREVIOUS line's last column.
//
// Scenario A: 3-line file 'ab\ncd\nef'. For known cursors P, round-trip
//   idx = getIndexForCursor(P); P2 = getCursorForIndex(base, idx)
// and require P2 == P (cursor_eq) plus the exact 1-based row — including the
// boundary indices (line starts).
// Scenario B: 250-line file -> two FileNodes (MAX_ELEMENT_NODE = 200 lines).
// Round-trip cursors around the node boundary (rows 200/201/202) to exercise
// the file-node jump.
//   pre-fix : rows off by one + boundary indices land on the previous line
//             -> cursor_eq fails -> FAIL
//   post-fix: 1-based rows + '<=' boundaries -> round-trip exact -> PASS
//
// Build/run: make test_dm08 && ./build/test_dm08   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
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

static void insert_newline(Cursor* c) { *c = insertNewLineInLineC(*c); }

static bool round_trip(Cursor base, int row, int col) {
  Cursor target = tryToReachAbsPosition(base, row, col);
  unsigned int idx = getIndexForCursor(target);
  Cursor back = getCursorForIndex(base, idx);

  printf("[DM-08] row %d col %d: index %u -> row %d col %d\n", row, col, idx, cursor_row(back),
         cursor_col(back));

  if (cursor_row(back) != row || cursor_col(back) != col || !cursor_eq(back, target)) {
    printf("FAIL: getCursorForIndex(%u) returned row %d col %d, expected row %d col %d\n", idx,
           cursor_row(back), cursor_col(back), row, col);
    return false;
  }
  return true;
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  // --- Scenario A: 'ab\ncd\nef' (3 lines, one FileNode) ---
  Cursor base = initNewWrittableFile();
  insert_single_byte(&base, 'a');
  insert_single_byte(&base, 'b');
  insert_newline(&base);
  insert_single_byte(&base, 'c');
  insert_single_byte(&base, 'd');
  insert_newline(&base);
  insert_single_byte(&base, 'e');
  insert_single_byte(&base, 'f');

  struct {
    int row;
    int col;
  } positions[] = {
    {1, 0}, {1, 1}, {1, 2}, {2, 0}, {2, 1}, {2, 2}, {3, 0}, {3, 1}, {3, 2},
  };

  bool ok = true;
  for (size_t i = 0; i < sizeof(positions) / sizeof(positions[0]); i++) {
    ok = round_trip(base, positions[i].row, positions[i].col) && ok;
  }
  destroyFullFile(base.file_id.file);

  // --- Scenario B: 250 empty lines -> two FileNodes (MAX_ELEMENT_NODE=200) ---
  Cursor big = initNewWrittableFile();
  for (int i = 0; i < 249; i++) {
    insert_newline(&big);
  }
  // Rows around the node boundary: 200 = last line of node 1, 201 = first
  // line of node 2 (index == node 2's absolute_byte_offset exactly).
  int big_rows[] = {199, 200, 201, 202, 250};
  for (size_t i = 0; i < sizeof(big_rows) / sizeof(big_rows[0]); i++) {
    ok = round_trip(big, big_rows[i], 0) && ok;
  }
  destroyFullFile(big.file_id.file);

  if (!ok) {
    return 1;
  }
  printf("PASS: getCursorForIndex round-trips getIndexForCursor with the 1-based row convention\n");
  return 0;
}