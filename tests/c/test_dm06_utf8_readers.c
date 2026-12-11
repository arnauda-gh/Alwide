// DM-06 discriminator (C-probe level; the live clipboard-paste trigger is
// covered e2e by tests/e2e/test_dm06_clipboard_utf8.py).
//
// readChar_U8FromFileWithFirstUsingFd (src/data-management/utf_8_extractor.c,
// used by clipboard_manager.c loadFromClipBoard) consumed utf8_size(lead)
// bytes from the stream WITHOUT checking continuation bytes: 0xC3 followed by
// 'a' became one 2-byte phantom char {C3,61} (garbage codepoint), inflating
// byte-count caches, misplacing columns and breaking the save/load round-trip
// (reload maps the bytes to '?'). The former FILE* variants had the same
// shape and no callers (removed). The validating reader used by file loading
// (readChar_U8FromUntrustedArray, io_manager.c loadFile) already returned '?'
// — the fd reader now routes through it.
//
// Scenario (caller convention: first byte already consumed, pipe holds the
// FOLLOWING bytes — same as analysis/repro/c/repro_dm04.c mode dm06):
//   0xC3 + pipe 'a'  : pre-fix {C3,61} phantom -> FAIL; post-fix '?' -> PASS
//   0xC3 + EOF       : pre-fix {C3,uninitialized} -> FAIL; post-fix '?' -> PASS
//   valid C3 A9 / F0 9F 9A 80 pass through unchanged (regression guards).
//
// Build/run: make test_dm06 && ./build/test_dm06   (exit 0 = PASS)

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/utf_8_extractor.h"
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

static int fail(const char* msg) {
  printf("FAIL: %s\n", msg);
  return 1;
}

// Feed `data` (n bytes) into a fresh pipe, then call the fd reader with the
// first byte already consumed (caller convention) and return its Char_U8.
static Char_U8 feed_and_read(const char* data, size_t n, char first) {
  int fds[2];
  assert(pipe(fds) == 0);
  ssize_t w = write(fds[1], data, n);
  (void)w;
  close(fds[1]);
  Char_U8 ch = readChar_U8FromFileWithFirstUsingFd(fds[0], first);
  close(fds[0]);
  return ch;
}

int main(void) {
  // Line-buffer stdout so FAIL output survives any early exit.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // (1) Invalid continuation: 0xC3 lead + 'a' (0x61, NOT a 0x80-0xBF byte).
  const char inv[] = {'a', 'b', 0};
  Char_U8 ch1 = feed_and_read(inv, 2, (char)0xC3);
  printf("[DM-06] 0xC3 + 'a' -> %02x %02x %02x %02x\n", (unsigned char)ch1.t[0], (unsigned char)ch1.t[1],
         (unsigned char)ch1.t[2], (unsigned char)ch1.t[3]);
  if (ch1.t[0] != '?' || ch1.t[1] != 0 || ch1.t[2] != 0 || ch1.t[3] != 0) {
    return fail("invalid continuation accepted as a multi-byte char; expected a single '?' replacement");
  }

  // (2) Truncated sequence at EOF: 0xC3 lead, pipe already drained.
  Char_U8 ch2 = feed_and_read(inv, 0, (char)0xC3);
  printf("[DM-06] 0xC3 + EOF  -> %02x %02x %02x %02x\n", (unsigned char)ch2.t[0], (unsigned char)ch2.t[1],
         (unsigned char)ch2.t[2], (unsigned char)ch2.t[3]);
  if (ch2.t[0] != '?' || ch2.t[1] != 0) {
    return fail("truncated sequence did not yield '?' (pre-fix returned uninitialized continuation bytes)");
  }

  // (3) Regression guard: valid 2-byte sequence U+00E9 (C3 A9) passes through.
  const char e2[] = {(char)0xA9, 0};
  Char_U8 ch3 = feed_and_read(e2, 1, (char)0xC3);
  printf("[DM-06] valid C3 A9 -> %02x %02x %02x %02x\n", (unsigned char)ch3.t[0], (unsigned char)ch3.t[1],
         (unsigned char)ch3.t[2], (unsigned char)ch3.t[3]);
  if (ch3.t[0] != (char)0xC3 || ch3.t[1] != (char)0xA9 || ch3.t[2] != 0 || ch3.t[3] != 0) {
    return fail("valid 2-byte sequence was altered");
  }

  // (4) Regression guard: valid 4-byte sequence U+1F680 (F0 9F 9A 80).
  const char e4[] = {(char)0x9F, (char)0x9A, (char)0x80, 0};
  Char_U8 ch4 = feed_and_read(e4, 3, (char)0xF0);
  printf("[DM-06] valid emoji -> %02x %02x %02x %02x\n", (unsigned char)ch4.t[0], (unsigned char)ch4.t[1],
         (unsigned char)ch4.t[2], (unsigned char)ch4.t[3]);
  if (memcmp(ch4.t, "\xf0\x9f\x9a\x80", 4) != 0) {
    return fail("valid 4-byte sequence was altered");
  }

  // (5) Guard: the validating array reader (file-load path) still maps the
  // same invalid input to '?' consuming 1 byte — the fd reader now matches.
  const char inv_full[] = {(char)0xC3, 'a', 0};
  size_t consumed = 0;
  Char_U8 ch5 = readChar_U8FromUntrustedArray(inv_full, 2, &consumed);
  printf("[DM-06] validating reader 0xC3 'a' -> %02x (consumed=%zu)\n", (unsigned char)ch5.t[0], consumed);
  if (ch5.t[0] != '?' || consumed != 1) {
    return fail("readChar_U8FromUntrustedArray regression");
  }

  printf("PASS: stream UTF-8 reader replaces malformed/truncated sequences with '?' "
         "instead of phantom chars\n");
  return 0;
}