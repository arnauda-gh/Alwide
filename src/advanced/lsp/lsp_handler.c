#include "lsp_handler.h"

#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../config/language_feature.h"
#include "../../environnement/global_variables.h"
#include "../../utils/logger.h"
#include "../../utils/tools.h"

void setLspDatas(LSP_Data* lsp_data, IO_FileID io_file, LF_LanguageFeature* feature) {
  snprintf(lsp_data->lang_id, sizeof(lsp_data->lang_id), "%s", feature->id);
  lsp_data->computed = NULL;
  snprintf(lsp_data->path_abs, sizeof(lsp_data->path_abs), "%s", io_file.path_abs);

  // LSP-04: formatting staleness guard — ULLONG_MAX means "no request recorded":
  // a response without a matching recording is discarded as stale.
  lsp_data->edit_count = 0;
  lsp_data->formatting_guard = ULLONG_MAX;

  // LSP-18: untitled buffers (FILE_STATUS NONE, path "untitled") have no real path —
  // server echo-backs can't be matched to them. Decline LSP engagement entirely.
  if (io_file.status == NONE) {
    lsp_data->is_enable = false;
    return;
  }

  LSP_Server* lsp_server = getLSPServerForLanguage(&lsp_servers, lsp_data->lang_id);

  lsp_data->is_enable = lsp_server != NULL;

  if (lsp_data->is_enable) {
    lsp_data->computed = malloc(sizeof(LSP_ComputedData));
    assert(lsp_data->computed != NULL);
    LSP_initComputedData(lsp_data->computed);
  }
}

void destroyLspDatas(LSP_Data* lsp_datas) {
  LSP_destroyComputedData(lsp_datas->computed);
  free(lsp_datas->computed);
}

// LSP-14: send didClose on buffer close so the server forgets the document (no
// server-side leak / late diagnostics / reopen version regression); every closeFile site.
void LSP_notifyLspFileDidCloseForBuffer(LSP_Data* lsp_datas, const char* path_abs) {
  if (lsp_datas == NULL || !lsp_datas->is_enable || path_abs == NULL || path_abs[0] == '\0') {
    // LSP-18: is_enable == false (untitled, --no-lsp, no configured server) means
    // no didOpen was ever sent — nothing to close.
    return;
  }

  // Direct, NON-recovering lookup: closing must NOT resurrect a dead server just
  // to send it a close notification. Skip missing/dead cells; the send no-ops.
  LSPServerLinkedList_Cell* cell = lsp_servers.head;
  while (cell != NULL && strcmp(cell->lsp_server.language, lsp_datas->lang_id) != 0) {
    cell = cell->next;
  }
  if (cell == NULL || cell->lsp_server.is_dead) {
    return;
  }

  LSP_notifyLspFileDidClose(&cell->lsp_server, (char*)path_abs);
  fprintf(stderr, "LSP-14: textDocument/didClose sent for '%s' (language '%s').\n", path_abs, lsp_datas->lang_id);
}

void LSP_destroyComputedData(LSP_ComputedData* lsp_payload) {
  if (!lsp_payload) {
    return;
  }
  // free diagnostics
  LSP_destroyDiagnosticList(&lsp_payload->diagnostics);

  // free completions
  LSP_destroyCompletionList(&lsp_payload->completions);

  // free hoverlist
  LSP_destroyHover(&lsp_payload->hover);

  // free signature help
  LSP_destroySignatureHelp(&lsp_payload->signature_help);

  // free code actions
  LSP_destroyCodeActionList(&lsp_payload->code_actions);

  // free definition-like lists
  LSP_destroyLocationArray(&lsp_payload->gotos);
}

void LSP_initComputedData(LSP_ComputedData* payload) {
  // TODO create LSP_init***** to avoid initializing every fields of every fields...

  // init diagnostics
  LSP_initDiagnosticList(&payload->diagnostics);

  // init completions
  payload->completions.completions.items = NULL;
  payload->completions.completions.size = 0;
  payload->completions.isIncomplete = false;

  // init code actions
  LSP_initCodeActionList(&payload->code_actions);

  // init hover
  payload->hover.size = 0;
  payload->hover.contents = NULL;
  payload->hover.is_range = false;

  // init signature help
  payload->signature_help.signatures = NULL;
  payload->signature_help.signatures_size = 0;
  payload->signature_help.activeSignature = -1;
  payload->signature_help.activeParameter = -1;

  // init definition-like lists
  payload->gotos.items = NULL;
  payload->gotos.size = 0;
  payload->goto_type = LSP_GOTO_DEFINITION;
}

void initLSPServerList(LSPServerLinkedList* list) {
  list->head = NULL;
  list->disabled = false;
}

void setLSPServersDisabled(LSPServerLinkedList* list, bool disabled) {
  if (list != NULL) {
    list->disabled = disabled;
  }
}

void destroyLSPServerList(LSPServerLinkedList* list) {
  LSPServerLinkedList_Cell* cell = list->head;
  while (cell != NULL) {
    LSPServerLinkedList_Cell* tmp = cell;
    cell = cell->next;

    LSP_closeLSPServer(&tmp->lsp_server);
    free(tmp);
  }
  list->head = NULL;
}

LSP_Server* allocateNewLSPServerToLSPServerList(LSPServerLinkedList* list) {
  LSPServerLinkedList_Cell* tmp = list->head;
  list->head = malloc(sizeof(LSPServerLinkedList_Cell));
  list->head->respawn_attempts = 0;   // LSP-08
  list->head->death_notified = false; // LSP-08
  LSP_resetServerStruct(&list->head->lsp_server);
  list->head->next = tmp;
  return &list->head->lsp_server;
}


