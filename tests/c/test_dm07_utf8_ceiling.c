// DM-07 discriminator (unit level; the input-side half — manualUtf8Decode's
// missing ceiling — is static in src/core/editor_input.c and is proven
// end-to-end by tests/e2e/test_dm07_nul_pty.py, which feeds the raw bytes
// F7 BF BF BF through a PTY).
//
// unicode_to_utf8 (src/data-management/encoding/utf8.c) had no validation:
// codepoints > 0x10FFFF fell through every branch to an all-zero Char_U8 —
// a literal NUL byte inserted into the buffer and saved to disk (proven:
// disk_content_hex "58 00 59") — and the surrogate range D800-DFFF was
// encoded as WTF-8. Post-fix both classes are rejected with the repo-wide
// replacement character '?' (same policy as readChar_U8FromUntrustedArray).
//
// Scenario:
//   unicode_to_utf8(0x1FFFFF / 0x110000 / 0xD800 / 0xDFFF)
//     pre-fix : 00 00 00 00 / 00 00 00 00 / E3 A0 80 / EF BF BF -> FAIL
//     post-fix: all '?' (3f) -> PASS
//   plus boundary + valid pass-through guards (unchanged behavior).
//
// Build/run: make test_dm07 && ./build/test_dm07   (exit 0 = PASS)

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/encoding/utf8.h"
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

static int fail(const char* msg, Unicode c, Char_U8 got) {
  printf("FAIL: unicode_to_utf8(U+%X) -> %02x %02x %02x %02x: %s\n", c, (unsigned char)got.t[0],
         (unsigned char)got.t[1], (unsigned char)got.t[2], (unsigned char)got.t[3], msg);
  return 1;
}

static void expect_bytes(Unicode c, const char* want, size_t n) {
  Char_U8 got = unicode_to_utf8(c);
  char flat[4] = {got.t[0], got.t[1], got.t[2], got.t[3]};
  if (memcmp(flat, want, n) != 0 || (n < 4 && flat[n] != 0)) {
    printf("FAIL: unicode_to_utf8(U+%X) -> %02x %02x %02x %02x, expected", c, (unsigned char)got.t[0],
           (unsigned char)got.t[1], (unsigned char)got.t[2], (unsigned char)got.t[3]);
    for (size_t i = 0; i < n; i++) printf(" %02x", (unsigned char)want[i]);
    printf("\n");
    exit(1);
  }
}

static void expect_replacement(Unicode c) {
  Char_U8 got = unicode_to_utf8(c);
  if (!(got.t[0] == '?' && got.t[1] == 0 && got.t[2] == 0 && got.t[3] == 0)) {
    exit(fail("out-of-range/surrogate codepoint not replaced with '?'", c, got));
  }
}

int main(void) {
  // Line-buffer stdout so FAIL output survives any early exit.
  setvbuf(stdout, NULL, _IOLBF, 0);

  // (1) The DM-07 codepoint and the first value past the ceiling: rejected.
  expect_replacement(0x1FFFFF); // F7 BF BF BF decoded value (pre-fix: literal NUL)
  expect_replacement(0x110000); // U+10FFFF + 1 (pre-fix: literal NUL)
  expect_replacement(0xFFFFFFFF);

  // (2) UTF-16 surrogates: rejected instead of WTF-8 encoded.
  expect_replacement(0xD800); // pre-fix: E3 A0 80
  expect_replacement(0xDFFF); // pre-fix: EF BF BF

  // (3) Boundary + valid pass-through guards (behavior must NOT change).
  expect_bytes(0x00, "\x00", 1);          // codepoint 0 stays encodable (NUL filtered upstream)
  expect_bytes(0x7F, "\x7f", 1);         // ASCII max
  expect_bytes(0x80, "\xc2\x80", 2);     // 2-byte min
  expect_bytes(0x7FF, "\xdf\xbf", 2);    // 2-byte max
  expect_bytes(0x800, "\xe0\xa0\x80", 3);   // 3-byte min
  expect_bytes(0xD7FF, "\xed\x9f\xbf", 3); // last codepoint before surrogates
  expect_bytes(0xE000, "\xee\x80\x80", 3); // first codepoint after surrogates
  expect_bytes(0xFFFF, "\xef\xbf\xbf", 3);
  expect_bytes(0x10000, "\xf0\x90\x80\x80", 4); // 4-byte min
  expect_bytes(0x1F680, "\xf0\x9f\x9a\x80", 4); // rocket emoji
  expect_bytes(0x10FFFF, "\xf4\x8f\xbf\xbf", 4); // Unicode max

  // (4) Round-trip guard: valid codepoints survive utf8 -> utf8 -> unicode.
  const Unicode samples[] = {0x41, 0xE9, 0x20AC, 0x1F680, 0x10FFFF};
  for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
    if (utf8_to_unicode(unicode_to_utf8(samples[i])) != samples[i]) {
      printf("FAIL: round-trip broken for U+%X\n", samples[i]);
      return 1;
    }
  }

  printf("PASS: unicode_to_utf8 rejects >U+10FFFF and surrogates with '?'; "
         "valid codepoints unchanged\n");
  return 0;
}