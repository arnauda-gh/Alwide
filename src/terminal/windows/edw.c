#include "edw.h"

#include <assert.h>
#include <libgen.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ttydefaults.h>
#include <unistd.h>

#include "../../core/editor_context.h"
#include "../../data-management/file_management.h"
#include "../../environnement/global_variables.h"
#include "../../utils/tools.h"
#include "../click_handler.h"
#include "../highlight.h"
#include "../key_management.h"
#include "../term_handler.h"
#include "gui_entities.h"
#include "pow.h"

void gui_initEDWContext(gui_EDW* context) {
  context->ftw = NULL; // File Text Window
  context->lnw = NULL; // Line Number Window
  context->pow = NULL; // Popup Window
  context->sbw = NULL; // Status Bar Window

  context->refresh_edw = true; // Need to reprint editor window
  context->show_sbw = true;    // Status bar visible by default
  context->sbw_hovered = false;
  context->sbw_button_hovered = false;
  context->length_line_number = 0;

  // popup init values
  context->show_pow = false;
  context->pow_owner = NO_OWNER;
  context->item_select_offset_y = 0;
  context->item_selected = 0;
  context->lastTextAnchor.row = 0;
  context->lastTextAnchor.column = 0;
  context->lastMousePosition.row = 0;
  context->lastMousePosition.column = 0;
}


void gui_resizeEDW(gui_Context* gui_context, int length_line_number) {
  gui_EDW* context = &gui_context->edw_context;

  if (length_line_number != -1) {
    context->length_line_number = length_line_number;
  }

  delwin(context->ftw);
  delwin(context->lnw);
  delwin(context->sbw);

  int height = LINES - gui_context->ofw_context.ofw_height;
  if (height < 1) {
    height = 1;
  }

  context->ftw = newwin(height, 0, gui_context->ofw_context.ofw_height,
                        context->length_line_number + 1 + gui_context->few_context.few_width);
  context->lnw = newwin(height, context->length_line_number + 1, gui_context->ofw_context.ofw_height,
                        gui_context->few_context.few_width);

  if (context->show_sbw) {
    context->sbw = newwin(1, getmaxx(context->ftw) + getmaxx(context->lnw), LINES - 1, getbegx(context->lnw));
    wbkgd(context->sbw, COLOR_PAIR(DEFAULT_COLOR_PAIR));
  }
  else {
    context->sbw = NULL;
  }

  wbkgd(context->ftw, COLOR_PAIR(DEFAULT_COLOR_PAIR));
  context->refresh_edw = true;
}


void printEditor_printLineNumber(gui_EDW* context, Cursor cursor, int screen_y, FileIdentifier file_cur, int row,
                                 WindowHighlightDescriptor* highlight_descriptor, int whd_offset) {
  char line_number[40];
  sprintf(line_number, "%d", file_cur.absolute_row);
  int lineNumberSize = strlen(line_number);

  NCURSES_PAIRS_T color = DEFAULT_COLOR_PAIR;
  attr_t attr = A_BOLD | A_ITALIC;


  LineMarker marker = gui_getMarkerForCurrentLine(row, highlight_descriptor, whd_offset, NULL);
  switch (marker) {
    case LSP_ERROR:
      color = ERROR_COLOR_PAIR;
      break;
    case LSP_WARNING:
      color = WARNING_COLOR_PAIR;
      break;
    case LSP_INFORMATION:
      color = INFO_COLOR_PAIR;
      break;
    default:
      attr = A_DIM;
      break;
  }

  wattr_set(context->lnw, attr, color, NULL);

  if (file_cur.absolute_row == cursor.file_id.absolute_row) {
    attr = A_BOLD;
    wattroff(context->lnw, A_DIM);
    wattron(context->lnw, A_BOLD);
  }
  else {
    attr = A_DIM;
  }

  wmove(context->lnw, row - screen_y, 0);
  for (int i = 0; i < getmaxx(context->lnw) - lineNumberSize - 1; i++) {
    wprintw(context->lnw, " ");
  }
  wprintw(context->lnw, "%s", line_number);
  wattr_set(context->lnw, attr, DEFAULT_COLOR_PAIR, NULL);
  wprintw(context->lnw, "│");
}


