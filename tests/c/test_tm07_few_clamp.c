// TM-07 discrimination probe (headless newterm, pattern of
// tests/c/test_tm12_status_bar.c).
//
// TM-07 (analysis/02_bugs.md Rev.6 :421, MED, static-proven): the explorer
// widen path (scroll-left / shift-scroll on the explorer pane) adds +1 per
// scroll event with NO upper bound (click_handler.c handleFileExplorerClick);
// gui_resizeFEW re-lays out EDW, and ftw/lnw begin_x grow with few_width —
// once few_width >= COLS the editor windows are created fully off-screen
// (editor invisible, only the explorer shows). Terminal shrink below the
// explorer width does the same (KEY_RESIZE re-lays out but never re-clamps).
//
// Fix under test:
//   - few.c clamp_few_width(): every width-setting site caps few_width at
//     COLS - FILE_EXPLORER_WIDTH_RESERVE (floored at 0) — gui_resizeFEW
//     (covers the unbounded +1 widen path AND the -1 re-layout path) and the
//     gui_switchFEW restore path;
//   - editor_actions.c act_Resize(): re-clamp via gui_resizeFEW(-1) when a
//     terminal shrink leaves few_width over the cap (documented minimal edit
//     outside the owned files, per the TM-07 brief).
//
// Scenarios (headless screen is 80x24 -> cap = COLS - 20 = 60):
//   A gui_resizeFEW(5000): post-fix few_width == 60 (capped); pre-fix 5000
//     -> editor windows would sit at beg_x > COLS -> FAIL. THE DISCRIMINATOR
//     for the widen path.
//   B gui_resizeFEW(-1) with few_width = COLS-5 (over the cap, under the old
//     COLS-8 shrink bound): post-fix re-clamps to 60; pre-fix stays 75 -> FAIL.
//     Covers the re-layout/re-clamp semantics act_Resize now relies on.
//   C gui_switchFEW restore with saved_few_width = 5000: post-fix few_width ==
//     60; pre-fix 5000 -> FAIL (terminal shrink while the explorer was closed).
//
// Build/run: make test_tm07 && ./build/test_tm07   (exit 0 = PASS)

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
#include "io-management/workspace_settings.h"
#include "environnement/constants.h"
#include "terminal/windows/few.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_tm12_status_bar.c.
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
  setvbuf(stdout, NULL, _IOLBF, 0);

  char out_path[] = "/tmp/alwide_tm07_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm07_probe_in_XXXXXX";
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
  if (COLS < 40) {
    printf("SKIP: headless screen %dx%d too narrow for the cap scenarios\n", COLS, LINES);
    endwin();
    remove(out_path);
    remove(in_path);
    return 0;
  }
  if (start_color()) {
    init_pair(DEFAULT_COLOR_PAIR, COLOR_WHITE, COLOR_BLACK);
  }

  // Cap under test: COLS - FILE_EXPLORER_WIDTH_RESERVE (constants.h defines
  // the reserve as 20; the literal keeps this probe compiling against the
  // pre-fix tree for the discrimination run).
  const int cap = COLS - 20;
  printf("screen %dx%d, cap=%d\n", COLS, LINES, cap);

  gui_Context gui;
  memset(&gui, 0, sizeof(gui));

  // ---- Scenario A: unbounded widen (5000 columns requested). ----
  gui_resizeFEW(&gui, 5000);
  printf("A: few_width=%d\n", gui.few_context.few_width);
  check(gui.few_context.few_width == cap,
        "A: gui_resizeFEW(5000) capped at COLS - reserve (pre-fix: 5000, editor off-screen)");

  // ---- Scenario B: -1 re-layout re-clamps an over-cap width. ----
  gui.few_context.few_width = COLS - 5; // over the cap, under the old COLS-8 bound
  gui_resizeFEW(&gui, -1);
  printf("B: few_width=%d\n", gui.few_context.few_width);
  check(gui.few_context.few_width == cap,
        "B: gui_resizeFEW(-1) re-clamps COLS-5 to the cap (pre-fix: unchanged)");

  // ---- Scenario C: switchFEW restore clamps the saved width. ----
  gui_switchFEW(&gui); // close: saved_few_width = getmaxx(few), few = NULL
  check(gui.few_context.few == NULL, "C: switchFEW closed the explorer");
  gui.few_context.saved_few_width = 5000;
  gui_switchFEW(&gui); // open: restores the (over-cap) saved width
  printf("C: few_width=%d\n", gui.few_context.few_width);
  check(gui.few_context.few_width == cap,
        "C: restored width clamped to the cap (pre-fix: 5000 after a terminal shrink)");

  // Cleanup: close the explorer + EDW windows (delwin(NULL) is safe: returns ERR).
  gui_switchFEW(&gui);
  if (gui.edw_context.ftw) delwin(gui.edw_context.ftw);
  if (gui.edw_context.lnw) delwin(gui.edw_context.lnw);
  if (gui.edw_context.sbw) delwin(gui.edw_context.sbw);
  if (gui.ofw_context.ofw) delwin(gui.ofw_context.ofw);

  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-07: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-07: PASS\n");
  return 0;
}
