#ifndef CLIPBOARD_MANAGER_H
#define CLIPBOARD_MANAGER_H

#include "../data-management/file_management.h"
#include "../data-management/file_structure.h"

bool saveToClipBoard(Cursor begin, Cursor end);

Cursor loadFromClipBoard(FileContainer* fc);

int getClipboardText(char* buf, int max_len);

#endif // CLIPBOARD_MANAGER_H