void printEditor_printFileContent(gui_EDW* context, Cursor cursor, Cursor select_cursor, int screen_x,
                                  WindowHighlightDescriptor* highlight_descriptor, FileIdentifier file_cur,
                                  const int column_count, int* whd_offset, int tab_size) {
  LineIdentifier begin_screen_line_cur =
    tryToReachAbsColumn(moduloLineIdentifierR(getLineForFileIdentifier(file_cur), 0), screen_x);
  LineIdentifier end_screen_line_cur = tryToReachAbsColumn(begin_screen_line_cur, screen_x + column_count - 3);

  int column = screen_x;
  while (end_screen_line_cur.absolute_column >= screen_x &&
         begin_screen_line_cur.absolute_column <= end_screen_line_cur.absolute_column &&
         screen_x + column_count - 3 >= column) {
    Char_U8 ch = getCharForLineIdentifier(begin_screen_line_cur);
    Cursor ch_cursor = cursorOf(file_cur, begin_screen_line_cur);

    int size = charPrintSize(ch, tab_size);
    // If the char is detected as not printable char.
    if (size <= 0) {
      ch = readChar_U8FromCharArray("�");
      size = 1;
    }

    // If a char of size 2 is at the end of the line replace it by '_' to avoid line overflow.
    if (size >= 2 && screen_x + column_count - 4 < column) {
      ch = readChar_U8FromCharArray("_");
      // TM-16: the '_' replacement occupies ONE cell — advance the column
      // counter by the cells actually printed, not by the replaced char's
      // size. Inert in the current geometry (the loop cap
      // screen_x + column_count - 3 >= column already forces the exit for any
      // column >= screen_x + column_count - 2, the '_' prints as 1 cell
      // regardless of `size`, and the '>' marker lands at the ncurses cursor
      // position, not at `column`; printEditor_printCursor's wchgat size comes
      // from charPrintSize, a different variable), but the accounting is now
      // correct by invariant instead of relying on the cap constant.
      size = 1;
    }

    // determine if the char is selected or not.
    bool selected_style =
      cursor_is_disabled(select_cursor) == false && cursor_is_inside(ch_cursor, select_cursor, cursor);
    // get current highlight.
    TextPartHighlightDescriptor* current_highlight =
      whd_tphd_forCursorWithOffsetIndex(highlight_descriptor, ch_cursor, whd_offset);


    // default style
    attr_t attr = A_NORMAL;
    NCURSES_PAIRS_T color = DEFAULT_COLOR_PAIR;

    // override default style if a textPartHighlight was found.
    if (current_highlight != NULL) {
      attr = current_highlight->attributes;
      color = current_highlight->color;
    }

    // add the offset if the current text is selected
    if (selected_style) {
      color += COLOR_HOVER_OFFSET;
    }

    // setting the char attribute.
    wattr_set(context->ftw, attr, color, 0);

    if (ch.t[0] == '\t') {
      Char_U8 space = readChar_U8FromInput(' ');
      for (int i = 0; i < tab_size; i++) {
        gui_printChar_U8ToNcurses(context->ftw, space);
      }
    }
    else {
      gui_printChar_U8ToNcurses(context->ftw, ch);
    }

    // move to next column
    begin_screen_line_cur.relative_column++;
    begin_screen_line_cur.absolute_column++;
    column += size;
  }

  // show empty line selected.
  if (begin_screen_line_cur.absolute_column == end_screen_line_cur.absolute_column &&
      hasElementAfterLine(end_screen_line_cur) == false) {
    if (cursor_is_disabled(select_cursor) == false &&
        cursor_is_inside(cursorOf(file_cur, begin_screen_line_cur), select_cursor, cursor)) {

      // if line selected
      wattr_set(context->ftw, A_NORMAL, DEFAULT_COLOR_HOVER_PAIR, 0);
      wprintw(context->ftw, " ");
      wattr_set(context->ftw, A_NORMAL, 0, NULL);
    }
  }

  // If the line is not fully display show '>'
  if (hasElementAfterLine(end_screen_line_cur)) {
    wattr_set(context->ftw, A_BOLD | A_UNDERLINE | A_DIM, DEFAULT_COLOR_PAIR, 0);
    wprintw(context->ftw, ">");
  }

  wprintw(context->ftw, "\n");
}


