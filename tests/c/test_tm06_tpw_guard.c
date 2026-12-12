// TM-06 discrimination probe (headless newterm, pattern of
// tests/c/test_tm01_print_bounds.c / test_tm12_status_bar.c).
//
// TM-06 (analysis/02_bugs.md Rev.6 :413, MED, static-proven):
// gui_createToplevelPopup registered the popup node as visible + strong_focus
// EVEN WHEN newwin returned NULL (ncurses 6.6 rejects negative begy/begx —
// E1 handoff), so on small terminals (language popup: popup_y = LINES-1-24 < 0
// when LINES < 25; few_action context popup: click-anchored clamps can go
// negative) every non-mouse key was routed to the phantom node by
// dispatchInputToTPW and swallowed while nothing was painted — the app looked
// frozen (and Enter applied a language change).
//
// Fix under test (src/terminal/windows/tpw.c):
//   1) clamp the anchor: y/x < 0 -> 0 before newwin (windows larger than the
//      screen are tolerated by ncurses; only the anchor must be valid —
//      downward anchoring/height sizing is TM-18/E5);
//   2) if newwin STILL returns NULL (e.g. negative height), free the node and
//      do NOT register it (payload stays caller-owned).
//
// Scenarios:
//   A negative-y clamp (the language-popup shape on a 15-row terminal):
//     post-fix: returns non-NULL, tpw != NULL, getbegy(tpw) == 0, registered.
//     pre-fix:  newwin(5,20,-10,10) -> NULL, node registered anyway -> FAIL.
//   B negative-x clamp: post-fix getbegx(tpw) == 0; pre-fix tpw == NULL -> FAIL.
//   C NULL-registration guard (unfixable geometry: negative height — verified
//     newwin(-5,10,0,0) -> NULL on ncurses 6.6): post-fix returns NULL and the
//     list stays EMPTY; pre-fix returns non-NULL with tpw == NULL, registered
//     -> FAIL.
//
// Build/run: make test_tm06 && ./build/test_tm06   (exit 0 = PASS)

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
#include "terminal/windows/tpw.h"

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
  // Line-buffer stdout: LeakSanitizer's _exit() runs before glibc's stdio
  // flush (same note as tests/c/test_tm01_print_bounds.c).
  setvbuf(stdout, NULL, _IOLBF, 0);

  char out_path[] = "/tmp/alwide_tm06_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm06_probe_in_XXXXXX";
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
  if (start_color()) {
    init_pair(INFO_COLOR_PAIR, COLOR_WHITE, COLOR_BLUE);
  }

  gui_Context gui;
  memset(&gui, 0, sizeof(gui));

  // ---- Scenario A: negative-y anchor (language popup on a short terminal). ----
  gui_TPW* a = gui_createToplevelPopup(&gui, -10, 10, 5, 20, NULL, NULL, NULL, NULL);
  printf("A: popup=%p tpw=%p\n", (void*)a, a ? (void*)a->tpw : NULL);
  check(a != NULL, "A: creation succeeds after the y<0 -> 0 clamp");
  check(a != NULL && a->tpw != NULL, "A: tpw exists (pre-fix newwin(...,-10,...) returned NULL)");
  check(a != NULL && a->tpw != NULL && getbegy(a->tpw) == 0, "A: window anchored at y=0");
  check(a != NULL && gui.toplevel_popups == a, "A: registered exactly once");

  // ---- Scenario B: negative-x anchor. ----
  gui_TPW* b = gui_createToplevelPopup(&gui, 2, -30, 5, 20, NULL, NULL, NULL, NULL);
  printf("B: popup=%p tpw=%p\n", (void*)b, b ? (void*)b->tpw : NULL);
  check(b != NULL && b->tpw != NULL && getbegx(b->tpw) == 0, "B: x<0 clamped to 0, tpw exists");

  // ---- Scenario C: NULL-registration guard (negative height -> newwin NULL). ----
  gui_TPW* c = gui_createToplevelPopup(&gui, 0, 0, -5, 10, NULL, NULL, NULL, NULL);
  printf("C: popup=%p\n", (void*)c);
  check(c == NULL, "C: creation returns NULL when newwin fails (pre-fix registered a phantom)");
  check(gui.toplevel_popups == b, "C: the failed popup is NOT registered (list head still B)");

  // Cleanup: close the registered popups (A, B) — gui_closeTPW delwins + frees.
  gui_closeAllTPW(&gui);

  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-06: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-06: PASS\n");
  return 0;
}
