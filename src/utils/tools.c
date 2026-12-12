#include "tools.h"
#include "../advanced/lsp/lsp_client.h"
#include "../data-management/encoding/utf16.h"
#include "../data-management/encoding/utf8.h"
#include "../data-management/file_management.h"

#include <errno.h>
#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "../terminal/key_management.h"

bool areStringEquals(String str1, String str2) { return strcmp(str1.content, str2.content) == 0; }


time_val timeInMilliseconds(void) {
  struct timeval tv;

  gettimeofday(&tv, NULL);
  return (((time_val)tv.tv_sec) * 1000) + (tv.tv_usec / 1000);
}

time_val diff2Time(time_val start, time_val end) {
  time_val diff = start - end;
  if (diff < 0) {
    return -diff;
  }
  return diff;
}


int min(int a, int b) {
  if (a < b) {
    return a;
  }
  return b;
}

int max(int a, int b) {
  if (a > b) {
    return a;
  }
  return b;
}

int numberOfDigitOfNumber(int n) {
  char page_number[40];
  sprintf(page_number, "%d", n);
  return strlen(page_number);
}

int powInt(int x, int y) {
  int res = x;

  for (int i = 1; i < y; i++) {
    res *= x;
  }

  return res;
}

/**
 * Give as fileName the absolute path of the file !
 */
unsigned long long hashFileName(char* fileName) {
  if (fileName == NULL) {
    return 0;
  }
  /* 64-bit FNV-1a avoids signed overflow UB and trivial path collisions. */
  uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char* p = (const unsigned char*)fileName; *p != '\0'; p++) {
    hash ^= *p;
    hash *= 1099511628211ULL;
  }
  return (unsigned long long)hash;
}



static bool isExecutableRegularFile(const char* path) {
  struct stat st;
  if (stat(path, &st) != 0) {
    return false;
  }
  return S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

char* whereis(const char* prog) {
  if (prog == NULL || prog[0] == '\0') {
    return NULL;
  }

  if (strchr(prog, '/') != NULL) {
    return isExecutableRegularFile(prog) ? strdup(prog) : NULL;
  }

  const char* path_env = getenv("PATH");
  if (path_env == NULL) {
    return NULL;
  }

  const char* cursor = path_env;
  while (true) {
    const char* colon = strchr(cursor, ':');
    size_t seg_len = colon != NULL ? (size_t)(colon - cursor) : strlen(cursor);

    const char* dir = seg_len == 0 ? "." : cursor;
    size_t dir_len = seg_len == 0 ? 1 : seg_len;

    char candidate[PATH_MAX];
    int n;
    if (dir[dir_len - 1] == '/') {
      n = snprintf(candidate, sizeof(candidate), "%.*s%s", (int)dir_len, dir, prog);
    }
    else {
      n = snprintf(candidate, sizeof(candidate), "%.*s/%s", (int)dir_len, dir, prog);
    }

    if (n > 0 && (size_t)n < sizeof(candidate) && isExecutableRegularFile(candidate)) {
      return strdup(candidate);
    }

    if (colon == NULL) {
      break;
    }
    cursor = colon + 1;
  }

  return NULL;
}


void encodeURI(const char* src, char* dest, size_t dest_size) {
  const char* p = src;
  size_t written = 0;
  while (*p && (written + 1 < dest_size)) {
    if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~' || *p == '/') {
      *dest++ = *p++;
      written++;
    }
    else {
      if (written + 4 > dest_size) {
        break;
      }
      sprintf(dest, "%%%02X", (unsigned char)*p);
      dest += 3;
      written += 3;
      p++;
    }
  }
  *dest = '\0';
}

void resolvePath(char* dest, size_t dest_size, const char* src) {
  if (src == NULL) {
    dest[0] = '\0';
    return;
  }
  const char* home = getenv("HOME");
  if (home != NULL) {
    if (src[0] == '~') {
      snprintf(dest, dest_size, "%s%s", home, src + 1);
      return;
    }
    // Support legacy %s placeholder
    if (strstr(src, "%s") == src) {
      snprintf(dest, dest_size, "%s%s", home, src + 2);
      return;
    }
  }
  strncpy(dest, src, dest_size - 1);
  dest[dest_size - 1] = '\0';
}

