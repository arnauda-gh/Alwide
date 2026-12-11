// TS-15 discriminator (C-probe level — the drift precondition is not reachable
// through ordinary input on current code, so no honest e2e gate exists).
//
// getLineString (src/advanced/intelligence/search.c:86-113) sized its buffer
// from the SUM OF CACHED byte_count values but WROTE per-char sizeChar_U8
// sizes. The two agree while the caches are accurate; if a byte_count ever
// UNDER-counts (the DM-10 drift class the catalog flags as SUSPECT), the
// allocation is too small and the write loop overflows the heap buffer —
// a latent heap overflow one cache-maintenance bug away from being live.
//
// Fix: size the buffer from the ACTUAL Σ sizeChar_U8 over the line (two-pass),
// removing the cache dependency for the allocation.
//
// The probe SIMULATES the drift precondition: a one-line file "ca\xc3\xa9"
// (actual UTF-8 size 5) whose LineNode/FileNode byte_count caches claim 4.
// ilj_findNext then searches for "caf":
//   pre-fix : malloc(4+1) = 5 bytes, the write loop stores 5 bytes + NUL
//             (offsets 0..5) -> ASAN heap-buffer-overflow, abort -> FAIL.
//   post-fix: two-pass sizing computes 5 -> malloc(6), clean write, the match
//             is found at row 1 cols 0..3 -> PASS.
//
// Build/run: make test_ts15 && ./test_ts15   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "advanced/intelligence/search.h"
#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "data-management/utf_8_extractor.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as src/test_ts19_lang_id.c / src/test_line.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {
  // Line content: 'c' 'a' 'f' é -> actual UTF-8 footprint 1+1+1+2 = 5 bytes.
  Char_U8 chs[4];
  chs[0] = readChar_U8FromCharArray("c");
  chs[1] = readChar_U8FromCharArray("a");
  chs[2] = readChar_U8FromCharArray("f");
  chs[3] = readChar_U8FromCharArray("\xc3\xa9"); // é, 2 bytes

  // DRIFT SIMULATION: the caches under-count by one byte (actual 5, cached 4).
  LineNode ln;
  ln.fixed = false;
  ln.next = NULL;
  ln.prev = NULL;
  ln.ch = chs;
  ln.element_number = 4;
  ln.byte_count = 4; // drifted (should be 5)

  FileNode fn;
  fn.next = NULL;
  fn.prev = NULL;
  fn.lines = &ln;
  fn.current_max_element_number = 1;
  fn.element_number = 1;
  fn.lines_byte_count[0] = 4; // drifted as well
  fn.byte_count = 4;
  fn.absolute_byte_offset = 0;

  Cursor cur;
  cur.file_id.relative_row = 1;
  cur.file_id.absolute_row = 1;
  cur.file_id.file = &fn;
  cur.line_id.relative_column = 0;
  cur.line_id.absolute_column = 0;
  cur.line_id.line = &ln;

  Cursor sel; // selection disabled (ilj_findNext does not use it)
  memset(&sel, 0, sizeof(sel));
  sel.file_id.absolute_row = -1;

  FileContainer fc;
  memset(&fc, 0, sizeof(fc));
  fc.cursor = cur;
  fc.select_cursor = sel;

  Cursor start, end;
  bool found = ilj_findNext(&fc, "caf", true, false, &start, &end);

  if (!found) {
    printf("FAIL: ilj_findNext did not find the 'caf' match\n");
    return 1;
  }
  if (cursor_row(start) != 1 || cursor_col(start) != 0 || cursor_col(end) != 3) {
    printf("FAIL: match span wrong: (%d,%d)..(%d,%d), expected (1,0)..(1,3)\n", cursor_row(start), cursor_col(start),
           cursor_row(end), cursor_col(end));
    return 1;
  }

  printf("PASS: search over an under-counted byte_count cache stayed in bounds "
         "and found the match at (1,0)..(1,3)\n");
  return 0;
}