#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../utils/tools.h"
#include "file_management.h"
#include "state_control.h"

static uint64_t global_state_id_counter = 1;

void initHistory(History* history) {
  history->state_id = global_state_id_counter++;
  history->action.action = ACTION_NONE;
  history->action.time = 0;
  history->prev = NULL;
  history->next = NULL;
}

Cursor undo(History** history_p, Cursor cursor, void (*onEachStateChange)(Action action, Cursor* cursor, void* payload),
            void* payload, LF_Tabulation* tab) {
  History* history = *history_p;

  // If history is at root return and do nothing. Can't undo ;).
  if (history->action.action == ACTION_NONE) {
    return cursor;
  }

  time_val canceled_time_action = history->action.time;
  cursor = doReverseAction(&history->action, cursor, onEachStateChange, payload, tab);
  history->action.time = canceled_time_action;

  *history_p = history->prev;

  if (diff2Time(history->action.time, history->prev->action.time) < TIME_CONSIDER_UNIQUE_UNDO) {
    return undo(history_p, cursor, onEachStateChange, payload, tab);
  }

  return cursor;
}

Cursor redo(History** history_p, Cursor cursor, void (*onEachStateChange)(Action action, Cursor* cursor, void* payload),
            void* payload, LF_Tabulation* tab) {
  History* history = *history_p;

  // If history is at the end return and do nothing. Cannot redo nothing ;).
  if (history->next == NULL) {
    return cursor;
  }

  *history_p = history->next;
  history = *history_p;

  time_val canceled_time_action = history->action.time;

  cursor = doReverseAction(&history->action, cursor, onEachStateChange, payload, tab);
  history->action.time = canceled_time_action;

  if (history->next != NULL &&
      diff2Time(history->action.time, history->next->action.time) < TIME_CONSIDER_UNIQUE_UNDO) {
    return redo(history_p, cursor, onEachStateChange, payload, tab);
  }

  return cursor;
}


void saveAction(History** history_p, Action action,
                void (*onEachStateChange)(Action action, Cursor* cursor, void* payload), Cursor* cursor,
                void* payload) {
  History* history = *history_p;
  if (action.action == ACTION_NONE) {
    return;
  }

  destroyEndOfHistory(history);
  assert(history->next == NULL);

  assert(history != NULL);
  history->next = malloc(sizeof(History));

  assert(history->next != NULL);
  // DM-13: release builds must not deref NULL (the assert above is the debug
  // fail-fast). On OOM the action is NOT recorded: drop its payload
  // (ownership was not transferred) and return — the edit stays applied but
  // unundoable and dependents are not notified. Graceful, no crash.
  if (history->next == NULL) {
    fprintf(stderr, "Impossible to record undo action, out of memory.\r\n");
    destroyAction(action);
    return;
  }
  history->next->state_id = global_state_id_counter++;
  history->next->prev = history;
  history->next->next = NULL;
  history->next->action = action;

  history = history->next;

  *history_p = history;


  if (onEachStateChange != NULL) {
    onEachStateChange(action, cursor, payload);
  }
}

/*
 * DM-05: moduloLineIdentifierR TRUSTS its column — an out-of-range column
 * walks off the line chain (assert(line->next != NULL) aborts debug/ASAN,
 * release derefs NULL). Restored undo descriptors come from a state file
 * that authenticates only by filename hash + mtime, so a tampered column
 * can reach it. Clamp every replayed position into the LIVE line's bounds
 * first: for a legitimate history this is a no-op (each action's descriptor
 * is valid on the buffer state its undo operates on — an insert's range
 * exists in the post-insert buffer, a delete's start column survives the
 * deletion), while a tampered descriptor misapplies a bounded edit instead
 * of crashing. Rows are already clamped by tryToReachAbsRow.
 */
static LineIdentifier clampedLineIdentifierFor(FileIdentifier file_id, int column) {
  LineNode* line = getLineForFileIdentifier(file_id);
  if (column < 0) {
    column = 0;
  }
  int length = sizeLineNode(line);
  if (column > length) {
    column = length;
  }
  return moduloLineIdentifierR(line, column);
}

