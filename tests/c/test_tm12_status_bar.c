// TM-12 discrimination probe (C-probe level — the REAL gui_repaintSBW on a
// headless newterm screen, the pattern of tests/c/test_tm01_print_bounds.c).
//
// TM-12 (analysis/02_bugs.md Rev.6 :568, LOW) claimed three things about the
// status bar (edw.c gui_repaintSBW):
//   (a) countStringFrame with NULL width counts CHARS, wide chars count 1;
//   (b) wmove(sbw, 0, width - str_len) can go negative on narrow terminals ->
//       the status overwrites the left text at the stuck cursor;
//   (c) the left path string is unbounded -> long filenames overwrite the
//       right-aligned status.
//
// VERDICTS (verified against current code, 2026-12-11):
//   (a) STALE — E1's TM-09 fix (graphics_tools.c, commit 143e2e9) made
//       countStringFrame count display CELLS (charPrintSize); with
//       screen_max_width == NULL there is no soft wrap, so str_len is now the
//       cell count — exactly what the right-aligned wmove needs. REVIEW-TM-E1.md
//       explicitly hands the status-bar side to E2: "the new cell semantics are
//       the MORE correct input ... do not restore char counting". No change.
//   (b) REAL — isolation scratch (/tmp/opencode/tm12_wmove_scratch.c, ncurses
//       6.6.20251230): wmove(w, 0, -34) returns ERR (-1) and leaves the cursor
//       UNCHANGED (at the clipped end of the left string); the following
//       waddstr prints the status AT THE STUCK CURSOR, so the whole status line
//       is lost on narrow terminals (row0 read back " <  /tmp/opencode/tP").
//       Scenario A below discriminates this.
//   (c) NOT independently observable pre-fix — the status is drawn AFTER the
//       left string and (when its wmove succeeds) covers every column right of
//       x_right, so left overflow is always painted over. Fixed anyway as
//       hygiene per the catalog (clamp + truncate); scenario C discriminates
//       the companion defect it exposes: the " *" edited marker is drawn as
//       part of the unbounded left string and lands UNDER the status whenever
//       the budget is tight, i.e. the marker silently disappears pre-fix.
//
// Scenarios (status_str is 53 CELLS — "Plain Text  •  2 sp  •  0 B  •   0
// lines  •   0:0  ", the separators after the size segment are "  • " = 4
// cells, and countStringFrame counts '•' as 1 cell via charPrintSize; button
// " < " = 3 cells; left_str from the 63-char path truncates to
// ".../nested/some_file_with_a_long_name.rb", 41 chars):
//   A width 20 (x_right = 20-53 < 0), unedited — THE DISCRIMINATOR:
//       post-fix: x_right clamped to 0, left skipped -> row0 starts with
//       "Plain Text".  pre-fix: FAIL (wmove ERR -> status lost at the stuck
//       cursor; observed row0 " <  .../nested/someP").
//   B width 60 (x_right = 7), unedited — NON-DISCRIMINATING GUARD:
//       post-fix budget 3 truncates left to "..." at columns 4-6; pre-fix the
//       status overwrites column 7+, leaving the same "..." visible -> row0
//       byte-identical pre/post. Proves the fix does not change wide-terminal
//       rendering for the unedited case.
//   C width 62 (x_right = 9), EDITED (history state_id 7 != saved 0):
//       post-fix: budget 5 -> " *" marker kept after a 3-char path -> row0
//       "... *" at columns 4-8, status from column 9.  pre-fix: FAIL (marker
//       drawn under the status; observed row0 " <  .../nPlain Text...").
//   D width 70, SHORT path "/tmp/a.c" (8 chars, no 45-char truncation),
//       unedited — NON-DISCRIMINATING GUARD: x_right = 17, budget 13 >= 8 ->
//       the left string fits entirely, no truncation pre- or post-fix -> row0
//       byte-identical. Covers the common real-world case (fix is a no-op).
//
// Build/run: make test_tm12 && ./build/test_tm12   (exit 0 = PASS)

#include <ncurses.h>
#include <limits.h>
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
#include "terminal/highlight.h"
#include "terminal/windows/edw.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_tm11_stale_repaint.c.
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

// Long absolute path NOT under the cwd (so the status bar keeps the absolute
// form) and longer than the 45-char truncation threshold -> left_str becomes
// ".../nested/some_file_with_a_long_name.rb" (41 chars).
static const char* TM12_LONG_PATH = "/tmp/opencode/tm12/deeply/nested/some_file_with_a_long_name.rb";
// Short path (8 chars, under no truncation) for the fits-entirely guard D.
static const char* TM12_SHORT_PATH = "/tmp/a.c";

