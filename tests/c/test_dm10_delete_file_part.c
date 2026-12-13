// DM-10 discriminator (C-probe level).
//
// deleteFilePart's ROOT branch (src/data-management/file_structure.c, the
// `prev == NULL` "node is fixed" path) zeroed element_number BEFORE the
// destroy loop re-read it -> 0 iterations, then free(lines) freed the slot
// array without the contents: every LineNode ch array + non-fixed segment
// LEAKED, and lines_byte_count[] was left STALE (contrast initEmptyFileNode,
// which zeroes all MAX_ELEMENT_NODE entries). checkByteCountIntegrity bounds
// its sums by element_number, so the drift also passes the render-time assert
// silently.
//
// REACHABILITY NOTE (verified while building this probe — see scenario A):
// the branch needs a (head, relative_row == 0) entry. The only caller,
// bulkDelete (file_structure.c), passes cursor.file_id AS-IS (its
// tryToReachAbsRow(x, x.absolute_row) early-returns), and editor cursors are
// 1-based (relative_row >= 1; initNewWrittableFile asserts relative_row == 1
// for the first line). Scenario A traces the catalog's trigger (>=202-line
// file, selection (1,0) -> row 202+, Delete/Ctrl+X = bulkDelete): the partial
// branch consumes the range (atDelete = min(length, element-1) first), the
// root branch does NOT fire, and the head keeps its truncated first line. The
// catalog's "root branch executes" claim does not hold for that input on
// current code; the branch stays reachable only for a direct (head, 0) entry.
// Scenario B therefore drives the branch directly (simulated precondition,
// TS-15 pattern) and is the discriminator; scenario A pins the editor-path
// behavior so the fix cannot regress it.
//
// Scenario B: 202-line file with content on line 1 ("xyz" -> head
// lines_byte_count[0] = 3), then deleteFilePart((head, rel 0), 200):
//   pre-fix : element_number/byte_count zeroed, loop skipped, lines freed ->
//             lines_byte_count[0] stays 3 -> FAIL; ~200 ch arrays leak (LSan).
//   post-fix: destroyFullLine over all lines BEFORE zeroing, lines freed +
//             NULLed, every lines_byte_count[i] == 0 -> PASS, LSan clean.
//
// Build/run: make test_dm10 && ./build/test_dm10   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "data-management/utf_8_extractor.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as tests/c/test_ts15_search_buffer.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

// deleteFilePart is internal (commented out of file_structure.h).
void deleteFilePart(FileIdentifier file_id, int length);

static void insert_single_byte(Cursor* c, char b) {
  Char_U8 ch = {{0, 0, 0, 0}};
  ch.t[0] = b;
  *c = insertCharInLineC(*c, ch);
}

// Build a 202-line file: head node holds 200 lines, the next node 2.
static Cursor build_202_line_file(void) {
  Cursor c = initNewWrittableFile();
  for (int i = 0; i < 201; i++) {
    c = insertNewLineInLineC(c);
  }
  return c;
}

static FileNode* head_of(Cursor c) {
  FileNode* head = c.file_id.file;
  while (head->prev != NULL) {
    head = head->prev;
  }
  return head;
}

