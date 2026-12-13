// TM-12 discrimination probe (C-probe level — the REAL gui_repaintSBW on a
// headless newterm screen, the pattern of tests/c/test_tm01_print_bounds.c),
// EXTENDED for the TM-12 user-review follow-up (REVIEW-TM12-REVIEW.md; three
// defects found in TM-12's commit b86431e):
//
// TM-12 original claims (analysis/02_bugs.md Rev.6 :568, LOW) and verdicts
// (verified 2026-12-11, kept for the record):
//   (a) countStringFrame with NULL width counts CHARS — STALE: the TM-09 fix
//       made it count display CELLS (charPrintSize); exactly what the
//       right-aligned wmove needs. No change.
//   (b) wmove(sbw, 0, width - str_len) goes negative on narrow terminals ->
//       status lost at the stuck cursor — REAL. TM-12 clamped x_right to 0.
//   (c) the left path string is unbounded -> overflows the status — fixed by
//       TM-12 with clamp + truncate; the " *" edited marker disappearing
//       under the status was the companion defect scenario C discriminates.
//
// TM-12-REVIEW defects in b86431e (what this extension discriminates):
//   #1 the left text (path + " *") could end FLUSH against the status — no
//       guaranteed gap cell between the "*" marker and the language.
//   #2 x_right clamped to 0 let the status OVERPAINT the still-clickable
//       " < " button at narrow widths.
//   #3 waddstr could RAW-CLIP at the window edge when the status did not fit
//       (no truncation check at all).
//
// Approved design — status priority ladder (drop order tab -> size -> lines;
// keep priority R:C > lang > lines > size > tab; separators exact):
//   full (lang+tab+size+lines+R:C, 53 cells at probe defaults) -> drop tab
//   (44) -> drop size (37) -> minimum keep-set lang+R:C (23); a dropped result
//   that fits is marked with a trailing "…" when a spare cell allows; when even
//   the minimum keep-set exceeds the budget, a cell-aware LEADING-"…" clip
//   (charPrintSize cells, char-boundary safe). x_right floor = left_start keeps
//   the button cells [0, button_cols) inviolable for width >= left_start; the
//   left budget is x_right - left_start - 1 (guaranteed gap cell). Extreme
//   narrow (width < left_start): status-only from column 0, button sacrificed.
//
// Scenarios (status_str is 53 CELLS — "Plain Text  •  2 sp  •  0 B  •   0
// lines  •   0:0  "; button " < " = 3 cells; left_str from the 63-char path
// truncates to ".../nested/some_file_with_a_long_name.rb", 41 chars):
//   A width 20, unedited — narrow ladder + button inviolability (REVIEW #2):
//       post-fix: x_right = left_start = 4, budget 16 < 23 -> leading-"…"
//       clip: row0 = " <  " + "…Plain Text  •  " (button cells visible).
//       pre-fix FAIL: status overpainted the button at clamped x_right=0.
//   B width 60, unedited — gap guarantee (REVIEW #1): post-fix left_budget =
//       7-4-1 = 2 -> ".." at columns 4-5, gap at 6, status at 7. pre-fix
//       FAIL: "..." ate the gap cell (buf[6] == '.').
//   C width 62, EDITED (history state_id 7 != saved 0) — marker + gap:
//       post-fix: left_budget 4 -> ".." + " *" at columns 4-7, GAP at 8,
//       status at 9. pre-fix FAIL: "... *" put the "*" flush at column 8
//       (no cell between "*" and the language).
//   D width 70, short path "/tmp/a.c" — NON-DISCRIMINATING GUARD: budget 12
//       >= 8, left string fits entirely -> row0 byte-identical pre/post-fix
//       (normal widths are untouched by the fix).
//   E width 44 — priority-drop ladder (REVIEW #3): budget 40 drops tab (44>40)
//       then size (44-7... drop size -> 37 <= 40) -> "Plain Text  •    0
//       lines  •   0:0  " + trailing "…" (spare cell). Assertions: "…"
//       present, lang + R:C present, size and tab ABSENT. pre-fix FAIL:
//       button overpainted, "0 B" visible, no "…".
//   F width 3 — extreme-narrow ladder: width < left_start -> status-only from
//       column 0 (button sacrificed), budget 3 < 23 -> leading-"…" clip:
//       row0 = "…Pl". pre-fix FAIL: no "…", raw-clipped status, no button.
//
// Build/run: make test_tm12 && ./build/test_tm12   (exit 0 = PASS)

