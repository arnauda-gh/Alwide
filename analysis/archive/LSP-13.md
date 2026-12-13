# LSP-13 fixlog — `compareTextEdit` qsort comparator never returns 0 → UB + nondeterministic order

- **Status:** DONE
- **Commit:** `ae4f070` on `fix/lsp-stack` (on top of `a2caca2` / LSP-09) — exactly one commit,
  2 files, +385/-2.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-13 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN
  both ways: BASE produces wire-order-dependent, corrupted output; FIXED is canonical).
- **Expected-file note:** source change confined to the expected
  `src/advanced/lsp/lsp-features/lsp_tools.c`. New committed test:
  `tests/e2e/test_lsp_same_position_edits.py`. No exceptions.

## What changed and why

Catalog line numbers were stale (LSP-09 added ~51 lines above); `compareTextEdit` relocated by
symbol — it is now at `lsp_tools.c:300-331` (was `:227-238` in the catalog).

The old comparator (last line `return e1->range.pos1.column <= e2->range.pos1.column ? 1 : -1;`)
returned **1 for every equal pair**: `cmp(a,b) == cmp(b,a) == 1` and `cmp(a,a) == 1`. That is not
a strict weak ordering → glibc `qsort` behavior is undefined for such a comparator, and
`applyTextEditsArray` applies the sorted array bottom-to-top *relying on the order*, so two
same-position edits (servers emit these in refactors) could apply in either order → corrupted
result. Crash risk low; wrong-output risk real (proven below).

Fix (minimal, same style as the original):

