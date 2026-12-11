// DM-04 discriminator (C-probe level — the overflow needs a tree-sitter node
// whose byte range ends MID-CHARACTER, a precondition produced by invalid-UTF-8
// desync (DM-06/07, cluster C2) and not reachable through ordinary input, so
// no honest e2e gate exists; the probe builds the precondition directly, the
// same way analysis/repro/c/repro_dm04.c did before this probe was committed).
//
// readNBytesCharAtCursor (src/data-management/file_structure.c) checked its
// length bound PER CHARACTER (outer `while (buff_length < length)`) but the
// multibyte branch wrote up to 4 bytes per iteration WITHOUT re-checking:
// entering the inner loop with buff_length == length-1 on a 4-byte character
// writes dest[length-1 .. length+2] — 2-3 bytes past the callers' exact-size
// buffers (VLAs content[content_length+1] in tree_query.c, malloc(content_length
// + 1) in tree_manager.c getNodeContent/fillWithNodeContent).
//
// Scenario (mirrors fillWithNodeContent: node spans bytes [0,5) of an
// 'ABCD' + U+1F680 buffer — 5 = mid-emoji):
//   content = malloc(6); readNBytesAtPosition(..., content, 5)
//     pre-fix : writes content[4..7] -> ASAN heap-buffer-overflow WRITE -> abort
//     post-fix: the 4-byte char does not fit in the remaining 1 byte -> the
//               read stops cleanly at 4 bytes ('ABCD'), cursor stays on the
//               char -> PASS
//   plus: a full-length read (5 -> 8 bytes available) still returns all 8
//   bytes including the emoji, and the VLA caller pattern is bounds-safe too.
//
// Build/run: make test_dm04 && ./build/test_dm04   (exit 0 = PASS)

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "data-management/utf_8_extractor.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_ts15_search_buffer.c.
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
  // Line-buffer stdout: LeakSanitizer's _exit() on leak reports runs BEFORE
  // glibc's stdio flush, so buffered printf output would be lost on FAIL.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // Buffer: 'A' 'B' 'C' 'D' + U+1F680 (F0 9F 9A 80) = 8 bytes, one line.
  Cursor c = initNewWrittableFile();
  for (char ascii = 'A'; ascii <= 'D'; ascii++) {
    insert_single_byte(&c, ascii);
  }
  Char_U8 emoji = {{(char)0xF0, (char)0x9F, (char)0x9A, (char)0x80}};
  c = insertCharInLineC(c, emoji);
  // Content-level check (file->byte_count also counts the initial empty-line
  // placeholder byte, so assert on the LINE, which holds exactly the 8 chars).
  if (c.file_id.file->lines->element_number != 5 || c.file_id.file->lines->byte_count != 8) {
    printf("FAIL: setup line elements=%d bytes=%d, expected 5/8\n", c.file_id.file->lines->element_number,
           c.file_id.file->lines->byte_count);
    destroyFullFile(c.file_id.file);
    return 1;
  }

  // (1) tree_manager.c getNodeContent pattern: exact-size heap buffer, node
  // range ends mid-character (5 bytes -> 'ABCD' + 1 byte of the emoji).
  unsigned int content_length = 5;
  char* content = malloc(content_length + 1);
  assert(content != NULL);
  memset(content, 0xAA, content_length + 1);
  content[content_length] = '\0';

  Cursor start = tryToReachAbsPosition(c, 1, 0);
  int n = readNBytesAtPosition(&start, 0, 0, content, (int)content_length);
  printf("[DM-04] heap caller (malloc(%u), to_read=%u): returned %d, content '%s'\n", content_length + 1,
         content_length, n, content);
  if (n != 4 || memcmp(content, "ABCD", 4) != 0) {
    printf("FAIL: expected a clean 4-byte read stopping BEFORE the split "
           "multibyte char (got %d)\n", n);
    free(content);
    destroyFullFile(c.file_id.file);
    return 1;
  }
  // The cursor must NOT have advanced into the character that did not fit.
  if (cursor_col(start) != 4) {
    printf("FAIL: cursor col=%d after short read, expected 4 (char start)\n", cursor_col(start));
    free(content);
    destroyFullFile(c.file_id.file);
    return 1;
  }
  free(content);

  // (2) tree_query.c VLA caller pattern: same bounds contract on the stack.
  char vlav[6];
  memset(vlav, 0xAA, sizeof(vlav));
  Cursor start2 = tryToReachAbsPosition(c, 1, 0);
  int n2 = readNBytesAtPosition(&start2, 0, 0, vlav, 5);
  printf("[DM-04] VLA caller (char[6], to_read=5): returned %d\n", n2);
  if (n2 != 4 || memcmp(vlav, "ABCD", 4) != 0) {
    printf("FAIL: VLA caller expected 4 bytes, got %d\n", n2);
    destroyFullFile(c.file_id.file);
    return 1;
  }

  // (3) No regression: a read that FITS the whole emoji still returns all 8
  // bytes (the bound only ever refuses to SPLIT a character).
  char full[9];
  memset(full, 0, sizeof(full));
  Cursor start3 = tryToReachAbsPosition(c, 1, 0);
  int n3 = readNBytesAtPosition(&start3, 0, 0, full, 8);
  printf("[DM-04] full read (to_read=8): returned %d\n", n3);
  if (n3 != 8 || memcmp(full, "ABCD\xF0\x9F\x9A\x80", 8) != 0) {
    printf("FAIL: full read expected 8 bytes incl. the emoji, got %d\n", n3);
    destroyFullFile(c.file_id.file);
    return 1;
  }

  destroyFullFile(c.file_id.file);
  printf("PASS: readNBytesCharAtCursor never writes past the caller's "
         "exact-size buffer on mid-character node ranges\n");
  return 0;
}