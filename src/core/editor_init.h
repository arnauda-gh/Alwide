#ifndef ALWIDE_EDITOR_FILE_EXPLORER_H
#define ALWIDE_EDITOR_FILE_EXPLORER_H
#include <stdbool.h>
#include <stdio.h>
#include "editor_context.h"


void initDefaultContext(int file_count, EditorContext* ctx);
void setupFileExplorer(EditorContext* ctx);

#endif // ALWIDE_EDITOR_FILE_EXPLORER_H
