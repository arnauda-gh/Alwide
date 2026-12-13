#include "viewport_history.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../utils/tools.h"
#include "io_manager.h"

void createConfigDir() {
  const char* home = getenv("HOME");
  if (!home || home[0] == '\0') {
    return;
  }
  char dir_path[PATH_MAX];
  int n = snprintf(dir_path, sizeof(dir_path), "%s%s", home, FILE_HISTORY_PATH);
  if (n > 0 && (size_t)n < sizeof(dir_path)) {
    mkdir_p(dir_path, 0700);
  }
}


void getLastFilePosition(char* fileName, int* row, int* column, int* screen_x, int* screen_y) {
  createConfigDir();

  const char* home = getenv("HOME");
  if (!home) {
    *row = 1;
    *column = 0;
    return;
  }

  char path[PATH_MAX];
  int n = snprintf(path, sizeof(path), "%s%s%llu", home, FILE_HISTORY_PATH, hashFileName(fileName));
  if (n < 0 || (size_t)n >= sizeof(path)) {
    *row = 1;
    *column = 0;
    return;
  }

  FILE* f = fopen(path, "r");

  if (f == NULL) {
    *row = 1;
    *column = 0;
    return;
  }

  // DM-16: fscanf writes ONLY what it matches — a truncated/corrupted entry
  // (crash during write, disk full) would leave partial garbage in the
  // caller's outputs. Fall back to the documented defaults, same as every
  // early-return path above.
  int parsed = fscanf(f, " %d %d %d %d", row, column, screen_x, screen_y);

  fclose(f);

  if (parsed != 4) {
    *row = 1;
    *column = 0;
    *screen_x = 1;
    *screen_y = 1;
  }
}

void setlastFilePosition(char* fileName, int row, int column, int screen_x, int screen_y) {
  createConfigDir();

  const char* home = getenv("HOME");
  if (!home) {
    return;
  }

  char path[PATH_MAX];
  int n = snprintf(path, sizeof(path), "%s%s%llu", home, FILE_HISTORY_PATH, hashFileName(fileName));
  if (n < 0 || (size_t)n >= sizeof(path)) {
    return;
  }

  FILE* f = fopen(path, "w");

  if (f == NULL) {
    printf("Error saving history.\r\n");
    return;
  }

  fprintf(f, "%d %d \n %d %d", row, column, screen_x, screen_y);

  fclose(f);
}


void fetchSavedCursorPosition(IO_FileID file, Cursor* cursor, int* screen_x, int* screen_y) {
  if (file.status == EXIST) {
    int loaded_row;
    int loaded_column;

    getLastFilePosition(file.path_abs, &loaded_row, &loaded_column, screen_x, screen_y);
    // DM-16: clamp corrupted values INTO the asserts' domain instead of
    // aborting on them — a corrupted history file is recoverable input, not
    // a programming error (the asserts stay for genuine invariant breaks).
    // Without this, release builds fed a garbage column into
    // moduloLineIdentifierR's unvalidated-column walk (DM-05 primitive) and
    // garbage viewport coords reached the renderer.
    if (loaded_row < 1) {
      loaded_row = 1;
    }
    if (loaded_column < 0) {
      loaded_column = 0;
    }
    if (*screen_x < 1) {
      *screen_x = 1;
    }
    if (*screen_y < 1) {
      *screen_y = 1;
    }
    // if assert don't pass file_history is corrupted.
    assert(loaded_row >= 1);
    assert(loaded_column >= 0);

    cursor->file_id = tryToReachAbsRow(cursor->file_id, loaded_row);
    cursor->line_id =
      tryToReachAbsColumn(moduloLineIdentifierR(getLineForFileIdentifier(cursor->file_id), 0), loaded_column);

    // TODO may check for screen_x and screen_y to be not too far from code.
  }
}

ViewPort viewPortOf(gui_Context* context, int* screen_x, int* screen_y) {
  return (ViewPort){.gui = context, .screen_x = screen_x, .screen_y = screen_y};
}