void addLSPServerCellToLSPServerList(LSPServerLinkedList* list, LSPServerLinkedList_Cell* cell) {
  LSPServerLinkedList_Cell* tmp = list->head;
  list->head = cell;
  cell->next = tmp;
}

// LSP-08: respawn cap per language per session — crash-looping servers must not
// respawn forever. No backoff needed: recovery is lazy, so LSP usage rate-limits it.
#define LSP_MAX_SERVER_RESPAWNS 3

// LSP-08: recovery for a dead cell (main/UI thread only): notify, tear down,
// respawn in the SAME cell — held LSP_Server* pointers stay valid across it.
static void recoverDeadLSPServer(LSPServerLinkedList_Cell* cell) {
  LSP_Server* server = &cell->lsp_server;

  // LSP-08: snapshot the language BEFORE teardown — LSP_openLSPServer memsets
  // the struct first; passing &server->language back in would alias a zeroed buffer.
  char language[LANGUAGE_ID_LENGTH];
  snprintf(language, sizeof(language), "%s", server->language);

  if (cell->death_notified) {
    // Cap already hit and reported: stay dead, stay quiet (no notify spam on
    // every later LSP call). Features for this language no-op via
    // LSP_isServerReady, exactly as before the fix — but now with a reason the
    // user was told about.
    return;
  }

  if (cell->respawn_attempts >= LSP_MAX_SERVER_RESPAWNS) {
    cell->death_notified = true;
    notifyUser(NULL, LOG_ERROR,
               "LSP-08: LSP server for language '%s' crashed again — respawn cap of %d attempt(s) per "
               "session reached. LSP features stay disabled for this language.",
               language, LSP_MAX_SERVER_RESPAWNS);
    return;
  }

  cell->respawn_attempts++;
  notifyUser(NULL, LOG_WARNING, "LSP-08: LSP server for language '%s' died — respawning (attempt %d of %d).",
             language, cell->respawn_attempts, LSP_MAX_SERVER_RESPAWNS);

  LSP_closeLSPServer(server);
  if (!loadNewLSPServer(server, language)) {
    // LSP_openLSPServer already reported why (e.g. exe not found) and left the
    // struct reset (pid -1, no lock): LSP features for this language no-op.
    notifyUser(NULL, LOG_ERROR, "LSP-08: could not respawn the LSP server for language '%s'.", language);
  }
}

LSP_Server* getLSPServerForLanguage(LSPServerLinkedList* list, char* language) {
  if (list == NULL || list->disabled) {
    return NULL;
  }
  LSPServerLinkedList_Cell* cell = list->head;

  while (cell != NULL && strcmp(cell->lsp_server.language, language) != 0) {
    cell = cell->next;
  }

  if (cell == NULL) {
    // If the cell is null, it will try to open the lsp_server associated.
    cell = malloc(sizeof(LSPServerLinkedList_Cell));
    cell->respawn_attempts = 0;   // LSP-08
    cell->death_notified = false; // LSP-08
    bool load_result = loadNewLSPServer(&cell->lsp_server, language);

    // Open failed.
    if (load_result == false) {
      free(cell);
      return NULL;
    }

    // Open success. Adding the lsp_server to the current list.
    addLSPServerCellToLSPServerList(&lsp_servers, cell);
  }
  else if (cell->lsp_server.is_dead) {
    // LSP-08: a dead cell is no longer terminal — capped respawn (recoverDeadLSPServer).
    // The relaxed is_dead read is deliberate (worst case: one event-loop tick late).
    recoverDeadLSPServer(cell);
  }

  return &cell->lsp_server;
}

// LSP-17: single source of truth for the workspace path; NULL when there are no
// workspace settings and $PWD is unset — every consumer must NULL-check.
static char* getLSPWorkspacePath(void) {
  return workspace_settings.is_used ? workspace_settings.dir_path : getenv("PWD");
}

void* sendInit(void* args) {
  LSP_Server* container = args;
  // LSP-17 defense in depth: loadNewLSPServer already refuses a missing workspace
  // path; abort anyway rather than passing NULL into LSP_initializeServer.
  char* workspace_path = getLSPWorkspacePath();
  if (workspace_path == NULL) {
    return 0;
  }
  LSP_initializeServer(container, "al", "0.5", workspace_path);
  return 0;
}

bool loadNewLSPServer(LSP_Server* container, char* language) {
  LF_LanguageFeature* feature = LF_getFeatureById(language);
  if (!feature || strlen(feature->lsp.exe) == 0) {
    return false;
  }

  // LSP-17: no workspace path: SKIP the launch, NOT a "/" fallback — LSP-09
  // confines server targets to the workspace; a "/" root would expose the whole fs.
  if (getLSPWorkspacePath() == NULL) {
    static bool workspace_path_missing_notified = false;
    if (!workspace_path_missing_notified) {
      workspace_path_missing_notified = true;
      notifyUser(NULL, LOG_ERROR,
                 "LSP-17: no workspace path ($PWD unset, no workspace settings) — LSP servers are "
                 "not launched for this session. LSP features stay disabled.");
    }
    return false;
  }

  bool opening_result = LSP_openLSPServer(feature->lsp.exe, feature->lsp.arguments, language, container);


  if (opening_result) {
    // execute the init in another thread to avoid blocking on the opening of a new thread.
    if (pthread_create(&container->init_thread, NULL, sendInit, container) == 0) {
      container->has_init_thread = true;
    }
    else {
      LSP_closeLSPServer(container);
      return false;
    }
  }

  return opening_result;
}
