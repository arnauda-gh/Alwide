#include "io_manager.h"
#include "../environnement/constants.h"
#include "../utils/tools.h"
#include "../data-management/file_structure.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_LOAD_FILE_SIZE (256L * 1024L * 1024L)

Cursor initWrittableFileFromFile(char* fileName, LF_Tabulation* tab) {
  Cursor cursor = initNewWrittableFile();
  loadFile(cursor, fileName, tab);
  return cursorOf(cursor.file_id, moduloLineIdentifierR(getLineForFileIdentifier(cursor.file_id), 0));
}


static void append_newline(FileNode** active_file_p, int* active_line_idx_p, LineNode** active_line_node_p) {
  FileNode* active_file = *active_file_p;
  int active_line_idx = *active_line_idx_p;
  
  int total_bytes = 0;
  LineNode* seg = active_file->lines + active_line_idx;
  while (seg != NULL) {
    total_bytes += seg->byte_count;
    seg = seg->next;
  }
  active_file->lines_byte_count[active_line_idx] = total_bytes;

  active_line_idx++;
  
  if (active_line_idx < MAX_ELEMENT_NODE) {
    if (active_line_idx >= active_file->current_max_element_number) {
      active_file->current_max_element_number = min(active_file->current_max_element_number + CACHE_SIZE, MAX_ELEMENT_NODE);
      LineNode* old_tab = active_file->lines;
      active_file->lines = realloc_LineNodeArray(active_file->lines, active_file->current_max_element_number);
      if (active_file->lines != old_tab) {
        rebindFullFileNode(active_file);
      }
    }
    
    LineNode* new_line = active_file->lines + active_line_idx;
    initEmptyLineNode(new_line);
    new_line->fixed = true;
    active_file->element_number = active_line_idx + 1;
    
    *active_line_idx_p = active_line_idx;
    *active_line_node_p = new_line;
  }
  else {
    FileNode* next_file = malloc_FileNodeArray(1);
    initEmptyFileNode(next_file);
    
    active_file->next = next_file;
    next_file->prev = active_file;
    
    next_file->current_max_element_number = CACHE_SIZE;
    next_file->lines = malloc_LineNodeArray(CACHE_SIZE);
    
    LineNode* new_line = next_file->lines;
    initEmptyLineNode(new_line);
    new_line->fixed = true;
    next_file->element_number = 1;
    
    *active_file_p = next_file;
    *active_line_idx_p = 0;
    *active_line_node_p = new_line;
  }
}

static void append_char(LineNode** active_line_node_p, Char_U8 ch) {
  LineNode* active_line_node = *active_line_node_p;
  
  if (active_line_node->element_number == MAX_ELEMENT_NODE) {
    LineNode* next_node = malloc_LineNodeArray(1);
    initEmptyLineNode(next_node);
    
    active_line_node->next = next_node;
    next_node->prev = active_line_node;
    
    active_line_node = next_node;
    *active_line_node_p = active_line_node;
  }
  
  if (active_line_node->element_number >= active_line_node->current_max_element_number) {
    active_line_node->current_max_element_number = min(active_line_node->current_max_element_number + CACHE_SIZE, MAX_ELEMENT_NODE);
    active_line_node->ch = realloc_CharU8Array(active_line_node->ch, active_line_node->current_max_element_number);
  }
  
  active_line_node->ch[active_line_node->element_number] = ch;
  active_line_node->element_number++;
  active_line_node->byte_count += utf8_size(ch);
}