Cursor doReverseAction(Action* action_p, Cursor cursor,
                       void (*onEachStateChange)(Action action, Cursor* cursor, void* payload), void* payload,
                       LF_Tabulation* tabulation) {
  Action action = *action_p;
  Cursor tmp;
  Cursor tmp_end;
  ACTION_TYPE type = action.action;
  switch (type) {
    case DELETE_ONE:
      tmp.file_id = tryToReachAbsRow(cursor.file_id, action.cur.row);
      tmp.line_id = clampedLineIdentifierFor(tmp.file_id, action.cur.column);
      if (action.unique_ch == '\n') {
        cursor = insertNewLineInLineC(tmp);
        destroyAction(action);
        *action_p = createInsertAction(cursor, cursor_to_desc(tmp));
        if (onEachStateChange != NULL) {
          onEachStateChange(*action_p, &cursor, payload);
        }
        return cursor;
      }
      cursor = insertCharInLineC(tmp, unicode_to_utf8(action.unique_ch));
      destroyAction(action);
      *action_p = createInsertAction(cursor, cursor_to_desc(tmp));
      if (onEachStateChange != NULL) {
        onEachStateChange(*action_p, &cursor, payload);
      }
      return cursor;
    case DELETE:
      tmp.file_id = tryToReachAbsRow(cursor.file_id, action.cur.row);
      tmp.line_id = clampedLineIdentifierFor(tmp.file_id, action.cur.column);
      cursor = insertCharArrayAtCursor(tmp, action.ch, tabulation);
      destroyAction(action);
      *action_p = createInsertAction(cursor, cursor_to_desc(tmp));
      if (onEachStateChange != NULL) {
        onEachStateChange(*action_p, &cursor, payload);
      }
      return cursor;
    case INSERT:
      tmp.file_id = tryToReachAbsRow(cursor.file_id, action.cur.row);
      tmp.line_id = clampedLineIdentifierFor(tmp.file_id, action.cur.column);
      tmp_end.file_id = tryToReachAbsRow(cursor.file_id, action.cur_end.row);
      tmp_end.line_id = clampedLineIdentifierFor(tmp_end.file_id, action.cur_end.column);

      destroyAction(action);
      *action_p = createDeleteAction(tmp, cursor_to_desc(tmp_end));
      deleteSelection(&tmp, &tmp_end);
      if (onEachStateChange != NULL) {
        onEachStateChange(*action_p, &tmp, payload);
      }
      return tmp;
    case ACTION_NONE:
      return cursor;
    default:
      assert(false);
  }
}

Action createDeleteAction(Cursor cur1, CursorDescriptor cur2_desc) {
  if (cursor_is_disabled(cur1) || cursor_desc_is_disabled(cur2_desc)) {
    Action action;
    action.action = ACTION_NONE;
    action.time = 0;
    return action;
  }

  Cursor cur2 = tryToReachAbsPosition(cur1, cur2_desc.row, cur2_desc.column);

  if (cursor_le(cur2, cur1)) {
    Cursor tmp = cur1;
    cur1 = cur2;
    cur2 = tmp;
  }

  Action action;
  action.time = timeInMilliseconds();
  action.cur = cursor_to_desc(cur1);
  // Not used.
  Cursor disabled_cursor = cursor_disable(cur1);
  action.cur_end = cursor_to_desc(disabled_cursor);

  char* dump = dumpSelection(cur1, cur2);

  if (dump[0] == '\0') { // Empty selection
    free(dump);
    action.action = ACTION_NONE;
    action.time = 0;
    return action;
  }

  // If there is only 1 element to save we don't use malloc. We use unique_ch.
  if (dump[1] == '\0') {
    action.action = DELETE_ONE;
    action.ch = NULL;
    action.unique_ch = dump[0];
    action.byte_start = getIndexForCursor(cur1);
    action.byte_end = action.byte_start + 1;

    free(dump);
    return action;
  }


  action.action = DELETE;
  action.unique_ch = '\0';
  action.ch = dump;
  action.byte_start = getIndexForCursor(cur1);
  action.byte_end = getIndexForCursor(cur2);

  assert(action.ch != NULL);

  return action;
}

