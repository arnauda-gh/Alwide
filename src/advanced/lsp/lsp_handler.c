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

  // LSP-04: initialize the formatting staleness guard. The sentinel means "no
  // formatting request recorded for this buffer generation": a response
  // arriving without a matching recording is discarded as stale.
  lsp_data->edit_count = 0;
  lsp_data->formatting_guard = ULLONG_MAX;

  // LSP-18: untitled buffers (FILE_STATUS NONE — setupFile gives them the
  // literal path "untitled") have no real filesystem path. A URI derived from
  // it (getLocalURI -> "file://untitled") fails decodeFileURI's leading-'/'
  // requirement, so anything the server echoes back for it (diagnostics, ...)
  // cannot be matched to a buffer and is silently dropped at the notification
  // dispatcher. Decline LSP engagement for such buffers entirely: no server
  // lookup/spawn, no didOpen, no requests, no computed payload. is_enable
  // stays false, so every LSP feature no-ops for the buffer (the language
  // popup notifies the user when it assigns an LSP language to one).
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

// LSP-14: closing a buffer must notify its LSP server (textDocument/didClose)
// so the document is forgotten server-side — otherwise closed documents stay
// open forever (server-side leak), their diagnostics keep arriving for buffers
// that no longer exist, and reopening re-sends didOpen against a document the
// server still holds (version regressions). Called from every closeFile call
// site: Ctrl+W (editor_input.c) and the explorer delete sync
// (few_action_popup.c). The language popup sends its own didClose when the
// buffer switches language (language_popup.c) — the two paths never overlap:
// after a language change the buffer's lsp_datas point at the NEW server, so
// a later close notifies exactly that server, once (no double didClose).
void LSP_notifyLspFileDidCloseForBuffer(LSP_Data* lsp_datas, const char* path_abs) {
  if (lsp_datas == NULL || !lsp_datas->is_enable || path_abs == NULL || path_abs[0] == '\0') {
    // LSP-18: untitled buffers (FILE_STATUS NONE) never engaged LSP — no
    // didOpen was ever sent for them, so there is nothing to close.
    // is_enable == false also covers --no-lsp sessions and languages without
    // a configured server: nothing was ever opened on any server.
    return;
  }

  // Direct, NON-recovering lookup. LSP-08's getLSPServerForLanguage lazily
  // respawns dead servers — closing a buffer must NOT resurrect a server just
  // to send it a close notification (a dead server already forgot the
  // document; a capped one stays quiet). Walk the list and skip missing/dead
  // cells: the send then no-ops safely.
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

// LSP-08: maximum respawn attempts per language per session. A server that
// crashes repeatedly (rust-analyzer OOM-killed on a huge workspace, a config
// crash-loop, ...) must NOT be respawned forever: after this many attempts the
// language stays dead for the session and the user is notified once ("giving
// up") instead of the editor spawning in a loop.
// No backoff timer is needed: recovery is lazy — it only runs when an LSP
// feature asks for the server (getLSPServerForLanguage), and every attempt
// already costs a full fork/exec + initialize handshake, so a crash-looping
// server is naturally rate-limited by LSP usage.
#define LSP_MAX_SERVER_RESPAWNS 3

// LSP-08: recovery for a dead server cell (called from getLSPServerForLanguage
// on the main/UI thread only — markServerDead may set is_dead from the init
// thread, but the respawn itself always runs here). Notifies the user, then
// fully tears the dead server down (LSP_closeLSPServer kills + reaps the child
// if it is merely wedged rather than crashed — the LSP-02 deadline path — joins
// the init thread, frees pending packets, response contexts and pipes) and
// spawns a fresh process for the same language (loadNewLSPServer). The cell is
// reused, so the LSP_Server* handed out by getLSPServerForLanguage stays valid
// across the respawn; callers that hold it keep working.
static void recoverDeadLSPServer(LSPServerLinkedList_Cell* cell) {
  LSP_Server* server = &cell->lsp_server;

  // LSP-08: snapshot the language BEFORE teardown: LSP_openLSPServer memsets
  // the struct (LSP_resetServerStruct) before re-copying `language` into it,
  // so passing &server->language back in would alias a zeroed buffer.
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
    // LSP-08: a dead cell is no longer terminal for the session — notify the
    // user and attempt a capped respawn (see recoverDeadLSPServer). is_dead is
    // a single-word flag written under pending_lock by markServerDead; the
    // relaxed read here is deliberate (worst case: recovery kicks in one event
    // loop tick later). This also covers servers marked dead by the LSP-02
    // read deadline: they get killed + replaced by a fresh process.
    recoverDeadLSPServer(cell);
  }

  return &cell->lsp_server;
}

// LSP-17: single source of truth for the workspace path sent to LSP servers
// (rootUri/workspaceFolders). Returns NULL when there are no workspace
// settings and $PWD is unset (service/PTY launchers: `env -u PWD al file.c`)
// — every consumer must NULL-check before use: pre-fix sendInit handed the
// NULL straight to LSP_initializeServer -> buildInitPacket -> getLocalURI,
// where realpath(NULL) fails and the fallback strncpy dereferenced it
// (init-thread segfault at the first LSP launch).
static char* getLSPWorkspacePath(void) {
  return workspace_settings.is_used ? workspace_settings.dir_path : getenv("PWD");
}

void* sendInit(void* args) {
  LSP_Server* container = args;
  // LSP-17 defense in depth: loadNewLSPServer below refuses to spawn a server
  // without a workspace path, so this is unreachable in practice; if it ever
  // fires anyway (e.g. the environment changed in between), abort the
  // handshake instead of passing NULL into LSP_initializeServer. The spawned
  // server (if any) is reaped at editor shutdown by LSP_closeLSPServer.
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

  // LSP-17: no workspace path (no workspace settings, $PWD unset): SKIP the
  // launch entirely instead of spawning a server the init thread cannot
  // initialize (pre-fix: NULL reached getLocalURI -> strncpy(NULL) segfault).
  // Policy — skip, NOT a "/" fallback: LSP-09 confines server-originated
  // targets to the workspace root, so a "/" root would confine to the whole
  // filesystem (security regression). The editor stays fully usable; LSP
  // features for this session no-op via LSP_isServerReady. getLSPServerForLanguage
  // is called lazily per LSP feature, so the notification is latched once per
  // session (main/UI thread only — same contract as recoverDeadLSPServer).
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
