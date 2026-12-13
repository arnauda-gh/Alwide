#include "utf8.h"

Char_U8 unicode_to_utf8(Unicode c) {
  Char_U8 ch = {{0, 0, 0, 0}};

  if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
    /* DM-07: out-of-range codepoints and UTF-16 surrogates → '?': pre-fix, out-of-range fell through
       to a NUL written to disk and surrogates encoded as WTF-8. 0x00 stays encodable (filtered upstream). */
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

  /* DM-17: strict lead-byte classification — invalid leads (stray continuations 0x80-0xBF, overlongs
     0xC0-0xC1, 5/6-byte forms 0xF5-0xFF) report length 1, routing them to the '?' replacement path, not byte-cache inflation. */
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
