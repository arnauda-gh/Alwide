// DM-09 discriminator (C-probe level — deleteLineAtCursor is DORMANT: zero
// callers repo-wide, declaration only).
//
// deleteLineAtCursor (src/data-management/file_management.c) single-line
// branch called destroyFullLine() without updating the FileNode caches
// (lines_byte_count[] / byte_count): cache over-count -> wrong LSP byte
// indices and the checkByteCountIntegrity render-assert class.
//
// Scenario: single-line file with content 'ab'. Record the empty-file cache
// baseline, type 'ab', delete the line at cursor, then require:
//   - byte_count back to the empty-file baseline,
//   - lines_byte_count[0] == 0,
//   - the line is empty, integrity holds, cursor at (1,0).
//   pre-fix : caches keep the 'ab' counts -> FAIL
//   post-fix: caches recomputed -> PASS
// A multi-line guard scenario pins the untouched removeLineInFileC branch.
//
// Build/run: make test_dm09 && ./build/test_dm09   (exit 0 = PASS)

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

  // (1) Single-line branch: the DM-09 site.
  Cursor c = initNewWrittableFile();
  FileNode* file = c.file_id.file;
  int baseline_byte_count = file->byte_count; // empty-file invariant (placeholder slot)
  printf("[DM-09] empty-file baseline byte_count=%d\n", baseline_byte_count);

  insert_single_byte(&c, 'a');
  insert_single_byte(&c, 'b');
  if (file->lines_byte_count[0] != 2 || file->byte_count != baseline_byte_count + 2) {
    printf("FAIL: setup caches wrong (lines_byte_count[0]=%d byte_count=%d)\n", file->lines_byte_count[0],
           file->byte_count);
    destroyFullFile(file);
    return 1;
  }

  c = deleteLineAtCursor(c);

  printf("[DM-09] after deleteLineAtCursor: byte_count=%d lines_byte_count[0]=%d cursor=(%d,%d)\n", file->byte_count,
         file->lines_byte_count[0], cursor_row(c), cursor_col(c));

  if (file->byte_count != baseline_byte_count || file->lines_byte_count[0] != 0) {
    printf("FAIL: stale caches after single-line delete (byte_count=%d expected %d, lines_byte_count[0]=%d expected 0)\n",
           file->byte_count, baseline_byte_count, file->lines_byte_count[0]);
    destroyFullFile(file);
    return 1;
  }
  if (!isEmptyLine(getLineForFileIdentifier(c.file_id)) || !checkByteCountIntegrity(file)) {
    printf("FAIL: line not empty / byte-count integrity broken after single-line delete\n");
    destroyFullFile(file);
    return 1;
  }
  if (cursor_row(c) != 1 || cursor_col(c) != 0) {
    printf("FAIL: cursor not reset to (1,0), got (%d,%d)\n", cursor_row(c), cursor_col(c));
    destroyFullFile(file);
    return 1;
  }
  destroyFullFile(file);

  // (2) Multi-line guard: the removeLineInFileC branch must stay consistent.
  Cursor c2 = initNewWrittableFile();
  FileNode* file2 = c2.file_id.file;
  insert_single_byte(&c2, 'a');
  insert_single_byte(&c2, 'b');
  c2 = insertNewLineInLineC(c2);
  insert_single_byte(&c2, 'c');
  insert_single_byte(&c2, 'd');

  Cursor on_row1 = tryToReachAbsPosition(c2, 1, 0);
  on_row1 = deleteLineAtCursor(on_row1);

  printf("[DM-09] multi-line guard: rows=%d integrity=%s cursor=(%d,%d)\n", sizeFileNode(file2),
         checkByteCountIntegrity(file2) ? "ok" : "BROKEN", cursor_row(on_row1), cursor_col(on_row1));

  if (sizeFileNode(file2) != 1 || !checkByteCountIntegrity(file2)) {
    printf("FAIL: multi-line delete branch regressed\n");
    destroyFullFile(file2);
    return 1;
  }
  destroyFullFile(file2);

  printf("PASS: deleteLineAtCursor keeps lines_byte_count[]/byte_count consistent in both branches\n");
  return 0;
}