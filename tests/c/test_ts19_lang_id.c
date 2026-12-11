// TS-19 discriminator (C-probe level -- the defect is NOT e2e-observable on
// this build: the e2e PTY path is masked by a deterministic 0x00 stack byte
// at InjectionDescriptor.lang_id[99], so the unterminated-buffer scan stops
// inside the object and no ASAN report fires; three pre-fix e2e runs passed).
//
// extractInjectionDataFromCapture must NUL-terminate injection->lang_id for
// #set! injection.language overrides of >= LANG_ID_LENGTH-1 chars (the old
// strncpy(injection->lang_id, override, LANG_ID_LENGTH - 1) leaves the buffer
// unterminated; injection_init zeroes only lang_id[0]).
//
// Determinism: the descriptor is PRE-FILLED with 0xAB so an unterminated
// lang_id cannot hide behind zero stack garbage (in a real session the slot
// at lang_id[99] happened to hold 0x00). capture_count = 0 keeps the probe
// off the cursor/TSQuery paths -- only injection_init + the strncpy run.
//
// Build/run: make test_ts19 && ./test_ts19   (exit 0 = PASS)
//   pre-fix : lang_id len within buffer = 100 -> FAIL (unterminated)
//   post-fix: lang_id len within buffer =  99 -> PASS (truncated + terminated)

#include <stdio.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_query.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as src/test_line.c. The probe never uses them -- capture_count
// = 0 keeps execution inside injection_init + the strncpy path.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

// Defined in tree_query.c without a header declaration; mirror the definition.
bool extractInjectionDataFromCapture(Cursor* cursor, TSQuery* query, TSQueryMatch* qmatch,
                                     InjectionDescriptor* injection, const char* override_lang_id);

int main(void) {
  InjectionDescriptor inj;
  memset(&inj, 0xAB, sizeof(inj)); // non-zero garbage pattern (see header note)

  TSQueryMatch qmatch;
  memset(&qmatch, 0, sizeof(qmatch)); // capture_count = 0

  // 119-char override ('X' * 119 + NUL): >= LANG_ID_LENGTH-1 (99).
  char long_override[120];
  memset(long_override, 'X', sizeof(long_override));
  long_override[sizeof(long_override) - 1] = '\0';

  extractInjectionDataFromCapture(NULL, NULL, &qmatch, &inj, long_override);

  size_t len = strnlen(inj.lang_id, LANG_ID_LENGTH);
  printf("lang_id length within the %d-byte buffer: %zu\n", LANG_ID_LENGTH, len);
  if (len >= (size_t)LANG_ID_LENGTH) {
    printf("FAIL: lang_id NOT NUL-terminated for a 119-char #set! override (TS-19: "
           "later strcmp/snprintf reads run out of bounds)\n");
    return 1;
  }
  if (len != (size_t)(LANG_ID_LENGTH - 1)) {
    printf("FAIL: lang_id length %zu != expected %d\n", len, LANG_ID_LENGTH - 1);
    return 1;
  }
  printf("PASS: override truncated to %d chars and NUL-terminated\n", LANG_ID_LENGTH - 1);
  return 0;
}