Action createInsertAction(Cursor cur1, CursorDescriptor cur2_desc) {
  Cursor cur2 = tryToReachAbsPosition(cur1, cur2_desc.row, cur2_desc.column);
  if (cursor_eq(cur1, cur2)) {
    Action action;
    action.action = ACTION_NONE;
    action.time = 0;
    return action;
  }
  Action action;
  action.action = INSERT;
  // Know that cur is the first cursor can be useful.
  if (cursor_le(cur2, cur1) == true) {
    Cursor tmp = cur1;
    cur1 = cur2;
    cur2 = tmp;
  }
  action.time = timeInMilliseconds();
  action.unique_ch = '\0';
  action.ch = NULL;
  action.cur = cursor_to_desc(cur1);
  action.cur_end = cursor_to_desc(cur2);
  action.byte_start = getIndexForCursor(cur1);
  action.byte_end = getIndexForCursor(cur2);
  return action;
}

void destroyAction(Action action) {
  if (action.action == ACTION_NONE) {
    return;
  }
  free(action.ch);
}

void destroyEndOfHistory(History* history) {
  assert(history != NULL);
  History* tmp = history;

  history = history->next;
  while (history != NULL) {
    History* tmp2 = history;
    history = history->next;

    if (tmp2->action.action != ACTION_NONE) {
      destroyAction(tmp2->action);
    }
    free(tmp2);
  }

  tmp->next = NULL;
}


void createTmpDir() {
  char dir[PATH_MAX];
  getAlwideStateDir(dir, sizeof(dir), "state_control");
}

bool saveCurrentStateControl(History root, History* current_state, char* fileName) {
  char state_dir[PATH_MAX];
  if (!getAlwideStateDir(state_dir, sizeof(state_dir), "state_control")) {
    return false;
  }

  char fileStateControl[PATH_MAX];
  int n = snprintf(fileStateControl, sizeof(fileStateControl), "%s/%llu", state_dir, hashFileName(fileName));
  if (n < 0 || (size_t)n >= sizeof(fileStateControl)) {
    return false;
  }

  // DM-12: stat() BEFORE the state file is opened/truncated. A failure here
  // (source deleted/unreadable race, or a path that was never saved) used to
  // persist an UNINITIALIZED st_mtime as the state file's integrity guard —
  // weakening the persistent-undo restore gate (DM-05 class). Skipping the
  // save is safe: the load path rejects a state file whose mtime does not
  // match the source file's, and callers already handle a false return
  // (notifyUser "Failed to save undo history state.").
  struct stat attr;
  if (stat(fileName, &attr) != 0) {
    fprintf(stderr, "Impossible to save state control, couldn't stat %s.\r\n", fileName);
    return false;
  }

  int fd = open(fileStateControl, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    fprintf(stderr, "Impossible to save state control, couldn't open file %s.\r\n", fileStateControl);
    return false;
  }

  FILE* f = fdopen(fd, "w");
  if (f == NULL) {
    close(fd);
    fprintf(stderr, "Impossible to save state control, couldn't open file %s.\r\n", fileStateControl);
    return false;
  }

  fprintf(f, "%ld\n", (long)attr.st_mtime);

  History* current = root.next;
  while (current != NULL) {
    char isCurrentState = current == current_state ? 'y' : 'n';
    fprintf(f, "%c %c %lld\n", isCurrentState, current->action.action, current->action.time);

    switch (current->action.action) {
      case DELETE:
        fprintf(f, "%d %d %d\n", current->action.cur.row, current->action.cur.column, current->action.byte_start);
        fprintf(f, "%ld\n", strlen(current->action.ch));
        fprintf(f, "%s\n", current->action.ch);
        break;
      case DELETE_ONE:
        fprintf(f, "%d %d %d\n", current->action.cur.row, current->action.cur.column, current->action.byte_start);
        fprintf(f, "%c\n", current->action.unique_ch);
        break;
      case INSERT:
        fprintf(f, "%d %d %d\n", current->action.cur.row, current->action.cur.column, current->action.byte_start);
        fprintf(f, "%d %d %d\n", current->action.cur_end.row, current->action.cur_end.column, current->action.byte_end);
        break;
      case ACTION_NONE:
        break;
      default:
        assert(false);
    }
    current = current->next;
  }

  fclose(f);
  return true;
}

/*
 * DM-05: the loader validates payload LENGTHS but not descriptor VALUES.
 * Row < 1 / column < 0 are unambiguously invalid — every legitimate producer
 * emits absolute_row >= 1 / absolute_column >= 0 (disabled cursors are
 * rejected as ACTION_NONE before recording) — so drop the WHOLE history on
 * them (the corrupt: path). Full bounds validation against the live buffer
 * at load is deliberately NOT done: earlier actions' positions legitimately
 * refer to buffer states that later actions shifted (e.g. insert at col 4,
 * then delete the text, save, reopen — the insert's cur_end col 4 exceeds
 * the final empty line's length, yet undoing it after the delete-undo is
 * still valid). Buffer-relative out-of-range values are handled at replay
 * time by clampedLineIdentifierFor() instead.
 */