bool loadFile(Cursor cursor, char* fileName, LF_Tabulation* tab) {
  FILE* f = fopen(fileName, "rb");
  if (f == NULL) {
    fprintf(stderr, "Couldn't open file %s !\r\n", fileName);
    return false;
  }

  /* Reject special files (FIFOs, directories, devices) and oversized inputs. */
  struct stat st;
  if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > MAX_LOAD_FILE_SIZE) {
    fclose(f);
    return false;
  }
  long file_size = (long)st.st_size;

  char* buf = malloc((size_t)file_size + 1);
  if (!buf) {
    fclose(f);
    return false;
  }

  size_t read_bytes = fread(buf, 1, (size_t)file_size, f);
  buf[read_bytes] = '\0';
  fclose(f);

  FileNode* active_file = cursor.file_id.file;
  int active_line_idx = 0;
  LineNode* active_line = active_file->lines + active_line_idx;
  LineNode* active_line_node = active_line;

  size_t offset = 0;
  while (offset < read_bytes) {
    char c = buf[offset];
    if (iscntrl((unsigned char)c)) {
      if (c == '\n') {
        append_newline(&active_file, &active_line_idx, &active_line_node);
        offset++;
      }
      else if (c == 9) {
        Char_U8 ch;
        if (!tab->use_space) {
          ch.t[0] = '\t';
          for (int i = 1; i < 4; i++) ch.t[i] = 0;
          append_char(&active_line_node, ch);
        }
        else {
          ch.t[0] = ' ';
          for (int i = 1; i < 4; i++) ch.t[i] = 0;
          for (int i = 0; i < tab->size; i++) {
            append_char(&active_line_node, ch);
          }
        }
        offset++;
      }
      else {
        // Skip other control chars
        offset++;
      }
    }
    else {
      size_t consumed = 0;
      Char_U8 ch = readChar_U8FromUntrustedArray(buf + offset, read_bytes - offset, &consumed);
      append_char(&active_line_node, ch);
      offset += (consumed > 0) ? consumed : 1;
    }
  }

  free(buf);

  // Complete last line
  int total_bytes = 0;
  LineNode* seg = active_file->lines + active_line_idx;
  while (seg != NULL) {
    total_bytes += seg->byte_count;
    seg = seg->next;
  }
  active_file->lines_byte_count[active_line_idx] = total_bytes;

  // Recalculate file nodes byte count
  FileNode* fn = cursor.file_id.file;
  while (fn != NULL) {
    int sum = 0;
    for (int i = 0; i < fn->element_number; i++) {
      sum += fn->lines_byte_count[i];
    }
    fn->byte_count = sum + fn->element_number;
    fn = fn->next;
  }

  // Debug check
  fn = cursor.file_id.file;
  while (fn != NULL) {
    for (int i = 0; i < fn->element_number; i++) {
      if (fn->lines[i].prev != NULL) {
        fprintf(stderr, "WARNING: fn->lines[%d].prev is NOT NULL! it is %p, fn->lines is %p\n", i, (void*)fn->lines[i].prev, (void*)fn->lines);
      }
    }
    fn = fn->next;
  }

  updateAbsoluteByteOffsets(cursor.file_id.file);
  return true;
}

static bool writeBufferToStream(FileNode* root, FILE* f) {
  bool first = true;
  bool write_ok = true;
  while (root != NULL && write_ok) {
    for (int i = 0; i < root->element_number && write_ok; i++) {
      if (!first) {
        if (fputc('\n', f) == EOF) {
          write_ok = false;
          break;
        }
      }
      else {
        first = false;
      }
      LineNode* line = root->lines + i;
      while (line != NULL) {
        for (int j = 0; j < line->element_number; j++) {
          int sz = utf8_size(line->ch[j]);
          if (sz > 0 && fwrite(line->ch[j].t, 1, (size_t)sz, f) != (size_t)sz) {
            write_ok = false;
            break;
          }
        }
        if (!write_ok) {
          break;
        }
        line = line->next;
      }
    }
    root = root->next;
  }

  if (!write_ok || ferror(f) != 0 || fflush(f) != 0) {
    fclose(f);
    return false;
  }

  (void)fsync(fileno(f));

  if (fclose(f) != 0) {
    return false;
  }

  return true;
}

static bool writeBufferToTempFile(FileNode* root, const char* target_path, mode_t mode, char* out_tmp_path,
                                  size_t out_tmp_size) {
  char path_copy[PATH_MAX];
  snprintf(path_copy, sizeof(path_copy), "%s", target_path);
  char* dir = dirname(path_copy);

  int tn = snprintf(out_tmp_path, out_tmp_size, "%s/.alwide_tmp_XXXXXX", dir);
  if (tn < 0 || (size_t)tn >= out_tmp_size) {
    return false;
  }

  int tmp_fd = mkstemp(out_tmp_path);
  if (tmp_fd < 0) {
    return false;
  }

  (void)fchmod(tmp_fd, mode & 0777);

  FILE* f = fdopen(tmp_fd, "w");
  if (!f) {
    close(tmp_fd);
    unlink(out_tmp_path);
    return false;
  }

  if (!writeBufferToStream(root, f)) {
    unlink(out_tmp_path);
    return false;
  }

  return true;
}

