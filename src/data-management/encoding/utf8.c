#include "utf8.h"

Char_U8 unicode_to_utf8(Unicode c) {
  Char_U8 ch = {{0, 0, 0, 0}};

  if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
    /* DM-07: reject out-of-range codepoints and UTF-16 surrogates. Pre-fix,
       values above 0x10FFFF fell through every branch to an all-zero Char_U8
       — a literal NUL byte inserted into buffers and saved to disk (proven:
       disk_content_hex "58 00 59" from raw PTY bytes F7 BF BF BF) — and the
       surrogate range was encoded as WTF-8. '?' is the repo-wide replacement
       character (same policy as readChar_U8FromUntrustedArray). Codepoint
       0x00 stays encodable: NUL bytes are filtered upstream in
       handleCharInsertion. */
    ch.t[0] = '?';
    return ch;
  }

  if (c <= 0x7F) {
    ch.t[0] = (char)c;
  }
  else if (c <= 0x7FF) {
    ch.t[0] = (char)(0xC0 | (c >> 6));
    ch.t[1] = (char)(0x80 | (c & 0x3F));
  }
  else if (c <= 0xFFFF) {
    ch.t[0] = (char)(0xE0 | (c >> 12));
    ch.t[1] = (char)(0x80 | ((c >> 6) & 0x3F));
    ch.t[2] = (char)(0x80 | (c & 0x3F));
  }
  else if (c <= 0x10FFFF) {
    ch.t[0] = (char)(0xF0 | (c >> 18));
    ch.t[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    ch.t[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    ch.t[3] = (char)(0x80 | (c & 0x3F));
  }
  return ch;
}

Unicode utf8_to_unicode(Char_U8 ch) {
  int size = utf8_size(ch);
  unsigned char* t = (unsigned char*)ch.t;
  Unicode codepoint = 0;

  if (size == 1) {
    codepoint = t[0];
  }
  else if (size == 2) {
    codepoint = ((t[0] & 0x1F) << 6) | (t[1] & 0x3F);
  }
  else if (size == 3) {
    codepoint = ((t[0] & 0x0F) << 12) | ((t[1] & 0x3F) << 6) | (t[2] & 0x3F);
  }
  else if (size == 4) {
    codepoint = ((t[0] & 0x07) << 18) | ((t[1] & 0x3F) << 12) | ((t[2] & 0x3F) << 6) | (t[3] & 0x3F);
  }
  return codepoint;
}

int utf8_size(Char_U8 ch) {
  unsigned char b = (unsigned char)ch.t[0];

  /* DM-17: strict lead-byte classification. The former prefix-only test
     ((b>>7&1)==0 -> 1, (b>>5&1)==0 -> 2, (b>>4&1)==0 -> 3, else 4) treated
     stray continuation bytes (0x80-0xBF), overlong leads (0xC0-0xC1) and
     5/6-byte leads (0xF5-0xFF) as 2/3/4-byte starts: consumers inflated
     byte-count caches and misplaced columns, and the validating reader
     (readChar_U8FromUntrustedArray) even accepted {80,80} and {C0,80}
     (overlong NUL, codepoint 0) as characters on the file-load path.
     Invalid leads now report length 1, routing them to the '?' replacement
     path — consistent with DM-06 (stream reader) and DM-07 (encoder
     rejection). Valid leads keep their historical sizes, so legitimate
     characters are bit-identical. */
  if (b < 0x80) {
    return 1;
  }
  if (b >= 0xC2 && b <= 0xDF) {
    return 2;
  }
  if (b >= 0xE0 && b <= 0xEF) {
    return 3;
  }
  if (b >= 0xF0 && b <= 0xF4) {
    return 4;
  }
  return 1;
}

bool utf8_equals(Char_U8 ch1, Char_U8 ch2) {
  int size1 = utf8_size(ch1);
  int size2 = utf8_size(ch2);
  if (size1 != size2) {
    return false;
  }

  for (int i = 0; i < size1; i++) {
    if (ch1.t[i] != ch2.t[i]) {
      return false;
    }
  }

  return true;
}
