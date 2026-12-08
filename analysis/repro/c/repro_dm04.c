/*
 * repro_dm04.c — Dynamic proof for DM-04 (heap overflow in readNBytesCharAtCursor)
 *                + unit proofs for DM-06 (unvalidated UTF-8 fd reader) and
 *                DM-07 (unicode_to_utf8 returns NUL for codepoint > 0x10FFFF).
 *
 * Build (debug flags, ASAN, same as Makefile):
 *   clang -g -D_SHOW_ERROR -fsanitize=address -Isrc -Ilib \
 *     -D_DEFAULT_SOURCE -D_XOPEN_SOURCE=600 $(pkg-config --cflags ncursesw) \
 *     analysis/repro/c/repro_dm04.c \
 *     build/src/data-management/file_structure.o \
 *     build/src/data-management/utf_8_extractor.o \
 *     build/src/data-management/encoding/utf8.o \
 *     build/src/data-management/encoding/utf16.o \
 *     build/src/utils/tools.o build/src/utils/logger.o \
 *     -o analysis/repro/c/repro_dm04 -lncursesw -ltinfo
 *
 * DM-04 scenario (mirrors src/advanced/tree-sitter/tree_manager.c:299-320
 * getNodeContent/fillWithNodeContent, which mallocs exactly content_length+1
 * and reads exactly content_length bytes):
 *   Buffer content: "ABCD" + U+1F680 (F0 9F 9A 80, 4 bytes) = 8 bytes.
 *   A tree-sitter node whose byte range ends MID-CHARACTER (bytes [0,5) —
 *   the desync precondition DM-04 documents, reachable via DM-06/07 garbage)
 *   => content_length = 5, buffer = malloc(6), readNBytesAtPosition(..., 5).
 *   Reading walks A,B,C,D (buff_length 0..4), then the 4-byte emoji starts at
 *   buff_length == length-1 and the unbounded inner loop writes dest[4..7]
 *   into a 6-byte heap buffer -> 2-byte heap-buffer-overflow (ASAN).
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "data-management/file_structure.h"
#include "data-management/encoding/utf8.h"

/* tools.c provides min(), but linking tools.o drags in LSP/GUI deps; stub it. */
int min(int a, int b) { return a < b ? a : b; }

/* ---- DM-04: heap overflow via readNBytesAtPosition (tree_manager.c path) ---- */
static void dm04_heap_overflow(void) {
  printf("[DM-04] building buffer 'ABCD' + U+1F680 (single 4-byte Char_U8 F0 9F 9A 80) ...\n");
  Cursor c = initNewWrittableFile();
  for (char ascii = 'A'; ascii <= 'D'; ascii++) {
    Char_U8 ch = {{0, 0, 0, 0}};
    ch.t[0] = ascii;
    c = insertCharInLineC(c, ch);
  }
  /* Insert the emoji as ONE character, exactly as a real buffer holds it. */
  Char_U8 emoji = {{(char)0xF0, (char)0x9F, (char)0x9A, (char)0x80}};
  c = insertCharInLineC(c, emoji);
  printf("[DM-04] file byte_count=%d (expect 8)\n", c.file_id.file->byte_count);

  /* Mirror fillWithNodeContent(): node spans bytes [0,5) -> mid-character end. */
  uint32_t content_length = 5; /* ts_node_end_byte - ts_node_start_byte */
  char *content = malloc(content_length + 1); /* tree_manager.c:305 — exact-size heap buffer */
  assert(content != NULL);
  content[content_length] = '\0';

  Cursor start = tryToReachAbsPosition(c, 1, 0);
  /* fillWithNodeContent: to_read = min(length - 1, content_length) == content_length */
  int to_read = (int)content_length;
  printf("[DM-04] readNBytesAtPosition(row=0, col=0, dest=malloc(%u), to_read=%d) ...\n",
         content_length + 1, to_read);
  fflush(stdout);
  /* ASAN must fire here: heap-buffer-overflow WRITE at content[6] (buffer is 6 bytes). */
  readNBytesAtPosition(&start, 0, 0, content, to_read);
  printf("[DM-04] UNEXPECTED: no overflow detected (to_read=%d)\n", to_read);
  free(content);
}

