// TM-18 discrimination probe (headless newterm, pattern of
// tests/c/test_tm17_pow_outside_click.c).
//
// TM-18 (analysis/02_bugs.md Rev.6 :580, LOW): gui_showGenericPopup computed
// height = min(getmaxy(ftw) - y, prefered_height) — 0 when the anchor sits on
// the last visible editor row — and ncurses 6.6 newwin(0, ...) then FILLS THE
// REMAINING SCREEN ROWS (verified in scratch: maxy = LINES - begy, i.e. the
// popup covers the status bar) or returns NULL at the screen edge (begy ==
// LINES), silently dropping the popup. Negative begx anchors (E1's finding)
// and degenerate widths hit the same NULL-drop class.
//
// The probe drives the REAL gui_showGenericPopup on a headless screen with a
// 10x40 ftw at (0,0) and asserts the post-fix geometry contract:
//   A last visible row (y == ftw_height, room_below == 0): height clamped to
//     >= 1 and the popup anchored ABOVE the cursor (bottom edge at cursor row
//     - 1), fully on-screen. Pre-fix: begy == 10 (below the editor, over the
//     status bar) and maxy == 14 (remaining rows) -> FAIL. THE DISCRIMINATOR.
//   B room below, preferred fits (y=7, ph=5): height 3, begy 7 — unchanged
//     below-anchoring (guard, passes both ways).
//   C near the top (y=1): below-anchored 5 rows at begy 1 (guard, both ways).
//   F cramped room below (y=9, room_below=1 < ph): stays below-anchored with
//     height 1 — the flip to above-anchoring only happens at room_below <= 0
//     (guard, both ways; documents the trigger boundary).
//   D negative x anchor (E1 class, x=-5): begx clamped to 0, popup non-NULL.
//     Pre-fix: newwin(5, 20, 5, -5) -> NULL -> show_pow false -> FAIL.
//   E anchor past the right edge (x=100): width clamped to 1, non-NULL.
//     Pre-fix: newwin(5, -60, ...) -> NULL -> FAIL.
//
// Build/run: make test_tm18 && ./build/test_tm18   (exit 0 = PASS)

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
#include "core/editor_context.h"
#include "terminal/key_management.h"
#include "terminal/windows/gui_entities.h"
#include "terminal/windows/pow.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_tm17_pow_outside_click.c.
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

// Open one popup through the real path and print the resulting geometry for
// the discrimination tail.
static void print_popup_geometry(gui_Context* gui, const char* label) {
  printf("%s: show_pow=%d pow=%p", label, gui->edw_context.show_pow, (void*)gui->edw_context.pow);
  if (gui->edw_context.pow != NULL) {
    printf(" maxy=%d maxx=%d begy=%d begx=%d", getmaxy(gui->edw_context.pow), getmaxx(gui->edw_context.pow),
           getbegy(gui->edw_context.pow), getbegx(gui->edw_context.pow));
  }
  printf("\n");
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  char out_path[] = "/tmp/alwide_tm18_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm18_probe_in_XXXXXX";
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

  gui_Context gui;
  memset(&gui, 0, sizeof(gui));
  gui.edw_context.ftw = newwin(10, 40, 0, 0);
  if (gui.edw_context.ftw == NULL) {
    printf("SKIP: newwin failed for the probe ftw\n");
    endwin();
    remove(out_path);
    remove(in_path);
    return 0;
  }
  if (has_colors()) {
    start_color(); // gui_showGenericPopup wbkgd's the popup with a color pair
  }

  // ---- A: last visible row — above-cursor anchoring. ----
  gui_showGenericPopup(&gui, 10, 5, 5, 20, SIGNATURE_HELP);
  print_popup_geometry(&gui, "A(y=10)");
  WINDOW* pow_a = gui.edw_context.pow;
  check(pow_a != NULL, "A: popup non-NULL on the last visible row");
  if (pow_a != NULL) {
    check(getbegy(pow_a) == 4, "A: anchored above the cursor (begy == 4, pre-fix: 10 over the status bar)");
    check(getmaxy(pow_a) == 5, "A: height == min(prefered, rows above) == 5 (pre-fix: 0 -> remaining rows)");
    check(getbegy(pow_a) + getmaxy(pow_a) <= 9, "A: popup stays above the cursor row (y-1 == 9)");
    delwin(pow_a);
    gui.edw_context.pow = NULL;
    gui.edw_context.show_pow = false;
  }

  // ---- B: room below, preferred fits — below-anchoring unchanged. ----
  gui_showGenericPopup(&gui, 7, 5, 5, 20, SIGNATURE_HELP);
  print_popup_geometry(&gui, "B(y=7)");
  WINDOW* pow_b = gui.edw_context.pow;
  check(pow_b != NULL && getbegy(pow_b) == 7 && getmaxy(pow_b) == 3,
        "B: room-below popup unchanged (begy 7, height 3)");
  if (pow_b != NULL) {
    delwin(pow_b);
    gui.edw_context.pow = NULL;
    gui.edw_context.show_pow = false;
  }

  // ---- C: near the top — below-anchoring guard. ----
  gui_showGenericPopup(&gui, 1, 5, 5, 20, SIGNATURE_HELP);
  WINDOW* pow_c = gui.edw_context.pow;
  check(pow_c != NULL && getbegy(pow_c) == 1 && getmaxy(pow_c) == 5, "C: near-top popup unchanged (begy 1, height 5)");
  if (pow_c != NULL) {
    delwin(pow_c);
    gui.edw_context.pow = NULL;
    gui.edw_context.show_pow = false;
  }

  // ---- F: cramped room below (room_below == 1) — still below-anchored. ----
  gui_showGenericPopup(&gui, 9, 5, 5, 20, SIGNATURE_HELP);
  WINDOW* pow_f = gui.edw_context.pow;
  check(pow_f != NULL && getbegy(pow_f) == 9 && getmaxy(pow_f) == 1,
        "F: cramped-below popup unchanged (begy 9, height 1)");
  if (pow_f != NULL) {
    delwin(pow_f);
    gui.edw_context.pow = NULL;
    gui.edw_context.show_pow = false;
  }

  // ---- D: negative x anchor (E1 class) — begx clamped, never NULL. ----
  gui_showGenericPopup(&gui, 5, -5, 5, 20, SIGNATURE_HELP);
  print_popup_geometry(&gui, "D(x=-5)");
  WINDOW* pow_d = gui.edw_context.pow;
  check(pow_d != NULL, "D: negative-x popup non-NULL (pre-fix: newwin begx -5 -> NULL, silently dropped)");
  if (pow_d != NULL) {
    check(getbegx(pow_d) == 0, "D: begx clamped to 0");
    delwin(pow_d);
    gui.edw_context.pow = NULL;
    gui.edw_context.show_pow = false;
  }

  // ---- E: anchor past the right edge — width clamped, never NULL. ----
  gui_showGenericPopup(&gui, 5, 100, 5, 20, SIGNATURE_HELP);
  print_popup_geometry(&gui, "E(x=100)");
  WINDOW* pow_e = gui.edw_context.pow;
  check(pow_e != NULL, "E: past-right-edge popup non-NULL (pre-fix: width -60 -> NULL)");
  if (pow_e != NULL) {
    check(getmaxx(pow_e) == 1, "E: width clamped to 1");
    delwin(pow_e);
    gui.edw_context.pow = NULL;
    gui.edw_context.show_pow = false;
  }

  delwin(gui.edw_context.ftw);
  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-18: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-18: PASS\n");
  return 0;
}