#include "lsp_tools.h"

#include <libgen.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../../../data-management/encoding/utf16.h"
#include "../../../data-management/file_management.h"
#include "../../../environnement/global_variables.h"
#include "../../../utils/logger.h"
#include "../../tree-sitter/tree_manager.h"

void applyTextEdit(LSP_Server* lsp, Cursor* cursor, LSP_TextEdit* text_edit, History** history_p,
                   PayloadStateChange *payload_state_change, LF_Tabulation* tab) {
  // LSP-10: malformed server edits (payload without a usable "newText") carry
  // new_text == NULL. Skip them entirely: inserting "" would silently delete
  // the range, and there is no valid text to insert anyway.
  if (text_edit->new_text == NULL) {
    return;
  }

  // As a text edit can represent a "replacement" we have to handle this deleting old text and inserting new text after.
  // Delete part
  *cursor = LSP_tryToReachCursorForLSPPosition(lsp, *cursor, text_edit->range.pos1);
  Cursor end = LSP_tryToReachCursorForLSPPosition(lsp, *cursor, text_edit->range.pos2);
  deleteSelectionWithState(history_p, cursor, &end, payload_state_change);
  // insert part
  *cursor = insertCharArrayAtCursorWithState(history_p, *cursor, text_edit->new_text, payload_state_change, tab);
}

void applyTextEditsArray(LSP_Server* lsp, Cursor* cursor, LSP_TextEdit* edits, int edits_size, History** history_p,
                         PayloadStateChange *payload_state_change, LF_Tabulation* tab) {
  if (edits_size <= 0) {
    return;
  }

  // Sort edits from bottom to top to avoid offset issues
  qsort(edits, edits_size, sizeof(LSP_TextEdit), compareTextEdit);

  // Tracker for the cursor position (0-based LSP)
  LSP_Position tracker = LSP_pos_from_cursor(lsp, *cursor);

  for (int i = 0; i < edits_size; i++) {
    // LSP-10: skip malformed edits (new_text == NULL) before any tracker
    // arithmetic — they are not applied, so the cursor must not shift for them.
    if (edits[i].new_text == NULL) {
      continue;
    }

    LSP_Position edit_start = edits[i].range.pos1;
    LSP_Position edit_end = edits[i].range.pos2;
    LSP_Position new_text_end = calculateEndPos(lsp, edit_start, edits[i].new_text);

    // Apply the edit
    applyTextEdit(lsp, cursor, &edits[i], history_p, payload_state_change, tab);

    // Track the cursor shift
    if (compareLSPPos(tracker, edit_end) >= 0) {
      // Tracker is AFTER or AT the end of the original edit range
      if (tracker.row == edit_end.row) {
        // Tracker is on the same line as the end of the edit
        tracker.column = new_text_end.column + (tracker.column - edit_end.column);
      }
      tracker.row += (new_text_end.row - edit_end.row);
    }
    else if (compareLSPPos(tracker, edit_start) > 0) {
      // Tracker is INSIDE the edit range
      // Move tracker to the end of the new text
      tracker = new_text_end;
    }
  }

  // Restore cursor at tracked position
  *cursor = LSP_tryToReachCursorForLSPPosition(lsp, *cursor, tracker);
}

static bool listContainsName(const char* buf, const char* name) {
  if (buf == NULL || name == NULL || name[0] == '\0') {
    return false;
  }

  size_t name_len = strlen(name);
  const char* found = strstr(buf, name);
  while (found != NULL) {
    bool start_ok = (found == buf) || (found >= buf + 2 && found[-2] == ',' && found[-1] == ' ');
    bool end_ok = (found[name_len] == '\0') || (found[name_len] == ',' && found[name_len + 1] == ' ');
    if (start_ok && end_ok) {
      return true;
    }
    found = strstr(found + 1, name);
  }
  return false;
}

static void appendUniqueName(char* buf, size_t buf_size, const char* name) {
  if (buf == NULL || buf_size == 0 || name == NULL || name[0] == '\0') {
    return;
  }

  if (listContainsName(buf, name)) {
    return;
  }

  size_t len = strlen(buf);
  if (len >= buf_size - 1) {
    return;
  }
  snprintf(buf + len, buf_size - len, "%s%s", (len > 0) ? ", " : "", name);
}

/* Avoid passing a NULL TSTree to ts_tree_edit() on background or newly opened tabs. */
static PayloadStateChange buildSafeFilePayload(FileContainer* fc, TS_Data* inactive_ts) {
  TS_Data* ts_ptr = (fc->highlight_data.tree != NULL) ? &fc->highlight_data : inactive_ts;
  return getPayloadStateChange(ts_ptr, &fc->lsp_datas);
}