static bool action_descriptors_sane(const Action* action) {
  switch (action->action) {
    case DELETE:
    case DELETE_ONE:
      return action->cur.row >= 1 && action->cur.column >= 0;
    case INSERT:
      return action->cur.row >= 1 && action->cur.column >= 0 && action->cur_end.row >= 1 &&
             action->cur_end.column >= 0;
    case ACTION_NONE:
      return true;
    default:
      return false;
  }
}

void loadCurrentStateControl(History* root, History** current_state, IO_FileID io_file) {
  *current_state = root;
  initHistory(root);

  if (io_file.status != EXIST) {
    return;
  }

  char state_dir[PATH_MAX];
  if (!getAlwideStateDir(state_dir, sizeof(state_dir), "state_control")) {
    return;
  }

  char fileStateControl[PATH_MAX];
  int n = snprintf(fileStateControl, sizeof(fileStateControl), "%s/%llu", state_dir, hashFileName(io_file.path_abs));
  if (n < 0 || (size_t)n >= sizeof(fileStateControl)) {
    return;
  }

  int fd = open(fileStateControl, O_RDONLY | O_NOFOLLOW);
  if (fd < 0) {
    return;
  }

  FILE* f = fdopen(fd, "r");
  if (f == NULL) {
    close(fd);
    return;
  }

  struct stat attr;
  if (stat(io_file.path_abs, &attr) != 0) {
    fclose(f);
    return;
  }

  long loaded_sec;
  if (fscanf(f, "%ld\n", &loaded_sec) != 1) {
    fclose(f);
    return;
  }

  if (loaded_sec != (long)attr.st_mtime) {
    fclose(f);
    return;
  }

  History* state_to_return = *current_state;
  char scan_separtor;
  while (true) {
    char isCurrentState;
    if (fscanf(f, "%c", &isCurrentState) != 1) {
      break;
    }

    Action action;
    action.ch = NULL;
    action.unique_ch = '\0';
    char tmp_ch_action_read = '\0';
    if (fscanf(f, "%c%c%c%lld%c", &scan_separtor, &tmp_ch_action_read, &scan_separtor, &action.time,
               &scan_separtor) != 5) {
      goto corrupt;
    }
    action.action = tmp_ch_action_read;

    switch (action.action) {
      case DELETE:
        if (fscanf(f, "%d%c%d%c%d%c", &action.cur.row, &scan_separtor, &action.cur.column, &scan_separtor,
                   &action.byte_start, &scan_separtor) != 6) {
          goto corrupt;
        }
        /* Reject malformed or oversized lengths before allocating and reading raw payload. */
        long str_len = -1;
        if (fscanf(f, "%ld%c", &str_len, &scan_separtor) != 2 || str_len < 0 || str_len > 16L * 1024L * 1024L) {
          goto corrupt;
        }
        action.ch = malloc((size_t)str_len + 1);
        if (action.ch == NULL) {
          goto corrupt;
        }
        if (str_len > 0 && fread(action.ch, 1, (size_t)str_len, f) != (size_t)str_len) {
          free(action.ch);
          goto corrupt;
        }
        action.ch[str_len] = '\0';
        (void)fgetc(f);
        break;
      case DELETE_ONE:
        if (fscanf(f, "%d%c%d%c%d%c", &action.cur.row, &scan_separtor, &action.cur.column, &scan_separtor,
                   &action.byte_start, &scan_separtor) != 6) {
          goto corrupt;
        }
        if (fscanf(f, "%c%c", &action.unique_ch, &scan_separtor) != 2) {
          goto corrupt;
        }
        break;
      case INSERT:
        if (fscanf(f, "%d%c%d%c%d%c", &action.cur.row, &scan_separtor, &action.cur.column, &scan_separtor,
                   &action.byte_start, &scan_separtor) != 6) {
          goto corrupt;
        }
        if (fscanf(f, "%d%c%d%c%d%c", &action.cur_end.row, &scan_separtor, &action.cur_end.column, &scan_separtor,
                   &action.byte_end, &scan_separtor) != 6) {
          goto corrupt;
        }
        break;
      case ACTION_NONE:
        break;
      default:
        goto corrupt;
    }

    // DM-05: reject unambiguously-invalid descriptors at load; any one of
    // them drops the whole restored history (corrupt: path).
    if (!action_descriptors_sane(&action)) {
      destroyAction(action); // release any payload parsed but not yet linked
      goto corrupt;
    }

    // Do not add a onEachStateChange function, here change must not be flagged ! Loading history.
    saveAction(current_state, action, NULL, NULL, NULL);
    if (isCurrentState == 'y') {
      state_to_return = *current_state;
    }
  }

  *current_state = state_to_return;
  fclose(f);
  return;

corrupt:
  /* Discard corrupted state files cleanly instead of asserting. */
  fclose(f);
  destroyEndOfHistory(root);
  initHistory(root);
  *current_state = root;
}


