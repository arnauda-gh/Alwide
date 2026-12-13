#include "lsp_formatting.h"
#include <stdlib.h>
#include <string.h>
#include "../../../environnement/constants.h"
#include "../../../environnement/global_variables.h"
#include "../../../terminal/windows/edw.h"
#include "../../../utils/logger.h"
#include "../lsp_handler.h"
#include "lsp_completion.h"
#include "lsp_tools.h"

// LSP-04: de-dup helper — true when a formatting-family request (full or on-type)
// is already in flight for this file; repeated triggers must not stack edit sets.
static bool hasPendingFormattingForFile(LSP_Server* lsp, FileContainer* file) {
  return LSP_hasPendingRequestForFile(lsp, "textDocument/formatting", file->io_file.path_abs) ||
         LSP_hasPendingRequestForFile(lsp, "textDocument/onTypeFormatting", file->io_file.path_abs);
}

void receiveFormattingData(cJSON* packet, FileContainer* file, ModuleContext* data) {
  // LSP-04: discard stale responses — a `formatting_guard` that no longer matches
  // `edit_count` means the buffer was edited after the request; applying would lose text.
  if (file->lsp_datas.formatting_guard != file->lsp_datas.edit_count) {
    notifyUser(NULL, LOG_DEBUG,
               "LSP Response: dropped stale formatting edits for '%s' (buffer edited since the request).",
               file->io_file.path_abs);
    return;
  }

  cJSON* result = cJSON_GetObjectItem(packet, "result");
  if (result == NULL || cJSON_IsNull(result)) {
    return;
  }

  LSP_Server* lsp = getLSPServerForLanguage(&lsp_servers, file->lsp_datas.lang_id);
  if (lsp == NULL) {
    return;
  }

  int edits_size = cJSON_GetArraySize(result);
  if (edits_size == 0) {
    return;
  }

  LSP_TextEdit* edits = malloc(edits_size * sizeof(LSP_TextEdit));
  for (int i = 0; i < edits_size; i++) {
    edits[i] = LSP_getTextEditFromJSON(cJSON_GetArrayItem(result, i));
  }

  applyTextEditsArray(lsp, data->cursor, edits, edits_size, &file->history_frame, data->payload_state_change,
                      LF_tab(file->feature));
  for (int i = 0; i < edits_size; i++) {
    LSP_destroyTextEdit(edits[i]);
  }
  free(edits);

  gui_updateEDW(data->view_port.gui);
}

void askFormatting(FileContainer* file) {
  if (!file->lsp_datas.is_enable) {
    return;
  }

  LSP_FormattingOptions options = {
    .tabSize = LF_tab_size(file->feature),
    .insertSpaces = LF_tab_use_space(file->feature),
    .trimTrailingWhitespace = true,
    .insertFinalNewline = true,
    .trimFinalNewlines = true,
  };

  LSP_Server* lsp = getLSPServerForLanguage(&lsp_servers, file->lsp_datas.lang_id);
  if (!LSP_isServerReady(lsp)) {
    return;
  }

  // LSP-04: de-dup — a formatting-family request already in flight for this file
  // means repeated triggers (Ctrl+R mashing) must not stack more whole-document edits.
  if (hasPendingFormattingForFile(lsp, file)) {
    return;
  }

  // LSP-04: snapshot the buffer edit counter so receiveFormattingData can
  // recognize a response that lands after further edits as stale.
  file->lsp_datas.formatting_guard = file->lsp_datas.edit_count;

  LSP_requestFormatting(lsp, file->io_file.path_abs, options);
}

void askOnTypeFormatting(FileContainer* file, char* ch, ModuleContext* data) {
  if (!file->lsp_datas.is_enable) {
    return;
  }
  LSP_Server* lsp = getLSPServerForLanguage(&lsp_servers, file->lsp_datas.lang_id);
  if (!LSP_isServerReady(lsp)) {
    return;
  }

  bool is_trigger = false;
  for (int i = 0; i < lsp->on_type_trigger_chars_count; i++) {
    if (strcmp(lsp->on_type_trigger_chars[i], ch) == 0) {
      is_trigger = true;
      break;
    }
  }

  if (is_trigger) {
    // LSP-04: de-dup — the staleness guard is one per-file slot, so at most one
    // formatting-family request may be in flight; re-triggering while pending is a no-op.
    if (hasPendingFormattingForFile(lsp, file)) {
      return;
    }

    // LSP-04: snapshot the buffer edit counter (stale-response guard, see
    // askFormatting / receiveFormattingData).
    file->lsp_datas.formatting_guard = file->lsp_datas.edit_count;

    LSP_FormattingOptions options = {
      .tabSize = LF_tab_size(file->feature),
      .insertSpaces = LF_tab_use_space(file->feature),
      .trimTrailingWhitespace = true,
      .insertFinalNewline = true,
      .trimFinalNewlines = true,
    };

    LSP_requestOnTypeFormatting(lsp, file->io_file.path_abs, LSP_pos_from_cursor(lsp, *data->cursor), ch, options);
  }
}
