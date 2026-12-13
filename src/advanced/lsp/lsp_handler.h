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
  // LSP-04: formatting staleness guard — `formatting_guard` snapshots `edit_count`
  // at request time; a mismatch at response time means the buffer changed (stale).
  unsigned long long edit_count;
  unsigned long long formatting_guard;
} LSP_Data;

struct _LSPServerLinkedList_Cell {
  LSP_Server lsp_server;
  struct _LSPServerLinkedList_Cell* next;
  // LSP-08: death-recovery bookkeeping on the CELL (not LSP_Server):
  // LSP_resetServerStruct memsets the server on every (re)spawn, wiping counters.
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

// LSP-14: send didClose for a closing buffer so the server forgets it (no leak /
// late diagnostics / reopen regression). No-ops for non-LSP/untitled/dead cells.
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
