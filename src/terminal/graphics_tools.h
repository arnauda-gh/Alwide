#ifndef GRAPHICS_TOOLS_H
#define GRAPHICS_TOOLS_H

#include <ncurses.h>

#include "../data-management/utf_8_extractor.h"

/** Calculates the rows/columns a string occupies on screen (UTF-8, tab expansion). TM-09: *current_column is the
 * display-CELL column of the LAST row (reset on '\n' and soft wrap, via charPrintSize); *screen_max_width = widest row in cells. */
void countStringFrame(char* ch, int length, int* current_row, int* current_column, int* screen_max_width, int tab_size);

/**
 * Prints up to n characters from a string to an ncurses window.
 */
void printToNcursesNCharFromString(WINDOW* w, char* str, int n);

/** Robustly prints a string with wrapping and clipping (length -1 = NUL-terminated; line_length = wrap width; tab_size = spaces per tab).
 * TM-01: max_line_number = TRUE rows available from offset_y (no "unlimited" sentinel); rows <= 0 print nothing; the first failed wmove aborts. */
void printToWindow(WINDOW* w, char* ch, int length, int offset_x, int offset_y, int line_length, int max_line_number,
                   int tab_size);

/**
 * Prints a single UTF-8 character to an ncurses window.
 */
void gui_printChar_U8ToNcurses(WINDOW* w, Char_U8 ch);

#endif // GRAPHICS_TOOLS_H
