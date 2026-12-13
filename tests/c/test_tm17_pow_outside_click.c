// TM-17(c) discrimination probe (headless newterm, pattern of
// tests/c/test_tm12_status_bar.c).
//
// TM-17(c) (analysis/02_bugs.md Rev.6 :578, LOW, live UX sub-item): the
// outside-click close for DIAGNOSTICS / HOVER_DIAGNOSTICS popups in
// click_handler.c handleEditorClick was COMMENTED OUT ("// gui_closePopup(gui);"
// — a function that does not even exist; the real one is gui_closeEDWPopup),
// so those popups never closed until their anchor moved.
//
// Reachability note (honest scope): plain clicks inside the EDW area are fully
// covered by the ftw/lnw/sbw routing, so the else-branch fires for events that
// land outside ftw without being consumed by the lnw branch — e.g. wheel
// events over the gutter (which TM-15's fix lets fall through) and left-area
// clicks while the editor holds focus. This probe drives handleEditorClick
// directly with a wheel event over the gutter.
//
// Scenarios:
//   A owner DIAGNOSTICS + wheel-left over the gutter (x inside lnw, outside
//     ftw): post-fix gui_closeEDWPopup runs -> show_pow == false; pre-fix the
//     branch was empty -> show_pow stays true -> FAIL. THE DISCRIMINATOR.
//   B owner SIGNATURE_HELP (guard): the owner check excludes it -> show_pow
//     stays true both pre- and post-fix (non-discriminating guard).
//
// Build/run: make test_tm17 && ./build/test_tm17   (exit 0 = PASS)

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
#include "terminal/click_handler.h"
#include "terminal/highlight.h"
#include "terminal/key_management.h"
#include "terminal/windows/gui_entities.h"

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

// One handleEditorClick call with a wheel-left event at (x=5, y=5): the gutter
// lnw spans x in [0,10), ftw starts at x=10, so the event is outside ftw and
// falls into the close branch when the owner matches. handleEditorClick works
// on ctx.gui_context (a COPY of the caller's), so the popup state is set on
// and read back from that copy.
static void run_wheel_over_gutter(gui_Context* gui_base, FileContainer* fc, WindowHighlightDescriptor* whd,
                                  PopupOwner owner, bool* out_show_pow, PopupOwner* out_owner) {
  EditorContext ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.gui_context = *gui_base; // shares the WINDOW pointers; popup state set below
  ctx.gui_context.edw_context.show_pow = true;
  ctx.gui_context.edw_context.pow_owner = owner;

  Cursor cursor = {0};
  Cursor select_cursor = {0};
  int desired_column = 0;
  int screen_x = 0;
  int screen_y = 0;
  MEVENT m;
  memset(&m, 0, sizeof(m));
  m.x = 5;
  m.y = 5;
  m.bstate = BUTTON6_PRESSED; // scroll-left over the gutter

  handleEditorClick(&ctx, &cursor, &select_cursor, &desired_column, &screen_x, &screen_y, &m, false, fc, whd);

  *out_show_pow = ctx.gui_context.edw_context.show_pow;
  *out_owner = ctx.gui_context.edw_context.pow_owner;
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  char out_path[] = "/tmp/alwide_tm17_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_tm17_probe_in_XXXXXX";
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
  // Gutter at x [0,10), editor text at x [10,50), no status bar.
  gui.edw_context.lnw = newwin(10, 10, 0, 0);
  gui.edw_context.ftw = newwin(10, 40, 0, 10);
  gui.edw_context.sbw = NULL;
  gui.edw_context.show_sbw = false;
  if (gui.edw_context.lnw == NULL || gui.edw_context.ftw == NULL) {
    printf("SKIP: newwin failed for the probe windows\n");
    endwin();
    remove(out_path);
    remove(in_path);
    return 0;
  }

  FileContainer fc;
  memset(&fc, 0, sizeof(fc));
  fc.feature = &default_feature; // LF_tab_size derefs it; LSP disabled (zeroed)

  WindowHighlightDescriptor whd;
  memset(&whd, 0, sizeof(whd)); // size == 0 -> no line markers

  // ---- Scenario A: DIAGNOSTICS owner closes on the outside event. ----
  bool show_pow_a = true;
  PopupOwner owner_a = DIAGNOSTICS;
  run_wheel_over_gutter(&gui, &fc, &whd, DIAGNOSTICS, &show_pow_a, &owner_a);
  printf("A: show_pow=%d owner=%d\n", show_pow_a, owner_a);
  check(show_pow_a == false,
        "A: DIAGNOSTICS popup closed by the outside event (pre-fix: branch commented out, stays open)");
  check(owner_a == NO_OWNER, "A: owner reset to NO_OWNER");

  // ---- Scenario B: SIGNATURE_HELP owner is NOT closed (guard). ----
  bool show_pow_b = false;
  PopupOwner owner_b = NO_OWNER;
  run_wheel_over_gutter(&gui, &fc, &whd, SIGNATURE_HELP, &show_pow_b, &owner_b);
  printf("B: show_pow=%d owner=%d\n", show_pow_b, owner_b);
  check(show_pow_b == true && owner_b == SIGNATURE_HELP,
        "B: SIGNATURE_HELP popup untouched by the outside event (owner check intact)");

  delwin(gui.edw_context.ftw);
  delwin(gui.edw_context.lnw);

  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("TM-17: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-17: PASS\n");
  return 0;
}
