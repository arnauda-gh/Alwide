// SC-01 discrimination probe (headless newterm, pattern of
// tests/c/test_tm18_popup_geometry.c) — ONE source, compiled TWICE:
//   test_sc_sim  (default build)              — asserts SIMULATED mode behavior
//   test_sc_real (-DSIMULATED_CURSOR=0 link)  — asserts REAL mode behavior
// The #if below picks the assertions for the mode the probe was compiled in;
// the Makefile links test_sc_real against an edw.o built with the same flag.
// A mode-MISMATCHED build (probe assertions vs. edw.o behavior) MUST fail this
// probe — that is the discrimination: the SIM/REAL observables are mutually
// exclusive, so wrong-mode linkage cannot pass.
//
// SC-01 history: SIMULATED_CURSOR used to be an unconditional valueless
// #define (constants.h), so the #else branch of gui_repaintEDW — repaired by
// TM-10 (4431437) to call move_physical_cursor — was a dormant compile
// landmine nobody had compiled since. The value guard in constants.h + the
// SIMULATED=0 Makefile knob make both modes selectable; this probe makes both
// modes compile-verified AND behavior-verified forever.
//
// Setup mirrors the app's new-file path: createRoot (empty buffer) +
// insertCharArrayAtCursor("AB") + goToBegin, screen_x/screen_y = 1 (as
// setupFileContainer), curs_set(0) like term_handler.c's init, then the REAL
// gui_repaintEDW render path + doupdate over a captured output stream.
//
// Observables (xterm-256color terminfo, forced for determinism):
//   SIM  mode: printEditor_printCursor wchgat's the cursor cell A_STANDOUT ->
//     the stream carries the standout SGR parameter (7). ncurses merges
//     attribute transitions into combined SGR lists (observed: \x1b[0;7m for
//     the cell, NOT bare smso \x1b[7m), so the check is an SGR-parameter scan,
//     not a substring search. No other A_STANDOUT source exists on this render
//     path (content/line numbers use A_NORMAL/A_BOLD/A_ITALIC/A_DIM/
//     A_UNDERLINE), so standout presence == the simulated cell was painted.
//     A REAL-mode edw.o here -> no standout anywhere -> FAIL.
//   REAL mode: move_physical_cursor runs curs_set(1) -> the stream carries the
//     show-cursor sequence \x1b[?25h (cnorm; the SIM stream only ever has
//     \x1b[?25l from the app-parity curs_set(0)). And NO standout SGR (no
//     simulated cell). A SIM-mode edw.o here -> standout present, no cnorm ->
//     FAIL (both checks).
//
// Honest scope — cursor POSITIONING in REAL mode: move_physical_cursor's
// move(abs_y, abs_x) targets stdscr, but the app's frame order
// (gui_repaintGUI: wnoutrefresh(stdscr) -> gui_repaintEDW -> doupdate) ends
// the frame with wnoutrefresh(ftw), and ncurses only flushes a cursor position
// from the LAST-refreshed window — verified in scratch: a post-move
// wnoutrefresh(stdscr) DOES emit cup \x1b[<r>;<c>H, the app order does not.
// So REAL mode verifiably SHOWS the hardware cursor (cnorm) but leaves it
// wherever the last paint left it, not at the file cursor — a latent defect
// of the dormant branch, documented in analysis/fixlog/REVIEW-SC-01.md. The
// probe asserts exactly what the code verifiably does, no more.
//
// Build/run: make test_sc_sim test_sc_real && ./build/test_sc_sim && ./build/test_sc_real
//   (exit 0 = PASS; SC_DUMP=1 dumps the captured stream for debugging)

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
#include "environnement/constants.h"
#include "io-management/workspace_settings.h"
#include "terminal/term_handler.h"
#include "terminal/windows/edw.h"
#include "terminal/windows/gui_entities.h"

#if SIMULATED_CURSOR != 0 && SIMULATED_CURSOR != 1
#error "SC-01: SIMULATED_CURSOR must be 0 or 1 (see the constants.h value guard)"
#endif

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_tm18_popup_geometry.c.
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

