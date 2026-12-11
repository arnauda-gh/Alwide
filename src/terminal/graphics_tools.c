#include "graphics_tools.h"
#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <string.h>
#include "../data-management/encoding/utf8.h"
#include "../data-management/utf_8_extractor.h"

void countStringFrame(char* ch, int length, int* current_row, int* current_column, int* screen_max_width,
                      int tab_size) {
  assert(current_row != NULL);
  assert(current_column != NULL);

  const int line_length = (screen_max_width == NULL || *screen_max_width == 0) ? INT_MAX : *screen_max_width;

  int current_ch_index = 0;
  int current_line_length = 0;
  int max_line = 0;
  while (current_ch_index < length) {
    if (ch[current_ch_index] == '\n') {
      (*current_row)++;
      *current_column = 0;
      if (current_line_length > max_line) {
        max_line = current_line_length;
      }
      current_line_length = 0;
    }
    else {
      size_t consumed = 0;
      Char_U8 tmp_ch =
        readChar_U8FromUntrustedArray(ch + current_ch_index, (size_t)(length - current_ch_index), &consumed);
      current_ch_index += (consumed > 0) ? (int)consumed - 1 : 0;
      // TM-09: track display CELLS (charPrintSize), not characters, and reset
      // the column on SOFT WRAP too — otherwise *current_column holds the total
      // char count since the last newline instead of the last-row column, and
      // consumers using it as an X offset (signature-help highlight/suffix in
      // pow.c) print at a stuck/wrong cursor.
      const int cells = charPrintSize(tmp_ch, tab_size);
      if (current_line_length + cells > line_length) {
        if (current_line_length > max_line) {
          max_line = current_line_length;
        }
        current_line_length = 0;
        (*current_row)++;
        *current_column = 0;
      }
      current_line_length += cells;
      *current_column += cells;
    }
    current_ch_index++;
  }
  if (current_line_length > max_line) {
    max_line = current_line_length;
  }

  if (screen_max_width != NULL) {
    *screen_max_width = max_line;
  }
}

void printToNcursesNCharFromString(WINDOW* w, char* str, int n) {
  for (int i = 0; i < n && str[i] != '\0'; i++) {
    unsigned char c = (unsigned char)str[i];
    wprintw(w, "%c", iscntrl(c) ? ' ' : (char)c);
  }
}

void printToWindow(WINDOW* w, char* ch, int length, int offset_x, int offset_y, int line_length, int max_line_number,
                   int tab_size) {
  if (length == -1) {
    length = strlen(ch);
  }
  // TM-01: max_line_number is the TRUE number of rows available from offset_y
  // (caller-computed). Rows <= 0 mean nothing fits: print nothing. The old
  // 0 -> INT_MAX sentinel made the loop unbounded over server-controlled
  // strings, and wmove failures past the window bottom were SILENT: the cursor
  // stayed stuck and ncurses kept writing at it (corner-clipped on ncurses 6.6,
  // but content-corrupting and unstoppable). Every wmove is now checked and
  // printing aborts on the first failure.
  if (max_line_number <= 0) {
    return;
  }
  const Char_U8 space = readChar_U8FromCharArray(" ");

  if (wmove(w, offset_y, offset_x) == ERR) {
    return;
  }

  int current_row = 0;
  int current_ch_index = 0;
  int current_line_length = 0;
  while (current_ch_index < length && current_row < max_line_number) {

    if (ch[current_ch_index] == '\n') {
      current_line_length = 0;
      current_row++;
      if (current_row >= max_line_number) {
        break;
      }
      if (wmove(w, offset_y + current_row, offset_x) == ERR) {
        break;
      }
    }
    else {
      size_t consumed = 0;
      Char_U8 tmp_ch =
        readChar_U8FromUntrustedArray(ch + current_ch_index, (size_t)(length - current_ch_index), &consumed);
      current_ch_index += (consumed > 0) ? (int)consumed - 1 : 0;

      if (current_line_length + charPrintSize(tmp_ch, tab_size) > line_length) {
        current_line_length = 0;
        current_row++;
        if (current_row >= max_line_number) {
          break;
        }
        if (wmove(w, offset_y + current_row, offset_x) == ERR) {
          break;
        }
      }

      current_line_length += charPrintSize(tmp_ch, tab_size);

      if (tmp_ch.t[0] != '\t') {
        gui_printChar_U8ToNcurses(w, tmp_ch);
      }
      else {
        for (int i = 0; i < tab_size; i++) {
          gui_printChar_U8ToNcurses(w, space);
        }
      }
    }

    current_ch_index++;
  }
}

void gui_printChar_U8ToNcurses(WINDOW* w, Char_U8 ch) {
  Unicode cp = utf8_to_unicode(ch);
  if (isDangerousDisplayChar(cp)) {
    /* Render BiDi/control chars visibly as 1-cell reverse '?' (Trojan Source protection). */
    attr_t old_attrs = A_NORMAL;
    short old_pair = 0;
    wattr_get(w, &old_attrs, &old_pair, NULL);
    wattr_set(w, old_attrs | A_REVERSE, old_pair, NULL);
    waddch(w, '?');
    wattr_set(w, old_attrs, old_pair, NULL);
    return;
  }

  int size = sizeChar_U8(ch);
  if (size > 0) {
    waddnstr(w, ch.t, size);
  }
}