bool saveFile(FileNode* root, IO_FileID* file) {
  if (file == NULL) {
    return false;
  }

  if (file->status == DONT_EXIST) {
    struct stat existing_st;
    if (lstat(file->path_args, &existing_st) == 0) {
      return false;
    }

    /* Stage in a temp file first so failed writes never leave an empty orphan on disk. */
    char tmp_path[PATH_MAX];
    if (!writeBufferToTempFile(root, file->path_args, 0644, tmp_path, sizeof(tmp_path))) {
      return false;
    }

    /* Publish without overwriting if another file appeared in the meantime. */
    if (link(tmp_path, file->path_args) == 0) {
      unlink(tmp_path);
    }
    else if (errno == EPERM || errno == ENOSYS || errno == EOPNOTSUPP) {
      int new_fd = open(file->path_args, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
      if (new_fd < 0) {
        unlink(tmp_path);
        return false;
      }
      FILE* f = fdopen(new_fd, "w");
      if (!f) {
        close(new_fd);
        unlink(file->path_args);
        unlink(tmp_path);
        return false;
      }
      if (!writeBufferToStream(root, f)) {
        unlink(file->path_args);
        unlink(tmp_path);
        return false;
      }
      unlink(tmp_path);
    }
    else {
      unlink(tmp_path);
      return false;
    }

    if (realpath(file->path_args, file->path_abs) == NULL) {
      snprintf(file->path_abs, sizeof(file->path_abs), "%s", file->path_args);
    }
    file->status = EXIST;
    return true;
  }

  if (file->status != EXIST) {
    return false;
  }

  struct stat orig_st;
  bool has_orig_stat = (stat(file->path_abs, &orig_st) == 0);
  if (has_orig_stat && !S_ISREG(orig_st.st_mode)) {
    return false;
  }

  char tmp_path[PATH_MAX];
  mode_t mode = has_orig_stat ? (orig_st.st_mode & 0777) : 0644;
  if (writeBufferToTempFile(root, file->path_abs, mode, tmp_path, sizeof(tmp_path))) {
    if (rename(tmp_path, file->path_abs) == 0) {
      return true;
    }
    unlink(tmp_path);
    return false;
  }

  /* Fallback when the parent directory is read-only (e.g., 0500/0755 owned by another user)
   * while the existing target file itself is writable. */
  if (errno == EACCES || errno == EPERM) {
    int fd = open(file->path_abs, O_WRONLY | O_TRUNC);
    if (fd < 0) {
      return false;
    }
    FILE* f = fdopen(fd, "w");
    if (!f) {
      close(fd);
      return false;
    }
    return writeBufferToStream(root, f);
  }

  return false;
}


void setupFile(char* path, IO_FileID* file) {
  // 3 file status: no file given, file doesn't exist, file exists.
  if (strcmp(path, "") != 0) {
    snprintf(file->path_args, sizeof(file->path_args), "%s", path);
    if (access(path, F_OK) == 0) {
      file->status = EXIST;
      // File exist
      if (realpath(path, file->path_abs) == NULL) {
        snprintf(file->path_abs, sizeof(file->path_abs), "%s", path);
      }
    }
    else {
      // File doesn't exist.
      file->status = DONT_EXIST;
      char path_copy1[PATH_MAX];
      char path_copy2[PATH_MAX];
      snprintf(path_copy1, sizeof(path_copy1), "%s", path);
      snprintf(path_copy2, sizeof(path_copy2), "%s", path);

      char* dname = dirname(path_copy1);
      char* bname = basename(path_copy2);

      char dir_abs[PATH_MAX];
      if (realpath(dname, dir_abs) != NULL) {
        snprintf(file->path_abs, PATH_MAX, "%s/%s", dir_abs, bname);
      }
      else {
        // Fallback
        if (path[0] == '/') {
          snprintf(file->path_abs, sizeof(file->path_abs), "%s", path);
        }
        else {
          char cwd[PATH_MAX];
          if (getcwd(cwd, sizeof(cwd)) != NULL) {
            snprintf(file->path_abs, PATH_MAX, "%s/%s", cwd, path);
          }
          else {
            snprintf(file->path_abs, sizeof(file->path_abs), "%s", path);
          }
        }
      }
    }
  }
  else {
    // No file given
    file->status = NONE;
    snprintf(file->path_args, sizeof(file->path_args), "untitled");
    snprintf(file->path_abs, sizeof(file->path_abs), "untitled");
  }
}
