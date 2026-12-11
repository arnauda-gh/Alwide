// DM-11 discriminator (C-probe level with a SIMULATED precondition, TS-15
// pattern — the fixed-next branch of insertNewLineInLineC is unreachable in
// production: middle chain segments are never `fixed` (fixed == lines[] head
// slots), verified via the fixed-assignment audit).
//
// insertNewLineInLineC (src/data-management/file_structure.c), the
// relative_column == element_number branch: newLine steals
// line_id.line->next's ch/counts; if that node were `fixed`, cleanup must
// reset IT — but the code reset line_id.line instead: pre-cursor content
// erased + the fixed node left double-owning the stolen array (content loss +
// double-free/leak class).
//
// Scenario: fill one line to 200 chars (head segment full) + 1 char (second
// segment), force the second segment fixed (simulated precondition), put the
// cursor at the END of the head segment, insert a newline:
//   pre-fix : head emptied (content loss) + head's ch array leaked -> FAIL
//   post-fix: head keeps its 200 chars, line 2 gets the moved char,
//             integrity holds, destroy is leak-free -> PASS
//
// Build/run: make test_dm11 && ./build/test_dm11   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_structure.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_dm04_read_bounds.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  Cursor c = initNewWrittableFile();
  FileNode* file = c.file_id.file;

  // 201 chars: head segment fills to MAX_ELEMENT_NODE (200), the 201st slides
  // into a second (malloc'd, non-fixed) segment.
  for (int i = 0; i < 201; i++) {
    Char_U8 ch = {{0, 0, 0, 0}};
    ch.t[0] = 'a';
    c = insertCharInLineC(c, ch);
  }

  LineNode* head = getLineForFileIdentifier(c.file_id);
  while (head->prev != NULL) {
    head = head->prev;
  }
  if (head->element_number != 200 || head->next == NULL || head->next->element_number != 1) {
    printf("FAIL: setup did not build a 200+1 two-segment line (head=%d next=%s)\n", head->element_number,
           head->next ? "present" : "NULL");
    destroyFullFile(file);
    return 1;
  }

  // SIMULATED precondition: production never fixes middle segments; force it
  // to drive the dead branch directly.
  head->next->fixed = true;

  // Cursor at the END of the head segment (relative_column == element_number).
  Cursor at_split = moduloCursorR(file, 1, 200);
  Cursor after = insertNewLineInLineC(at_split);

  LineNode* head_after = getLineForFileIdentifier(tryToReachAbsPosition(after, 1, 0).file_id);
  while (head_after->prev != NULL) {
    head_after = head_after->prev;
  }
  int line1_chars = sizeLineNode(head_after);
  LineNode* line2_first = getLineForFileIdentifier(tryToReachAbsPosition(after, 2, 0).file_id);
  int line2_chars = sizeLineNode(line2_first);

  printf("[DM-11] after insertNewLineInLineC: line1=%d chars line2=%d chars integrity=%s\n", line1_chars, line2_chars,
         checkFileIntegrity(file) ? "ok" : "BROKEN");

  if (line1_chars != 200) {
    printf("FAIL: pre-cursor segment lost %d chars (expected 200 kept, got %d) — wrong-node reset\n", 200 - line1_chars,
           line1_chars);
    destroyFullFile(file);
    return 1;
  }
  if (line2_chars != 1) {
    printf("FAIL: moved segment wrong on line 2 (expected 1 char, got %d)\n", line2_chars);
    destroyFullFile(file);
    return 1;
  }
  if (!checkFileIntegrity(file)) {
    printf("FAIL: file integrity broken after the fixed-next branch\n");
    destroyFullFile(file);
    return 1;
  }

  // Teardown: restore the production invariant (malloc'd segments are never
  // fixed) so destroyFullLine frees the simulated segment — a fixed node is
  // lines[]-slot-owned by design and destroyFullLine would not free it.
  LineNode* tail_seg = head_after->next;
  if (tail_seg != NULL) {
    tail_seg->fixed = false;
  }
  destroyFullFile(file); // pre-fix: the stolen node is orphaned here and the erased head's ch array leaks (LSan catches)

  printf("PASS: insertNewLineInLineC fixed-next branch resets the STOLEN node (content preserved, no leak)\n");
  return 0;
}