- Start position compared row-then-column as before (descending = bottom-to-top convention).
- **New stable secondary key:** equal start positions fall through to the END position
  (`range.pos2` row-then-column, same descending convention — consistent with the overall
  bottom-to-top orientation the catalog's "stable secondary key (end position)" asks for).
- **Return 0 only when fully equal** (start and end identical) — the strict-weak-ordering
  contract qsort requires. Edits with identical start AND end remain mutually unordered by
  design (they are semantically ambiguous); the comparator now says so honestly (0) instead of
  lying with 1.

No other behavior touched: `applyTextEditsArray` loop, LSP-10 skip logic, LSP-09 confinement,
tracker arithmetic all unchanged.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` after the change — clean; transcript filtered for `warning|error`
   (excluding the `-D_SHOW_ERROR` flag itself) = **0** lines. Also 0 on the BASE swap build
   and on the post-restore rebuild.
2. **Discrimination proof (gate 5a)** — scratch C harness `analysis/repro/work/lsp13/`
   (gitignored): `repro_lsp13.c` + `stubs.c` link the REAL `compareTextEdit` +
   `applyTextEditsArray` from `lsp_tools.o` with the document-mutating functions
   (`deleteSelectionWithState`, `insertCharArrayAtCursorWithState`,
   `LSP_tryToReachCursorForLSPPosition`, `LSP_pos_from_cursor`,
   `LSP_getPositionEncoding`→UTF-32) stubbed over a flat buffer that LOGS every applied edit;
   the remaining 10 cross-module externals (`notifyUser`, `openNewFile`, `parseTree`, …) are
   link-only stubs, never called. BASE object snapshot-rebuilt via
   `git archive HEAD src` into `/tmp/opencode/lsp13/base_repo/` (working tree never touched);
   FIXED object compiled fresh from the working tree; identical flags. `timeout 30` per run:
   - **BASE** (`repro_lsp13_base`, exit **1** = FAIL):
     - S1: `cmp(a,a)=1 cmp(a,b)=1 cmp(b,a)=1` for same-position edits a=(0,0)-(0,5),
       b=(0,0)-(0,0) → strict-weak-ordering contract VIOLATED.
     - S2: wire [A,B] → applied order `ins "BB"`, `ins "5A"` → final doc **`5Aha beta`**
       (INSERT first, then REPLACE deletes the ORIGINAL (0,0)-(0,5) which now covers "BBalp" —
       the catalog's corrupted result, live). Wire [B,A] → applied `5A`, `BB` → `BB5A beta`.
       Order AND content depend on wire order → no canonical order → VIOLATED.
     - S3: six-edit array (same-position groups) comes out with the same-position pair
       inverted w.r.t. the canonical (start,end) order → VIOLATED.
     - Transcripts: `/tmp/opencode/lsp13/base_run.txt`, `/tmp/opencode/lsp13/fixed_run.txt`.
   - **FIXED** (`repro_lsp13_fixed`, exit **0** = PASS): `cmp(a,a)=0`, antisymmetric
     (`cmp(a,b)=-1`, `cmp(b,a)=1`); both wire permutations → identical canonical order
     `[REPLACE(end 5), INSERT(end 0)]` → identical content `BB5A beta\n`; six-edit array
     fully sorted bottom-to-top. ASAN+LSAN clean on both binaries (no reports; exit codes are
     the designed 0/1).
3. **BASE-vs-fix e2e (gate 5b, dynamic):** new test `tests/e2e/test_lsp_same_position_edits.py`
   (PTY e2e, embedded fake `clangd`; Ctrl+R → `textDocument/formatting` answered with
   [REPLACE (0,0)-(0,5) "5A", INSERT (0,0)-(0,0) "BB"] + MARKER logMessage). Temporary swap of
   `lsp_tools.c` to HEAD (`git show HEAD:…`, incremental rebuild, 0 warnings) → test **FAILS**
   deterministically with the catalog evidence: `AssertionError: '5Aha beta\n' != 'BB5A beta\n'`
   (transcript `/tmp/opencode/lsp13/base_e2e.txt`). Sources restored byte-identical from
   `/tmp/opencode/lsp13/lsp_tools_fixed.c` (`cmp` confirmed) + rebuilt → PASS. So the BASE-fail
   IS deterministic in e2e on this machine (glibc qsort is deterministic for fixed input); the
   test is both a regression guard and a BASE discriminator.
4. **New test on fix (3 consecutive runs):** `timeout 120 python3 -m unittest
   tests.e2e.test_lsp_same_position_edits -v` → **OK** (1.055 s / OK / OK — no flakes).
5. **`make test`:** **29/29 OK** (28 previous — including the twelve existing `test_lsp_*` —
   plus the 1 new), `Ran 29 tests in 43.340s / OK` on the final (fixed, restored+rebuilt)
   binary.
6. **ASAN/LSAN gate:** harness binaries run under full ASAN+LSAN (clean); the e2e asserts no
   `AddressSanitizer`/`LeakSanitizer`/`runtime error:` markers in `alwide.log` and the
   harness `quit_discarding` scans the PTY stream; editor exits 0. The comparator change adds
   no allocations.
7. **Tree hygiene:** the commit contains exactly `src/advanced/lsp/lsp-features/lsp_tools.c`
   + `tests/e2e/test_lsp_same_position_edits.py`; the pre-existing dirty submodules
   (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), the `analysis/` noise
   (`PIPELINE_PLAN.md`, `lsp03_*`), `tests/e2e/__pycache__/`, and this untracked fixlog were
   never staged. Scratch: `analysis/repro/work/lsp13/` (gitignored) +
   `/tmp/opencode/lsp13/` (base_repo archive, fixed/BASE objects, transcripts).

## Caveats / notes for siblings

- **Line shifts:** `compareTextEdit` grew from 12 to 32 lines at `lsp_tools.c:300` (file end
  is now `:379`); `compareLSPPos` :334, `calculateEndPos` :350. Everything above `:300`
  unchanged from the LSP-09 state.
- **Ordering convention:** the comparator is a DESCENDING (bottom-to-top) total order on
  (start.row, start.column, end.row, end.column), 0 only for full equality. If a sibling ever
  needs ascending order it must negate — do not reuse `compareTextEdit` directly.
- **Identical start AND end edits** compare 0 → qsort (unstable) may keep either relative
  order; that ambiguity is inherent (the catalog sanctions it). A future stable-sort upgrade
  would make it input-order-faithful, but is out of scope.
- **All four edit paths** (completion textEdit/additionalTextEdits, formatting, workspace
  applyEdit, code actions) funnel through `applyTextEditsArray` → they all inherit the
  deterministic order automatically; no per-path changes were needed.
- **Test harness pattern:** the new test reuses the null_newtext fake-server skeleton +
  confinement's `quit_discarding`/`editor_alive` helpers (buffer is modified by the edits, so
  the quit popup appears). `--dump-state` content assertions read in-memory buffers.
- **LSP-09/LSP-10 interactions:** untouched — confinement runs before any edits are applied;
  the LSP-10 skip (new_text == NULL) happens after the sort and is unaffected (skipped edits
  carry a (0,0)-(0,0) range and sort as equal-to-each-other, harmless).
- `analysis/fixlog/` remains untracked/unstaged.
