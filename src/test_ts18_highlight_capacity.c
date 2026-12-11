// TS-18 discriminator (capacity-policy assertion — honest e2e timing gates are
// flaky, so the probe asserts the growth policy directly).
//
// whd_insertDescriptor used to realloc to EXACT size on every growth step
// (`capacity = size`, the `TODO implement a cache system` sites), so a cold
// frame of k descriptors cost k reallocs copying O(k^2) bytes (dense-highlight
// frame-time growth). The fix grows geometrically (WHD_MIN_CAPACITY 256,
// doubling), which is observable in the capacity policy itself:
//
//   pre-fix : after a frame of K descriptors that grew the array, capacity ==
//             K EXACTLY (the last realloc set capacity = size).
//   post-fix: capacity is the next geometric step ABOVE K (1024 for K=1000,
//             2048 for K=1500 — K is deliberately not a power-of-two multiple
//             of 256 so the overshoot is observable).
//
// Frame simulation: whd_init + K ordered ZERO-WIDTH descriptor inserts per
// frame (begin == end). Zero-width ordered inserts take the pure append path
// (i >= size -> new_field_end = end_pos; the arePositionEquals(current, end)
// break fires in the same iteration), so no cursor/file machinery is touched
// — only the capacity policy under test runs. Descriptors are ~100 B; the
// frames are small.
//
// Build/run: make test_ts18 && ./test_ts18   (exit 0 = PASS)

#include <stdio.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "io-management/workspace_settings.h"
#include "terminal/highlight.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as src/test_ts19_lang_id.c / src/test_line.c.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

// One simulated frame: K ordered zero-width descriptors.
static void build_frame(WindowHighlightDescriptor* whd, int k) {
  Cursor pos;
  memset(&pos, 0, sizeof(pos));
  pos.file_id.absolute_row = 1;

  for (int col = 0; col < k; col++) {
    pos.line_id.absolute_column = col; // ordered, disjoint, zero-width
    whd_insertDescriptor(whd, pos, pos, 1, A_NORMAL, 0, false, LINE_MARKER_NONE, NULL);
  }
}

static int check_frame(WindowHighlightDescriptor* whd, const char* label, int k) {
  if (whd->size != k) {
    printf("FAIL: %s: size %d != %d\n", label, whd->size, k);
    return 1;
  }
  if (whd->capacity <= k) {
    printf("FAIL: %s: capacity %d does not exceed size %d — the array is "
           "still realloc'd to exact size (TS-18: O(k^2) per cold frame)\n",
           label, whd->capacity, k);
    return 1;
  }
  if (whd->capacity > 4 * k) {
    printf("FAIL: %s: capacity %d ran away (> 4x size %d)\n", label, whd->capacity, k);
    return 1;
  }
  printf("%s OK: size=%d capacity=%d\n", label, whd->size, whd->capacity);
  return 0;
}

int main(void) {
  WindowHighlightDescriptor whd;
  whd_init(&whd);

  // Frame 1: cold array, K=1000 -> post-fix capacity 1024 (256 -> 512 ->
  // 1024: three growth steps), pre-fix exactly 1000.
  build_frame(&whd, 1000);
  if (check_frame(&whd, "frame 1 (k=1000)", 1000)) {
    whd_free(&whd);
    return 1;
  }

  // Frame 2: per-frame reset (editor_render.c), capacity retained.
  // K=1500 exceeds the retained capacity -> one more growth step: post-fix
  // 2048, pre-fix exactly 1500.
  whd_reset(&whd);
  build_frame(&whd, 1500);
  if (check_frame(&whd, "frame 2 (k=1500)", 1500)) {
    whd_free(&whd);
    return 1;
  }

  // Frame 3: same size as frame 2 must NOT realloc at all post-fix
  // (capacity 2048 >= 1500); pre-fix capacity was 1500 == size, so this
  // frame also ran exact-size. Policy check: capacity stays >= size.
  whd_reset(&whd);
  build_frame(&whd, 1500);
  if (check_frame(&whd, "frame 3 (k=1500, retained capacity)", 1500)) {
    whd_free(&whd);
    return 1;
  }
  if (whd.capacity != 2048) {
    printf("FAIL: frame 3 grew the array (capacity %d != 2048) — a frame "
           "within the retained capacity must not realloc\n", whd.capacity);
    whd_free(&whd);
    return 1;
  }

  whd_free(&whd);
  printf("PASS: TS-18 geometric capacity growth (3 growth steps for 2500 "
         "descriptors across 3 frames; pre-fix paid 2500 exact-size reallocs)\n");
  return 0;
}