#ifndef GRAPHICS_TOOLS_H
#define GRAPHICS_TOOLS_H

#include <ncurses.h>

#include "../data-management/utf_8_extractor.h"

/**
 * Calculates the number of rows and columns a string will occupy on screen.
 * Handles UTF-8 characters and tab expansion.
 *
 * TM-09: *current_column is the display-CELL column of the LAST row of the
 * string (reset on '\n' AND on soft wrap), not a total char count. Cells are
 * counted via charPrintSize (wide chars = 2, tabs = tab_size), so the value
 * is directly usable as an ncurses X offset. *screen_max_width is overwritten
 * with the widest row (in cells) when non-NULL.
 */
void countStringFrame(char* ch, int length, int* current_row, int* current_column, int* screen_max_width, int tab_size);

/**
 * Prints up to n characters from a string to an ncurses window.
 */
void printToNcursesNCharFromString(WINDOW* w, char* str, int n);

/**
 * Robustly prints a string to an ncurses window with wrapping and clipping.
 * @param w The ncurses window
 * @param ch The string to print
 * @param length Length of the string (-1 for NUL-terminated)
 * @param offset_x Starting X position
 * @param offset_y Starting Y position
 * @param line_length Maximum width of a line before wrapping
 * @param max_line_number TRUE number of rows available from offset_y; rows <= 0
 *        print nothing (TM-01: there is no "unlimited" sentinel — printing
 *        aborts at the first row that does not fit or at the first failed wmove)
 * @param tab_size Number of spaces per tab
 */
void printToWindow(WINDOW* w, char* ch, int length, int offset_x, int offset_y, int line_length, int max_line_number,
                   int tab_size);

/**
 * Prints a single UTF-8 character to an ncurses window.
 */
void gui_printChar_U8ToNcurses(WINDOW* w, Char_U8 ch);

#endif // GRAPHICS_TOOLS_H
