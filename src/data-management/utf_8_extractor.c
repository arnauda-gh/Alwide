#include "utf_8_extractor.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#include "encoding/utf8.h"

void printChar_U8(FILE* f, Char_U8 ch) {
  int size = utf8_size(ch);
  for (int i = 0; i < size; i++) {
    fprintf(f, "%c", ch.t[i]);
  }
}

int sizeChar_U8(Char_U8 ch) { return utf8_size(ch); }

Char_U8 readChar_U8FromFileWithFirstUsingFd(int fd, char c) {
  /* DM-06: the caller already consumed the first byte `c` from the stream.
     Gather up to `size - 1` continuation candidates, then route the whole
     thing through the validating reader (readChar_U8FromUntrustedArray) so a
     malformed sequence becomes a single '?' instead of a phantom char with a
     garbage codepoint — the same replacement the file-load path uses
     (io_manager.c loadFile). Bytes of a malformed sequence are consumed from
     the stream (a raw fd has no pushback); the returned Char_U8 is always a
     complete valid sequence or '?', so byte-count caches, columns and the
     save/load round-trip stay consistent. The former unvalidated FILE*
     variants (readChar_U8FromFile / readChar_U8FromFileWithFirst) had no
     callers and were removed. */
  Char_U8 ch = {{c, 0, 0, 0}};
  int size = utf8_size(ch);
  size_t available = 1;

  for (int i = 1; i < size; i++) {
    if (read(fd, ch.t + i, 1) != 1) {
      break; /* EOF mid-sequence: the validating reader treats it as truncated */
    }
    available++;
  }

  return readChar_U8FromUntrustedArray(ch.t, available, NULL);
}

Char_U8 readChar_U8FromInput(int codepoint) { return unicode_to_utf8((Unicode)codepoint); }

Char_U8 readChar_U8FromCharArray(char* array) {
  if (array == NULL || array[0] == '\0') {
    return (Char_U8){{0, 0, 0, 0}};
  }
  /* Bound the read to the NUL terminator so truncated UTF-8 never over-reads. */
  return readChar_U8FromUntrustedArray(array, strnlen(array, 4), NULL);
}

Char_U8 readChar_U8FromCharArrayWithFirst(char* array, char c) {
  if (c == '\0') {
    return (Char_U8){{0, 0, 0, 0}};
  }
  if (array != NULL && array[0] == c) {
    return readChar_U8FromUntrustedArray(array, strnlen(array, 4), NULL);
  }

  /* Caller supplied `c` separately; bound continuation bytes from `array + 1` at NUL. */
  char tmp[4] = {c, 0, 0, 0};
  size_t extra = (array != NULL) ? strnlen(array + 1, 3) : 0;
  if (extra > 0) {
    memcpy(tmp + 1, array + 1, extra);
  }
  return readChar_U8FromUntrustedArray(tmp, 1 + extra, NULL);
}

Char_U8 readChar_U8FromUntrustedArray(const char* buf, size_t remaining, size_t* out_consumed) {
  if (buf == NULL || remaining == 0) {
    if (out_consumed != NULL) {
      *out_consumed = 0;
    }
    return (Char_U8){{0, 0, 0, 0}};
  }

  Char_U8 ch = {{0, 0, 0, 0}};
  ch.t[0] = buf[0];
  int size = utf8_size(ch);

  if (size <= 1) {
    if ((unsigned char)buf[0] >= 0x80) {
      /* Reject stray continuation bytes or invalid UTF-8 leading bytes. */
      ch.t[0] = '?';
    }
    if (out_consumed != NULL) {
      *out_consumed = 1;
    }
    return ch;
  }

  if ((size_t)size > remaining) {
    /* Truncated multi-byte sequence at buffer end: consume 1 byte safely. */
    ch.t[0] = '?';
    if (out_consumed != NULL) {
      *out_consumed = 1;
    }
    return ch;
  }

  for (int i = 1; i < size; i++) {
    if (((unsigned char)buf[i] & 0xC0) != 0x80) {
      /* Malformed sequence: fall back to 1-byte '?' so callers never skip past NUL/ASCII. */
      ch = (Char_U8){{'?', 0, 0, 0}};
      if (out_consumed != NULL) {
        *out_consumed = 1;
      }
      return ch;
    }
    ch.t[i] = buf[i];
  }

  if (out_consumed != NULL) {
    *out_consumed = (size_t)size;
  }
  return ch;
}

bool isDangerousDisplayChar(Unicode cp) {
  /* C0/C1 terminal control codes and Unicode BiDi controls (Trojan Source). */
  if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) {
    return true;
  }
  if (cp == 0x061C || cp == 0x200E || cp == 0x200F) {
    return true;
  }
  if ((cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069)) {
    return true;
  }
  return false;
}

void printCharToBits(FILE* f, char ch) {
  for (int i = 7; i >= 0; i--) {
    char result = (ch >> i) & 0b1;
    fprintf(f, "%d", result);
  }
  fprintf(f, " ");
}

void printChar_U8ToBits(FILE* f, Char_U8 ch) {
  printCharToBits(f, ch.t[0]);
  printCharToBits(f, ch.t[1]);
  printCharToBits(f, ch.t[2]);
  printCharToBits(f, ch.t[3]);
}

int charPrintSize(Char_U8 ch, int tab_size) {
  if (ch.t[0] == '\t') {
    return tab_size;
  }

  if (isDangerousDisplayChar(utf8_to_unicode(ch))) {
    return 1;
  }

  if (utf8_size(ch) == 1) {
    return 1;
  }

  wchar_t wc;
  if (mbtowc(&wc, ch.t, 4) <= 0) {
    return 1;
  }
  int width = wcwidth(wc);
  return (width >= 0) ? width : 1;
}

bool isBetween(Char_U8 ch, char begin, char end) { return ch.t[0] >= begin && ch.t[0] <= end; }

bool isAWordLetter(Char_U8 ch) {
  if (isBetween(ch, 'a', 'z') || isBetween(ch, 'A', 'Z') || isBetween(ch, '0', '9')) {
    return true;
  }

  // High-level letter checks (can be improved by using Unicode properties)
  static const char* word_letters[] = {"_", "ç", "é", "è", "à", "û", "ê", NULL};
  for (int i = 0; word_letters[i] != NULL; i++) {
    if (utf8_equals(ch, readChar_U8FromCharArray((char*)word_letters[i]))) {
      return true;
    }
  }
  return false;
}

bool isInvisible(Char_U8 ch) { return ch.t[0] == ' ' || ch.t[0] == '\t'; }

bool areChar_U8Equals(Char_U8 ch1, Char_U8 ch2) { return utf8_equals(ch1, ch2); }