int main(void) {
  // Line-buffer stdout: LeakSanitizer's _exit() on leak reports runs BEFORE
  // glibc's stdio flush, so buffered printf output would be lost on FAIL.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // ---- Scenario A: the catalog trigger through the real caller (bulkDelete)
  {
    Cursor c = build_202_line_file();
    FileNode* head = head_of(c);
    FileNode* second = head->next;
    printf("[DM-10][A] setup: head lines=%d, second lines=%d\n", head->element_number,
           second != NULL ? second->element_number : -1);

    // Content on line 1 and on the last line (202).
    Cursor l1 = tryToReachAbsPosition(c, 1, 0);
    for (const char* p = "xyz"; *p != '\0'; p++) {
      insert_single_byte(&l1, *p);
      l1 = tryToReachAbsPosition(l1, 1, cursor_col(l1) + 1);
    }
    Cursor l202 = tryToReachAbsPosition(c, 202, 0);
    for (const char* p = "abcde"; *p != '\0'; p++) {
      insert_single_byte(&l202, *p);
      l202 = tryToReachAbsPosition(l202, 202, cursor_col(l202) + 1);
    }

    // Selection (1,0) -> (202,0), Delete semantics = bulkDelete.
    Cursor cur = tryToReachAbsPosition(c, 1, 0);
    Cursor sel = tryToReachAbsPosition(cur, 202, 0);
    cur = bulkDelete(cur, sel);

    head = head_of(cur);
    int total_lines = 0;
    for (FileNode* f = head; f != NULL; f = f->next) {
      total_lines += f->element_number;
    }
    printf("[DM-10][A] after bulkDelete: head lines=%d, head->next=%s, total lines=%d, byte_count=%d\n",
           head->element_number, head->next != NULL ? "alive" : "NULL (destroyed)", total_lines, head->byte_count);

    bool ok = true;
    if (head->element_number < 1) {
      printf("[DM-10][A] FAIL: the head node was EMPTIED — the root branch "
             "fired through bulkDelete (behavior changed vs pre-fix trace)\n");
      ok = false;
    }
    if (!checkFileIntegrity(head)) {
      printf("[DM-10][A] FAIL: checkFileIntegrity failed after bulkDelete\n");
      ok = false;
    }
    // Observed stable pre-fix behavior (the DM-10 fix does not touch this
    // path — the root branch never fires here): the selection delete leaves
    // ONE line in the head node and destroys the second FileNode.
    if (total_lines != 1) {
      printf("[DM-10][A] FAIL: expected 1 remaining line (observed stable "
             "pre-fix behavior), got %d\n", total_lines);
      ok = false;
    }
    destroyFullFile(head);
    if (!ok) {
      return 1;
    }
    printf("[DM-10][A] PASS: editor-path selection delete keeps the head node "
           "and integrity (root branch not taken — see reachability note)\n");
  }

  // ---- Scenario B: direct (head, relative_row == 0) entry into the root branch
  {
    Cursor c = build_202_line_file();
    FileNode* head = head_of(c);

    // Content on line 1 so lines_byte_count[0] is non-zero (stale-cache proof).
    Cursor l1 = tryToReachAbsPosition(c, 1, 0);
    for (const char* p = "xyz"; *p != '\0'; p++) {
      insert_single_byte(&l1, *p);
      l1 = tryToReachAbsPosition(l1, 1, cursor_col(l1) + 1);
    }
    if (head->lines_byte_count[0] != 3) {
      printf("[DM-10][B] FAIL: setup lines_byte_count[0]=%d, expected 3\n", head->lines_byte_count[0]);
      destroyFullFile(head);
      return 1;
    }

    // Direct root-branch entry: (head, rel 0), delete all 200 head lines.
    FileIdentifier anchor = moduloFileIdentifierR(head, 0);
    deleteFilePart(anchor, 200);

    bool ok = true;
    if (head->element_number != 0 || head->byte_count != 0 || head->current_max_element_number != 0) {
      printf("[DM-10][B] FAIL: counters not zeroed (elements=%d bytes=%d max=%d)\n", head->element_number,
             head->byte_count, head->current_max_element_number);
      ok = false;
    }
    if (head->lines != NULL) {
      printf("[DM-10][B] FAIL: lines not NULLed\n");
      ok = false;
    }
    for (int i = 0; i < MAX_ELEMENT_NODE; i++) {
      if (head->lines_byte_count[i] != 0) {
        printf("[DM-10][B] FAIL: stale lines_byte_count[%d]=%d after full delete "
               "(the destroy loop ran 0 times pre-fix)\n", i, head->lines_byte_count[i]);
        ok = false;
        break;
      }
    }
    destroyFullFile(head); // frees head + the remaining second node
    if (!ok) {
      return 1;
    }
    printf("[DM-10][B] PASS: root branch destroys line contents before "
           "zeroing and clears lines_byte_count[]\n");
  }

  printf("PASS: DM-10 deleteFilePart root branch leak + stale caches fixed\n");
  return 0;
}