/*
 * Replace multiple delete or multiple insert by one big insert and one big delete.
 */
/*
 * Checks if the doubly-linked history list is structurally sound.
 */
static bool checkHistoryIntegrity(History* root) {
  History* current = root;
  while (current != NULL) {
    if (current->next != NULL) {
      if (current->next->prev != current) {
        return false;
      }
    }
    current = current->next;
  }
  return true;
}

/*
 * Checks if two deletion actions are contiguous and can be merged.
 */
static bool canMergeDeletes(const Action* current, const Action* next) {
  if (next->action != DELETE_ONE) {
    return false;
  }

  // We do not want to join/merge when a newline character is deleted.
  if (next->unique_ch == '\n') {
    return false;
  }

  // Deletions must occur on the exact same row and be horizontally contiguous.
  return (current->cur.row == next->cur.row && current->cur.column - 1 == next->cur.column);
}

/*
 * Checks if two insertion actions are contiguous and can be merged.
 */
static bool canMergeInserts(const Action* current, const Action* next) {
  if (next->action != INSERT) {
    return false;
  }

  // We do not want to join/merge when a newline character is inserted.
  if (next->unique_ch == '\n') {
    return false;
  }

  // The end cursor of the current insertion must match the start of the next insertion.
  return (current->cur_end.row == next->cur.row && current->cur_end.column == next->cur.column);
}

/*
 * Merges the `next` deletion action into the `current` deletion action.
 * DM-13: returns false on OOM (nothing merged, `next` stays linked — the
 * caller must NOT unlink it then).
 */
static bool mergeDeleteActions(Action* current, const Action* next) {
  char* merged_ch = NULL;
  if (current->action == DELETE_ONE) {
    merged_ch = malloc(3 * sizeof(char));
    if (merged_ch == NULL) {
      fprintf(stderr, "Impossible to merge delete actions, out of memory.\r\n");
      return false;
    }
    merged_ch[0] = next->unique_ch;
    merged_ch[1] = current->unique_ch;
    merged_ch[2] = '\0';
    current->action = DELETE;
  }
  else {
    int old_size = strlen(current->ch);
    // realloc keeps the old block valid on failure — keep using it and skip
    // the merge instead of memmove-ing through NULL.
    merged_ch = realloc(current->ch, (old_size + 2) * sizeof(char));
    if (merged_ch == NULL) {
      fprintf(stderr, "Impossible to merge delete actions, out of memory.\r\n");
      return false;
    }
    memmove(merged_ch + 1, merged_ch, old_size);
    merged_ch[0] = next->unique_ch;
    merged_ch[old_size + 1] = '\0';
  }

  current->ch = merged_ch;
  current->cur = next->cur;
  current->time = next->time;
  current->byte_start = next->byte_start;
  return true;
}

/*
 * Merges the `next` insertion action into the `current` insertion action.
 */
static void mergeInsertActions(Action* current, const Action* next) {
  current->cur_end = next->cur_end;
  current->time = next->time;
  current->byte_end = next->byte_end;
}

/*
 * Safely unlinks the `next` node from the history doubly-linked list,
 * updates the `history_frame` reference if it was pointing to the removed node,
 * destroys the action's resources, and frees the node's memory.
 */
static void unlinkAndFreeNextNode(History* current, History* next, History** history_frame) {
  if (next == *history_frame) {
    *history_frame = current;
  }

  current->next = next->next;
  if (next->next != NULL) {
    next->next->prev = current;
  }

  destroyAction(next->action);
  free(next);
}

