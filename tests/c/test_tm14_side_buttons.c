/* TM-14 guard probe: side mouse buttons 8/9 must live in 32-bit-clean,
 * non-aliasing bstate bits.
 *
 * ncurses here is NCURSES_MOUSE_VERSION 2 with mmask_t = uint32_t: the
 * BUTTON6-10 stanza is behind `#if NCURSES_MOUSE_VERSION > 2`, so ncurses
 * does NOT define BUTTON8/9_PRESSED — the key_management.h 64-bit #ifndef
 * fallbacks fire and 0x100000000ULL/0x200000000ULL TRUNCATE TO 0 in the
 * 32-bit bstate (clang: -Wconstant-conversion proves it): the side-button
 * feature is dead on this platform, not merely dormant. (The catalog's
 * "shift-count aliasing" theory applies only to ncurses builds with
 * NCURSES_MOUSE_VERSION > 2, where BUTTON8_PRESSED = 2 << 35 is itself UB.)
 *
 * Fix: key_management.h redefines BUTTON8/9_PRESSED to bits 29/24 — free in
 * the 32-bit layout (BUTTON6_TRIPLE_CLICKED slot / BUTTON5_TRIPLE_CLICKED
 * slot, both never set or tested by the input pipeline, which runs
 * mousemask(0) and parses SGR/X10 events itself) — so the feature is
 * deterministic on every toolchain. kitty_protocol.c additionally gates
 * buttons 8/9 to press events (SGR reports releases too; acting on both
 * would navigate twice per click).
 *
 * WHY A VALUE-LOCK PROBE: the pre-fix failure (truncate-to-0 / UB shift) is
 * a compile-time/UBSan observable, not a runtime one here; this probe pins
 * the FIXED bit values + the no-aliasing invariant. Pre-fix FAIL (0 vs
 * 1<<29 / 1<<24), post-fix PASS.
 *
 * Build/run: make test_tm14 && ./build/test_tm14   (exit 0 = PASS)
 */
#include <ncurses.h>
#include <stdbool.h>
#include <stdio.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "io-management/workspace_settings.h"
#include "terminal/key_management.h"

static int failures = 0;

static void check(bool ok, const char* msg) {
  if (!ok) {
    printf("FAIL: %s\n", msg);
    failures++;
  }
  else {
    printf("ok: %s\n", msg);
  }
}

/* Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
   same pattern as tests/c/test_dm15_iscntrl_cast.c. */
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {

  /* A: value lock — fixed, 32-bit-clean, in-range single bits. */
  check(BUTTON8_PRESSED == (1u << 29), "BUTTON8_PRESSED is bit 29 (32-bit clean)");
  check(BUTTON9_PRESSED == (1u << 24), "BUTTON9_PRESSED is bit 24 (32-bit clean)");
  check((mmask_t)BUTTON8_PRESSED == BUTTON8_PRESSED, "BUTTON8_PRESSED survives mmask_t truncation");
  check((mmask_t)BUTTON9_PRESSED == BUTTON9_PRESSED, "BUTTON9_PRESSED survives mmask_t truncation");

  /* B: no aliasing with any bit the input pipeline sets or tests. */
  const mmask_t used[] = {
      REPORT_MOUSE_POSITION, BUTTON_CTRL, BUTTON_SHIFT, BUTTON_ALT,
      BUTTON1_PRESSED, BUTTON1_RELEASED, BUTTON1_CLICKED, BUTTON1_DOUBLE_CLICKED,
      BUTTON2_PRESSED, BUTTON2_RELEASED, BUTTON2_CLICKED, BUTTON2_DOUBLE_CLICKED,
      BUTTON3_PRESSED, BUTTON3_RELEASED, BUTTON3_CLICKED, BUTTON3_DOUBLE_CLICKED,
      BUTTON4_PRESSED,
#ifdef BUTTON5_PRESSED
      BUTTON5_PRESSED,
#endif
      BUTTON6_PRESSED, BUTTON7_PRESSED,
  };
  for (size_t i = 0; i < sizeof(used) / sizeof(used[0]); i++) {
    char msg[128];
    snprintf(msg, sizeof(msg), "BUTTON8_PRESSED does not alias used bit %u", (unsigned)used[i]);
    check((BUTTON8_PRESSED & used[i]) == 0, msg);
    snprintf(msg, sizeof(msg), "BUTTON9_PRESSED does not alias used bit %u", (unsigned)used[i]);
    check((BUTTON9_PRESSED & used[i]) == 0, msg);
  }

  /* C: detectComplexMouseEvents must not clobber the side bits or synthesize
     button-1 events from them. */
  MEVENT ev = {0};
  ev.id = 0;
  ev.x = 5;
  ev.y = 5;
  ev.z = 0;
  ev.bstate = BUTTON8_PRESSED;
  detectComplexMouseEvents(&ev);
  check((ev.bstate & BUTTON8_PRESSED) != 0, "button-8 bit survives detectComplexMouseEvents");
  check((ev.bstate & (BUTTON1_PRESSED | BUTTON1_RELEASED | BUTTON1_CLICKED | BUTTON1_DOUBLE_CLICKED)) == 0,
        "no button-1 event synthesized from a button-8 event");

  if (failures != 0) {
    printf("TM-14: %d FAILURE(S)\n", failures);
    return 1;
  }
  printf("TM-14: PASS\n");
  return 0;
}