void getLocalURI(char* realive_abs_path, char* uri) {
  char abs_path[PATH_MAX];
  // LSP-17: NULL input (no workspace settings, $PWD unset) — realpath(NULL)
  // fails and the fallback below would strncpy the NULL pointer (init-thread
  // segfault via buildInitPacket's rootUri). Produce an empty URI instead.
  // The only caller that can pass NULL (sendInit's workspace path) is gated
  // upstream — loadNewLSPServer/sendInit skip the launch entirely — so this
  // guard is defense in depth, not a behavior change.
  if (realive_abs_path == NULL) {
    uri[0] = '\0';
    return;
  }
  if (realpath(realive_abs_path, abs_path) == NULL) {
    strncpy(abs_path, realive_abs_path, PATH_MAX - 1);
    abs_path[PATH_MAX - 1] = '\0';
  }
  strcpy(uri, "file://");
  encodeURI(abs_path, uri + 7, URI_MAX - 7);
}

bool isDir(char* path) {
  /* CO-17: check the stat result -- on failure st_mode was UNINITIALIZED stack
   * garbage (UB; a garbage-true result misdirects setupWorkspace), and a NULL
   * path (PWD unset) used to reach stat(NULL) the same way. */
  if (path == NULL) {
    return false;
  }
  struct stat file_info;
  if (stat(path, &file_info) != 0) {
    return false;
  }
  return S_ISDIR(file_info.st_mode);
}

// copy from http://www.cse.yorku.ca/~oz/hash.html
int hashString(unsigned char* str) {
  unsigned long hash = 5381;
  int c;

  while ((c = *str++)) {
    hash = ((hash << 5) + hash) + c; /* hash * 33 + c */
  }

  return (int)hash;
}


char* loadFullFile(const char* path, long* length) {
  if (path == NULL || length == NULL) {
    return NULL;
  }
  FILE* f = fopen(path, "rb");
  if (!f) {
    return NULL;
  }
  struct stat st;
  if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 64 * 1024 * 1024) {
    fclose(f);
    return NULL;
  }
  *length = (long)st.st_size;

  char* string = malloc((size_t)*length + 1);
  if (!string) {
    fclose(f);
    return NULL;
  }
  size_t read_bytes = fread(string, 1, (size_t)*length, f);
  fclose(f);

  string[read_bytes] = 0;
  *length = (long)read_bytes;

  return string;
}


static bool checkIsDir(const char* path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// Fonction qui crée récursivement les répertoires comme `mkdir -p`
int mkdir_p(const char* path, mode_t mode) {
  if (path == NULL || path[0] == '\0') {
    return -1;
  }

  char tmp[PATH_MAX];
  int n = snprintf(tmp, sizeof(tmp), "%s", path);
  if (n < 0 || (size_t)n >= sizeof(tmp)) {
    return -1;
  }

  size_t len = (size_t)n;
  while (len > 1 && tmp[len - 1] == '/') {
    tmp[len - 1] = '\0';
    len--;
  }

  for (char* p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, mode) != 0) {
        if (errno != EEXIST || !checkIsDir(tmp)) {
          perror("mkdir");
          return -1;
        }
      }
      *p = '/';
    }
  }
  if (mkdir(tmp, mode) != 0) {
    if (errno != EEXIST || !checkIsDir(tmp)) {
      perror("mkdir");
      return -1;
    }
  }
  return 0;
}

static bool ensurePrivateDir(const char* dir_path) {
  if (mkdir_p(dir_path, 0700) != 0) {
    return false;
  }
  struct stat st;
  if (lstat(dir_path, &st) != 0) {
    return false;
  }
  if (!S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
    return false;
  }
  if ((st.st_mode & 0777) != 0700) {
    if (chmod(dir_path, 0700) != 0) {
      return false;
    }
  }
  return true;
}

static bool resolvePrivateSubdir(const char* base_dir, const char* subdir, char* out_path, size_t out_size) {
  if (!ensurePrivateDir(base_dir)) {
    return false;
  }

  if (subdir != NULL && subdir[0] != '\0') {
    int n = snprintf(out_path, out_size, "%s/%s", base_dir, subdir);
    if (n < 0 || (size_t)n >= out_size) {
      return false;
    }
    return ensurePrivateDir(out_path);
  }

  int n = snprintf(out_path, out_size, "%s", base_dir);
  return n >= 0 && (size_t)n < out_size;
}