/*
 * LSP-09: workspace confinement for server-originated file targets.
 *
 * Workspace root: the editor's root folder (EditorContext pwd), initialized
 * from workspace_settings.dir_path (`al <dir>`) or $PWD — the same source
 * sent to servers as rootUri/workspaceFolders (lsp_handler.c sendInit).
 *
 * Policy (deny + notify): a target is allowed iff realpath(target) — symlinks
 * followed, so a symlink escape resolves outside and is refused — lies inside
 * the realpath'd workspace root, using a boundary-respecting prefix check
 * ("<root>/x" is inside; "<root>2/x" is NOT, even though the root string is a
 * prefix of it). Nonexistent targets are confined via their resolved parent
 * directory; they still must exist to be opened/modified (the callers'
 * stat/S_ISREG checks are unchanged), so applyEdit file creation remains
 * unsupported — same as before the fix.
 *
 * Returns true iff target_path may be opened/modified on the server's behalf.
 */
bool LSP_isServerTargetInWorkspace(struct EditorContext* ctx, const char* target_path) {
  if (ctx == NULL || target_path == NULL || target_path[0] != '/') {
    return false;
  }

  char root[PATH_MAX];
  if (realpath(ctx->pwd.path, root) == NULL) {
    return false; /* No usable workspace root -> fail closed. */
  }
  size_t root_len = strlen(root);
  while (root_len > 1 && root[root_len - 1] == '/') {
    root[--root_len] = '\0';
  }

  char resolved[PATH_MAX];
  if (realpath(target_path, resolved) == NULL) {
    /* Target does not exist: confine via its parent directory instead. */
    char parent_copy[PATH_MAX];
    snprintf(parent_copy, sizeof(parent_copy), "%s", target_path);
    char* parent_dir = dirname(parent_copy);
    if (parent_dir == NULL || realpath(parent_dir, resolved) == NULL) {
      return false;
    }
  }

  if (strcmp(resolved, root) == 0) {
    return true;
  }
  return strncmp(resolved, root, root_len) == 0 && resolved[root_len] == '/';
}

/*
 * Multi-file LSP WorkspaceEdit policy:
 * - Targets are confined to the workspace root (LSP-09): out-of-workspace
 *   targets (incl. symlink escapes) are refused + notified, never opened.
 * - Active buffer: edit silently in memory.
 * - Other open buffers: edit in memory (unsaved) and notify.
 * - Unopened regular files: open without stealing focus, edit (unsaved), and notify.
 */
