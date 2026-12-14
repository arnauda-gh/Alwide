#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>

#include "data-management/file_management.h"
#include "data-management/file_structure.h"
#include "io-management/io_manager.h"
#include "config/language_feature.h"
#include "utils/tools.h"

// Dummy declarations for global vars needed by the linked objects
int color_pair = 1;
int color_index = 1;
void* config = NULL;
void* language_features = NULL;
void* parsers = NULL;
void* lsp_servers = NULL;
void* workspace_settings = NULL;

double get_time_ms() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

void check_corruption(FileNode* root, const char* stage) {
  FileNode* fn = root;
  while (fn != NULL) {
    for (int i = 0; i < fn->element_number; i++) {
      if (fn->lines[i].prev != NULL) {
        fprintf(stderr, "[%s] CORRUPTION DETECTED: fn->lines[%d].prev = %p (lines = %p)\n", 
                stage, i, (void*)fn->lines[i].prev, (void*)fn->lines);
      }
    }
    fn = fn->next;
  }
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "Usage: %s <filename>\n", argv[0]);
    return 1;
  }

  char* filename = argv[1];

  LF_Tabulation tab = { .size = 4, .use_space = true };

 // 1. Measure load time
  double start = get_time_ms();
  Cursor cursor = initWrittableFileFromFile(filename, &tab);
  double end = get_time_ms();
  double load_time = end - start;

  FileNode* root = cursor.file_id.file;
  check_corruption(root, "After Load");

 // 2. Count lines and characters
  int line_count = sizeFileNode(root);

  FileNode* node = root;
  int char_count = 0;
  int byte_count = 0;
  while (node != NULL) {
    byte_count += node->byte_count;
    for (int i = 0; i < node->element_number; i++) {
      LineNode* line = node->lines + i;
      while (line != NULL) {
        char_count += line->element_number;
        line = line->next;
      }
    }
    node = node->next;
  }

  printf("%s | Lines: %5d | Chars: %7d | Bytes: %7d | Load Time: %8.3f ms", 
         filename, line_count, char_count, byte_count, load_time);

  if (line_count > 0) {
 // 3. tryToReachAbsPosition from beginning
    start = get_time_ms();
    Cursor c_reach_last = tryToReachAbsPosition(cursor, line_count, 0);
    end = get_time_ms();
    double reach_time = end - start;
    check_corruption(root, "After Reach Last");

 // 4. getIndexForCursor at end
    start = get_time_ms();
    unsigned int end_idx = getIndexForCursor(c_reach_last);
    end = get_time_ms();
    double get_idx_time = end - start;
    check_corruption(root, "After GetIndex End");

 // 4b. getCursorForIndex to middle index
    Cursor mid_cursor = tryToReachAbsPosition(cursor, line_count / 2, 0);
    unsigned int mid_idx = getIndexForCursor(mid_cursor);
    start = get_time_ms();
    Cursor c_mid = getCursorForIndex(cursor, mid_idx);
    end = get_time_ms();
    double get_cursor_time = end - start;
    check_corruption(root, "After GetCursor Mid");

 // 5. Sequential moveRight (1000 chars)
    int scan_count = 1000;
    if (scan_count > char_count) scan_count = char_count;
    Cursor scan_cursor = cursor;
    start = get_time_ms();
    for (int s = 0; s < scan_count; s++) {
      scan_cursor = moveRight(scan_cursor);
    }
    end = get_time_ms();
    double move_time = end - start;
    check_corruption(root, "After moveRight");

 // 5b. Benchmark byteCursorToCursor
    int test_row = line_count / 2;
    Cursor line_start_cursor = tryToReachAbsPosition(cursor, test_row, 0);
    int line_bytes = line_start_cursor.file_id.file->lines_byte_count[line_start_cursor.file_id.relative_row - 1];
    if (line_bytes < 10) line_bytes = 10;
    start = get_time_ms();
    for (int t = 0; t < 1000; t++) {
      int byte_col = (t * 7) % line_bytes;
      volatile Cursor dummy = byteCursorToCursor(line_start_cursor, test_row - 1, byte_col);
      (void)dummy;
    }
    end = get_time_ms();
    double byte_cursor_time = end - start;

 // 5c. Benchmark LSP_pos_from_cursor
    start = get_time_ms();
    int test_cols = line_start_cursor.line_id.line->element_number;
    if (test_cols < 1) test_cols = 1;
    for (int t = 0; t < 1000; t++) {
      int col = (t * 3) % test_cols;
      Cursor col_cursor = cursorOf(line_start_cursor.file_id, tryToReachAbsColumn(line_start_cursor.line_id, col));
      volatile LSP_Position lsp_pos = LSP_pos_from_cursor(NULL, col_cursor);
      (void)lsp_pos;
    }
    end = get_time_ms();
    double lsp_pos_time = end - start;

    printf(" | Reach: %.3f ms | GetIndex: %.3f ms | GetCursor: %.3f ms | moveRight x%d: %.3f ms | byteCursor x1000: %.3f ms | lspPos x1000: %.3f ms", 
           reach_time, get_idx_time, get_cursor_time, scan_count, move_time, byte_cursor_time, lsp_pos_time);
  }

  printf("\n");

  destroyFullFile(root);
  return 0;
}