#include <langinfo.h>
#include <locale.h>
#include <ncurses.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
// equals the sbw width; sbw is a 1-row window of exactly that width. Narrower
// probes (extreme-narrow ladder) split the row so both windows stay valid.
static void make_context(gui_EDW* context, int y, int width) {
  gui_initEDWContext(context);
  int lnw_cols = (width >= 6) ? 6 : width - 1;
  context->lnw = newwin(1, lnw_cols, y, 0);
  context->ftw = newwin(1, width - lnw_cols, y, lnw_cols);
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
  // Production mirror (src/environnement/setup.c:44): the multibyte separator
  // "•" and the truncation marker "…" must be ONE cell each (wcwidth). Under
  // the C locale ncurses treats every byte as a cell, so the ladder geometry
  // and the winnstr read-back below no longer hold — SKIP without UTF-8.
  setlocale(LC_ALL, "");
  const char* codeset = nl_langinfo(CODESET);
  if (codeset == NULL || strcasecmp(codeset, "UTF-8") != 0) {
    printf("SKIP: no UTF-8 locale (codeset=%s) — the '…' ladder needs wcwidth cells\n", codeset ? codeset : "?");
    return 0;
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

  // ---- Scenario A: width 20 — button inviolability + "…"-degraded status. ----
  run_scenario("A", 1, 20, TM12_LONG_PATH, 0, buf, sizeof(buf));
  printf("A row0=[%s]\n", buf);
  check(buf[0] == ' ' && buf[1] == '<' && buf[2] == ' ' && buf[3] == ' ',
        "A: button ' < ' + gap cells intact at width 20 (pre-fix: status overpainted the button at clamped x_right=0)");
  check(strncmp(buf + 4, "\xe2\x80\xa6", 3) == 0,
        "A: status '…'-degraded from column 4 (leading-ellipsis clip of the minimum keep-set; pre-fix: raw-clipped full status over the button)");
  check(strstr(buf + 7, "Plain Text") != NULL, "A: lang survives the clip");

  // ---- Scenario B: width 60, unedited — gap guarantee. ----
  run_scenario("B", 6, 60, TM12_LONG_PATH, 0, buf, sizeof(buf));
  printf("B row0=[%s]\n", buf);
  check(buf[0] == ' ' && buf[1] == '<' && buf[2] == ' ', "B: switch button ' < ' intact");
  check(buf[4] == '.' && buf[5] == '.' && buf[6] == ' ',
        "B: '..' path remnant at columns 4-5 + guaranteed gap at column 6 (left_budget = x_right - left_start - 1; pre-fix '...' ate the gap)");
  check(strncmp(buf + 7, "Plain Text", 10) == 0, "B: status starts at column 7 (width - str_len = 60 - 53; unchanged by the fix)");

  // ---- Scenario C: width 62 + EDITED — marker kept, gap before the status. ----
  run_scenario("C", 11, 62, TM12_LONG_PATH, 7, buf, sizeof(buf));
  printf("C row0=[%s]\n", buf);
  check(buf[4] == '.' && buf[5] == '.' && buf[6] == ' ' && buf[7] == '*' && buf[8] == ' ',
        "C: '..' path + kept ' *' marker at columns 4-7, GAP cell at 8 between '*' and lang (pre-fix: '... *' put '*' flush against the status)");
  check(strncmp(buf + 9, "Plain Text", 10) == 0, "C: status starts at column 9 (width - str_len = 62 - 53)");

  // ---- Scenario D: width 70, short path — NON-DISCRIMINATING GUARD. ----
  run_scenario("D", 16, 70, TM12_SHORT_PATH, 0, buf, sizeof(buf));
  printf("D row0=[%s]\n", buf);
  check(strncmp(buf + 4, "/tmp/a.c", 8) == 0, "D: full short path kept at columns 4-11 (budget 12 >= 8, no truncation)");
  check(buf[12] == ' ' && buf[16] == ' ', "D: gap between path and status stays blank");
  check(strncmp(buf + 17, "Plain Text", 10) == 0, "D: status starts at column 17 (width - str_len = 70 - 53)");

  // ---- Scenario E: width 44 — priority-drop ladder (size drops before lang/R:C). ----
  run_scenario("E", 6, 44, TM12_LONG_PATH, 0, buf, sizeof(buf));
  printf("E row0=[%s]\n", buf);
  check(buf[0] == ' ' && buf[1] == '<' && buf[2] == ' ', "E: button intact (status floored at left_start = 4)");
  check(strstr(buf, "\xe2\x80\xa6") != NULL, "E: cut marker '…' present (drop ladder fired; pre-fix: no truncation marker)");
  check(strstr(buf, "Plain Text") != NULL, "E: lang kept (highest keep priority next to R:C)");
  check(strstr(buf, "0:0") != NULL, "E: R:C kept (highest keep priority)");
  check(strstr(buf, "0 B") == NULL, "E: size dropped before lang/R:C (budget 40: 53 -> drop tab 44 -> drop size 37)");
  check(strstr(buf, "2 sp") == NULL, "E: tab dropped first (lowest keep priority)");

  // ---- Scenario F: width 3 — extreme-narrow ladder (button sacrificed). ----
  run_scenario("F", 11, 3, TM12_LONG_PATH, 0, buf, sizeof(buf));
  printf("F row0=[%s]\n", buf);
  check(strncmp(buf, "\xe2\x80\xa6Pl", 5) == 0 && buf[5] == '\0',
        "F: status-only from column 0, leading-'…' clip '…Pl' (width < left_start: button sacrificed, documented in-code)");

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