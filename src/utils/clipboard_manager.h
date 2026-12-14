#ifndef CLIPBOARD_MANAGER_H
#define CLIPBOARD_MANAGER_H

#include <stdbool.h>

#include "../data-management/file_management.h"
#include "../data-management/file_structure.h"

bool saveToClipBoard(Cursor begin, Cursor end);

/* Paste_error (optional, NULL-able): set when the paste hit an error —
 * Reader unavailable, broken descriptor, or the stall deadline expired
 * (content returned is then possibly incomplete). The caller decides the
 * User-facing policy (act_Paste notifies); the textbox path
 * (getClipboardText, data-management) has no EditorContext and stays
 * Stderr-only. */
Cursor loadFromClipBoard(FileContainer* fc, bool* paste_error);

int getClipboardText(char* buf, int max_len);

#endif // CLIPBOARD_MANAGER_H
