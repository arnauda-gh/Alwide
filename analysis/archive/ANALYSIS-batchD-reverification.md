# Batch D tree-sitter-highlighting — adversarial re-verification

**Date:** 2026-12-10 · **Branch:** `deep-bug-analysis` @ `0491fa0` · **Mode:** READ-ONLY
(no staged/committed changes; repo clean except the pre-existing dirty submodule
`lib/tree-sitter-latex` and pre-existing untracked bench files)

**Scope:** TS-01, TS-03, TS-05, TS-06, TS-07, TS-08, TS-09, TS-21 (TS-02 = proven
credibility anchor, NOT re-verified). LOWs TS-13/14/15 addressed as deferral notes.

**Method:** (1) full static re-trace on the current tree with line numbers;
(2) empirical PTY probes against the real debug+ASAN `al` binary via
`tests/e2e/harness.py` (SGR-stream capture as black-box observation channel —
`--dump-state` does not dump highlight descriptors, editor_destroy.c:109+);
(3) pure tree-sitter C probes compiling the vendored amalgamation
(`lib/tree-sitter/lib/src/lib.c`) + grammar `parser.c`/`scanner.c` directly.
Baseline: `make` up to date; `make test` 61/61 OK before and after this work.
Timeout discipline on every run; scratch (scripts, tampered asset copies,
transcripts) under `/tmp/opencode/batchd/` (note: `analysis/repro/` is **not**
gitignored on this branch — `git check-ignore` rc=1 — so new files went to /tmp).

## Verdict summary

| Item | Catalog claim | Verdict | Confidence | One-liner |
|---|---|---|---|---|
| TS-01 | stale `included_ranges` on shared parser | **CONFIRMED** (HIGH kept) | High | Truncation reproduced (72→4 theme SGRs, ratio 0.056) **and** EOF-overrun `assert(line_id.line != NULL)` SIGABRT reproduced |
| TS-03 | highlight off-by-one `[S+1, E]` | **REFUTED** | High | Tokens highlighted exactly (`def`=fg26×3, `foo`=fg20×3, char-after-token default) — catalog assumed 0-based columns; editor is 1-based, the two off-by-ones cancel |
| TS-05 | char-column TSInputEdit → tree drift | **REFUTED** | High | 7/7 wrong-delta edit scenarios produce trees byte-identical to ground truth (`has_changes` invalidation forces re-lex); PTY end-to-end shows no visible drift |
| TS-06 | missing query → `ts_query_new(NULL, garbage)` SEGV | **PARTIAL** | High | Mechanism real (no NULL guard, uninit `length`), but crash NOT observed in 4/4 runs — garbage length deterministically 0 in this build → **silent empty query** (no crash, no notify, highlighting silently lost) |
| TS-07 | `color_n` stack garbage <256 → style bleed | **CONFIRMED** (symptom corrected) | High | TERM=linux → zero theme colors (uniform default), not per-char bleed; impact "unreadable highlighting on 8/16-color terminals" stands |
| TS-08 | index exhaustion after ~8 languages | **CONFIRMED** | High | 9th loaded language hits the 255 boundary (block 244-271 partially usable), 10th fully uncolored (272-299); arithmetic 20+28L verified empirically; `can_change_color()` guard absence static-only |
| TS-09 | `exit(0)` on unknown theme attr char | **CONFIRMED** | High | exit 0 + `Attribute x is not supported.` in log + unsaved work in another buffer lost |
| TS-21 | valueless `#set!` rejects match; `#offset!` unsupported | **CONFIRMED** | High | Query LOADS fine (31 patterns); patterns 27 (`#set! injection.combined`) and 30 (`#offset!`) rejected at runtime; PTY: `Unsupported predicates : 'offset!'.` once per match per frame |

---

## TS-01 — `included_ranges` never reset on the shared parser · CONFIRMED (HIGH)