/* ---- DM-07: unicode_to_utf8 returns NUL for codepoints > 0x10FFFF ---- */
static void dm07_nul_codepoint(void) {
  printf("[DM-07] unicode_to_utf8(0x1FFFFF) (decoder accepts F7 BF BF BF) ...\n");
  Char_U8 ch = unicode_to_utf8(0x1FFFFF);
  printf("[DM-07] result bytes: %02x %02x %02x %02x\n",
         (unsigned char)ch.t[0], (unsigned char)ch.t[1], (unsigned char)ch.t[2], (unsigned char)ch.t[3]);
  bool is_nul = ch.t[0] == 0 && ch.t[1] == 0 && ch.t[2] == 0 && ch.t[3] == 0;
  printf("[DM-07] %s\n", is_nul ? "CONFIRMED: all-zero Char_U8 -> NUL byte gets inserted into buffer"
                                : "refuted");

  /* Surrogate case: 0xD800 encoded as WTF-8 by the c <= 0xFFFF branch. */
  Char_U8 sur = unicode_to_utf8(0xD800);
  printf("[DM-07] unicode_to_utf8(0xD800 surrogate) bytes: %02x %02x %02x %02x\n",
         (unsigned char)sur.t[0], (unsigned char)sur.t[1], (unsigned char)sur.t[2], (unsigned char)sur.t[3]);
}

/* ---- DM-06: readChar_U8FromFileWithFirstUsingFd swallows invalid continuations ---- */
static void dm06_unvalidated_fd_reader(void) {
  printf("[DM-06] readChar_U8FromFileWithFirstUsingFd on invalid UTF-8 (0xC3 0x61) ...\n");
  int fds[2];
  assert(pipe(fds) == 0);
  /* Caller convention: first byte (0xC3) already consumed by caller and passed
     as `c`; the pipe holds the FOLLOWING bytes. 'a' (0x61) is NOT a valid
     continuation byte (must be 0x80-0xBF). */
  const char invalid[] = {'a', 'b'};
  ssize_t w = write(fds[1], invalid, sizeof(invalid));
  (void)w;
  close(fds[1]);

  Char_U8 ch = readChar_U8FromFileWithFirstUsingFd(fds[0], (char)0xC3);
  int size = utf8_size(ch);
  printf("[DM-06] returned Char_U8: %02x %02x %02x %02x (utf8_size=%d)\n",
         (unsigned char)ch.t[0], (unsigned char)ch.t[1], (unsigned char)ch.t[2], (unsigned char)ch.t[3], size);
  printf("[DM-06] %s\n",
         (ch.t[1] == 'a') ? "CONFIRMED: invalid continuation 'a' accepted as 2-byte phantom char"
                          : "refuted");
  close(fds[0]);

  /* Contrast: validating reader maps invalid bytes to '?'. */
  const char invalid_full[] = {(char)0xC3, 'a', 'b'};
  size_t consumed = 0;
  Char_U8 good = readChar_U8FromUntrustedArray(invalid_full, sizeof(invalid_full), &consumed);
  printf("[DM-06] readChar_U8FromUntrustedArray same full input: %02x (consumed=%zu) — validating variant differs\n",
         (unsigned char)good.t[0], consumed);
}

int main(int argc, char **argv) {
  const char *only = argc > 1 ? argv[1] : "all";
  if (!strcmp(only, "all") || !strcmp(only, "dm07")) dm07_nul_codepoint();
  if (!strcmp(only, "all") || !strcmp(only, "dm06")) dm06_unvalidated_fd_reader();
  if (!strcmp(only, "all") || !strcmp(only, "dm04")) dm04_heap_overflow();
  return 0;
}