#include "theme.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "../utils/logger.h"


bool getThemeFromFile(char* file_name, HighlightThemeList* list) {
  initHighlightThemeList(list);

  FILE* f = fopen(file_name, "r");
  if (f == NULL) {
    notifyUser(NULL, LOG_WARNING, "Unable to open theme file %s.", file_name);
    return false;
  }


  int scan_res = 8;
  while (scan_res == 8) {
    HighlightTheme theme;
    // TS-10: the theme file is user-editable, so the two %s conversions must be
    // bounded by their destination sizes (group[256], attr[10] per theme.h) —
    // an over-long token used to overflow this stack struct. A line that does
    // not match the 8-field pattern used to end the loop silently (the rest of
    // the theme ignored with no diagnostic); now warn once and stop.
    scan_res =
      fscanf(f, " @%255s ( %hd , %hd , %hd ) ( %hd , %hd , %hd ) \"%9s\"", theme.group, &theme.color.r, &theme.color.g,
             &theme.color.b, &theme.color_hover.r, &theme.color_hover.g, &theme.color_hover.b, theme.attr);
    if (scan_res == 8) {
      addToHiglightThemeList(list, theme);
    }
    else if (scan_res != EOF) {
      notifyUser(NULL, LOG_WARNING, "Malformed line in theme file %s; the remaining theme groups are ignored.",
                 file_name);
      break;
    }
  }

  fclose(f);
  return true;
}

void initHighlightThemeList(HighlightThemeList* list) {
  list->size = 0;
  list->groups = NULL;
}

void destroyThemeList(HighlightThemeList* list) { free(list->groups); }


void addToHiglightThemeList(HighlightThemeList* list, HighlightTheme theme) {
  list->size++;
  list->groups = realloc(list->groups, sizeof(HighlightTheme) * list->size);
  list->groups[list->size - 1] = theme;
}

attr_t getAttrForTheme(HighlightTheme theme) {
  attr_t attr = A_NORMAL;

  for (int i = 0; theme.attr[i] != '\0' && i < 10; i++) {
    switch (theme.attr[i]) {
      case 'i':
        attr |= A_ITALIC;
        break;
      case 'b':
        attr |= A_BOLD;
        break;
      case 'u':
        attr |= A_UNDERLINE;
        break;
      case 'r':
        attr |= A_REVERSE;
        break;
      case 'd':
        attr |= A_DIM;
        break;
      case 's':
        attr |= A_STANDOUT;
        break;
      case 'k':
        attr |= A_BLINK;
        break;
      case 'p':
        attr |= A_PROTECT;
        break;
      case 'v':
        attr |= A_INVIS;
        break;
      case '"':
        break;
      default:
        // TS-09: the theme file is user-editable (loadNewParser's notify tells
        // users so) — an unknown attribute char must never be fatal. The old
        // exit(0) killed the editor instantly, looking like a clean exit while
        // unsaved work in other buffers was lost. Warn naming the bad char and
        // its group, then skip it: the attribute chars parsed before it stay
        // applied and the remaining groups still load.
        notifyUser(NULL, LOG_WARNING, "Unsupported theme attribute '%c' in group '%s'; skipping.",
                   theme.attr[i], theme.group);
        break;
    }
  }

  return attr;
}