void printEditor_printCursor(gui_EDW* context, Cursor cursor, int screen_x, int screen_y,
                             WindowHighlightDescriptor* highlight_descriptor, const int line_count,
                             const int column_count, int tab_size) {
  // Check if cursor is in the screen and print it if needed.
  if (cursor.file_id.absolute_row >= screen_y && cursor.file_id.absolute_row < screen_y + line_count &&
      cursor.line_id.absolute_column >= screen_x - 1 && cursor.line_id.absolute_column <= screen_x + column_count - 3) {
    int x = getScreenXForCursor(cursor, screen_x, tab_size);
    wmove(context->ftw, cursor.file_id.absolute_row - screen_y, x);

    TextPartHighlightDescriptor* current_highlight = NULL;

    char size = 1;
    if (hasElementAfterLine(cursor.line_id) == true) {
      // Check the size of the the char which is under cursor.
      Cursor tmp = moveRight(cursor);
      size = charPrintSize(getCharForLineIdentifier(tmp.line_id), tab_size);
      int unused = 0;
      current_highlight = whd_tphd_forCursorWithOffsetIndex(highlight_descriptor, tmp, &unused);
    }
    else {
      int unused = 0;
      current_highlight = whd_tphd_forCursorWithOffsetIndex(highlight_descriptor, cursor, &unused);
    }


    attr_t attr = A_STANDOUT;
    NCURSES_PAIRS_T color = DEFAULT_COLOR_PAIR;

    if (current_highlight != NULL) {
      attr |= current_highlight->attributes;
      color = current_highlight->color;
    }

    wchgat(context->ftw, size, attr, color, NULL);
  }
}


void move_physical_cursor(gui_EDW* context, Cursor cursor, int screen_x, int screen_y, const int line_count,
                          const int column_count, int tab_size) {
  int ftw_x = getScreenXForCursor(cursor, screen_x, tab_size);
  if (cursor.file_id.absolute_row >= screen_y && cursor.file_id.absolute_row < screen_y + line_count && ftw_x >= 0 &&
      ftw_x <= getmaxx(context->ftw) - 3) {
    curs_set(1);
    int abs_y = cursor.file_id.absolute_row - screen_y + getbegy(context->ftw);
    int abs_x = ftw_x + getbegx(context->ftw);
    move(abs_y, abs_x);
  }
  else {
    curs_set(0);
  }
}