// Build an editor context mirroring gui_resizeEDW's window stack: lnw (6 cols)
// + ftw (width-6 cols) so gui_repaintSBW's `width = getmaxx(ftw)+getmaxx(lnw)`
// equals the sbw width; sbw is a 1-row window of exactly that width.
static void make_context(gui_EDW* context, int y, int width) {
  gui_initEDWContext(context);
  context->lnw = newwin(1, 6, y, 0);
  context->ftw = newwin(1, width - 6, y, 6);
  context->sbw = newwin(1, width, y, 0);
  context->show_sbw = true;
}

// Run one gui_repaintSBW scenario and read row 0 back.
static void run_scenario(const char* tag, int y, int width, const char* path_abs, uint64_t state_id, char* buf,
                         int buf_size) {
  gui_EDW context;
  make_context(&context, y, width);
  if (context.ftw == NULL || context.lnw == NULL || context.sbw == NULL) {
    printf("SKIP: %s newwin failed\n", tag);
    return;
  }

  FileContainer fc;
  memset(&fc, 0, sizeof(fc));
  fc.root = NULL; // sizeFileNode(NULL) == 0 -> "0 B" / "   0 lines"
  fc.feature = &default_feature; // "Plain Text", tab 2, use_space
  fc.io_file.status = EXIST;
  strncpy(fc.io_file.path_abs, path_abs, PATH_MAX - 1);
  History h = {0};
  h.state_id = state_id; // 0 == saved_state_id -> unedited; non-zero -> " *"
  fc.history_frame = &h;
  fc.saved_state_id = 0;
  // fc.cursor stays zeroed: cursor_row/cursor_col just read fields -> "0:0".

  gui_repaintSBW(&context, &fc);

  memset(buf, 0, buf_size);
  wmove(context.sbw, 0, 0);
  winnstr(context.sbw, buf, buf_size - 1);

  delwin(context.ftw);
  delwin(context.lnw);
  delwin(context.sbw);
}

int main(void) {
  // Line-buffer stdout: LeakSanitizer's _exit() runs before glibc's stdio
  // flush (same note as tests/c/test_tm01_print_bounds.c).
  setvbuf(stdout, NULL, _IOLBF, 0);

  char out_path[] = "/tmp/alwide_tm12_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm12_probe_in_XXXXXX";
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
    endwin();
    return 0;
  }
  set_term(sp);
  if (COLS < 72 || LINES < 18) {
    printf("SKIP: headless screen %dx%d too small for the widest scenario\n", COLS, LINES);
    endwin();
    remove(out_path);
    remove(in_path);
    return 0;
  }

  char buf[128];

  // ---- Scenario A: width 20 — THE DISCRIMINATOR (negative x_right). ----
  run_scenario("A", 1, 20, TM12_LONG_PATH, 0, buf, sizeof(buf));
  printf("A row0=[%s]\n", buf);
  check(strncmp(buf, "Plain Text", 10) == 0,
        "A: row0 starts with the status 'Plain Text' (x_right clamped to 0; "
        "pre-fix wmove(0,-33) fails and the status is lost at the stuck cursor)");

  // ---- Scenario B: width 60, unedited — NON-DISCRIMINATING GUARD. ----
  run_scenario("B", 6, 60, TM12_LONG_PATH, 0, buf, sizeof(buf));
  printf("B row0=[%s]\n", buf);
  check(buf[0] == ' ' && buf[1] == '<' && buf[2] == ' ', "B: switch button ' < ' intact");
  check(buf[4] == '.' && buf[5] == '.' && buf[6] == '.',
        "B: '...' path remnant at columns 4-6 (post-fix budget-3 truncation; pre-fix the same bytes survive under the status overwrite)");
  check(strncmp(buf + 7, "Plain Text", 10) == 0, "B: status starts at column 7 (width - str_len = 60 - 53)");

  // ---- Scenario C: width 62 + EDITED — marker-placement discriminator. ----
  run_scenario("C", 11, 62, TM12_LONG_PATH, 7, buf, sizeof(buf));
  printf("C row0=[%s]\n", buf);
  check(buf[4] == '.' && buf[5] == '.' && buf[6] == '.' && buf[7] == ' ' && buf[8] == '*',
        "C: 3-char path + kept edited marker ' *' at columns 4-8 (budget 5; pre-fix the marker lands under the status)");
  check(strncmp(buf + 9, "Plain Text", 10) == 0, "C: status starts at column 9 (width - str_len = 62 - 53)");

  // ---- Scenario D: width 70, short path — NON-DISCRIMINATING GUARD. ----
  run_scenario("D", 16, 70, TM12_SHORT_PATH, 0, buf, sizeof(buf));
  printf("D row0=[%s]\n", buf);
  check(strncmp(buf + 4, "/tmp/a.c", 8) == 0, "D: full short path kept at columns 4-11 (budget 13 >= 8, no truncation)");
  check(buf[12] == ' ' && buf[16] == ' ', "D: gap between path and status stays blank");
  check(strncmp(buf + 17, "Plain Text", 10) == 0, "D: status starts at column 17 (width - str_len = 70 - 53)");

  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-12: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-12: PASS\n");
  return 0;
}