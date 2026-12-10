#ifndef LSP_HANDLER_H
#define LSP_HANDLER_H
#include <stdbool.h>

#include "../../config/language_feature.h"
#include "../../environnement/constants.h"
#include "../../io-management/io_manager.h"
#include "lsp_client.h"


typedef struct {
  LSP_DiagnosticList diagnostics;
  LSP_CompletionList completions;
  LSP_Hover hover;
  LSP_SignatureHelp signature_help;
  LSP_CodeActionList code_actions;
  // used by the TUI when multiple choice happens to let choose the user.
  LSP_LocationArray gotos;
  LSP_GOTO_TYPE goto_type;
} LSP_ComputedData;

void LSP_initComputedData(LSP_ComputedData* payload);


typedef struct {
  char lang_id[LANG_ID_LENGTH];
  bool is_enable;
  LSP_ComputedData* computed;
  char path_abs[PATH_MAX];
  // LSP-04: staleness guard for formatting responses. `edit_count` is bumped on
  // every buffer edit of this file (onStateChangeLSP, the single chokepoint
  // every mutation funnels through). `formatting_guard` snapshots `edit_count`
  // when a formatting request is sent for this file (askFormatting /
  // askOnTypeFormatting — de-duplicated to one in-flight request per file). A
  // formatting response whose snapshot no longer matches the counter is stale
  // (the buffer changed after the request was sent) and is discarded instead
  // of being applied over newer text. Initialized to ULLONG_MAX (sentinel:
  // "no request recorded for this buffer generation").
  unsigned long long edit_count;
  unsigned long long formatting_guard;
} LSP_Data;

struct _LSPServerLinkedList_Cell {
  LSP_Server lsp_server;
  struct _LSPServerLinkedList_Cell* next;
  // LSP-08: server-death recovery bookkeeping, kept on the CELL (not on
  // LSP_Server) because LSP_resetServerStruct memsets the server struct on
  // every (re)spawn — a counter stored there would be wiped and the respawn
  // cap would never engage.
  // Number of respawn attempts already spent for this language this session.
  int respawn_attempts;
  // True once the respawn cap has been hit and the user has been notified
  // ("giving up"): keeps the dead cell quiet (no notify spam on every later
  // LSP call) while LSP features for the language stay disabled.
  bool death_notified;
};

typedef struct _LSPServerLinkedList_Cell LSPServerLinkedList_Cell;


typedef struct {
  LSPServerLinkedList_Cell* head;
  bool disabled;
} LSPServerLinkedList;


void setLspDatas(LSP_Data* lsp_data, IO_FileID io_file, LF_LanguageFeature* feature);

void destroyLspDatas(LSP_Data* lsp_datas);

// LSP-14: send textDocument/didClose for a buffer that is being closed, so
// the server forgets the document (no server-side leak, no late diagnostics,
// no version regression on reopen). Callers: every closeFile call site.
// No-ops safely for non-LSP/untitled buffers (LSP-18: they never had a
// didOpen) and for dead/capped servers (LSP-08: no respawn is triggered).
void LSP_notifyLspFileDidCloseForBuffer(LSP_Data* lsp_datas, const char* path_abs);

void LSP_destroyComputedData(LSP_ComputedData* lsp_payload);


//// ------------ UTILS ------------


void initLSPServerList(LSPServerLinkedList* list);

void setLSPServersDisabled(LSPServerLinkedList* list, bool disabled);

void destroyLSPServerList(LSPServerLinkedList* list);

LSP_Server* allocateNewLSPServerToLSPServerList(LSPServerLinkedList* list);

void addLSPServerCellToLSPServerList(LSPServerLinkedList* list, LSPServerLinkedList_Cell* cell);

LSP_Server* getLSPServerForLanguage(LSPServerLinkedList* list, char* language);

bool loadNewLSPServer(LSP_Server* container, char* language);


#endif // LSP_HANDLER_H