void gui_repaintEDW(gui_EDW* context, FileContainer* fc, WindowHighlightDescriptor* highlight_descriptor) {
  if (!context->refresh_edw) {
    return;
  }
  fprintf(stderr, "print EDW\n");
  wmove(context->ftw, 0, 0);
  FileIdentifier file_cur = fc->cursor.file_id;

  const int line_count = getmaxy(context->ftw);
  const int column_count = getmaxx(context->ftw);


  // ===============  FOR EACH LINE  ===============
  int whd_offset = 0;
  for (int row = fc->screen_y; row < fc->screen_y + line_count; row++) {
    // getting the row to print.
    file_cur = tryToReachAbsRow(file_cur, row);

    // if the row is couldn't be reached skip it.
    if (file_cur.absolute_row != row) {
      // show empty line number.
      wmove(context->lnw, row - fc->screen_y, 0);
      for (int i = 0; i < getmaxx(context->lnw); i++) {
        wprintw(context->lnw, " ");
      }

      // show ~ as content in file text window
      wattr_set(context->ftw, A_NORMAL, DEFAULT_COLOR_PAIR, NULL);
      wprintw(context->ftw, "~\n");

      continue;
    }

    // ===============  Print line number  ===============
    printEditor_printLineNumber(context, fc->cursor, fc->screen_y, file_cur, row, highlight_descriptor, whd_offset);


    // ===============  Print File Content  ===============
    printEditor_printFileContent(context, fc->cursor, fc->select_cursor, fc->screen_x, highlight_descriptor, file_cur,
                                 column_count, &whd_offset, LF_tab_size(fc->feature));
  }

  // ===============  Print Cursor  ===============
  // SC-01: value test, not #ifdef — constants.h guards the define so
  // -DSIMULATED_CURSOR=0 (Makefile knob SIMULATED=0) selects the physical
  // branch; the dual probes tests/c/test_sc_cursor_modes.c compile-verify both.
#if SIMULATED_CURSOR
  printEditor_printCursor(context, fc->cursor, fc->screen_x, fc->screen_y, highlight_descriptor, line_count,
                          column_count, LF_tab_size(fc->feature));
#else
  // TM-10: the bare cursor/screen_x/screen_y/tab_size identifiers never
  // existed in this scope — the branch was a dormant compile landmine, only
  // unreachable because SIMULATED_CURSOR was defined unconditionally in
  // constants.h. Use the FileContainer's fields (same values the simulated
  // branch above passes) so a SIMULATED_CURSOR=0 build exercises it again.
  move_physical_cursor(context, fc->cursor, fc->screen_x, fc->screen_y, line_count, column_count,
                       LF_tab_size(fc->feature));
#endif

  wnoutrefresh(context->lnw);
  wnoutrefresh(context->ftw);

  if (context->show_pow) {
    assert(context->pow != NULL);
    gui_printPopup(context, &fc->cursor, fc->lsp_datas.computed, LF_tab_size(fc->feature));
    wnoutrefresh(context->pow);
  }

  gui_repaintSBW(context, fc);

  context->refresh_edw = false;
}

int getEDW_LengthLineNumber(gui_Context* gui_context) { return gui_context->edw_context.length_line_number; }

bool gui_showEDWPopup(gui_Context* gui_context, int y, int x, int height, int width, PopupOwner owner) {
  delwin(gui_context->edw_context.pow);
  // TM-18: ncurses 6.6 silently returns NULL for negative begy/begx (and for
  // degenerate sizes at the screen edge), which drops the popup without a
  // trace — the LSP feature just vanishes. Clamp the anchors into the screen
  // and keep the window minimal so a failed layout degrades visibly instead.
  if (height < 1) {
    height = 1;
  }
  if (width < 1) {
    width = 1;
  }
  int begy = y - height + getbegy(gui_context->edw_context.ftw);
  int begx = x + getbegx(gui_context->edw_context.ftw) + 2;
  if (begy < 0) {
    begy = 0;
  }
  if (begx < 0) {
    begx = 0;
  }
  gui_context->edw_context.pow = newwin(height, width, begy, begx);

  gui_context->edw_context.show_pow = gui_context->edw_context.pow != NULL;
  if (gui_context->edw_context.show_pow) {
    gui_context->edw_context.pow_owner = owner;
  }
  gui_context->edw_context.refresh_edw = true;

  return gui_context->edw_context.show_pow;
}