bool getAlwideStateDir(char* out_path, size_t out_size, const char* subdir) {
  if (out_path == NULL || out_size == 0) {
    return false;
  }

  char base_dir[PATH_MAX];
  const char* xdg_state = getenv("XDG_STATE_HOME");
  const char* home = getenv("HOME");
  int n = -1;

  if (xdg_state != NULL && xdg_state[0] == '/') {
    n = snprintf(base_dir, sizeof(base_dir), "%s/alwide", xdg_state);
  }
  else if (home != NULL && home[0] != '\0') {
    n = snprintf(base_dir, sizeof(base_dir), "%s/.local/state/alwide", home);
  }
  else {
    n = snprintf(base_dir, sizeof(base_dir), "/tmp/alwide-%lu", (unsigned long)getuid());
  }

  if (n < 0 || (size_t)n >= sizeof(base_dir)) {
    return false;
  }

  return resolvePrivateSubdir(base_dir, subdir, out_path, out_size);
}

bool getAlwideRuntimeDir(char* out_path, size_t out_size, const char* subdir) {
  if (out_path == NULL || out_size == 0) {
    return false;
  }

  const char* xdg_runtime = getenv("XDG_RUNTIME_DIR");
  if (xdg_runtime != NULL && xdg_runtime[0] == '/') {
    char base_dir[PATH_MAX];
    int n = snprintf(base_dir, sizeof(base_dir), "%s/alwide", xdg_runtime);
    if (n < 0 || (size_t)n >= sizeof(base_dir)) {
      return false;
    }
    return resolvePrivateSubdir(base_dir, subdir, out_path, out_size);
  }

  return getAlwideStateDir(out_path, out_size, subdir);
}

static bool getAlwideStateFilePath(const char* filename, char* out_path, size_t out_size) {
  if (out_path == NULL || out_size == 0 || filename == NULL) {
    return false;
  }

  char state_dir[PATH_MAX];
  if (!getAlwideStateDir(state_dir, sizeof(state_dir), NULL)) {
    return false;
  }

  int n = snprintf(out_path, out_size, "%s/%s", state_dir, filename);
  return n >= 0 && (size_t)n < out_size;
}

bool getAlwideLspLogPath(char* out_path, size_t out_size) {
  return getAlwideStateFilePath("lsp.log", out_path, out_size);
}

bool getAlwideLogPath(char* out_path, size_t out_size) {
  return getAlwideStateFilePath("alwide.log", out_path, out_size);
}


int utf8_get_byte_offset(Char_U8* ch, int element_number, int character_column) {
  int byte_offset = 0;
  for (int i = 0; i < character_column && i < element_number; i++) {
    byte_offset += utf8_size(ch[i]);
  }
  return byte_offset;
}

char* trim(char* ch) {
  while (*ch != '\0' && isblank(*ch)) {
    ch++;
  }
  return ch;
}

static int hex_to_int(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return -1;
}

void decodeURI(const char* src, char* dest, size_t dest_size) {
  if (dest == NULL || dest_size == 0) {
    return;
  }
  if (src == NULL) {
    dest[0] = '\0';
    return;
  }

  const char* p = src;
  size_t written = 0;

  if (strncmp(p, "file://", 7) == 0) {
    p += 7;
    // Handle 'file:///path' (empty authority) vs 'file://localhost/path' (with authority)
    if (*p != '/') {
      const char* first_slash = strchr(p, '/');
      if (first_slash) {
        p = first_slash;
      }
    }
  }

  while (*p && (written + 1 < dest_size)) {
    if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
      int high = hex_to_int(p[1]);
      int low = hex_to_int(p[2]);
      if (high != -1 && low != -1) {
        char decoded = (char)((high << 4) | low);
        if (decoded == '\0') {
          break;
        }
        *dest++ = decoded;
        p += 3;
        written++;
        continue;
      }
    }
    *dest++ = *p++;
    written++;
  }
  *dest = '\0';
}

