// TS-14 discriminator (C-probe level — no honest e2e trigger exists).
//
// Reachability analysis (documented in analysis/fixlog/REVIEW-LOW-MISC.md):
// saveAction filters ACTION_NONE (state_control.c:77-79) and every ordinary
// undo/redo reversal produces a non-degenerate action (tryToReachAbsPosition
// clamps rows/columns; insertCharInLine advances past the inserted char), so
// the degenerate reverse the catalog suspects ("undo an INSERT whose recorded
// range no longer exists") is NOT reachable through ordinary input on current
// code. But the mechanism is real and unbounded in scope: doReverseAction
// invokes the state-change callback with whatever createInsertAction/
// createDeleteAction return — both return ACTION_NONE for empty selections /
// disabled cursors (state_control.c:161-166, 185-190, 218-223) — and any
// caller passing ACTION_NONE to onStateChangeTS would hit:
//   1. actionToChangeDescriptor returning an UNINITIALIZED descriptor (the
//      default case only asserts, state_control.c:606-681), and
//   2. onStateChangeTS feeding it to ts_tree_edit (no ACTION_NONE check).
// The e2e gate (pre-fix FAIL -> post-fix PASS) cannot be satisfied honestly
// for an unreachable state, so per the batch-D protocol this unit probe is
// the committed discriminator.
//
// Check 1 (consumer guard — THE GATING DISCRIMINATOR, deterministic):
// onStateChangeTS(ACTION_NONE, is_active=true, tree=NULL) must return WITHOUT
// touching the tree. Pre-fix the missing guard lets the garbage descriptor
// reach ts_tree_edit, which dereferences the tree immediately (vendored
// tree.c:55-57 `self->included_range_count`) -> SIGSEGV every run. The NULL
// tree only makes the violation deterministic (in a live session the tree is
// non-NULL and the garbage edit corrupts tree state instead); what the check
// proves is that ACTION_NONE never reaches the tree-edit path.
//   pre-fix : SIGSEGV in ts_tree_edit -> FAIL (non-zero exit) — observed
//   post-fix: early return -> PASS
//
// Check 2 (zero-init contract): a real INSERT call first fills the descriptor
// slot with distinctive values (mirroring the doReverseAction sequence: a live
// action's callback followed by a degenerate one), then actionToChangeDescriptor
// (ACTION_NONE) must return an all-zero ChangeDescriptor.
//   post-fix: `ChangeDescriptor edit_local = {0}` -> deterministic PASS.
//   pre-fix : the read value depends on the ASAN fake-stack allocator state
//             (verified: reads zero in this build's layout; a scalar-arg toy
//             variant reads the warm pattern 60/60) — NOT a reliable gate,
//             which is why check 1 above carries the discrimination.
//
// Build/run: make test_ts14 && ./test_ts14   (exit 0 = PASS)

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "advanced/lsp/lsp_handler.h"
#include "advanced/tree-sitter/tree_manager.h"
#include "config/language_feature.h"
#include "data-management/state_control.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as src/test_ts19_lang_id.c / src/test_line.c. The probe never
// uses them.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

int main(void) {
  // ---- Check 1: the consumer must not touch the tree for ACTION_NONE ----
  Action none_action;
  memset(&none_action, 0, sizeof(none_action));
  none_action.action = ACTION_NONE;

  TS_Data data;
  memset(&data, 0, sizeof(data));
  data.is_active = true;
  data.tree = NULL; // pre-fix: ts_tree_edit derefs it -> SIGSEGV (see header)

  onStateChangeTS(none_action, &data);
  printf("check 1 PASS: onStateChangeTS returned without touching the tree\n");

  // ---- Check 2: ACTION_NONE descriptor must be zero-initialized ----
  // Warm the descriptor slot with a real INSERT action first (see header):
  // every field the INSERT case fills gets a distinctive non-zero value.
  Action insert_action;
  memset(&insert_action, 0, sizeof(insert_action));
  insert_action.action = INSERT;
  insert_action.byte_start = 0x11111111u; // passes the case's != -1 asserts
  insert_action.byte_end = 0x22222222u;
  insert_action.cur.row = 3;
  insert_action.cur.column = 4;
  insert_action.cur_end.row = 5;
  insert_action.cur_end.column = 6;

  ChangeDescriptor warm = actionToChangeDescriptor(insert_action);
  if (warm.start_byte != 0x11111111u || warm.new_end_byte != 0x22222222u) {
    printf("FAIL: warm-up INSERT descriptor not filled (probe harness bug)\n");
    return 1;
  }

  ChangeDescriptor d = actionToChangeDescriptor(none_action);

  const unsigned int* fields = (const unsigned int*)&d;
  int nonzero = 0;
  for (unsigned int i = 0; i < sizeof(d) / sizeof(unsigned int); i++) {
    if (fields[i] != 0) {
      nonzero = 1;
      printf("field[%u] = 0x%08X (expected 0)\n", i, fields[i]);
    }
  }
  if (nonzero) {
    printf("FAIL: actionToChangeDescriptor(ACTION_NONE) returned an "
           "UNINITIALIZED descriptor (TS-14: consumers feed it to "
           "ts_tree_edit / the LSP incremental sync)\n");
    return 1;
  }
  printf("check 2 PASS: ACTION_NONE descriptor is zero-initialized\n");

  printf("PASS: TS-14 guards in place (ACTION_NONE early return + zero-init)\n");
  return 0;
}