bool applyWorkspaceEditToFiles(ModuleContext* data, LSP_WorkspaceEdit* ws_edit) {
  if (!data || !data->files_state.files || !data->files_state.size || !data->files_state.current_file_index ||
      !ws_edit || ws_edit->document_changes_count <= 0) {
    return false;
  }

  int active_idx = *data->files_state.current_file_index;
  bool applied_any = false;
  bool active_modified = false;
  bool opened_any = false;

  int other_open_count = 0;
  char other_open_names[512] = {0};
  int newly_opened_count = 0;
  char newly_opened_names[512] = {0};

  TS_Data inactive_ts = {.is_active = false, .tree = NULL};
  bool dummy_refresh_ofw = false;
  bool dummy_refresh_local = false;
  bool* refresh_ofw_ptr =
    (data->view_port.gui != NULL) ? &data->view_port.gui->ofw_context.refresh_ofw : &dummy_refresh_ofw;
  bool* refresh_local_ptr =
    (data->files_state.refresh_local_vars != NULL) ? data->files_state.refresh_local_vars : &dummy_refresh_local;

  for (int i = 0; i < ws_edit->document_changes_count; i++) {
    LSP_TextDocumentEdit* doc_edit = &ws_edit->document_changes[i];
    if (doc_edit->edits_count <= 0 || doc_edit->text_document.file_name[0] != '/') {
      continue;
    }

    // LSP-09: confine server-supplied targets to the workspace root — a
    // malicious/compromised server must not open or modify arbitrary files
    // (deny + notify; see LSP_isServerTargetInWorkspace).
    if (!LSP_isServerTargetInWorkspace(data->editor_context, doc_edit->text_document.file_name)) {
      notifyUser(data->editor_context, LOG_WARNING, "LSP-09: refused out-of-workspace LSP edit target: %s",
                 doc_edit->text_document.file_name);
      continue;
    }

    char canonical_path[PATH_MAX];
    if (realpath(doc_edit->text_document.file_name, canonical_path) == NULL) {
      snprintf(canonical_path, sizeof(canonical_path), "%s", doc_edit->text_document.file_name);
    }

    int idx = -1;
    int file_count = *data->files_state.size;
    FileContainer* files = *data->files_state.files;
    for (int j = 0; j < file_count; j++) {
      if (strcmp(files[j].io_file.path_abs, canonical_path) == 0) {
        idx = j;
        break;
      }
    }

    char path_copy[PATH_MAX];
    snprintf(path_copy, sizeof(path_copy), "%s", canonical_path);
    const char* bname = basename(path_copy);

    if (idx >= 0) {
      FileContainer* fc = &files[idx];
      LSP_Server* lsp = getLSPServerForLanguage(&lsp_servers, fc->lsp_datas.lang_id);
      PayloadStateChange fc_payload = buildSafeFilePayload(fc, &inactive_ts);
      applyTextEditsArray(lsp, &fc->cursor, doc_edit->edits, doc_edit->edits_count, &fc->history_frame, &fc_payload,
                          LF_tab(fc->feature));
      applied_any = true;

      if (idx == active_idx) {
        active_modified = true;
      }
      else {
        *refresh_ofw_ptr = true;
        if (!listContainsName(newly_opened_names, bname)) {
          other_open_count++;
          appendUniqueName(other_open_names, sizeof(other_open_names), bname);
        }
      }
    }
    else {
      struct stat st;
      if (stat(canonical_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        notifyUser(data->editor_context, LOG_WARNING, "Refused to open non-regular LSP edit target.");
        continue;
      }

      int saved_active = *data->files_state.current_file_index;
      openNewFile(canonical_path, data->files_state.files, data->files_state.size, data->files_state.current_file_index,
                  refresh_ofw_ptr, refresh_local_ptr);
      int new_idx = *data->files_state.current_file_index;
      /* Restore active tab focus while keeping the new buffer loaded. */
      *data->files_state.current_file_index = saved_active;

      if (new_idx >= 0 && new_idx < *data->files_state.size) {
        FileContainer* new_fc = &(*data->files_state.files)[new_idx];
        LSP_Server* lsp = getLSPServerForLanguage(&lsp_servers, new_fc->lsp_datas.lang_id);
        PayloadStateChange new_payload = buildSafeFilePayload(new_fc, &inactive_ts);
        applyTextEditsArray(lsp, &new_fc->cursor, doc_edit->edits, doc_edit->edits_count, &new_fc->history_frame,
                            &new_payload, LF_tab(new_fc->feature));
        opened_any = true;
        applied_any = true;
        newly_opened_count++;
        appendUniqueName(newly_opened_names, sizeof(newly_opened_names), bname);
      }
    }
  }

  if (opened_any && active_idx >= 0 && active_idx < *data->files_state.size) {
    /* Refresh cursor pointer in case openNewFile() reallocated the files array. */
    FileContainer* active_fc = &(*data->files_state.files)[active_idx];
    data->cursor = &active_fc->cursor;
    if (active_modified && active_fc->highlight_data.is_active) {
      History* dummy = NULL;
      parseTree(&active_fc->root, &active_fc->history_frame, &active_fc->highlight_data, &dummy);
    }
  }

  if (other_open_count > 0) {
    notifyUser(data->editor_context, LOG_INFO, "LSP modified open file(s): %s (unsaved)", other_open_names);
  }
  if (newly_opened_count > 0) {
    notifyUser(data->editor_context, LOG_INFO, "LSP opened and modified file(s): %s (unsaved)", newly_opened_names);
  }

  return applied_any;
}

int compareTextEdit(const void* e1_p, const void* e2_p) {
  LSP_TextEdit* e1 = (LSP_TextEdit*)e1_p;
  LSP_TextEdit* e2 = (LSP_TextEdit*)e2_p;
  // LSP-13: qsort requires a strict weak ordering — return 0 ONLY for fully
  // equal edits. The old comparator returned 1 for equal start positions
  // (cmp(a,b) == cmp(b,a) == 1): undefined behavior for qsort, and
  // applyTextEditsArray applies bottom-to-top relying on this order, so two
  // same-position edits (servers emit these in refactors) could apply in
  // either order -> corrupted result. Bottom-to-top: larger position first;
  // equal start positions fall through to a stable secondary key (end
  // position), so the sort order is deterministic for any input permutation.
  if (e1->range.pos1.row < e2->range.pos1.row) {
    return 1;
  }
  if (e1->range.pos1.row > e2->range.pos1.row) {
    return -1;
  }
  if (e1->range.pos1.column < e2->range.pos1.column) {
    return 1;
  }
  if (e1->range.pos1.column > e2->range.pos1.column) {
    return -1;
  }
  if (e1->range.pos2.row < e2->range.pos2.row) {
    return 1;
  }
  if (e1->range.pos2.row > e2->range.pos2.row) {
    return -1;
  }
  if (e1->range.pos2.column < e2->range.pos2.column) {
    return 1;
  }
  if (e1->range.pos2.column > e2->range.pos2.column) {
    return -1;
  }
  return 0;
}

int compareLSPPos(LSP_Position p1, LSP_Position p2) {
  if (p1.row < p2.row) {
    return -1;
  }
  if (p1.row > p2.row) {
    return 1;
  }
  if (p1.column < p2.column) {
    return -1;
  }
  if (p1.column > p2.column) {
    return 1;
  }
  return 0;
}

LSP_Position calculateEndPos(LSP_Server* server, LSP_Position start, const char* text) {
  LSP_Position end = start;
  if (!text) {
    return end;
  }
  LSP_PositionEncoding encoding = LSP_getPositionEncoding(server);
  int index = 0;
  while (text[index]) {
    if (text[index] == '\n') {
      end.row++;
      end.column = 0;
      index++;
    }
    else {
      Char_U8 u8 = readChar_U8FromCharArrayWithFirst((char*)text + index, text[index]);
      int sz = utf8_size(u8);
      index += sz;
      if (encoding == LSP_POSITION_ENCODING_UTF32) {
        end.column += 1;
      }
      else if (encoding == LSP_POSITION_ENCODING_UTF8) {
        end.column += sz;
      }
      else {
        end.column += utf16_length(u8);
      }
    }
  }
  return end;
}