// Read the whole captured ncurses output stream from disk (call BEFORE
// endwin). NOTE: read through a FRESH handle — doupdate()'s bytes land in the
// file, but the newterm output FILE*'s own position counter can lag them
// (observed: ftell == 0 while the file already holds the full stream), so
// trusting the FILE* would silently assert on an empty buffer.
static char* read_stream(const char* path, long* out_len) {
  FILE* f = fopen(path, "r");
  if (f == NULL) {
    *out_len = 0;
    return NULL;
  }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  char* buf = malloc((size_t)n + 1);
  if (buf == NULL) {
    fclose(f);
    *out_len = 0;
    return NULL;
  }
  *out_len = (long)fread(buf, 1, (size_t)n, f);
  buf[*out_len] = '\0';
  fclose(f);
  return buf;
}

// Scan the captured stream for an SGR sequence carrying the standout-ON
// parameter (exact "7"; 27 = standout-off does not count). ncurses merges
// attribute transitions (\x1b[0;7m observed), so bare-smso substring search
// misses the simulated cell.
static bool stream_has_standout(const char* s, long n) {
  for (long i = 0; i + 2 < n; i++) {
    if (s[i] != '\x1b' || s[i + 1] != '[') {
      continue;
    }
    long j = i + 2;
    while (j < n && ((s[j] >= '0' && s[j] <= '9') || s[j] == ';')) {
      j++;
    }
    if (j >= n || s[j] != 'm') {
      continue; // not a parameter-only SGR (e.g. ?25h, H, d) — skip
    }
    const char* p = s + i + 2;
    long plen = j - (i + 2);
    for (long k = 0; k < plen;) {
      long e = k;
      while (e < plen && p[e] != ';') {
        e++;
      }
      if (e - k == 1 && p[k] == '7') {
        return true;
      }
      k = e + 1;
    }
    i = j;
  }
  return false;
}

