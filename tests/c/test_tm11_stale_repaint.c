// TM-11 regression CANARY (C-probe level — the REAL gui_repaintEDW on headless
// ncurses windows, the newterm() pattern of tests/c/test_tm01_print_bounds.c).
//
// TM-11 (analysis/02_bugs.md, MEDIUM, "STATIC-PROVEN") claimed: ftw is never
// erased between repaints and printEditor_printFileContent stops at end-of-line
// with no padding, so stale characters survive every repaint ("type hello
// world, delete world -> screen still shows hello world").
//
// VERDICT: REFUSED — the claimed defect is DISPROVEN on ncurses 6.6
// (6.6.20251230, this repo's default build). The static observation is
// accurate (no werase/redrawwin on ftw anywhere in src) but its CONSEQUENCE is
// neutralized by an implicit ncurses semantic the static proof missed:
// **waddch/wprintw('\n') ERASES the current line from the cursor column to
// end-of-line (characters -> blank, attributes reset to plain)**. Every
// repaint's per-row trailing wprintw(ftw, "\n") (edw.c printFileContent)
// therefore cleans each line's tail — including cells right of a shortened
// line — on every frame, and the stale wchgat cursor highlight with it.
//
// Evidence (all on this machine, ncurses 6.6.20251230):
//   * This probe, pre-fix (committed edw.c, wmove-only repaint): frame 2 after
//     deleting "world" reads back "hello " + blanks — NO ghost. The probe
//     PASSES pre-fix, i.e. it does not discriminate; it is a canary, kept so
//     a future ncurses that drops the '\n' erase-to-EOL semantic (or a
//     refactor replacing the trailing '\n' with explicit wmove) re-triggers
//     this check instead of silently reintroducing ghost text.
//   * Isolation scratches (/tmp/opencode/tm11_scroll_scratch*.c, ephemeral):
//     - '\n' from col 3 after "ABCDEF" -> "ABC" + blanks (content at cells
//       3..5 erased; wmove alone does NOT erase; explicit wmove(1,0) keeps
//       the line; '\n' moves to (y+1,0), clipped at the bottom row -> the
//       row-loop's final '\n' does NOT scroll ftw).
//     - erase-to-EOL resets attributes: a physical-screen reverse-highlighted
//       cell in the tail is cleaned by a single EL (\x1b[K) in the doupdate
//       diff — no reverse-ON, no stale bar.
//   * The 90-test e2e suite (real PTY, real doupdate) never observed ghost
//     text while exercising typing/backspacing throughout.
//
// Canary scenarios (all pass pre-fix and post-any-future-werase; they FAIL if
// a repaint ever stops cleaning shortened line tails):
//   frame 1: ftw row 0 == "hello world"; row 1 starts with '~' at column 0
//            (pins the per-row '\n' column reset).
//   frame 2: after 5 backspaces, ftw row 0 == "hello " + blanks — no ghost
//            'world' in cells 6..10.
//
// Build/run: make test_tm11 && ./build/test_tm11   (exit 0 = PASS)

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
#include "terminal/highlight.h"
#include "terminal/windows/edw.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_dm04_read_bounds.c / test_tm01_print_bounds.c.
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

static void insert_byte(Cursor* c, char b) {
  Char_U8 ch = {{0, 0, 0, 0}};
  ch.t[0] = b;
  *c = insertCharInLineC(*c, ch);
}

// Read row r of w into buf (NUL-terminated, blanks included as stored).
static void read_row(WINDOW* w, int r, char* buf, int buf_size) {
  memset(buf, 0, buf_size);
  wmove(w, r, 0);
  winnstr(w, buf, buf_size - 1);
}

int main(void) {
  // Line-buffer stdout: LeakSanitizer's _exit() runs before glibc's stdio
  // flush (same note as tests/c/test_tm01_print_bounds.c).
  setvbuf(stdout, NULL, _IOLBF, 0);

  // Headless ncurses: newterm() over two empty files (no tty needed).
  char out_path[] = "/tmp/alwide_tm11_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm11_probe_in_XXXXXX";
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

  // Editor windows mirroring gui_resizeEDW (status bar OFF: sbw NULL makes
  // gui_repaintEDW's gui_repaintSBW call return early).
  gui_EDW context;
  gui_initEDWContext(&context);
  context.ftw = newwin(5, 40, 0, 6);
  context.lnw = newwin(5, 6, 0, 0);
  context.sbw = NULL;
  context.show_sbw = false;
  if (context.ftw == NULL || context.lnw == NULL) {
    printf("SKIP: newwin failed\n");
    endwin();
    return 0;
  }

  // Empty highlight descriptor (whd_init: size 0) — every lookup returns NULL,
  // the same state a session with no tree-sitter diagnostics is in.
  WindowHighlightDescriptor whd;
  whd_init(&whd);

  // In-memory file: type "hello world" (test_dm09 insert pattern).
  Cursor c = initNewWrittableFile();
  FileNode* file = c.file_id.file;
  for (const char* p = "hello world"; *p != '\0'; p++) {
    insert_byte(&c, *p);
  }

  FileContainer fc;
  memset(&fc, 0, sizeof(fc));
  fc.root = file;
  fc.cursor = c;
  fc.select_cursor = cursor_disable(c);
  fc.screen_x = 1; // production viewport origin (setupFileContainer: screen_x = screen_y = 1)
  fc.screen_y = 1; // rows are 1-based (edw.c repaint loop / tryToReachAbsRow)
  fc.feature = &default_feature;
  fc.io_file.status = NONE;

  char buf[64];

  // ---- Frame 1: "hello world" renders. ----
  context.refresh_edw = true;
  gui_repaintEDW(&context, &fc, &whd);

  read_row(context.ftw, 0, buf, sizeof(buf));
  check(strncmp(buf, "hello world", 11) == 0, "frame 1: row 0 renders 'hello world'");

  read_row(context.ftw, 1, buf, sizeof(buf));
  check(buf[0] == '~', "frame 1: row 1 starts with '~' at column 0 (per-row newline resets column)");

  // ---- Frame 2: delete "world" (5 backspaces), repaint. ----
  for (int i = 0; i < 5; i++) {
    c = deleteCharAtCursor(c);
  }
  check(cursor_row(c) == 1 && cursor_col(c) == 6, "setup: cursor back at (1,6) after 5 backspaces");

  fc.cursor = c;
  context.refresh_edw = true;
  gui_repaintEDW(&context, &fc, &whd);

  read_row(context.ftw, 0, buf, sizeof(buf));
  // THE CANARY: the shortened line's tail (cells 6..10) must read back blank.
  // Passes on ncurses 6.6 pre-fix too (the trailing '\n' erase-to-EOL cleans
  // it); FAILS if a future ncurses/refactor stops cleaning line tails.
  check(strncmp(buf, "hello ", 6) == 0 && buf[6] == ' ',
        "frame 2: shortened line leaves no ghost 'world' (canary vs '\\n' erase-to-EOL)");

  destroyFullFile(file);
  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-11 CANARY: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-11 CANARY: PASS\n");
  return 0;
}