**Code (current tree):** `src/advanced/tree-sitter/tree_sitter_highlighter.c:66-71`
(`executeInjectionHighlightQuery` sets `ts_parser_set_included_ranges` on the
**cached shared** parser — the only set site in `src/`, never reset);
`tree_sitter_highlighter.c:60` (`getParserForLanguage` loads the injected
language on demand — proven by TS-02's ASAN trace through the same call);
`src/core/editor_state.c:75-77` (parseTree is **lazy**: only the current file is
parsed, when `tree == NULL`) → a second tab opened at startup keeps `tree == NULL`
until its first render, so the poisoning lands.

**Empirical (PTY, `t01_injection_ranges.py`, transcript `transcripts_t01.txt`):**
- Scenario A (truncation): control `main.js` alone = **72** theme-fg SGRs;
  poisoned session (`index.html` first → render injects → Ctrl+Shift+UP to
  `main.js`) = **4** (ratio 0.056; the 4 are UI-chrome artifacts — content
  highlights lost). Stale HTML script window (≈ bytes 289-332) truncates the
  whole-file parse.
- Scenario B (EOF overrun): stale window beyond an 18-byte `small.js` →
  **exit -6 (SIGABRT)** with `file_structure.c:2414: readNu8CharAtPosition:
  Assertion 'line_id.line != NULL' failed` — exactly the reader-overrun abort
  the catalog predicted (catalog cited the assert generically; real site is
  `readNu8CharAtPosition`, file_structure.c:2414).

**Corrected wording:** both downstream consequences (truncated tree, reader
overrun abort) are now ⚡-proven, upgrading the catalog's SUSPECT marks. The
trigger flow "open HTML with `<script>`, then open any JS file" works exactly
as described (second file opened as a tab at startup; lazy parse on switch).

**Harness note:** an earlier run appeared to show "no crash" — that was a
**wrong tab key** (`\x1b[1;6C`, Ctrl+Shift+Right does nothing). The real
switch is **Ctrl+Shift+UP** `\x1b[1;6A` (`H_KEY_CTRL_MAJ_UP` → `act_NextFile`,
editor_input.c:385-387; Prev = Ctrl+Shift+Down, editor_input.c:382-384).

**Fix:** `ts_parser_set_included_ranges(parser, NULL, 0)` immediately after the
injected parse (tree_sitter_highlighter.c:81-92), or a dedicated short-lived
parser for injections.

## TS-03 — highlight off-by-one · REFUTED

**Catalog claim (02_bugs.md:298-304):** descriptor `[S+1, E]` inclusive over
0-based char columns → first char of every token uncolored, char after token
colored; renderer (edw.c:157-169) compensates nowhere.

**Empirical (PTY, `t03_offbyone.py`, transcript `transcripts_t03.txt`; `def`
placed on line 2 so the startup cursor cannot clobber token cells via the
simulated-cursor path):**

```
'd':26 'e':26 'f':26 ' ':-8 'f':20 'o':20 'o':20 '(':-8 ')':-8 ':':-8
line2: 'r'..'n':26 (return)  'b'..'r':42 (bar)
VERDICT: NO OFF-BY-ONE (catalog REFUTED)
```

(`:-8` = bare SGR 37 = fixed-palette default white; 26=@keyword, 20=@function,
42=@variable per assets/theme.) Tokens are highlighted **exactly**; the
char-after-token is **default** — the opposite of the catalog's prediction.

**Why the static trace misread it:** the editor's `absolute_column` is
**1-based** for real characters; column 0 is a virtual before-line position
(guards `absolute_column != 0`: term_handler.c:228/:237; `getCharAtCursor`
returns `\n` at col 0, file_structure.c:2144-2148). `byteCursorToCursor`
(file_management.c:428-453) returns *chars-before-byte_column* =
(1-based column − 1). Therefore at tree_sitter_highlighter.c:48-49:
- `begin = moveRight(byteCursorToCursor(S))` = S+1 raw = **first char's 1-based col** ✓
- `end = byteCursorToCursor(E)` = E raw = **last char's 1-based col** ✓

The descriptor `[S+1, E]` raw is exactly the correct inclusive
[first-char, last-char] range under `tphd_isCursorIn` (highlight.c:41-42,
inclusive) and the uncompensated edw lookup. Two apparent off-by-ones cancel;
`moveRight` is not a bug. Works for multi-byte lines too (the walk uses
`utf8_size`, file_management.c:443-446). The LSP path
(lsp_highlighter.c:20-22/:36-38) uses the same pattern → same correct
convention (static only — no server tested).

**Residual observations (not bugs):** (1) the design mixes two conventions
(`byteCursorToCursor`'s chars-before output vs 1-based columns) and is easy to
misread — this catalog entry is the proof; a clarifying comment is warranted.
(2) `printEditor_printCursor` (edw.c:230-235) draws the simulated-cursor cell
with the highlight of `moveRight(cursor)` — the cell under the terminal cursor
borrows the *next* char's color (cosmetic; explains `d` showing fg26 when the
cursor sits on it).

**Fix:** none required. Optionally add convention comments.

## TS-05 — char-column TSInputEdit → tree drift · REFUTED

**C probe (`t05_drift.c`, transcript `transcripts_t05.txt`; python grammar incl.
its external scanner; each scenario: parse A → `ts_tree_edit` with char-column
points (what state_control.c:606-681 produces) → incremental reparse → compare
every node (type, byte range, points) against a fresh full parse):**

| scenario | edit | delta | result |
|---|---|---|---|
| S0 control | **no** `ts_tree_edit` | — | **9 diffs** (probe is sensitive) |
| S1 | ASCII insert after `café` (wrong abs col) | correct | 0 diffs |
| S1b | same, correct byte cols | correct | 0 diffs |
| S2 | insert `é` (2B/1ch) | **wrong** | 0 diffs |
| S3 | delete `café` (4B/3ch) | **wrong** | 0 diffs |
| S4 | 5 accumulated ASCII inserts | correct | 0 diffs |
| S5 | ASCII edit then multi-byte delete, same line | **wrong** | 0 diffs |
| S6/S6b | partial multi-byte delete `afé"` | **wrong** / correct | 0 / 0 diffs |

**Mechanism:** `ts_subtree_edit` marks affected subtrees with
`ts_subtree_set_has_changes` (subtree.c:723) → the incremental reparse
re-lexes the edited region from the input at correct **byte** positions; the
wrong point values only touch extents that are invalidated anyway → the tree
self-heals to ground truth. The catalog's three feared consequences fall with
it: (1) no highlight misalignment; (2) reparse reuse decisions are made on
invalidated subtrees, not drifted extents; (3) tree point extents equal ground
truth, so predicate navigation cannot land mid-character *from this source*
(DM-04 linkage from TS-05 refuted; DM-04 stands or falls on its own merits).

**PTY end-to-end (`t05_pty.py`, transcript `transcripts_t05_pty.txt`):** initial
comment line `# café — note` fully fg24 (incl. multi-byte `é`/`—`); after 6
end-of-line typed edits, **all 6 `E` cells drawn fg24** — no visible drift.
Matches the C-probe self-heal result.

**Residual:** the char-column edit points are still *technically* wrong
(state_control.c:616/:624 char columns into byte-expecting `TSPoint.column`);
a defensive char→byte conversion is optional hygiene, not a fix. Other grammars
not exhaustively tested, but python (external scanner, 7 wrong-delta scenarios)
fully healed. Catalog trigger ("type anywhere on a line containing multi-byte
characters") produces no corruption.

## TS-06 — missing query → `ts_query_new(NULL, garbage)` · PARTIAL (no crash; silent empty query)

**Code (current tree):** `tree_manager.c:60-67` (`long length` **uninitialized**
at :62; `source = loadFullFile(path, &length)`; passed straight to
`ts_query_new` at :64); `tools.c:221-233` (`loadFullFile` returns NULL on fopen
failure **without setting `*length`**); vendored `query.c:2979-3015`
(`ts_query_new` validates only the language, then `stream_new(source, len)`:
with `source == NULL`, `len == 0` → `input < end` false → **valid empty query**;
`len != 0` → `stream_skip_whitespace` derefs NULL → SEGV). No NULL guard
anywhere.

**Empirical (`t06_missing_query.py` 3 runs + `t06_missing_query2.py` control,
transcript `transcripts_t06.txt`):** scratch assets = repo assets minus
`queries/highlights-python.scm`, config pre-seeded (`default_path` honored):
- Editor **alive in 4/4 runs**, no crash, **no notification** in the log.
- `.py` (query missing): **0** theme SGRs — highlighting silently lost.
- Control `.js` (query present in scratch): **8** theme SGRs (indices 48-75 —
  the python parser loaded fine with its empty query and consumed 20-47) →
  scratch assets definitively in use; the silence is the missing query.
- Conclusion: the uninitialized `length` slot is **deterministically 0** in this
  build (4/4) → `ts_query_new` succeeds with 0 patterns → silent empty query.
  The claimed SEGV requires garbage ≠ 0 — a latent crash on other builds /
  optimization levels, **not reproduced here**.

**Corrected wording:** "hard crash on file open with a missing query asset" →
on this build: silent loss of highlighting with zero user feedback. The
graceful-notify path (tree_manager.c:179-185) is indeed not reached for the
*missing-file* case (it triggers only when `ts_query_new` returns NULL, i.e.
query *errors* — see side-finding: that path fired live for the broken go query).

**Notification question answered:** the two notify paths that DO fire today are
tree_manager.c:169 (theme load failure) and :182 + printQueryLoadError
(tree_query.c:9-28, query load failure) — :182 demonstrated live with the
bundled go query (below). The missing-query-file case notifies **nothing**.

**Fix (still warranted):** `length = 0` init + `if (source == NULL) { notify;
return NULL; }` before `ts_query_new`; optionally notify when the loaded query
has 0 patterns.

## TS-07 — `color_n`/`color_hover_n` stack garbage <256 colors · CONFIRMED (symptom corrected)

**Code:** `theme.c:9-32` (`getThemeFromFile` never writes `color_n`/`color_hover_n`);
`highlight.c:416-443` (`initColorsForTheme` assigns them **only** under
`COLORS >= 256`; the else branch no-ops); consumer `tree_sitter_highlighter.c:32`
→ `edw.c:177` (`wattr_set`).

**Empirical (`t07_color_bleed.py`, transcript `transcripts_t07.txt`):**
- `TERM=xterm-256color`: theme colors present (fg 26/20/42), exact highlighting.
- `TERM=linux`: **zero** `38;5;N` sequences; every cell default.

**Symptom correction:** the catalog says "ncurses keeps the last-set pair →
colors bleed (previous character's attributes)". Actual mechanism: with
COLORS < 256, `init_extended_color`/`init_extended_pair` are **never called**, so
*every* `color_n` (stack garbage) is an unregistered pair → every theme
`wattr_set` fails → cells keep the last *successfully set* attributes, which are
uniformly the default → **uniform total loss of syntax coloring**, not per-char
bleed. (Bleed would require successful non-default sets interleaved with failed
ones.) The impact claim "unreadable highlighting on 8/16-color terminals"
stands — in practice: *no* highlighting at all.

**Fix:** claim's fix stands — initialize `color_n = color_hover_n =
DEFAULT_COLOR_PAIR` in `getThemeFromFile`/theme-list init; better: map theme
colors to the fixed 8/16 palette when `COLORS < 256`.

## TS-08 — color-index exhaustion / no `can_change_color()` guard · CONFIRMED

**Code:** `highlight.c:416-431` (no `can_change_color()` guard — contrast
`term_handler.c:66-75` which has one for UI colors; no bound checks); globals
`main.c:22-23` (`color_pair = 6`, `color_index = 20`); assets/theme has exactly
**14 groups** × 2 indices (fg + hover-fg) = **28 per language**; hover pairs use
`color_pair + 1000` (highlight.c:428-429).

**Empirical (`t08_exhaustion.py`, transcript `transcripts_t08.txt`):** 11 language
tabs cycled with Ctrl+Shift+UP; parsers load lazily on first render, consuming
indices in tab order. Theme-fg counts per tab:

```
py:5(20-47) js:8(48-75) c:6(76-103) css:2(104-131) json:2(132-159) sh:2(160-187)
java:7(188-215) go:0(query-load failure, consumes NOTHING) lua:9(216-243)
mk:2(only 244)  md:0
```

- 8 successful loads → indices 20-243, all ≤ 255 → healthy.
- **9th successful load (mk): block 244-271 — only 244-255 usable → partial**
  (its one visible capture got index 244; everything ≥ 256 invalid).
- **10th successful load (md): block 272-299 — all invalid → zero colors.**

The catalog's arithmetic (20 + 28L; the 9th language is the first to cross 255)
is verified. *Wording nit:* the catalog says "the 9th needs 272 > 255" — 272 is
the index *after* the 9th block; the 9th block is 244-271 and is already
partially broken; the 10th (272-299) is fully dead.

**Not empirically tested:** (1) the `can_change_color()`/`oc`-less-terminal half
of the claim (needs a terminfo with 256 colors but no `oc` — exotic; static
absence of the guard stands); (2) the hover-pair `COLOR_PAIRS > ~1020`
assumption (SUSPECT kept).

**Solution options:**

| # | option | effect | cost/risk |
|---|---|---|---|
| 1 | `can_change_color()` guard + fixed-palette fallback | fixes claim half (1); no-`oc` terminals get usable colors | small; changes colors on such terminals |
| 2 | **dedupe indices by (r,g,b) across languages** | all 22 languages share ONE theme file → 28 indices TOTAL regardless of language count; exhaustion impossible | small-medium; refactor `initColorsForTheme` + per-container pair lookup |
| 3 | LRU/eviction of color blocks on language switch | unbounded language count | complex; eviction invalidates live descriptors |
| 4 | bound-check vs `COLORS`/`COLOR_PAIRS` + graceful degrade + notify | safety net for any residual overflow | small |
| 5 | share one hover-bg pair across languages (14→~17 langs per block halved) | extends headroom ~2× | small; hover colors less distinct |

Recommendation: **2 + 4** (dedupe removes the exhaustion class entirely; bounds
checks are the safety net), optionally + 1 for `oc`-less terminals.

## TS-09 — `exit(0)` on unknown theme attribute char · CONFIRMED

**Code:** `theme.c:48-89` (`getAttrForTheme`; :82-84 `fprintf` + `exit(0)`);
render-time trigger `tree_sitter_highlighter.c:31` (first capture of the bad
group per frame).

**Empirical (`t09_bad_theme_attr.py`, transcript `transcripts_t09.txt`):**
- Scenario 1: scratch theme with `@keyword ... "bx"` → open `.py` → **exit
  status 0** (clean-looking) + log `Attribute x is not supported.`
- Scenario 2: unsaved `UNSAVED_MARKER_12345` typed into `note.txt` (buffer 1),
  switch to `t.py` (buffer 2) → exit(0) → `note.txt` on disk unchanged →
  **unsaved work lost**.

Claim fully confirmed, including "looks like a clean exit" and cross-buffer
work loss. **Fix:** warn-and-skip (continue with A_NORMAL) or fail the theme
load gracefully (notify + disable highlighting) — never `exit(0)`.

## TS-21 — valueless `#set!` rejects whole match; `#offset!` unsupported · CONFIRMED

**C probe (`t21_query_steps.c`, transcript `transcripts_t21.txt`):**
- The bundled `highlights-javascript.scm` **loads fine** (31 patterns) — numeric
  predicate args (`0 1 0 -1`) pass `stream_is_ident_start` via `iswalnum`
  (query.c:409-411) → no load-time failure (catalog's framing confirmed).
- Pattern 27 predicate steps: `[String:set!][String:injection.combined][Done]…`
  → Alwide's own eval logic (mini-copy of tree_query.c:162-181) **REJECTED**:
  second value step is `Done`, not String (:172-174 → false) → entire match dead.
- Pattern 30: `[eq? @_name hbs Done][offset! @glimmer 0 1 0 -1 Done]` →
  **REJECTED** at :180 (`Unsupported predicates` + false).
- 5/5 matches on `html`…`` / `hbs`…`` rejected.

**PTY (`t21_tagged_template.py`, transcript `transcripts_t21_pty.txt`):**
`Unsupported predicates : 'offset!'.` × **3** in `alwide.log` over 3 render
frames (once per match per frame — spam scales with frame rate); the hbs
injection is dead (`App` renders with @string fg28 from the string pattern only).

**Scope note:** injections using the *valued* form `(#set! injection.language
"…")` (html:21, html:25) parse as `[set!, property, value, Done]` → accepted →
unaffected (this is why TS-01's HTML trigger works and TS-02's note "JS
injectors are dead per TS-21" holds). Dead features: JS tagged-template
injection (`#set! injection.combined`, `injection.include-children`) and hbs
(`#offset!`).

**Fix options:** treat valueless `#set! name` as a boolean property (consume +
store + return true); implement or **drop** `#offset!` (and the dead bundled
patterns) — see question list.

---

## Side-findings (not batch D, found during verification)

1. **Bundled `highlights-go.scm` fails to load → go highlighting dead.**
   `@function.builtin` (highlights-go.scm:8) is referenced **only** inside the
   `#match?` predicate and never registered as a pattern capture; predicate
   captures resolve via the **lookup-only** `symbol_table_id_for_name`
   (query.c:909-922, returns -1 when absent) → `TSQueryErrorCapture` (query.c:
   2307-2309) at offset 136 (line 8). Verified by C probe (`tgo_query.c`:
   `LOAD FAILED: type=4` = TSQueryErrorCapture, api.h:176-184) and live in the
   editor: `Unable to load queries from file '…highlights-go.scm'`
   (tree_manager.c:182) + `ERROR : Query Capture Error` (tree_query.c:12).
   Consequence: go files render unhighlighted + a warning; the go parser
   consumes no color indices (shifted the t08 tab blocks by one — accounted
   for). **Fix:** query asset — use `@function` in the predicate or add a
   pattern registering `@function.builtin`. This also *proves* the :182 notify
   path is reachable (answers the TS-06 notification question).
2. **Tab-switch key correction:** Ctrl+Shift+UP/DOWN (`\x1b[1;6A`/`\x1b[1;6B`),
   not Ctrl+Shift+Right (editor_input.c:382-387). Any future PTY probes or docs
   must use this.
3. **Simulated-cursor color borrowing:** `printEditor_printCursor` (edw.c:230-
   235) looks up the highlight at `moveRight(cursor)` → the cursor cell shows
   the *next* char's color. Cosmetic; unrelated to TS-03.
4. **Empty queries are treated as fully valid** (0 patterns → no error → no
   notify → silent no-highlight) — feeds TS-06's observed behavior.

## LOW items — deferral notes

- **TS-13 (NULL-tree guards):** guards provably missing (static), failure mode
  unreachable via ordinary input; confirming it needs **fault injection** of a
  parse failure. → **DEFER** verification; the cheap guards (`tree == NULL`
  early-return at tree_manager.c:231 + tree_sitter_highlighter.c:150) can ride
  along in the fix batch at ~zero risk if desired.
- **TS-14 (ACTION_NONE uninit descriptor):** mechanism proven, but the trigger
  (undo an INSERT whose recorded range no longer exists) is **degenerate**.
  → **DEFER** verification; zero-init + ACTION_NONE early-return in
  `onStateChangeTS` is a trivial hardening if the batch wants it.
- **TS-15 (search buffer sizing):** SUSPECT **pending DM-10 drift-direction
  confirmation** — its overflow precondition depends on another batch's
  outcome. → **DEFER** until DM-10 lands.

## Question list (for scoping the fix batch)

1. **TS-01 (CONFIRMED, HIGH):** reset `included_ranges` after the injected parse
   vs. dedicated short-lived injection parser? In this batch?
2. **TS-03 (REFUTED):** no fix needed — add convention comments at
   tree_sitter_highlighter.c:48-49 / `byteCursorToCursor` to prevent future
   misreads (this catalog entry was itself a misread)?
3. **TS-05 (REFUTED):** close as-is, or apply the defensive char→byte
   conversion when building `TSInputEdit` (state_control.c:606-681) anyway to
   remove the latent wrongness (no observed impact)?
4. **TS-06 (PARTIAL):** apply the NULL guard + `length = 0` init anyway (latent
   crash on other builds)? Add a notify for missing/empty queries (currently
   silent)? Fix the broken `highlights-go.scm` asset in this batch?
5. **TS-07 (CONFIRMED):** do <256-color terminals matter for support? If yes:
   init `color_n` to default pair (minimal) or map to fixed palette (usable
   colors)? If no: document the limitation?
6. **TS-08 (CONFIRMED):** which options — recommend **dedupe-by-(r,g,b) (2) +
   bounds-check/degrade (4)**, optionally `can_change_color()` fallback (1)?
7. **TS-08 hover pairs:** keep the `color_pair + 1000` assumption SUSPECT, or
   bound-check against `COLOR_PAIRS` too (option 4 covers it)?
8. **TS-09 (CONFIRMED):** warn-and-skip vs. graceful theme-load failure?
9. **TS-21 (CONFIRMED):** implement valueless-`#set!` + `#offset!` semantics,
   or **drop** the dead tagged-template/hbs patterns from the bundled JS query
   (they advertise non-functional features)?
10. **Batch scope:** include the 12 LOWs? TS-13/14/15 re-verify or defer
    (recommendation above: defer all three)?

## Artifacts

- **Report (this file):** `analysis/fixlog/ANALYSIS-batchD-reverification.md`
  (UNTRACKED — never stage/commit).
- **Scripts + transcripts:** `/tmp/opencode/batchd/` (README.md has one-line run
  instructions; `transcripts_t01.txt`, `transcripts_t03.txt`,
  `transcripts_t05.txt`, `transcripts_t05_pty.txt`, `transcripts_t06.txt`,
  `transcripts_t07.txt`, `transcripts_t08.txt`, `transcripts_t09.txt`,
  `transcripts_t21.txt`, `transcripts_t21_pty.txt`, `transcripts_tgo.txt`).
- C probes: `t05_drift.c` (TS-05, decisive), `t21_query_steps.c` (TS-21,
  decisive), `tgo_query.c` (go side-finding). Build commands in README.
- Tampered asset copies: `/tmp/opencode/batchd/assets_t06/`, `assets_t09/`
  (repo assets untouched).
