#include "editor_lsp.h"

#include <assert.h>
#include <ncurses.h>
#include <unistd.h>

#include "../advanced/lsp/lsp-features/lsp_completion.h"
#include "../advanced/lsp/lsp-features/lsp_signature_help.h"
#include "../advanced/lsp/lsp_client.h"
#include "../environnement/global_variables.h"
#include "../terminal/key_management.h"
#include "../utils/logger.h"
#include "../utils/tools.h"

ModuleContext buildModuleContext(EditorContext* ctx) {
  FileContainer* fc = &ctx->files[ctx->current_file_index];
  ModuleContext payload;
  payload.files_state = filesStateOf(&ctx->files, &ctx->file_count, &ctx->current_file_index, &ctx->refresh_local_vars);
  payload.view_port = viewPortOf(&ctx->gui_context, &fc->screen_x, &fc->screen_y);
  payload.cursor = &fc->cursor;
  payload.payload_state_change = &ctx->payload_state_change;
  payload.editor_context = ctx;
  return payload;
}

void handleLspServers(EditorContext* ctx, int* key) {
  LSPServerLinkedList_Cell* cell = lsp_servers.head;
  while (cell != NULL) {
    ModuleContext payload = buildModuleContext(ctx);
    while (LSP_dispatchOnReceive(&cell->lsp_server, dispatcher, &payload)) {
      // Refresh payload in case of realloc during dispatch
      if (*key == ERR) {
        *key = ONLY_REPAINT_INPUT;
      }
      payload = buildModuleContext(ctx);
    }
    cell = cell->next;
  }
}

static bool hasPendingFormatting() {
  LSPServerLinkedList_Cell* cell = lsp_servers.head;
  while (cell != NULL) {
    if (LSP_hasPendingRequest(&cell->lsp_server, "textDocument/formatting")) {
      return true;
    }
    cell = cell->next;
  }
  return false;
}

void waitForLspResponse(EditorContext* ctx, int timeout_ms) {
  time_val start = timeInMilliseconds();
  bool timed_out = true;
  while (diff2Time(timeInMilliseconds(), start) < timeout_ms) {
    int key = ERR;
    handleLspServers(ctx, &key);
    if (!hasPendingFormatting()) {
      timed_out = false;
      break;
    }
    usleep(5000); // 5ms
  }

  // LSP-04: the wait timed out with a formatting response still in flight —
  // the caller (Ctrl+S) is about to save the buffer as-is. Unregister the
  // pending formatting request context(s) for the active file so the late
  // response hits the orphan-drop path (LSP-01) instead of being applied over
  // whatever the buffer holds by then (typed edits would be silently lost,
  // and the saved state would diverge from the buffer). No $/cancelRequest is
  // sent: the server may still answer, and the answer is dropped as an orphan.
  if (timed_out) {
    FileContainer* fc = &ctx->files[ctx->current_file_index];
    int dropped = 0;
    LSPServerLinkedList_Cell* cell = lsp_servers.head;
    while (cell != NULL) {
      dropped += LSP_dropResponseContexts(&cell->lsp_server, "textDocument/formatting", fc->io_file.path_abs);
      dropped += LSP_dropResponseContexts(&cell->lsp_server, "textDocument/onTypeFormatting", fc->io_file.path_abs);
      cell = cell->next;
    }
    if (dropped > 0) {
      notifyUser(NULL, LOG_DEBUG,
                 "LSP Response: dropped %d pending formatting request context(s) for '%s' "
                 "after the %d ms wait timed out.",
                 dropped, fc->io_file.path_abs, timeout_ms);
    }
  }
}

void askOnCharTypeLspInfos(EditorContext* ctx, int key, FileContainer* fc, Cursor* cursor) {
  /* Only ask for LSP info on pure printable characters (Bits 0-23) */
  int codepoint = K_CODE(key);
  assert(codepoint == key);
  bool hasAsked = askSignatureHelpOnChar(ctx, codepoint, fc, cursor); // priority 1
  if (hasAsked) {
    return;
  }
  askCompletion(&ctx->gui_context, fc, false, false); // priority 2
}
