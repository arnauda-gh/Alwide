
#include "lsp_dispatcher.h"

#include <assert.h>
#include <libgen.h>
#include <string.h>

#include "../../terminal/term_handler.h"
#include "../../utils/logger.h"
#include "../../utils/tools.h"
#include "lsp_notification_dispatcher.h"
#include "lsp_response_dispatcher.h"

#include "lsp-features/lsp_tools.h"

void handleServerRequest(cJSON* packet, LSP_Server* lsp, ModuleContext* data) {
  char* method = LSP_getPacketMethod(packet);
  // LSP-16: keep the request's id ITEM — the response must echo it verbatim
  // (a server may originate the request with a STRING id; pre-fix the blind
  // numeric conversion rewrote it into garbage and the server could never
  // match our answer).
  cJSON* id_item = cJSON_GetObjectItem(packet, "id");
  cJSON* params = cJSON_GetObjectItem(packet, "params");

  if (strcmp(method, "workspace/applyEdit") == 0) {
    cJSON* edit_json = cJSON_GetObjectItem(params, "edit");
    LSP_WorkspaceEdit edit = LSP_getWorkspaceEditFromJSON(edit_json);

    bool applied = applyWorkspaceEditToFiles(data, &edit);

    LSP_destroyWorkspaceEdit(&edit);

    // Respond to server: { applied: true/false }
    cJSON* result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "applied", applied);
    LSP_sendResponse(lsp, id_item, result);

    gui_updateGUI(data->view_port.gui);
  }
  else {
    // LSP-19: proper answers for every other server-originated request —
    // result:null acks for window/showMessageRequest and
    // client/(un)registerCapability, -32601 MethodNotFound for everything the
    // editor does not implement. Pre-fix this branch answered ALL unknown
    // requests with result:null (a success the editor never performed) and
    // merely logged "NOT SUPPORTED" for the ack methods.
    fprintf(stderr, "LSP-19: server request '%s' -> answering per-method\n", method);
    cJSON* answer = LSP_buildServerRequestAnswer(packet);
    if (answer != NULL) {
      char* answer_text = cJSON_PrintUnformatted(answer);
      if (answer_text != NULL) {
        LSP_sendPacket(lsp, NULL, answer_text, LSP_RESPONSE);
        free(answer_text);
      }
      cJSON_Delete(answer);
    }
  }
}

void dispatcher(cJSON* packet, LSP_Server* lsp, void* payload) {
  ModuleContext* data = payload;
  printPacket(packet, packet);

  // Dispatcher
  switch (LSP_getPacketType(packet)) {
    case LSP_REQUEST:
      handleServerRequest(packet, lsp, data);
      break;
    case LSP_NOTIFICATION:
      notificationDispatcher(packet, data);
      break;
    case LSP_RESPONSE:
      responseDispatcher(packet, lsp, data);
      break;
  }
}

int getIndexFileContainerForName(ModuleContext* payload, char* file_name) {
  for (int i = 0; i < *payload->files_state.size; i++) {
    if (strcmp((*payload->files_state.files)[i].io_file.path_abs, file_name) == 0) {
      return i;
    }
  }
  return -1;
}


int getIndexFileContainerForUri(ModuleContext* payload, cJSON* params) {
  cJSON* uri_item = cJSON_GetObjectItem(params, "uri");
  if (!uri_item) {
    return -1;
  }
  char* uri;
  if (!((uri = cJSON_GetStringValue(uri_item)))) {
    return -1;
  }

  char decoded_path[PATH_MAX];
  if (!decodeFileURI(uri, decoded_path, sizeof(decoded_path))) {
    return -1;
  }

  char canonical_path[PATH_MAX];
  if (realpath(decoded_path, canonical_path) != NULL) {
    return getIndexFileContainerForName(payload, canonical_path);
  }

  // If realpath fails (e.g. file doesn't exist), try to canonicalize the directory
  char path_copy[PATH_MAX];
  snprintf(path_copy, sizeof(path_copy), "%s", decoded_path);
  char* dname = dirname(path_copy);
  char dir_abs[PATH_MAX];
  if (realpath(dname, dir_abs) != NULL) {
    char bname_copy[PATH_MAX];
    snprintf(bname_copy, sizeof(bname_copy), "%s", decoded_path);
    char* bname = basename(bname_copy);
    snprintf(canonical_path, PATH_MAX, "%s/%s", dir_abs, bname);
    return getIndexFileContainerForName(payload, canonical_path);
  }

  return getIndexFileContainerForName(payload, decoded_path);
}


void printPacket(cJSON* packet, cJSON* params) {
  if (LSP_getPacketType(packet) == LSP_NOTIFICATION) {
    fprintf(stderr, "\n\n <<< ================ %s ================\n",
            cJSON_GetStringValue(cJSON_GetObjectItem(packet, "method")));
  }
  else {
    fprintf(stderr, "\n\n <<< ================ %s ================\n",
            cJSON_GetStringValue(cJSON_GetObjectItem(packet, "id")));
  }
  char* text = cJSON_Print(params);
  fprintf(stderr, "%s\n", text);
  free(text);
}