/* Decode only local file:// URIs (empty or localhost authority) and reject NUL (%00) injection. */
bool decodeFileURI(const char* src, char* dest, size_t dest_size) {
  if (dest == NULL || dest_size == 0) {
    return false;
  }
  dest[0] = '\0';

  if (src == NULL || strncmp(src, "file://", 7) != 0) {
    return false;
  }

  const char* p = src + 7;
  if (*p == '/') {
    /* file:///abs/path */
  }
  else if (strncmp(p, "localhost/", 10) == 0) {
    p += 9;
  }
  else {
    return false;
  }

  size_t written = 0;
  while (*p != '\0') {
    if (written + 1 >= dest_size) {
      dest[0] = '\0';
      return false;
    }
    if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
      int high = hex_to_int(p[1]);
      int low = hex_to_int(p[2]);
      if (high == -1 || low == -1) {
        dest[0] = '\0';
        return false;
      }
      unsigned char byte = (unsigned char)((high << 4) | low);
      if (byte == '\0') {
        dest[0] = '\0';
        return false;
      }
      dest[written++] = (char)byte;
      p += 3;
    }
    else {
      dest[written++] = *p++;
    }
  }
  dest[written] = '\0';
  return dest[0] == '/';
}


CursorDescriptor positionToCursorDescriptor(LSP_Position position) {
  return (CursorDescriptor){.row = LSP_0_row_to_1_row(position.row), .column = position.column};
}


// --- Conversion Helpers ---

LSP_Position LSP_pos_from_cursor(LSP_Server* server_ptr, Cursor cursor) {
  LSP_Server* server = (LSP_Server*)server_ptr;
  LSP_PositionEncoding encoding = LSP_getPositionEncoding(server);
  int column_offset;
  if (encoding == LSP_POSITION_ENCODING_UTF32) {
    column_offset = cursor.line_id.absolute_column;
  }
  else if (encoding == LSP_POSITION_ENCODING_UTF8) {
    int total_line_bytes = cursor.file_id.file->lines_byte_count[cursor.file_id.relative_row - 1];
    int remaining_bytes = byteCountForCurrentLineToEnd(cursor.line_id.line, cursor.line_id.relative_column);
    column_offset = total_line_bytes - remaining_bytes;
  }
  else {
    // Default to UTF-16
    int utf16_offset = 0;
    LineNode* head = getLineForFileIdentifier(cursor.file_id);
    LineNode* current = head;
    while (current != cursor.line_id.line) {
      if (current->byte_count == current->element_number) {
        utf16_offset += current->element_number;
      }
      else {
        for (int i = 0; i < current->element_number; i++) {
          utf16_offset += utf16_length(current->ch[i]);
        }
      }
      current = current->next;
    }
    if (current->byte_count == current->element_number) {
      utf16_offset += cursor.line_id.relative_column;
    }
    else {
      for (int i = 0; i < cursor.line_id.relative_column; i++) {
        utf16_offset += utf16_length(current->ch[i]);
      }
    }
    column_offset = utf16_offset;
  }

  return (LSP_Position){.row = cursor.file_id.absolute_row - 1, .column = column_offset};
}

LSP_Range LSP_range_from_cursor(LSP_Server* server, Cursor c1, Cursor c2) {
  return (LSP_Range){.pos1 = LSP_pos_from_cursor(server, c1), .pos2 = LSP_pos_from_cursor(server, c2)};
}


int LSP_0_row_to_1_row(int lsp_row) {
  if (lsp_row == INT_MAX) {
    return INT_MAX;
  }
  return lsp_row + 1;
}

Cursor LSP_tryToReachCursorForLSPPosition(LSP_Server* server_ptr, Cursor cursor, LSP_Position position) {
  LSP_Server* server = (LSP_Server*)server_ptr;
  LSP_PositionEncoding encoding = LSP_getPositionEncoding(server);
  if (encoding == LSP_POSITION_ENCODING_UTF32) {
    return tryToReachAbsPosition(cursor, LSP_0_row_to_1_row(position.row), position.column);
  }
  if (encoding == LSP_POSITION_ENCODING_UTF8) {
    return byteCursorToCursor(cursor, position.row, position.column);
  }
  // Default to UTF-16
  Cursor target_row = tryToReachAbsPosition(cursor, LSP_0_row_to_1_row(position.row), 0);
  LineNode* current = target_row.line_id.line;
  while (current->prev != NULL) {
    current = current->prev;
  }

  int current_utf16 = 0;
  int char_col = 0;
  while (current != NULL && current_utf16 < position.column) {
    int i = 0;
    for (; i < current->element_number && current_utf16 < position.column; i++) {
      current_utf16 += utf16_length(current->ch[i]);
    }
    char_col += i;
    if (current_utf16 >= position.column) {
      break;
    }
    current = current->next;
  }
  return tryToReachAbsPosition(target_row, LSP_0_row_to_1_row(position.row), char_col);
}