bool gui_adaptEDWPopup(gui_Context* gui_context, int slice_x, int slice_y) {
  if (gui_context->edw_context.pow == NULL) {
    return false;
  }

  switch (gui_context->edw_context.pow_owner) {
    case NO_OWNER:
      // TO change with the value that you don't want to follow with scroll.
      return false;
    case DIAGNOSTICS:
      slice_x = 0;
    default:
      break;
  }

  if (slice_x == 0 && slice_y == 0) {
    return true;
  }

  const int x = getbegx(gui_context->edw_context.pow) - slice_x;
  const int y = getbegy(gui_context->edw_context.pow) - slice_y;
  const int width = getmaxx(gui_context->edw_context.pow);
  const int height = getmaxy(gui_context->edw_context.pow);

  delwin(gui_context->edw_context.pow);
  gui_context->edw_context.pow = newwin(height, width, y, x);

  gui_context->edw_context.show_pow = gui_context->edw_context.pow != NULL;
  if (gui_context->edw_context.pow) {
    gui_updateEDW(gui_context);
  }
  else {
    gui_context->edw_context.pow_owner = NO_OWNER;
  }

  return gui_context->edw_context.show_pow;
}

void gui_closeEDWPopup(gui_Context* gui_context) {
  gui_context->edw_context.show_pow = false;
  gui_context->edw_context.pow_owner = NO_OWNER;
  gui_updateEDW(gui_context);
}

void gui_switchSBW(gui_Context* gui_context) {
  gui_context->edw_context.show_sbw = !gui_context->edw_context.show_sbw;
  gui_resizeEDW(gui_context, -1);
}

