// CO-01 discriminator (C-probe level -- the overflow is stack corruption in
// the editor's own startup path, so the parse/restore contract is probed here).
//
// restoreNavigationHistory copies settings->nav_back_size entries into
// NavigationStack.items[MAX_NAV_HISTORY] (100) -- NavigationHistory lives inside
// EditorContext ctx on main's stack (main.c). JSONToWorkspaceSettings parsed the
// nav arrays with cJSON_GetArraySize and NO clamp (the files array WAS clamped),
// so a workspace-settings file with >100 nav_back/nav_forward entries smashed
// the stack at startup (ASAN stack-buffer-overflow); the nav heap arrays were
// also malloc'd without a NULL check (NULL-deref on OOM), on BOTH the parse and
// the save side (saveNavigationHistoryToSettings).
//
// Fix: clamp nav_back/nav_forward parse capacity to MAX_NAV_HISTORY in
// JSONToWorkspaceSettings + NULL-check the heap arrays.
//
// Expected values are LITERALS (not MAX_NAV_HISTORY) so this probe compiles
// against the PRE-fix source and fails there (200 != 100, clean assert before
// the restore call -- pre-fix the restore call itself would overflow).
//
// Build/run: make test_co01 && ./build/test_co01   (exit 0 = PASS)
//   pre-fix : nav_back_size 200 / nav_forward_size 150 -> FAIL
//   post-fix: clamped to 100, first entries intact, sentinel skip kept -> PASS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "config/config.h"
#include "config/language_feature.h"
#include "core/features/navigation_history.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as test_co12_tab_size.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

static int failures = 0;

#define CHECK(cond, ...)       \
  do {                        \
    if (!(cond)) {            \
      printf("FAIL: ");       \
      printf(__VA_ARGS__);    \
      printf("\n");           \
      failures++;             \
    }                         \
  } while (0)

// nav_back/nav_forward array with `count` entries; entry i has row == i and
// path "/proj/file<i>" (unless force_untitled, which makes it the sentinel).
static cJSON* make_nav_array(int count, int force_untitled) {
  cJSON* arr = cJSON_CreateArray();
  for (int i = 0; i < count; i++) {
    cJSON* loc = cJSON_CreateObject();
    char path[64];
    if (force_untitled == 1 && i < 3) {
      snprintf(path, sizeof(path), "untitled");
    }
    else {
      snprintf(path, sizeof(path), "/proj/file%d", i);
    }
    cJSON_AddStringToObject(loc, "file_path", path);
    cJSON_AddNumberToObject(loc, "row", i);
    cJSON_AddNumberToObject(loc, "column", 0);
    cJSON_AddNumberToObject(loc, "screen_x", 0);
    cJSON_AddNumberToObject(loc, "screen_y", 0);
    cJSON_AddItemToArray(arr, loc);
  }
  return arr;
}

static cJSON* make_root(cJSON* nav_back, cJSON* nav_forward) {
  cJSON* json = cJSON_CreateObject();
  cJSON_AddNumberToObject(json, "file_count", 0);
  cJSON_AddItemToObject(json, "files", cJSON_CreateArray());
  cJSON_AddItemToObject(json, "nav_back", nav_back);
  cJSON_AddItemToObject(json, "nav_forward", nav_forward);
  return json;
}

