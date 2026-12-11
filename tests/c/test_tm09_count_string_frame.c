// TM-09 discriminator (C-probe level — countStringFrame is a pure function,
// no ncurses init needed; links the full $(OBJECTS) like
// tests/c/test_dm04_read_bounds.c, hence the main.c stub globals).
//
// countStringFrame (src/terminal/graphics_tools.c) advanced *current_row on
// soft wrap but reset *current_column ONLY on '\n', so consumers using the
// returned column as an X offset (gui_printSignatureHelpPopup in
// src/terminal/windows/pow.c -> printToWindow offset_x for the highlighted
// parameter / suffix) got the TOTAL char count since the last newline instead
// of the last-row column. It also counted CHARS, not display CELLS, so wide
// chars and tabs were under-reported (charPrintSize == 2 / tab_size).
//
// Scenarios:
//   1) 11*'A' + "XY" at width 10 wraps once:
//        pre-fix : rows=1, column=13 (total chars)   -> FAIL
//        post-fix: rows=1, column=3  (last-row cells: the 11th 'A' + "XY")
//   2) "\tA" with tab_size=2 (locale-independent cells check):
//        pre-fix : column=2 (chars)                  -> FAIL
//        post-fix: column=3 (2-cell tab + 1)
//   3) "AB\nCD": '\n' reset still works (regression guard, passes both).
//   4) "a中b" (wcwidth 2) and "中中中" at width 3 (wide-char wraps):
//        pre-fix : column=3 / column=3 (chars)       -> FAIL
//        post-fix: column=4 / column=2 (cells)
//        Skipped when no UTF-8 locale is available in the test environment.
//
// Build/run: make test_tm09 && ./build/test_tm09  (exit 0 = PASS)

#include <locale.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "data-management/utf_8_extractor.h"
#include "io-management/workspace_settings.h"
#include "terminal/graphics_tools.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_dm04_read_bounds.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

static int failures = 0;

static void check(bool cond, const char* what) {
  if (!cond) {
    printf("FAIL: %s\n", what);
    failures++;
  }
  else {
    printf("ok: %s\n", what);
  }
}

int main(void) {
  // Line-buffer stdout: LeakSanitizer's _exit() on leak reports runs BEFORE
  // glibc's stdio flush, so buffered printf output would be lost on FAIL.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // 1) Soft wrap: *current_column must be the LAST-ROW column, not the total
  //    char count since the last newline.
  {
    char s[] = "AAAAAAAAAAAXY"; // 11 'A' + "XY" = 13 chars, wraps once at width 10
    int rows = 0;
    int col = 0;
    int width = 10;
    countStringFrame(s, (int)strlen(s), &rows, &col, &width, 4);
    check(rows == 1, "wrap: rows == 1");
    check(col == 3, "wrap: column == 3 (cells on last row, pre-fix gives 13)");
    check(width == 10, "wrap: max width reported == 10");
  }

  // 2) Tabs count as tab_size CELLS, not 1 char (locale-independent).
  {
    char s[] = "\tA";
    int rows = 0;
    int col = 0;
    int width = 20;
    countStringFrame(s, (int)strlen(s), &rows, &col, &width, 2);
    check(rows == 0, "tab: rows == 0");
    check(col == 3, "tab: column == 3 (2-cell tab + 'A', pre-fix gives 2)");
  }

  // 3) Explicit newline still resets the column (regression guard).
  {
    char s[] = "AB\nCD";
    int rows = 0;
    int col = 0;
    int width = 10;
    countStringFrame(s, (int)strlen(s), &rows, &col, &width, 4);
    check(rows == 1, "newline: rows == 1");
    check(col == 2, "newline: column == 2");
  }

  // 4) Wide chars count as display cells; wide-char wraps reset the column.
  //    Requires a UTF-8 locale for mbtowc/wcwidth (production sets one in
  //    setup.c; the probe sets its own). Skip gracefully when absent.
  {
    const char* candidates[] = {"", "C.UTF-8", "C.utf8", "en_US.utf8", "en_US.UTF-8"};
    bool utf8_locale = false;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
      if (setlocale(LC_ALL, candidates[i]) != NULL) {
        wchar_t wc;
        mbtowc(&wc, "\xe4\xb8\xad", 3); // U+4E2D
        if (wcwidth(wc) == 2) {
          utf8_locale = true;
          break;
        }
      }
    }
    if (!utf8_locale) {
      printf("SKIP: wide-char cases (no UTF-8 locale with wcwidth == 2)\n");
    }
    else {
      {
        char s[] = "a\xe4\xb8\xad" "b"; // a + U+4E2D + b
        int rows = 0;
        int col = 0;
        int width = 0; // NULL-ish: 0 means unlimited in countStringFrame
        countStringFrame(s, (int)strlen(s), &rows, &col, &width, 4);
        check(rows == 0, "wide: rows == 0");
        check(col == 4, "wide: column == 4 cells (pre-fix gives 3 chars)");
      }
      {
        char s[] = "\xe4\xb8\xad\xe4\xb8\xad\xe4\xb8\xad"; // 3x U+4E2D at width 3
        int rows = 0;
        int col = 0;
        int width = 3;
        countStringFrame(s, (int)strlen(s), &rows, &col, &width, 4);
        check(rows == 2, "wide-wrap: rows == 2");
        check(col == 2, "wide-wrap: column == 2 cells (pre-fix gives 3 chars)");
      }
    }
  }

  if (failures > 0) {
    printf("TM-09 PROBE: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-09 PROBE: PASS\n");
  return 0;
}