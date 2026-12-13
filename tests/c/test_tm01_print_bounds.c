// TM-01 discriminator (C-probe level — printToWindow called directly on a
// real ncurses window, initialized headlessly via newterm() over empty files,
// the same trick the scratch mechanism experiments used).
//
// printToWindow (src/terminal/graphics_tools.c) mapped the max_line_number==0
// sentinel to INT_MAX and never checked wmove's return: when the soft-wrap
// rows passed the window bottom, wmove failed SILENTLY, the cursor stayed
// stuck, and the loop kept writing the (server-controlled) string at the
// stuck cursor until the string ended — an unbounded render pass.
//
// MECHANISM EVIDENCE (this machine, ncurses 6.6, ASAN): the stuck-cursor
// writes do NOT overflow the window buffer — ncurses clips the cursor at the
// bottom-right corner of a non-scrolling window (post-call getyx = (14,59)
// for a 15x60 window fed 3000 chars; every one of the 900 cells in bounds,
// ASAN clean, the remaining chars overwrite the corner cell). The catalog's
// heap-overflow extent is therefore NOT reproducible here; the defect that
// remains is the unbounded loop + silent wmove failure + corner-content
// corruption, and the fix (true remaining-row count from callers, abort on
// the first failed wmove, max <= 0 prints nothing) is hardening + render
// correctness. This probe asserts the FIXED semantics; pre-fix it fails
// cases A, B and D:
//
//   A) max_line_number == 0 must print NOTHING (old sentinel: INT_MAX ->
//      "HELLO" landed in row 0).            pre-fix FAIL / post-fix PASS
//   B) max_line_number == 0 on a 3000-char single line (the exact TM-01
//      spill shape): NOTHING printed.      pre-fix: all 15 rows filled +
//      corner overwritten -> FAIL / post-fix PASS
//   C) max_line_number == 5 on the same 3000-char line: rows 0-4 filled,
//      rows 5-14 empty — the true-count clip (passes both ways; guards the
//      fixed call sites' contract).
//   D) offset_y past the bottom (20 in a 15-row window): the initial wmove
//      fails -> abort before any write, window untouched (pre-fix: silent
//      failure, "ABC" written at the stale (0,0) cursor).
//      pre-fix FAIL / post-fix PASS
//
// Build/run: make test_tm01 && ./build/test_tm01  (exit 0 = PASS)

#include <ncurses.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

// Non-blank char count in row r of w (-1 if the move failed, i.e. the row is
// past the bottom). Content-based: a blank ncurses line reads back as spaces,
// so "empty" must mean "no visible chars", not "n == 0".
static int row_nonblank(WINDOW* w, int r, char* buf, size_t buf_size) {
  memset(buf, 0, buf_size);
  if (wmove(w, r, 0) == ERR) {
    return -1;
  }
  int n = winnstr(w, buf, (int)buf_size - 1);
  int nonblank = 0;
  for (int i = 0; i < n; i++) {
    if (buf[i] != ' ' && buf[i] != '\0') {
      nonblank++;
    }
  }
  return nonblank;
}

int main(void) {
  // Line-buffer stdout: LeakSanitizer's _exit() on leak reports runs BEFORE
  // glibc's stdio flush, so buffered printf output would be lost on FAIL.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // Headless ncurses: newterm() over two empty files (no tty needed).
  char out_path[] = "/tmp/alwide_tm01_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm01_probe_in_XXXXXX";
  int out_fd = mkstemp(out_path);
  int in_fd = mkstemp(in_path);
  if (out_fd < 0 || in_fd < 0) {
    printf("SKIP: cannot create temp files for newterm\n");
    return 0;
  }
  close(out_fd);
  close(in_fd);
  FILE* of = fopen(out_path, "w");
  FILE* inf = fopen(in_path, "r");
  if (of == NULL || inf == NULL) {
    printf("SKIP: cannot open temp files for newterm\n");
    return 0;
  }
  if (getenv("TERM") == NULL) {
    setenv("TERM", "xterm-256color", 1);
  }
  SCREEN* sp = newterm(getenv("TERM"), of, inf);
  if (sp == NULL) {
    printf("SKIP: newterm failed (no usable terminfo for %s)\n", getenv("TERM"));
    return 0;
  }
  set_term(sp);

  WINDOW* w = newwin(15, 60, 1, 1);
  if (w == NULL) {
    printf("SKIP: newwin failed\n");
    endwin();
    return 0;
  }

  char buf[512];

  // A) max_line_number == 0: no rows available -> print NOTHING.
  printToWindow(w, "HELLO", -1, 0, 0, 60, 0, 4);
  {
    int nonblank = row_nonblank(w, 0, buf, sizeof(buf));
    check(nonblank == 0, "A: max=0 prints nothing (row 0 has no visible chars)");
  }
  werase(w);
  wmove(w, 0, 0);

  // B) max_line_number == 0 on a 3000-char single line (the exact TM-01
  //    spill shape): nothing fits -> NOTHING printed.
  {
    int len = 3000;
    char* big = malloc(len + 1);
    memset(big, 'x', len);
    big[len] = '\0';
    printToWindow(w, big, -1, 0, 0, 60, 0, 4);
    bool all_empty = true;
    for (int r = 0; r < 15; r++) {
      int nonblank = row_nonblank(w, r, buf, sizeof(buf));
      if (nonblank != 0) {
        all_empty = false;
      }
    }
    check(all_empty, "B: max=0 on a 3000-char line prints nothing (pre-fix: all rows filled)");
    free(big);
  }
  werase(w);
  wmove(w, 0, 0);

  // C) max_line_number == 5 on a 3000-char single line at width 60:
  //    exactly rows 0-4 are filled; rows 5-14 stay empty.
  {
    int len = 3000;
    char* big = malloc(len + 1);
    memset(big, 'x', len);
    big[len] = '\0';
    printToWindow(w, big, -1, 0, 0, 60, 5, 4);
    bool rows_0_4_full = true;
    for (int r = 0; r < 5; r++) {
      int nonblank = row_nonblank(w, r, buf, sizeof(buf));
      if (nonblank != 60) {
        rows_0_4_full = false;
      }
    }
    check(rows_0_4_full, "C: rows 0-4 filled with 60 chars each");
    bool rows_5_14_empty = true;
    for (int r = 5; r < 15; r++) {
      int nonblank = row_nonblank(w, r, buf, sizeof(buf));
      if (nonblank != 0) {
        rows_5_14_empty = false;
      }
    }
    check(rows_5_14_empty, "C: rows 5-14 empty (true-count clip)");
    free(big);
  }
  werase(w);
  wmove(w, 0, 0);

  // D) offset_y past the window bottom: the initial wmove fails -> abort
  //    before any write (pre-fix: silent failure, "ABC" at the stale cursor).
  printToWindow(w, "ABC", -1, 0, 20, 60, 5, 4);
  {
    int nonblank = row_nonblank(w, 0, buf, sizeof(buf));
    check(nonblank == 0, "D: offset_y past bottom prints nothing");
  }

  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-01 PROBE: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-01 PROBE: PASS\n");
  return 0;
}