void gui_repaintSBW(gui_EDW* context, FileContainer* fc) {
  if (context->sbw == NULL || !context->show_sbw || !fc) {
    return;
  }

  // Format left-aligned string: Path from CWD with smart truncation
  char left_str[256];
  if (fc->io_file.status == NONE || strlen(fc->io_file.path_abs) == 0) {
    snprintf(left_str, sizeof(left_str), " [New File]");
  }
  else {
    const char* path_to_use = fc->io_file.path_abs;
    char path_display[256];
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
      int cwd_len = strlen(cwd);
      if (strncmp(path_to_use, cwd, cwd_len) == 0) {
        const char* rel_path = path_to_use + cwd_len;
        if (*rel_path == '/') {
          rel_path++;
        }
        strncpy(path_display, rel_path, sizeof(path_display));
        path_display[sizeof(path_display) - 1] = '\0';
      }
      else {
        strncpy(path_display, path_to_use, sizeof(path_display));
        path_display[sizeof(path_display) - 1] = '\0';
      }
    }
    else {
      strncpy(path_display, path_to_use, sizeof(path_display));
      path_display[sizeof(path_display) - 1] = '\0';
    }

    // Truncate left-aligned path if it exceeds 45 characters
    int max_path_len = 45;
    int path_len = strlen(path_display);
    if (path_len > max_path_len) {
      char temp[256];
      int cut_index = path_len - max_path_len + 3; // +3 for "..."
      const char* slash = strchr(path_display + cut_index, '/');
      if (slash != NULL) {
        snprintf(temp, sizeof(temp), "...%s", slash);
      }
      else {
        snprintf(temp, sizeof(temp), "...%s", path_display + cut_index);
      }
      strncpy(path_display, temp, sizeof(path_display));
      path_display[sizeof(path_display) - 1] = '\0';
    }
    snprintf(left_str, sizeof(left_str), "%s", path_display);
  }

  // Format right-aligned string elements
  const char* lang = LF_label(fc->feature);
  int tab_size = LF_tab_size(fc->feature);
  bool use_space = LF_tab_use_space(fc->feature);

  // Sum byte counts across all FileNode blocks
  int total_bytes = 0;
  FileNode* fn = fc->root;
  while (fn != NULL) {
    total_bytes += fn->byte_count;
    fn = fn->next;
  }

  char size_str[32];
  if (total_bytes < 1024) {
    snprintf(size_str, sizeof(size_str), "%d B", total_bytes);
  }
  else if (total_bytes < 1024 * 1024) {
    snprintf(size_str, sizeof(size_str), "%.1f KB", total_bytes / 1024.0);
  }
  else {
    snprintf(size_str, sizeof(size_str), "%.1f MB", total_bytes / (1024.0 * 1024.0));
  }

  int total_lines = sizeFileNode(fc->root);

  char status_str[512];
  snprintf(status_str, sizeof(status_str), "%s  •  %d %s  •  %s  • %4d lines  • %4d:%-3d", lang ? lang : "Plain Text",
           tab_size, use_space ? "sp" : "tb", size_str, total_lines, cursor_row(fc->cursor), cursor_col(fc->cursor));

  // Use countStringFrame to get the real screen column size of the right-aligned status string
  int rows = 0;
  int cols = 0;
  countStringFrame(status_str, strlen(status_str), &rows, &cols, NULL, tab_size);
  int str_len = cols;

  int width = getmaxx(context->ftw) + getmaxx(context->lnw);

  werase(context->sbw);
  wattron(context->sbw, COLOR_PAIR(STATUS_BAR_COLOR_PAIR));

  // fill the window with space with style.
  wmove(context->sbw, 0, 0);
  whline(context->sbw, ' ', width);

  // Measure button width dynamically
  int button_rows = 0;
  int button_cols = 0;
  countStringFrame(STATUS_BAR_BUTTON_TEXT, strlen(STATUS_BAR_BUTTON_TEXT), &button_rows, &button_cols, NULL, tab_size);

  // REVIEW-TM12-REVIEW (defect #2): the button cells [0, button_cols) are
  // inviolable for every width >= button_cols + 1 — neither the status nor the
  // left text may paint over them (they stay clickable). Only below that width
  // does the extreme-narrow ladder sacrifice the button (see x_right below).
  const int left_start = button_cols + 1;
  if (width >= left_start) {
    // Print the switch button with hover animation
    if (context->sbw_button_hovered) {
      wattron(context->sbw, A_REVERSE | A_BOLD);
      mvwaddstr(context->sbw, 0, 0, STATUS_BAR_BUTTON_TEXT);
      wattroff(context->sbw, A_REVERSE | A_BOLD);
    }
    else {
      mvwaddstr(context->sbw, 0, 0, STATUS_BAR_BUTTON_TEXT);
    }
  }

  // REVIEW-TM12-REVIEW (defect #3): segment-aware status truncation — waddstr
  // must NEVER raw-clip at the window edge. Ladder (keep priority
  // R:C > lang > lines > size > tab, i.e. drop order tab -> size -> lines;
  // each drop removes the segment and its following separator, the remaining
  // separators stay exact):
  //   full (lang+tab+size+lines+R:C) -> drop tab -> drop size -> minimum
  //   keep-set (lang + R:C). While cols > budget, drop the lowest-priority
  //   segment; a dropped result that fits is marked with a trailing "…" when a
  //   spare cell allows; when even the minimum keep-set exceeds the budget, do
  //   a cell-aware leading-"…" clip (charPrintSize cells — TM-09 precedent —
  //   cut at character boundaries via readChar_U8FromUntrustedArray, TM-12's
  //   walk-back pattern).
  char status_no_tab[512];
  snprintf(status_no_tab, sizeof(status_no_tab), "%s  •  %s  • %4d lines  • %4d:%-3d", lang ? lang : "Plain Text", size_str,
           total_lines, cursor_row(fc->cursor), cursor_col(fc->cursor));
  char status_no_tab_size[512];
  snprintf(status_no_tab_size, sizeof(status_no_tab_size), "%s  •  %4d lines  • %4d:%-3d", lang ? lang : "Plain Text", total_lines,
           cursor_row(fc->cursor), cursor_col(fc->cursor));
  char status_min_keep[512];
  snprintf(status_min_keep, sizeof(status_min_keep), "%s  •  %4d:%-3d", lang ? lang : "Plain Text", cursor_row(fc->cursor),
           cursor_col(fc->cursor));

  char* ladder[4] = {status_str, status_no_tab, status_no_tab_size, status_min_keep};
  int ladder_cells[4];
  for (int rung_i = 0; rung_i < 4; rung_i++) {
    int rung_rows = 0;
    int rung_cols = 0;
    countStringFrame(ladder[rung_i], strlen(ladder[rung_i]), &rung_rows, &rung_cols, NULL, tab_size);
    ladder_cells[rung_i] = rung_cols;
  }

  // x_right: TM-12 clamped to 0 (the status won over the button — defect #2);
  // the review floors it at left_start so the status starts after the
  // button+gap zone. Below left_start the extreme-narrow ladder takes the
  // whole row from column 0 — button sacrificed, documented trade-off.
  int x_right;
  if (width < left_start) {
    x_right = 0;
  }
  else {
    x_right = width - str_len;
    if (x_right < left_start) {
      x_right = left_start;
    }
  }
  const int budget = width - x_right;

  if (budget > 0) {
    int rung = 0;
    while (rung < 3 && ladder_cells[rung] > budget) {
      rung++; // drop the lowest-priority segment that is still present
    }
    char shown[520];
    if (ladder_cells[rung] > budget) {
      // Even the minimum keep-set does not fit: leading-"…" cell-aware clip.
      shown[0] = '\xe2';
      shown[1] = '\x80';
      shown[2] = '\xa6'; // "…" (U+2026, one cell)
      const int len = (int)strlen(ladder[rung]);
      int used = 1; // the ellipsis itself occupies one cell
      int i = 0;
      while (i < len) {
        size_t consumed = 0;
        Char_U8 ch = readChar_U8FromUntrustedArray(ladder[rung] + i, (size_t)(len - i), &consumed);
        const int cells = charPrintSize(ch, tab_size);
        if (used + cells > budget) {
          break; // never split a character: cut at its boundary
        }
        used += cells;
        i += (consumed > 0) ? (int)consumed : 1;
      }
      memcpy(shown + 3, ladder[rung], (size_t)i);
      shown[3 + i] = '\0';
    }
    else {
      strcpy(shown, ladder[rung]);
      if (rung > 0 && ladder_cells[rung] < budget) {
        strcat(shown, "\xe2\x80\xa6"); // mark the cut point when a cell is spare
      }
    }

    // print the right-aligned text — shown never exceeds `budget` cells from
    // x_right, so waddstr can never clip at the window edge (defect #3).
    wmove(context->sbw, 0, x_right);
    waddstr(context->sbw, shown);
  }

  // TM-12: truncate left_str (+ the " *" edited marker) to the cells left of
  // the status so a long path never paints under it — and the marker never
  // disappears under it either. Bytes >= display cells (ASCII 1:1; a wide char
  // is 3-4 bytes for 1-2 cells), so a byte budget can never overflow the cell
  // budget; walk back over continuation bytes so the cut never splits a UTF-8
  // sequence. Paths are arbitrary bytes — on invalid UTF-8 the walk-back
  // degrades to an empty string, still safe.
  // REVIEW-TM12-REVIEW (defect #1): the budget loses one more cell — the
  // guaranteed gap between the left text and the status start, so the " *"
  // marker never touches the language. (Considered alternative: pin the marker
  // right after the button instead — rejected to keep the marker attached to
  // its path, per the approved spec.)
  const int left_budget = x_right - left_start - 1;
  if (left_budget > 0) {
    const char* edited = isFileEdited(fc) ? " *" : "";
    if ((int)strlen(edited) > left_budget) {
      edited = ""; // marker does not fit — drop it before eating path cells
    }
    const int path_budget = left_budget - (int)strlen(edited);
    if ((int)strlen(left_str) > path_budget) {
      int len = path_budget;
      while (len > 0 && ((unsigned char)left_str[len] & 0xC0) == 0x80) {
        len--; // first dropped byte continues a sequence — back up to its lead
      }
      left_str[len] = '\0';
    }
    mvwprintw(context->sbw, 0, left_start, "%s%s", left_str, edited);
  }

  wattroff(context->sbw, COLOR_PAIR(STATUS_BAR_COLOR_PAIR));

  wnoutrefresh(context->sbw);
}
