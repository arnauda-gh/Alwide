#include "lsp_handler.h"

#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "../../config/language_feature.h"
#include "../../environnement/global_variables.h"
#include "../../utils/tools.h"


void setLspDatas(LSP_Data* lsp_data, IO_FileID io_file, LF_LanguageFeature* feature) {
  snprintf(lsp_data->lang_id, sizeof(lsp_data->lang_id), "%s", feature->id);

  LSP_Server* lsp_server = getLSPServerForLanguage(&lsp_servers, lsp_data->lang_id);

  lsp_data->is_enable = lsp_server != NULL;
  lsp_data->computed = NULL;
  strncpy(lsp_data->path_abs, io_file.path_abs, PATH_MAX - 1);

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

void initLSPServerList(LSPServerLinkedList* list) { list->head = NULL; }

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
  LSP_resetServerStruct(&list->head->lsp_server);
  list->head->next = tmp;
  return &list->head->lsp_server;
}


void addLSPServerCellToLSPServerList(LSPServerLinkedList* list, LSPServerLinkedList_Cell* cell) {
  LSPServerLinkedList_Cell* tmp = list->head;
  list->head = cell;
  cell->next = tmp;
}

bool getProgName(char* language, char* prog_name, char* args) {
  LF_LanguageFeature* feature = LF_getFeatureById(language);
  if (!feature || strlen(feature->lsp.exe) == 0) {
    return false;
  }

  snprintf(prog_name, LANGUAGE_ID_LENGTH, "%s", feature->lsp.exe);
  snprintf(args, LANGUAGE_ID_LENGTH, "%s", feature->lsp.arguments);
  return true;
}

LSP_Server* getLSPServerForLanguage(LSPServerLinkedList* list, char* language) {
  LSPServerLinkedList_Cell* cell = list->head;

  while (cell != NULL && strcmp(cell->lsp_server.language, language) != 0) {
    cell = cell->next;
  }

  if (cell == NULL) {
    // If the cell is null, it will try to open the lsp_server associated.
    cell = malloc(sizeof(LSPServerLinkedList_Cell));
    bool load_result = loadNewLSPServer(&cell->lsp_server, language);

    // Open failed.
    if (load_result == false) {
      free(cell);
      return NULL;
    }

    // Open success. Adding the lsp_server to the current list.
    addLSPServerCellToLSPServerList(&lsp_servers, cell);
  }

  return &cell->lsp_server;
}

void* sendInit(void* args) {
  LSP_Server* container = args;
  LSP_initializeServer(container, "al", "0.5",
                       workspace_settings.is_used ? workspace_settings.dir_path : getenv("PWD"));
  return 0;
}

bool loadNewLSPServer(LSP_Server* container, char* language) {
  char prog_name[LANGUAGE_ID_LENGTH];
  char args[LANGUAGE_ID_LENGTH];

  if (getProgName(language, prog_name, args) == false) {
    return false;
  }

  bool opening_result = LSP_openLSPServer(prog_name, args, language, container);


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
