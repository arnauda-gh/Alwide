#ifndef ALWIDE_LSP_TOOLS_H
#define ALWIDE_LSP_TOOLS_H

#include "../../../data-management/file_management.h"
#include "../../../data-management/file_structure.h"
#include "../../../data-management/state_control.h"
#include "../../shared.h"
#include "../lsp_client.h"
#include "../lsp_dispatcher.h"

void applyTextEdit(LSP_Server* lsp, Cursor* cursor, LSP_TextEdit* text_edit, History** history_p,
                   PayloadStateChange *payload_state_change, LF_Tabulation* tab);


/**
 * Applies an array of text edits to the current cursor/file.
 * Edits are sorted bottom-to-top to ensure offsets remain valid during application.
 * The cursor position is tracked and updated based on the shifts.
 */
void applyTextEditsArray(LSP_Server* lsp, Cursor* cursor, LSP_TextEdit* edits, int edits_size, History** history_p,
                         PayloadStateChange *payload_state_change, LF_Tabulation* tab);

/**
 * LSP-09: true iff a server-originated absolute file target may be
 * opened/modified: realpath(target) (symlinks followed) must lie inside the
 * realpath'd workspace root (EditorContext pwd) with a boundary-respecting
 * prefix check. Nonexistent targets are confined via their parent directory.
 */
bool LSP_isServerTargetInWorkspace(struct EditorContext* ctx, const char* target_path);

/**
 * Applies a WorkspaceEdit across all targeted documents:
 * - Targets outside the workspace root are refused + notified (LSP-09).
 * - Active file: applied in memory without notification.
 * - Other open files: applied in memory (unsaved) with notification.
 * - Unopened regular files: opened in memory without switching focus, modified (unsaved), with notification.
 */
bool applyWorkspaceEditToFiles(ModuleContext* data, LSP_WorkspaceEdit* ws_edit);

int compareTextEdit(const void* e1_p, const void* e2_p);

int compareLSPPos(LSP_Position p1, LSP_Position p2);

LSP_Position calculateEndPos(LSP_Server* server, LSP_Position start, const char* text);


#endif // ALWIDE_LSP_TOOLS_H
