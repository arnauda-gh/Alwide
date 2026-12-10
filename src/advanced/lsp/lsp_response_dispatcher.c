#include "lsp_response_dispatcher.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "../../utils/logger.h"

#include "../../terminal/term_handler.h"
#include "../../terminal/windows/edw.h"
#include "../../terminal/windows/pow.h"
#include "lsp-features/lsp_code_action.h"
#include "lsp-features/lsp_completion.h"
#include "lsp-features/lsp_formatting.h"
#include "lsp-features/lsp_goto.h"
#include "lsp-features/lsp_hover.h"
#include "lsp-features/lsp_signature_help.h"


void responseDispatcher(cJSON* packet, LSP_Server* lsp, ModuleContext* data) {
  // Zero-init: if no request context matches, nothing may ever be dispatched
  // on stack garbage (release builds: strcmp over uninitialized
  // file_name/method would run until segfault or misroute).
  LSP_ResponseContext context = {0};
  // LSP-16: match the response's id ITEM against the pending contexts
  // (canonical comparison): a numeric id matches numerically, a server that
  // echoes our numeric id as a STRING (spec-legal) matches too — pre-fix the
  // blind (unsigned long)NaN conversion matched nothing and every string-echoed
  // response fell to the orphan-drop path below.
  bool pop_result = LSP_popResponseContext(lsp, cJSON_GetObjectItem(packet, "id"), &context);
  if (!pop_result) {
    // Orphan/duplicate response: no pending request context matches this id
    // (e.g. the server answered the same id twice, or invented one). Drop it
    // gracefully instead of dispatching on an invalid context.
    notifyUser(NULL, LOG_DEBUG, "LSP Response: dropped orphan response (no matching request context).");
    return;
  }

  int index = getIndexFileContainerForName(data, context.file_name);
  if (index == -1) {
    // LSP-15: the popped context owns its payload (hover LSP_Position*,
    // goto GotoContext*); free it before dropping the response.
    free(context.payload);
    notifyUser(NULL, LOG_DEBUG, "LSP Response: Couldn't find the file for the current response.");
    return;
  }

  FileContainer* file = (*data->files_state.files) + index;

  if (cJSON_GetObjectItem(packet, "error")) {
    if (strcmp(context.method, "textDocument/completion") == 0) {
      if (data->view_port.gui->edw_context.pow_owner == COMPLETION) {
        gui_closeEDWPopup(data->view_port.gui);
      }
    }
    fprintf(stderr, "LSP : ERROR RECEIVED from %s !\n    => Method issue : %s.\n    => Error message : %s\n",
            lsp->language, context.method,
            cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(packet, "error"), "message")));
    // LSP-15: server error response — nothing below consumes the popped
    // context's payload (hover LSP_Position*, goto GotoContext*); free it
    // before the early return.
    free(context.payload);
    return;
  }

  if (strcmp(context.method, "textDocument/completion") == 0) {
    receiveCompletionData(packet, file, &data->view_port, data->cursor);
  }
  else if (strcmp(context.method, "textDocument/formatting") == 0 ||
           strcmp(context.method, "textDocument/onTypeFormatting") == 0) {
    // LSP-03: data->cursor and data->payload_state_change are always bound to
    // the ACTIVE file (buildModuleContext, editor_lsp.c). Applying another
    // file's text edits through them clamps the target's absolute ranges inside
    // the active buffer (silent corruption of the wrong buffer), records the
    // actions in the target's undo history (poisoning it) and fires didChange
    // for the wrong URI. Refuse the application when the request's target file
    // is not the active one; the user can re-trigger the formatting on the file
    // itself. (Composes with the orphan-drop above and the LSP-10 skip
    // chokepoint: a dropped response allocates nothing, payload is NULL here.)
    if (index != *data->files_state.current_file_index) {
      notifyUser(NULL, LOG_DEBUG,
                 "LSP Response: dropped %s text edits for '%s' (target file is not the active file).",
                 context.method, context.file_name);
      return;
    }
    receiveFormattingData(packet, file, data);
  }
  else if (strcmp(context.method, "textDocument/hover") == 0) {
    receiveHoverData(packet, file, &data->view_port, data->cursor, context.payload);
  }
  else if (strcmp(context.method, "textDocument/signatureHelp") == 0) {
    receiveSignatureHelpData(packet, file, data->view_port.gui, data->cursor);
  }
  else if (strcmp(context.method, "textDocument/codeAction") == 0) {
    receiveCodeActionData(packet, file, data);
  }
  else if (strcmp(context.method, "workspace/executeCommand") == 0) {
    // Command execution response received.
    // Usually, the server sends a workspace/applyEdit request separately.
    // We just acknowledge the response here.
    fprintf(stderr, "LSP : Command executed successfully.\n");
  }
  else if (strcmp(context.method, "textDocument/definition") == 0 ||
           strcmp(context.method, "textDocument/declaration") == 0 ||
           strcmp(context.method, "textDocument/typeDefinition") == 0 ||
           strcmp(context.method, "textDocument/implementation") == 0 ||
           strcmp(context.method, "textDocument/references") == 0) {
    receiveGotoData(packet, lsp, file, data, &file->lsp_datas.computed->gotos, context.method, context.payload);
  }
  else {
    // LSP-15: no dispatch happens on an unknown method, so nothing consumes
    // the popped context's payload; free it (free(NULL) is safe for the
    // payload-less methods that can land here).
    free(context.payload);
    notifyUser(NULL, LOG_DEBUG, "LSP Response: Method NOT SUPPORTED '%s'.", context.method);
  }
}