int main(void) {
  // Line-buffer stdout: LeakSanitizer's _exit() on leak reports runs BEFORE
  // glibc's stdio flush (same note as tests/c/test_tm01_print_bounds.c).
  setvbuf(stdout, NULL, _IOLBF, 0);

  printf("SC probe built with SIMULATED_CURSOR=%d\n", SIMULATED_CURSOR);

  char out_path[] = "/tmp/alwide_sc_probe_out_XXXXXX";
  char in_path[] = "/tmp/alwide_sc_probe_in_XXXXXX";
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
  // Force the terminfo so smso/cup byte sequences are deterministic
  // (headless capture file — the ambient TERM is irrelevant).
  setenv("TERM", "xterm-256color", 1);
  SCREEN* sp = newterm(getenv("TERM"), of, inf);
  if (sp == NULL) {
    printf("SKIP: newterm failed (no usable terminfo for %s)\n", getenv("TERM"));
    endwin();
    return 0;
  }
  set_term(sp);

  if (has_colors()) {
    start_color();
    init_pair(DEFAULT_COLOR_PAIR, COLOR_WHITE, COLOR_BLACK);
  }
  // App parity: term_handler hides the hardware cursor at init; SIM keeps it
  // hidden, REAL re-shows it via move_physical_cursor's curs_set(1).
  curs_set(0);

  // Gutter lnw at x [1,7), editor ftw at (2,7) 10x40 — offset from the origin
  // so the REAL mode's ABSOLUTE cup target is distinct from window-relative
  // coordinates.
  gui_Context gui;
  memset(&gui, 0, sizeof(gui));
  gui.edw_context.lnw = newwin(10, 6, 2, 1);
  gui.edw_context.ftw = newwin(10, 40, 2, 7);
  gui.edw_context.sbw = NULL;
  gui.edw_context.show_sbw = false;
  gui.edw_context.show_pow = false;
  gui.edw_context.pow = NULL;
  gui.edw_context.refresh_edw = true;
  if (gui.edw_context.lnw == NULL || gui.edw_context.ftw == NULL) {
    printf("SKIP: newwin failed for the probe windows\n");
    endwin();
    remove(out_path);
    remove(in_path);
    return 0;
  }

  // New-file buffer with content "AB", cursor back at (row, col 0) — the
  // minimal structure gui_repaintEDW can render (createRoot + insert are the
  // app's own APIs; setupFileContainer mirrors screen_x/screen_y = 1).
  FileContainer fc;
  memset(&fc, 0, sizeof(fc));
  fc.feature = &default_feature;
  fc.cursor = createRoot(fc.io_file, LF_tab(fc.feature));
  char content[] = "AB";
  fc.cursor = insertCharArrayAtCursor(fc.cursor, content, LF_tab(fc.feature));
  fc.cursor = goToBegin(fc.cursor);
  fc.select_cursor = cursor_disable(fc.cursor);
  fc.screen_x = 1;
  fc.screen_y = 1;
  fc.root = fc.cursor.file_id.file;

  WindowHighlightDescriptor whd;
  memset(&whd, 0, sizeof(whd)); // size == 0 -> no highlight descriptors

  // ---- The real render path under test (the #if dispatch in gui_repaintEDW). ----
  gui_repaintEDW(&gui.edw_context, &fc, &whd);
  if (getenv("SC_DEBUG") != NULL) {
    char dbg[64] = {0};
    for (int r = 0; r < 3; r++) {
      memset(dbg, 0, sizeof(dbg));
      wmove(gui.edw_context.ftw, r, 0);
      winnstr(gui.edw_context.ftw, dbg, 40);
      printf("SC_DEBUG ftw row %d: [%s]\n", r, dbg);
    }
    memset(dbg, 0, sizeof(dbg));
    wmove(gui.edw_context.lnw, 0, 0);
    winnstr(gui.edw_context.lnw, dbg, 6);
    printf("SC_DEBUG lnw row 0: [%s]\n", dbg);
    printf("SC_DEBUG cursor: abs_row=%d rel_row=%d abs_col=%d screen_x=%d screen_y=%d root=%p\n",
           fc.cursor.file_id.absolute_row, fc.cursor.file_id.relative_row, fc.cursor.line_id.absolute_column,
           fc.screen_x, fc.screen_y, (void*)fc.root);
  }
  doupdate();

  long stream_len = 0;
  char* stream = read_stream(out_path, &stream_len);
  if (stream == NULL) {
    printf("SKIP: cannot buffer the captured stream\n");
    endwin();
    delwin(gui.edw_context.ftw);
    delwin(gui.edw_context.lnw);
    remove(out_path);
    remove(in_path);
    return 0;
  }
  if (getenv("SC_DUMP") != NULL) {
    printf("---- stream (%ld bytes) ----\n", stream_len);
    fwrite(stream, 1, (size_t)stream_len, stdout);
    printf("\n---- end stream ----\n");
  }

#if SIMULATED_CURSOR
  // SIMULATED mode: the cursor cell is painted as an A_STANDOUT cell.
  check(stream_has_standout(stream, stream_len),
        "SIM: simulated cursor cell painted (standout SGR param 7 in the stream) — a REAL-mode "
        "edw.o here has no standout and FAILS");
#else
  // REAL mode: no simulated cell anywhere, and move_physical_cursor's curs_set(1)
  // shows the hardware cursor (cnorm \x1b[?25h; see the header note on the
  // positioning gap — the move() itself is not flushable in the app frame order).
  check(!stream_has_standout(stream, stream_len),
        "REAL: no simulated cursor cell (no standout SGR) — a SIM-mode edw.o here paints one and FAILS");
  check(strstr(stream, "\x1b[?25h") != NULL, "REAL: hardware cursor shown (cnorm \\x1b[?25h from curs_set(1))");
#endif

  free(stream);
  destroyFullFile(fc.root);
  delwin(gui.edw_context.ftw);
  delwin(gui.edw_context.lnw);
  endwin();
  remove(out_path);
  remove(in_path);

  if (failures > 0) {
    printf("SC: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("SC: PASS (SIMULATED_CURSOR=%d)\n", SIMULATED_CURSOR);
  return 0;
}