/*
 * Optimizes the undo/redo history by merging contiguous deletions and insertions.
 */
void optimizeHistory(History* root, History** history_frame) {
  History* current = root;

  while (current != NULL && current != *history_frame && current->next != NULL) {
    History* next = current->next;
    bool merged = false;

    // Check if the two consecutive actions occurred within the threshold time limit
    if (diff2Time(current->action.time, next->action.time) < TIME_CONSIDER_UNIQUE_UNDO) {
      if ((current->action.action == DELETE || current->action.action == DELETE_ONE) &&
          canMergeDeletes(&current->action, &next->action)) {

        // DM-13: a failed merge (OOM) leaves both actions intact — do NOT
        // unlink/free `next` then.
        if (mergeDeleteActions(&current->action, &next->action)) {
          unlinkAndFreeNextNode(current, next, history_frame);
          merged = true;
        }
      }
      else if (current->action.action == INSERT && canMergeInserts(&current->action, &next->action)) {

        mergeInsertActions(&current->action, &next->action);
        unlinkAndFreeNextNode(current, next, history_frame);
        merged = true;
      }
    }

    if (!merged) {
      current = current->next;
    }
  }

  assert(checkHistoryIntegrity(root));
}


ChangeDescriptor actionToChangeDescriptor(Action action) {
  // TS-14: zero-init — the default (ACTION_NONE) case below only asserts and
  // returns, so without this the caller would receive an uninitialized struct
  // (stack garbage) and feed it to ts_tree_edit. Real actions fill every field
  // anyway; the zeroing is a no-op for them.
  ChangeDescriptor edit_local = {0};
  ChangeDescriptor* edit = &edit_local;
  switch (action.action) {
    case INSERT:
      // system("echo \"=== INSERT ===\" >> tree_logs.txt");
      assert(action.byte_start != -1);
      assert(action.byte_end != -1);
      edit->start_byte = action.byte_start;
      edit->start_point.row = action.cur.row - 1;
      edit->start_point.column = action.cur.column;

      edit->old_end_byte = action.byte_start;
      edit->old_end_point.row = edit->start_point.row;
      edit->old_end_point.column = edit->start_point.column;

      edit->new_end_byte = action.byte_end;
      edit->new_end_point.row = action.cur_end.row - 1;
      edit->new_end_point.column = action.cur_end.column;
      // To force the match with previous node.
      break;
    case DELETE:
      // system("echo \"=== DELETE ===\" >> tree_logs.txt");
      assert(action.byte_start != -1);
      edit->start_byte = action.byte_start;
      edit->start_point.row = action.cur.row - 1;
      edit->start_point.column = action.cur.column;

      edit->old_end_byte = action.byte_end;

      // TODO may optimize
      // CALCULATE ROW AND COLUMN POINT
      char* ch = action.ch;
      int current_row = edit->start_point.row;
      int current_column = edit->start_point.column;

      countStringFrame(ch, action.byte_end - action.byte_start, &current_row, &current_column, NULL, 2);

      edit->old_end_point.row = current_row;
      edit->old_end_point.column = current_column;


      edit->new_end_byte = action.byte_start;
      edit->new_end_point.row = edit->start_point.row;
      edit->new_end_point.column = edit->start_point.column;
      // To force the match with previous node.
      break;
    case DELETE_ONE:
      // system("echo \"=== DELETE_ONE ===\" >> tree_logs.txt");
      assert(action.byte_start != -1);
      edit->start_byte = action.byte_start;
      edit->start_point.row = action.cur.row - 1;
      edit->start_point.column = action.cur.column;

      edit->old_end_byte = action.byte_start + 1;
      edit->old_end_point.row = edit->start_point.row;
      edit->old_end_point.column = edit->start_point.column;
      if (action.unique_ch == '\n') {
        edit->old_end_point.row++;
        edit->old_end_point.column = 0;
      }
      else {
        edit->old_end_point.column++;
      }

      edit->new_end_byte = action.byte_start;
      edit->new_end_point.row = edit->start_point.row;
      edit->new_end_point.column = edit->start_point.column;
      // To force the match with previous node.

      break;
    default:
      assert(action.action == ACTION_NONE);
  }
  return edit_local;
}
