// DM-15 guard probe (C-probe level — NOT a behavioral discriminator; see
// below for why none can exist on this platform).
//
// insertCharArrayAtCursor (src/data-management/file_management.c) called
// iscntrl(c) with a SIGNED char: for every byte >= 0x80 of a non-ASCII
// paste/undo, c is negative -> non-conforming UB per the C standard (the
// argument must be representable as unsigned char or equal to EOF). The repo
// does it correctly at io_manager.c:136 (and batch-D TS-16 applied the same
// cast for isspace). Fix: iscntrl((unsigned char)c).
//
// WHY NO DISCRIMINATOR: glibc classifies EVERY negative index as non-control
// (verified empirically across all installed locales: C, C.utf8, en_US.utf8,
// en_AG.utf8 -> iscntrl(-128..-1) == 0 for all), so pre-fix and post-fix
// behave IDENTICALLY here — the catalog itself notes "glibc tolerates". The
// probe therefore pins the contract the fixed call must preserve: high-byte
// UTF-8 sequences pasted through insertCharArrayAtCursor decode and insert as
// UTF-8 characters (never dropped as 'control'), and the control-char paths
// (\n line split, tab expansion) keep working.
//
// Build/run: make test_dm15 && ./build/test_dm15   (exit 0 = PASS)

#include <stdio.h>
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

static int read_line_bytes(FileNode* root, char* buf, int max) {
  // Fresh cursor at (row 1, col 0): the cursor passed to
  // insertCharArrayAtCursor may reference reallocated line nodes afterwards.
  Cursor start = moduloCursorR(root, 1, 0);
  return readNBytesAtPosition(&start, 0, 0, buf, max);
}

int main(void) {
  // Line-buffer stdout (LeakSanitizer's _exit() beats glibc's stdio flush).
  setvbuf(stdout, NULL, _IOLBF, 0);

  LF_Tabulation tab;
  memset(&tab, 0, sizeof(tab)); // use_space = 0 -> tabs insert as '\t'

  // (1) 2-byte UTF-8 paste: "h" + U+00E9 (C3 A9) + "llo" -> 6 bytes back.
  {
    Cursor c = initNewWrittableFile();
    insertCharArrayAtCursor(c, "h\xc3\xa9llo", &tab);
    char buf[32];
    memset(buf, 0, sizeof(buf));
    int n = read_line_bytes(c.file_id.file, buf, (int)sizeof(buf) - 1);
    printf("[DM-15] 'h\\xc3\\xa9llo' round-trip: %d bytes\n", n);
    if (n != 6 || memcmp(buf, "h\xc3\xa9llo", 6) != 0) {
      printf("FAIL: 2-byte UTF-8 paste did not round-trip (got %d bytes)\n", n);
      destroyFullFile(c.file_id.file);
      return 1;
    }
    destroyFullFile(c.file_id.file);
  }

  // (2) mixed-width paste: U+00E9 (2 bytes) + U+20AC (3 bytes) -> 5 bytes.
  {
    Cursor c = initNewWrittableFile();
    insertCharArrayAtCursor(c, "\xc3\xa9\xe2\x82\xac", &tab);
    char buf[32];
    memset(buf, 0, sizeof(buf));
    int n = read_line_bytes(c.file_id.file, buf, (int)sizeof(buf) - 1);
    printf("[DM-15] U+00E9+U+20AC round-trip: %d bytes\n", n);
    if (n != 5 || memcmp(buf, "\xc3\xa9\xe2\x82\xac", 5) != 0) {
      printf("FAIL: mixed-width UTF-8 paste did not round-trip (got %d bytes)\n", n);
      destroyFullFile(c.file_id.file);
      return 1;
    }
    destroyFullFile(c.file_id.file);
  }

  // (3) control-char paths unchanged: '\n' splits lines, '\t' inserts a tab.
  {
    Cursor c = initNewWrittableFile();
    insertCharArrayAtCursor(c, "x\ny\tz", &tab);
    int lines = c.file_id.file->element_number;
    char buf[32];
    memset(buf, 0, sizeof(buf));
    int n = readNBytesAtPosition(&c, 0, 0, buf, (int)sizeof(buf) - 1);
    printf("[DM-15] 'x\\ny\\tz': lines=%d, bytes=%d\n", lines, n);
    if (lines != 2 || n != 5 || memcmp(buf, "x\ny\tz", 5) != 0) {
      printf("FAIL: control-char paste paths regressed (lines=%d n=%d)\n", lines, n);
      destroyFullFile(c.file_id.file);
      return 1;
    }
    destroyFullFile(c.file_id.file);
  }

  printf("PASS: insertCharArrayAtCursor handles high-byte UTF-8 and control "
         "chars per contract (UB cast fix preserves behavior)\n");
  return 0;
}