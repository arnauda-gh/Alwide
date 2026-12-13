// DM-17 discriminator: strict lead-byte classification in utf8_size
// (src/data-management/encoding/utf8.c).
//
// Pre-fix, the prefix-only classification ((b>>7&1)==0 -> 1, (b>>5&1)==0 -> 2,
// (b>>4&1)==0 -> 3, else 4) treated stray continuation bytes (0x80-0xBF),
// overlong leads (0xC0-0xC1) and 5/6-byte leads (0xF5-0xFF) as 2/3/4-byte
// starts. Consumers then inflated byte-count caches and misplaced columns,
// and the validating reader readChar_U8FromUntrustedArray even ACCEPTED
// {80,80} (stray continuation pair) and {C0,80} (overlong NUL, codepoint 0!)
// as characters on the file-load path. Post-fix: invalid leads report length
// 1, so those bytes route to the '?' replacement path — consistent with
// DM-06 (stream reader) and DM-07 (encoder rejection).
//
// Scenario:
//   utf8_size({0x80}) : pre-fix 2 -> FAIL; post-fix 1 -> PASS
//   utf8_size({0xC0}) : pre-fix 2 -> FAIL; post-fix 1 -> PASS
//   utf8_size({0xF5}) : pre-fix 4 -> FAIL; post-fix 1 -> PASS
//   validating reader on {80,80} / {C0,80}: pre-fix consumes 2 and returns a
//   phantom char -> FAIL; post-fix '?' consuming 1 -> PASS
//   valid leads (C2-DF / E0-EF / F0-F4) and sequences keep their sizes.
//
// Documented residual (out of DM-17 scope — lead bytes only): shape-valid
// 3-byte surrogates (ED A0 80) and 3-byte overlongs (E0 80 80) still pass
// the load reader's continuation checks; input-side surrogate/overlong
// rejection is DM-07's manualUtf8Decode ceiling.
//
// Build/run: make test_dm17 && ./build/test_dm17   (exit 0 = PASS)

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/encoding/utf8.h"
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

static void expect_size(unsigned char lead, int want) {
  Char_U8 ch = {{(char)lead, (char)(lead + 1), 0, 0}};
  int got = utf8_size(ch);
  if (got != want) {
    printf("FAIL: utf8_size(lead %02x) = %d, expected %d\n", lead, got, want);
    exit(1);
  }
}

static void expect_reader_replacement(const char* buf, size_t remaining, const char* what) {
  size_t consumed = 99;
  Char_U8 ch = readChar_U8FromUntrustedArray(buf, remaining, &consumed);
  printf("[DM-17] reader %s -> %02x (consumed=%zu)\n", what, (unsigned char)ch.t[0], consumed);
  if (!(ch.t[0] == '?' && consumed == 1 && ch.t[1] == 0)) {
    printf("FAIL: %s not replaced by a single '?' consuming 1 byte\n", what);
    exit(1);
  }
}

int main(void) {
  // Line-buffer stdout so FAIL output survives any early exit.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // (1) Strict lead classification.
  expect_size(0x00, 1);
  expect_size(0x41, 1);
  expect_size(0x7F, 1);
  expect_size(0x80, 1); // stray continuation  (pre-fix: 2)
  expect_size(0xBF, 1); // stray continuation  (pre-fix: 2)
  expect_size(0xC0, 1); // overlong lead       (pre-fix: 2)
  expect_size(0xC1, 1); // overlong lead       (pre-fix: 2)
  expect_size(0xC2, 2); // valid 2-byte min
  expect_size(0xDF, 2); // valid 2-byte max
  expect_size(0xE0, 3); // valid 3-byte min
  expect_size(0xED, 3);
  expect_size(0xEF, 3); // valid 3-byte max
  expect_size(0xF0, 4); // valid 4-byte min
  expect_size(0xF4, 4); // valid 4-byte max (U+10FFFF)
  expect_size(0xF5, 1); // 5-byte lead form   (pre-fix: 4)
  expect_size(0xF7, 1); // pre-fix: 4 (the DM-07 F7 lead)
  expect_size(0xF8, 1); // 6-byte lead form   (pre-fix: 4)
  expect_size(0xFF, 1); // pre-fix: 4

  // (2) Load-path integration: the validating reader must reject stray
  // continuations and overlong leads instead of accepting phantom chars.
  const char stray[] = {(char)0x80, (char)0x80, 0, 0};
  expect_reader_replacement(stray, 4, "{80,80} stray continuation pair");
  const char overlong[] = {(char)0xC0, (char)0x80, 0, 0};
  expect_reader_replacement(overlong, 4, "{C0,80} overlong NUL");

  // (3) Regression guards: valid sequences pass through unchanged.
  size_t consumed = 0;
  Char_U8 e = readChar_U8FromUntrustedArray("\xc3\xa9", 2, &consumed); // é
  if (!(e.t[0] == (char)0xC3 && e.t[1] == (char)0xA9 && consumed == 2)) {
    return fail("valid 2-byte sequence altered");
  }
  consumed = 0;
  Char_U8 hi = readChar_U8FromUntrustedArray("\xf0\x9f\x9a\x80", 4, &consumed); // U+1F680
  if (!(hi.t[0] == (char)0xF0 && hi.t[1] == (char)0x9F && hi.t[2] == (char)0x9A && hi.t[3] == (char)0x80 &&
        consumed == 4)) {
    return fail("valid 4-byte sequence altered");
  }

  printf("PASS: utf8_size strictly classifies lead bytes; stray continuations, "
         "overlongs and 5/6-byte leads route to the '?' replacement path\n");
  return 0;
}