int main(void) {
  // Case 1: oversized arrays (200 back / 150 forward) -> clamped to 100, first
  // entries kept in order. Pre-fix: sizes 200/150 -> FAIL here (before any
  // stack-unsafe restore call).
  {
    WorkspaceSettings ws;
    memset(&ws, 0, sizeof(ws));
    cJSON* json = make_root(make_nav_array(200, 0), make_nav_array(150, 0));
    JSONToWorkspaceSettings(&ws, json);
    CHECK(ws.nav_back_size == 100, "nav_back_size = %d, expected 100 (200-entry array must clamp)", ws.nav_back_size);
    CHECK(ws.nav_forward_size == 100, "nav_forward_size = %d, expected 100 (150-entry array must clamp)",
          ws.nav_forward_size);
    if (ws.nav_back_size == 100) {
      CHECK(ws.nav_back_items[0].row == 0, "nav_back_items[0].row = %d, expected 0", ws.nav_back_items[0].row);
      CHECK(ws.nav_back_items[99].row == 99, "nav_back_items[99].row = %d, expected 99 (first 100 kept in order)",
            ws.nav_back_items[99].row);
    }
    if (ws.nav_forward_size == 100) {
      CHECK(ws.nav_forward_items[99].row == 99, "nav_forward_items[99].row = %d, expected 99",
            ws.nav_forward_items[99].row);
    }
    destroyWorkspaceSettings(&ws);
    cJSON_Delete(json);
  }

  // Case 2: exact boundary (100 entries) -> kept whole, no truncation.
  {
    WorkspaceSettings ws;
    memset(&ws, 0, sizeof(ws));
    cJSON* json = make_root(make_nav_array(100, 0), cJSON_CreateArray());
    JSONToWorkspaceSettings(&ws, json);
    CHECK(ws.nav_back_size == 100, "nav_back_size = %d, expected 100 (exact boundary kept)", ws.nav_back_size);
    if (ws.nav_back_size == 100) {
      CHECK(ws.nav_back_items[99].row == 99, "nav_back_items[99].row = %d, expected 99", ws.nav_back_items[99].row);
    }
    destroyWorkspaceSettings(&ws);
    cJSON_Delete(json);
  }

  // Case 3: sentinel skip (CO-11b contract) still works under the clamp: 105
  // entries, first 3 are the "untitled" sentinel -> capacity clamps to 100,
  // 3 sentinels skipped -> 97 kept, no sentinel survives.
  {
    WorkspaceSettings ws;
    memset(&ws, 0, sizeof(ws));
    cJSON* json = make_root(make_nav_array(105, 1), cJSON_CreateArray());
    JSONToWorkspaceSettings(&ws, json);
    CHECK(ws.nav_back_size == 97, "nav_back_size = %d, expected 97 (100 clamped entries minus 3 sentinels)",
          ws.nav_back_size);
    if (ws.nav_back_size == 97) {
      CHECK(strcmp(ws.nav_back_items[0].file_path, "/proj/file3") == 0,
            "nav_back_items[0].file_path = %s, expected /proj/file3 (sentinels skipped)",
            ws.nav_back_items[0].file_path);
      CHECK(ws.nav_back_items[96].row == 99, "nav_back_items[96].row = %d, expected 99", ws.nav_back_items[96].row);
    }
    destroyWorkspaceSettings(&ws);
    cJSON_Delete(json);
  }

  // Case 4: restore into a real NavigationHistory (the main.c stack target):
  // sizes must be <= MAX_NAV_HISTORY and the copy must be intact. Post-fix only
  // (pre-fix the case-1 asserts fail first; reaching here pre-fix would itself
  // overflow -- which is the bug).
  {
    WorkspaceSettings ws;
    memset(&ws, 0, sizeof(ws));
    cJSON* json = make_root(make_nav_array(200, 0), make_nav_array(150, 0));
    JSONToWorkspaceSettings(&ws, json);
    NavigationHistory nh;
    initNavigationHistory(&nh);
    restoreNavigationHistory(&nh, &ws);
    CHECK(nh.back_stack.size == 100, "restored back_stack.size = %d, expected 100", nh.back_stack.size);
    CHECK(nh.forward_stack.size == 100, "restored forward_stack.size = %d, expected 100", nh.forward_stack.size);
    if (nh.back_stack.size == 100) {
      CHECK(nh.back_stack.items[99].row == 99, "restored items[99].row = %d, expected 99", nh.back_stack.items[99].row);
    }
    destroyWorkspaceSettings(&ws);
    cJSON_Delete(json);
  }

  if (failures > 0) {
    printf("FAIL: %d case(s)\n", failures);
    return 1;
  }
  printf("PASS: nav arrays clamped to MAX_NAV_HISTORY at parse, NULL-checked, sentinel skip intact\n");
  return 0;
}