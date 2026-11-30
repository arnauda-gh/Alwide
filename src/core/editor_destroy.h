#ifndef ALWIDE_CORE_DESTROY_H
#define ALWIDE_CORE_DESTROY_H

#include <stdbool.h>
#include "editor_context.h"

bool dumpEditorStateToJson(const EditorContext* ctx, const char* out_path);
void finalizeEditor(EditorContext* ctx);

#endif // ALWIDE_CORE_DESTROY_H
