# 04 — Static Security & Quality Audit: tree-sitter, intelligence, theme, shared, terminal/highlight

**Repo:** `/home/arno/dev/test/Alwide` · **Date:** 2026-12-06 · **Method:** static analysis only — no source file was modified, nothing was built or executed.
**Scope:** `src/advanced/tree-sitter/{tree_manager,tree_query,tree_sitter_highlighter}.c/.h`, `src/advanced/intelligence/{auto_pairs,comments,indentation,search}.c`, `src/advanced/{theme,shared}.c/.h`, `src/terminal/highlight.c`. Caller/context files (`src/core/`, `src/data-management/`, `src/terminal/`, `src/config/`, `src/utils/`, vendored `lib/tree-sitter/lib/src/`, `assets/queries/`, `assets/theme`, `assets/languages-features.json`) were read for trigger tracing; root causes located in `terminal/highlight.c` are reported under TS IDs as instructed. All line numbers were re-verified against the working tree at HEAD `5015f4c` (clean except two submodule pointers); three items from earlier working notes were corrected during re-verification and are reflected below.

This module implements tree-sitter syntax highlighting (parser/query/regex containers in `tree_manager`, predicate interpreter and injection extraction in `tree_query`, viewport query execution and capture→descriptor conversion in `tree_sitter_highlighter`), the theme loader (`theme.c`), the highlight-descriptor store (`terminal/highlight.c`), and the "intelligence" helpers (auto-pairs, comment toggling, search). Conventions verified throughout: file rows are 1-based, columns are 0-based character columns; `TSPoint.column` is **byte**-based (vendored `lexer.c:210` adds `lookahead_size` = decoded bytes per char); tree-sitter node end points are **exclusive**; `tphd_isCursorIn`/`whd_insertDescriptor` treat descriptor ranges as **inclusive** on both ends (`highlight.c:41-42`, `:231`). Debug builds use ASAN and active `assert()`; "release" behavior means `NDEBUG` builds where asserts compile out. IDs are stable identifiers assigned during investigation; sections are ordered by severity, so IDs are not monotonic.

---

## HIGH

### TS-01 — `ts_parser_set_included_ranges` poisons the shared per-language parser: every later file of an injected language is parsed inside a stale byte window

**Class:** memory-safety-adjacent correctness / cross-file state corruption · **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:66-71` (`executeInjectionHighlightQuery`), consumed by `src/advanced/tree-sitter/tree_manager.c:243-265` (`parseTree`) and `:209-232` (`onStateChangeTS`).

```c
TSRange injected_range;                                                   // tree_sitter_highlighter.c:66
injected_range.start_byte = ts_node_start_byte(injection->content_node);
injected_range.end_byte   = ts_node_end_byte(injection->content_node);
injected_range.start_point = ts_node_start_point(injection->content_node);
injected_range.end_point   = ts_node_end_point(injection->content_node);
ts_parser_set_included_ranges(injected_parser->parser, &injected_range, 1);   // :71
```

`injected_parser` is the **cached, shared** parser container for the injected language (`getParserForLanguage(&parsers, …)`, `:60` — the same container `parseTree` later uses for real files of that language, `tree_manager.c:248`). `:71` is the **only** `ts_parser_set_included_ranges` call in all of `src/` (grep-verified) and the ranges are **never reset**:

- `ts_lexer_set_input` (`lexer.c:388-392`) and `ts_lexer_reset` (`:396-400`) do not touch `included_ranges`; only `ts_lexer_new` (`:372-373`, `:381`) and `ts_lexer_set_included_ranges` (`:450-476`) do.
- `ts_parser_reset` (`parser.c:2072-2097`) ends every parse with `ts_lexer_reset(&self->lexer, length_zero())` (`:2084`) → `ts_lexer_goto({0})` → because `0 < start_byte`, the lexer snaps to the stale range start (`lexer.c:153-158`); past-range EOF state at `:182-192`.
- `ts_parser_parse` honors the ranges for the whole parse and stamps them into the resulting tree (`parser.c:2112`, `:2213-2218`).

**Trigger:** open an HTML file containing `<script>`/`<style>` (`assets/queries/highlights-html.scm:20-21` → javascript, `:24-25` → css), or a markdown file with a fenced code block (the `(language) @injection.language` capture, `highlights-markdown.scm:58-59`, plus `:61` html_block, `:63/:65` yaml/yml, `:67` markdown_inline), or a Lua file with `cdef(...)` (`highlights-lua.scm:227-234` → c). The injected language's parser (e.g. javascript) is left with `included_ranges = [a,b)` — the byte window of *that one file*. The next time any `.js` file is opened, `setFileHighlightDatas`/`parseTree` reuse the same poisoned parser: the lexer starts at the stale `start_byte` with the stale `start_point` extent, `internalReaderForTree` (`tree_manager.c:236-241`) reads the new file at the *old* file's row/column, and the resulting tree covers only the stale window — most of the new file is unhighlighted or garbage-parsed. Worse, if the stale window lies beyond the new file's end, the reader navigates past EOF: `readNu8CharAtPosition` walks lines with `assert(line_id.line != NULL)` (`file_structure.c:2414`) — abort in debug, NULL-line dereference in release. Any subsequent `ts_tree_edit` (`tree_manager.c:231`) with byte positions outside the truncated tree is undefined behavior (`tree.c:55-63` edits ranges/subtrees blindly), and predicate reads at stale node points feed DM-04 (see verdict section).

**Proof:** STATIC-PROVEN for the poisoning (single set site, no reset, lexer verified to retain and honor ranges across parses). Downstream consequences (truncated tree, garbage reads, UB edits) are SUSPECT — confirm with the ASAN debug build: open an HTML file with `<script>`, close it, open a small `.js` file, observe missing highlights / ASAN report.
**Impact:** after a single HTML/markdown/Lua file visit, every subsequent file of the injected language renders with missing or corrupted syntax highlighting; reader overruns and UB tree edits can crash or corrupt. HIGH.
**Fix:** call `ts_parser_set_included_ranges(parser, NULL, 0)` immediately after the injected parse (before `ts_tree_delete`), or give injections a dedicated short-lived `TSParser` instance per call.

---

### TS-02 — Stale `RegexMap*`/`ParserContainer*` across injection-triggered `parsers.list` realloc → use-after-free read+write

**Class:** heap use-after-free · **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:153` + `:88-89` (stale pointer capture), `src/advanced/tree-sitter/tree_manager.c:23-27` (realloc), consumed at `src/advanced/tree-sitter/tree_query.c:90-98` + `tree_manager.c:280-285`.

`TS_highlightCurrentFile` captures `parser = getParserForLanguage(&parsers, …)` (`tree_sitter_highlighter.c:133`) — a pointer **into the `parsers.list` array** (`tree_manager.c:45`, `:57`) — and passes `&parser->regex_map` into `executeHighlightQuery` (`:153`). Inside the match loop (`:101`), an injection match calls `executeInjectionHighlightQuery` (`:116-118`), which calls `getParserForLanguage` for the injected language (`:60`). If that language is not loaded yet, `loadNewParser` + `addParserToParserList` run:

```c
list->list = realloc(list->list, list->size * sizeof(ParserContainer));   // tree_manager.c:25
```

If `realloc` moves the block (typical for the 1→2, 2→4 growths of a ~160-byte `ParserContainer`), the old array — containing the `RegexMap` struct the caller is still holding — is freed. The loop then continues with the stale `regex_map`: the next match whose pattern carries a `#match?` predicate evaluates through `TSQueryCursorNextMatchWithPredicates` → `match()` → `getOrCreateRegex` (`tree_query.c:92-96`):

```c
bool exist = getRegexForRegexId(payload->regex_map, regex_id, regex);     // tree_query.c:92 — reads freed ->size/->items
if (exist == false) {
  addRegexPatternToRegexMap(payload->regex_map, …);                       // tree_query.c:94 — writes freed ->size, reallocs via freed ->items
```

`addRegexPatternToRegexMap` (`tree_manager.c:280-285`) does `regex_map->size++`, `realloc(regex_map->items, …)` (items pointer read from freed memory) and `regcomp(&regex_map->items[size-1].regex, …)` — UAF read **and** write. The nested call at `:88-89` (`&injected_parser->regex_map`) has the same problem one level deeper: a depth-2 injection that loads yet another language frees the map the nested loop is still using.

**Trigger (bundled assets):** open a **Lua** file containing `cdef("…")` in a session where the C parser is not loaded yet (`highlights-lua.scm:227-234` loads `c` mid-highlight → `realloc`). The Lua query itself uses `#match?` at `highlights-lua.scm:143` (`^[A-Z][A-Z_0-9]*$` — any ALL-CAPS identifier) and `#eq?`/`#any-of?` at `:132`/`:207`; the first Lua match *after* the injection match that evaluates the `#match?` predicate dereferences the freed map. Note which bundled injectors do **not** trigger this: `highlights-html.scm` and `highlights-markdown.scm` load new parsers but contain **no** `#match?`/`#eq?` predicates, so their (dangling) `regex_map` is never touched; the JavaScript injectors either target unimplemented languages (`regex`/`jsdoc` → `getParserForLanguage` returns NULL → early return at `:63-65`, no load) or are dead patterns (TS-21). The `theme_list` parameter is *not* a UAF: it is passed by value and its `groups` array is a separate allocation copied by value into the new array slot, so the stack copy stays valid.

**Proof:** STATIC-PROVEN stale-pointer capture-and-use (all links verified: pointer into array → realloc inside nested call → continued loop use with `#match?`). UAF *manifestation* is SUSPECT — glibc may extend in place; run under ASAN with the Lua trigger (any user-edited query combining an injection with `#match?` widens exposure to every language).
**Impact:** heap corruption / crash during rendering of Lua files with `cdef`; latent for any query set mixing injections and regex predicates. HIGH.
**Fix:** re-fetch the container (`getParserForLanguage`) after any call that can load a parser, or make `ParserList` a stable container (pointer array / linked list) so `ParserContainer` addresses never move.

---

## MEDIUM

### TS-03 — Highlight off-by-one: every token's first character is left unhighlighted and the character after the token gets its style

**Class:** correctness (rendering) · **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:45-51`, with inclusive-range semantics in `src/terminal/highlight.c:31-43` (`tphd_isCursorIn`, `:41-42`) and `:210-231` (`whd_insertDescriptor` loop `while (isPositionBeforeOrEqualPosition(current_pos, end_pos))`, `:231`). Same pattern in `src/advanced/lsp/lsp_highlighter.c:20-22` and `:36-38` (diagnostics + hover).

```c
TSPoint start_point = ts_node_start_point(node);          // :45
TSPoint end_point   = ts_node_end_point(node);            // :46  (EXCLUSIVE end)
Cursor begin_cursor = moveRight(byteCursorToCursor(tmp, start_point.row, start_point.column));  // :48  start+1
Cursor end_cursor   = byteCursorToCursor(tmp, end_point.row, end_point.column);                 // :49  exclusive end, kept inclusive
whd_insertDescriptor(highlight_descriptor, begin_cursor, end_cursor, color, attr, priority + 1, false, …);  // :50
```

A token spanning char columns `[S, E-1]` (tree-sitter end exclusive) therefore produces the descriptor `[S+1, E]` — inclusive on both ends. The renderer looks up descriptors per character with no compensation (`edw.c:157-169` via `whd_tphd_forCursorWithOffsetIndex`, `highlight.c:392-410`). Net effect on `foo bar` (two identifiers at cols 0-2 and 4-6): `f` renders default, `oo` colored, the space at col 3 colored as an identifier, `b` default, `ar` colored. The same `moveRight(begin)` pattern shifts LSP diagnostic underlines and hover ranges by one character (`lsp_highlighter.c:21`, `:37`).

**Trigger:** any file with syntax highlighting enabled — deterministic, every token, every frame.
**Proof:** STATIC-PROVEN (moveRight at `:48`; inclusive `tphd_isCursorIn` at `:41-42`; inclusive insert loop at `highlight.c:231`; uncompensated per-char lookup at `edw.c:157-158`).
**Impact:** visually broken highlighting on every line: first char of each token unstyled, one extra char after each token styled (whitespace/punctuation tinted). MEDIUM.
**Fix:** `begin = byteCursorToCursor(start_point)` (drop `moveRight`) and `end = moveLeft(byteCursorToCursor(end_point))`, or convert descriptors to half-open ranges consistently.

### TS-05 — Edit descriptors use CHAR columns where tree-sitter expects BYTE columns → tree point drift on non-ASCII lines

**Class:** correctness / UB-adjacent tree corruption (feeder for DM-04) · **Location:** `src/data-management/state_control.c:606-681` (`actionToChangeDescriptor`), applied at `src/advanced/tree-sitter/tree_manager.c:209-232` (`onStateChangeTS`).

```c
case INSERT:
  edit->start_byte = action.byte_start;                 // :614 — byte (correct)
  edit->start_point.row    = action.cur.row - 1;
  edit->start_point.column = action.cur.column;         // :616 — CHAR column (CursorDescriptor from cursor_to_desc)
  …
  edit->new_end_point.column = action.cur_end.column;   // :624 — CHAR column
case DELETE:
  countStringFrame(ch, action.byte_end - action.byte_start, &current_row, &current_column, NULL, 2);  // :642
  // countStringFrame increments *current_column once per CHARACTER (graphics_tools.c:29-33, UTF-8 aware)
  edit->old_end_point.column = current_column;          // :645 — CHAR column
```

`TSPoint.column` is byte-based: the lexer advances `extent.column += lookahead_size` (`lexer.c:200-213`, `:210`) where `lookahead_size` is the decoded byte count. `action.cur.column` comes from `cursor_to_desc` (`file_structure.c:2241-2246`, `line_id.absolute_column` = element/char count), and `countStringFrame` counts chars. On any line containing non-ASCII characters before the edit point, the edit's points are too small: `ts_tree_edit` (`tree.c:55-63`) adjusts the tree's point extents with the wrong values, so subsequent `ts_node_start_point`/`end_point` values drift from the real buffer layout. Consequences: (1) highlight misalignment on edited non-ASCII lines (descriptors computed from drifted points land on wrong chars); (2) incremental reparse (`tree_manager.c:260-262`, `old_tree`) makes reuse decisions on drifted extents; (3) predicate navigation `readNBytesAtPosition(tmp, start_point.row, start_point.column, …)` (`tree_query.c:281`, `:292`) walks `utf8_size`-stepped columns (`file_structure.c:2497-2515`) toward a drifted byte column → lands mid-character → DM-04 overflow precondition. The buffer itself stays authoritative (byte fields are correct), so there is no direct memory corruption from the edit itself. `DELETE_ONE` (`:653-674`) is safe: it only records single-byte chars (`state_control.c:193-202`), where char column == byte column.

**Trigger:** type anywhere on a line containing multi-byte characters (e.g. `# café — note`) after the non-ASCII chars; highlight the file; observe the tree/predicate misbehavior (drift magnitude grows with the number of multi-byte chars left of each edit).
**Proof:** STATIC-PROVEN (char-column producers verified at `state_control.c:616/:624/:642/:645` + `graphics_tools.c:33`; byte-column consumer verified at `lexer.c:210`). DM-04 linkage SUSPECT (needs runtime confirmation).
**Impact:** progressively corrupted syntax trees and highlights on edited non-ASCII lines; feeds DM-04. MEDIUM.
**Fix:** convert char→byte column when building `TSInputEdit` points (walk the line buffer accumulating `utf8_size`), in both `actionToChangeDescriptor` branches.

### TS-06 — `loadQueries` passes NULL source + uninitialized length to `ts_query_new` when a query file is missing → NULL-deref crash

**Class:** crash (NULL dereference) · **Location:** `src/advanced/tree-sitter/tree_manager.c:60-67`, with `src/utils/tools.c:211-238` (`loadFullFile`) and vendored `lib/tree-sitter/lib/src/query.c:2979-3014`.

```c
TSQuery* loadQueries(const ParserContainer* container, char path[PATH_MAX], …) {
  long length;                                                        // :62 — UNINITIALIZED
  char* source = loadFullFile(path, &length);                        // :63 — NULL on failure WITHOUT setting *length
  TSQuery* queries = ts_query_new(container->lang, source, length, …); // :64 — (NULL, stack garbage)
```

`loadFullFile` returns NULL on every failure path (`tools.c:216-218` fopen fail, `:220-223` non-regular/>64 MiB, `:227-230` malloc fail) and only writes `*length` at `:224` **after** those checks. `ts_query_new` validates only the language (`query.c:2986-2993`) and then parses the source string (`:3014` "Parse all of the S-expressions in the given string") → dereferences NULL (with garbage length) → segfault.

**Trigger:** `assets/queries/highlights-<lang>.scm` missing or unreadable while the theme loads fine (user edited/removed an asset, or `default_path` in config points at a tree with `theme/` but no `queries/`) → open any file of that language (or trigger an injection into it) → `loadNewParser` (`:174-185`) → crash. The graceful-failure path at `:179-185` (warn + return false) is never reached because the crash happens inside `ts_query_new`.
**Proof:** STATIC-PROVEN (all links verified).
**Impact:** hard crash on file open with a missing query asset. MEDIUM.
**Fix:** `if (source == NULL) return NULL;` before `ts_query_new` (and init `length = 0`).

### TS-07 — `color_n`/`color_hover_n` left as stack garbage on <256-color terminals → style leak via failed `wattr_set`

**Class:** correctness (uninitialized memory → rendering) · **Location:** `src/advanced/theme.c:9-32` (`getThemeFromFile` never sets them), `src/terminal/highlight.c:416-443` (`initColorsForTheme` only assigns under `COLORS >= 256`), consumed at `src/advanced/tree-sitter/tree_sitter_highlighter.c:32` → `edw.c:177`.

```c
HighlightTheme theme;                                                 // theme.c:21 — stack, color_n/color_hover_n uninitialized
scan_res = fscanf(f, " @%s ( %hd , %hd , %hd ) ( %hd , %hd , %hd ) \"%s\"",
                  theme.group, …, theme.attr);                       // :22-24 — fills colors+attr only
…
addToHiglightThemeList(list, theme);                                 // :26 — copies the garbage forward
```

```c
void initColorsForTheme(HighlightThemeList theme_list, …) {          // highlight.c:416
#if AL_HAS_EXTENDED_NCURSES_COLORS
  if (COLORS >= 256) { … groups[i].color_n = *color_pair; … }        // :418-431 — assigns only here
  else { (void)theme_list; … }                                       // :433-437 — garbage kept
```

`saveCaptureToHighlightDescriptor` copies `color = theme_list.groups[i].color_n` unconditionally (`tree_sitter_highlighter.c:32`) and the renderer calls `wattr_set(ftw, attr, color, 0)` (`edw.c:177`). With a garbage pair number, `wattr_set` fails and the character renders with the **previous** character's attributes (ncurses keeps the last-set pair on failure) — colors bleed across tokens.

**Trigger:** run with `TERM=linux` / any terminal reporting `COLORS < 256` (or a build without `AL_HAS_EXTENDED_NCURSES_COLORS`), open any source file → every highlighted token leaks the preceding char's style.
**Proof:** STATIC-PROVEN (fields never written on the <256 path; consumer verified).
**Impact:** unreadable highlighting on 8/16-color terminals. MEDIUM.
**Fix:** initialize `color_n = color_hover_n = DEFAULT_COLOR_PAIR` in `getThemeFromFile` (or `initHighlightThemeList`).

### TS-08 — `initColorsForTheme` ignores `can_change_color()`; color indices exhaust after ~8 languages

**Class:** correctness (terminal capability / resource exhaustion) · **Location:** `src/terminal/highlight.c:416-431`; contrast `src/terminal/term_handler.c:66-75` which *does* guard UI colors with `can_change_color()`; globals at `src/main.c:22-23` (`color_pair = 6`, `color_index = 20`); 14 groups in `assets/theme`; 22 languages in `assets/languages-features.json`.

```c
if (COLORS >= 256) {
  for (int i = 0; i < theme_list.size; i++) {
    init_extended_color((*color_index)++, …);                        // highlight.c:421 — no can_change_color() check, no bound check
    init_extended_pair(*color_pair, *color_index - 1, BG_COLOR_DEFAULT);
    …
    init_extended_color((*color_index)++, …);                        // :426 — hover color, second index
```

Two distinct failures: (1) on terminals advertising `COLORS >= 256` but where `can_change_color()` is false, every `init_color` fails and all theme pairs reference undefined colors → no syntax colors at all (the `term_handler.c:69` guard exists precisely for this case but is absent here); (2) each language theme consumes 2 × 14 = 28 color indices starting at 20: after 8 languages `color_index = 244`, the 9th needs 272 > 255 → `init_color` fails for every group of every subsequently opened language (degradation compounds with TS-07-style garbage pairs). The hover pairs (`*color_pair + 1000`, `:428`; `COLOR_HOVER_OFFSET 1000`, `constants.h:23`) additionally assume `COLOR_PAIRS > 1000 + 6 + 14·n` — on terminals with fewer pairs the hover styling of theme colors fails (SUSPECT, terminal-dependent).

**Trigger:** (1) `TERM` with 256 colors but no `oc` capability; (2) open 9+ distinct language files in one session (e.g. C, CSS, Dart, Go, HTML, INI, Java, JavaScript → 9th language uncolored).
**Proof:** STATIC-PROVEN (missing guard; index arithmetic verified against `main.c:23` and 14 theme groups).
**Impact:** loss of syntax coloring on affected terminals / after moderate multilingual use. MEDIUM.
**Fix:** guard with `can_change_color()` and fall back to the fixed palette; reuse/clip color indices (or reset per language); bound-check against `COLORS`/`COLOR_PAIRS`.

### TS-21 — Valueless `#set!` predicates reject the entire match (tagged-template injection dead); `#offset!` unsupported + per-frame stderr spam

**Class:** correctness (silent feature breakage) · **Location:** `src/advanced/tree-sitter/tree_query.c:162-178` (`#set!` handling), `:124-182` (`executeCurrentPredicate`), with `assets/queries/highlights-javascript.scm:208-216` and `:231-235`; vendored bare-symbol parsing at `query.c:2334-2347`.

The interpreter requires every `#set!` to carry a string value:

```c
if (strncmp(str.content, "set", str.length - 1) == 0) {              // tree_query.c:162
  …
  if (predicates_peekType(payload->stream) != TSQueryPredicateStepTypeString) { return false; }   // :168-170
  predicates_consumeString(…, &capture_name);                        // :171
  if (predicates_peekType(payload->stream) != TSQueryPredicateStepTypeString) { return false; }   // :172-174  ← valueless property dies here
  predicates_consumeString(…, &string_value);                        // :175
```

tree-sitter parses bare symbols like `injection.combined` as `String` steps (`query.c:2334-2347`), so `(#set! injection.combined)` yields steps `[set!, injection.combined, Done]`: the first `peekType` passes, the consume succeeds, the second `peekType` sees `Done` → **`return false`** → `arePredicatesMatching` (`:197-203`) rejects the whole match. Consequences:

1. `highlights-javascript.scm:208-216` — the tagged-template injection pattern (`html\`…\``, `css\`…\`` etc.) carries `#set! injection.combined` + `#set! injection.include-children` (`:215-216`) → **the pattern never matches**; JavaScript tagged-template injection is silently non-functional. (This is also why TS-02's bundled trigger is the Lua `cdef` injector, not JavaScript — corrected during re-verification.)
2. `highlights-javascript.scm:231-235` — the hbs/Glimmer pattern uses `#offset! @glimmer 0 1 0 -1` (`:235`); `executeCurrentPredicate` falls through every name check to `:180` → `fprintf(stderr, "Unsupported predicates : 'offset!'…")` and `return false` → pattern dead **plus one stderr line per match per render frame**.
3. Even for valueful `#set!`, `extractInjectionData` (`:232-240`) reads only `injection.language`; `injection.combined`/`injection.include-children` semantics (combined text, child traversal) are unimplemented — so had (1) worked, injections would still highlight only the bare `string_fragment` node.

Valueful injections (`#set! injection.language "html"` etc. in html/markdown/markdown_inline/lua) work correctly.

**Trigger:** open a `.js` file containing `` html`<b>${x}</b>` `` → no HTML highlighting inside the template (silent); a file containing `` hbs`<App/>` `` → stderr spam every frame.
**Proof:** STATIC-PROVEN (predicate-stream layout verified against the vendored parser; rejection path verified line-by-line).
**Impact:** bundled injection features silently dead; stderr I/O on every frame for affected files. MEDIUM.
**Fix:** treat valueless `#set! name` as a boolean property (consume the single string, store it, `return true`); either implement `#offset!` or drop the hbs pattern; implement combined/include-children via tree-cursor traversal if those injections are wanted.

---

## LOW

### TS-04 — Viewport point-range end stops *at* the last visible row; multi-byte-heavy last-row tokens can be filtered out

**Class:** correctness (rendering, narrow) · **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:142-148`; filtering at vendored `query.c:4585-4593` + `point.h:40-42`; rendered rows at `edw.c:280-286`.

```c
begin.row = screen_y - 1;                 // :143 — 0-based first visible row
begin.column = screen_x - 1;              // :144 — CHAR column used as a BYTE column
end.row = screen_y + height - 2;          // :146 — 0-based LAST visible row (not one past it)
end.column = screen_x + width;            // :147 — CHAR column as BYTE column (over-covers by ~3)
```

Rendered rows are `screen_y … screen_y+line_count-1` (1-based, `edw.c:286`, `line_count = getmaxy(ftw) = height`), i.e. 0-based `screen_y-1 … screen_y+height-2`. A node is excluded iff `end_node ≤ begin_point` or `start_node ≥ end_point` (`query.c:4585-4593`, lexicographic `point_gte`, `point.h:40-42`). Because `end.column = screen_x+width` over-covers the rightmost rendered column (`screen_x+column_count-3`, `edw.c:131/:136`), tokens starting **on** the last visible row are still included for pure-ASCII lines — the earlier "bottom row never highlighted" reading does not hold. The residual bug: `TSPoint.column` is byte-based (`lexer.c:210`) while `screen_x` is a char column, so on a last-visible-row line carrying ≥3 extra bytes from multi-byte characters left of a token, the token's start byte column reaches `screen_x+width` → `start ≥ end_point` → the node is filtered and those last-row tokens lose highlighting. `begin.column` has the same char/byte conflation (harmless over-coverage). Git history shows the author patched `begin.column` (`screen_x` → `screen_x - 1`) but left the row/column ends untouched.

**Trigger:** scroll so a line with emoji/accents sits on the bottom viewport row with a token near the right edge; the token renders unhighlighted.
**Proof:** STATIC-PROVEN (mechanism); impact narrow (SUSPECT for visibility).
**Impact:** occasional missing highlighting on the bottom row of non-ASCII-heavy lines. LOW.
**Fix:** `end.row = screen_y + height - 1` (true exclusive end) and convert `screen_x`-based columns to byte columns (or widen both ends generously).

### TS-09 — `getAttrForTheme` calls `exit(0)` on an unknown theme attribute character

**Class:** robustness · **Location:** `src/advanced/theme.c:48-86` (`:82-84`; truncation at `:51`).

```c
for (int i = 0; theme.attr[i] != '\0' && i < 10; i++) {   // :51 — attrs > 10 chars silently truncated
  switch (theme.attr[i]) { … 
    default:
      fprintf(stderr, "Attribute %c is not supported.\n", theme.attr[i]);
      exit(0);                                            // :84
```

**Trigger:** the theme file is user-editable (`loadNewParser` even tells users "You can edit path in config file", `tree_manager.c:169`); one typo'd attribute char (e.g. `"x"`) in `assets/theme` kills the editor instantly — `exit(0)` looks like a clean exit, so unsaved work in other buffers is lost without warning.
**Proof:** STATIC-PROVEN.
**Impact:** silent editor death from a one-character config typo. LOW.
**Fix:** warn and skip the unknown attribute (continue), or fail the theme load gracefully like the fopen path (`theme.c:13-16`).

### TS-10 — Unbounded `%s` in theme `fscanf` → stack overflow; malformed lines silently truncate the theme

**Class:** memory safety (stack buffer overflow) · **Location:** `src/advanced/theme.c:19-28` (`:22-24`), struct fields `char attr[10]; char group[256];` (`theme.h:15-16`).

`fscanf(f, " @%s … \"%s\"", theme.group, …, theme.attr)` has no field widths: a group token > 255 chars or an attr token > 9 chars overflows the stack struct. Additionally, any line that doesn't match the exact 8-field pattern makes `scan_res != 8` → the `while (scan_res == 8)` loop ends → **the rest of the theme is silently ignored** (no diagnostic).

**Trigger:** long or malformed token in a user-edited theme file.
**Proof:** STATIC-PROVEN.
**Impact:** stack corruption from a config file; silent partial theme loads. LOW.
**Fix:** `%255s` / `%9s`; report when `scan_res` is neither 8 nor EOF.

### TS-11 — `regcomp` return ignored → uninitialized `regex_t` → `regexec` UB; bundled `\d` patterns are non-POSIX

**Class:** UB / crash · **Location:** `src/advanced/tree-sitter/tree_manager.c:280-285` (`:284`), consumed at `src/advanced/tree-sitter/tree_query.c:294-295`.

```c
regex_map->items = realloc(regex_map->items, sizeof(RegexMapItem) * regex_map->size);   // :282
regex_map->items[regex_map->size - 1].regex_id = regex_id;
regcomp(&regex_map->items[regex_map->size - 1].regex, pattern, REG_EXTENDED);            // :284 — return value IGNORED
```

If `regcomp` fails, the `regex_t` stays uninitialized and `regexec(&regex, content, …)` (`tree_query.c:295`) runs on garbage → UB/crash. Bundled queries use `\d` inside bracket expressions (`highlights-c.scm:4`, `highlights-cpp.scm:4`, `highlights-java.scm:60`, `highlights-javascript.scm:59`: `"^[A-Z][A-Z\\d_]+$"` → regex `^[A-Z][A-Z\d_]+$`). POSIX ERE has no `\d`: glibc most likely accepts it inside a bracket (backslash not special → class becomes `[A-Z d _]`, i.e. **wrong semantics** — constants containing digits silently fail to match), while stricter libcs (e.g. musl) may reject → `regcomp` fails → the UB path above.

**Proof:** unchecked `regcomp` STATIC-PROVEN; libc acceptance of `\d` SUSPECT (verify by compiling the four patterns with `regcomp(REG_EXTENDED)` on glibc and musl).
**Impact:** wrong constant highlighting on glibc; potential crash on strict-libc builds. LOW.
**Fix:** check `regcomp`'s return; on failure skip the pattern (and warn); replace `\d` with `0-9` in bundled queries.

### TS-12 — VLAs sized by node content length → stack overflow on large nodes

**Class:** crash (stack overflow) · **Location:** `src/advanced/tree-sitter/tree_query.c:275-284` (`:277`) and `:286-298` (`:288`).

```c
uint32_t content_length = ts_node_end_byte(node) - ts_node_start_byte(node);
char content[content_length + 1];                        // :277 / :288 — VLA, unbounded
```

`#eq?`/`#any-of?`/`#match?` predicates run on captured nodes; a large string/number node (minified file, multi-MB literal) visible in the viewport allocates a multi-MB stack VLA per predicate evaluation. Injection recursion (TS-20) multiplies the stack depth. The viewport point-range limits *matches* to the screen but a single node can span the whole screen.

**Trigger:** open a file with a very large string literal inside a `#match?`/`#eq?`-pattern capture (e.g. a generated/minified asset).
**Proof:** STATIC-PROVEN (unbounded VLA); practical size SUSPECT (depends on file content).
**Impact:** stack overflow crash. LOW.
**Fix:** heap-allocate (or cap at a sane predicate length, e.g. 64 KiB, and skip longer nodes).

### TS-13 — No NULL-tree guards: `ts_tree_edit(NULL)` / `ts_tree_root_node(NULL)` after a failed parse

**Class:** crash (NULL dereference) · **Location:** `src/advanced/tree-sitter/tree_manager.c:209-232` (`:231`), `src/advanced/tree-sitter/tree_sitter_highlighter.c:150`; vendored `tree.c:38-39` (`&self->root` deref), `:55-56` (`self->included_range_count` deref).

`onStateChangeTS` checks only `data->is_active` (`:211`) before `ts_tree_edit(data->tree, &edit)` (`:231`); `TS_highlightCurrentFile` calls `ts_tree_root_node(highlight_data->tree)` (`:150`) with no NULL check. `ts_parser_parse` can return NULL (`parser.c:2105` missing language/read; `:2167` advance failure), and `parseTree` then stores NULL (`tree_manager.c:261`, old tree deleted at `:262`). `runPostProcessing` retries the parse every frame while `tree == NULL` (`editor_state.c:75-77`), but a keystroke arriving after a failed parse calls `ts_tree_edit(NULL)` → NULL deref; likewise a render after a failed parse derefs NULL.

**Trigger:** requires `ts_parser_parse` to fail (rare internal error) followed by an edit or repaint.
**Proof:** SUSPECT (failure mode not reachable via ordinary input; guards provably missing). Verify by fault-injecting a parse failure.
**Impact:** crash in an error path. LOW.
**Fix:** guard both sites (`if (data->tree == NULL) return;` / skip highlighting when `tree == NULL`).

### TS-14 — `actionToChangeDescriptor` returns an uninitialized descriptor for `ACTION_NONE`; `doReverseAction` bypasses the `ACTION_NONE` early-return

**Class:** UB (release) / assert (debug) · **Location:** `src/data-management/state_control.c:606-681` (`:607` uninitialized `edit_local`; `:677-679` default case), `:73-101` (`saveAction` early-return at `:77-79`), `:103-158` (`doReverseAction` calls `onEachStateChange` directly at `:118-120`, `:126-128`, `:136-138`, `:149-151`); consumer `tree_manager.c:209-232` (no `ACTION_NONE` check) → `tree.c:55-63`.

The `default:` case only asserts (`assert(action.action == ACTION_NONE)`, `:678`) — compiled out in release — and returns the uninitialized `edit_local`. `saveAction` filters `ACTION_NONE` (`:77-79`), but `doReverseAction` invokes the state-change callback **directly** with the freshly created reverse action; when that reverse action degenerates to `ACTION_NONE` (e.g. `createDeleteAction` finds an empty range at `:185-190`, or `createInsertAction` sees equal cursors at `:218-219` — reachable when `tryToReachAbsRow` clamps because the buffer shrank since the action was recorded), `onStateChangeTS` receives `ACTION_NONE` and feeds **garbage bytes/points** to `ts_tree_edit`.

**Trigger:** undo/redo an INSERT whose recorded range no longer exists (e.g. after the file was truncated/replaced underneath the history, or cursor-context mismatch). Debug builds abort on the assert; release builds run `ts_tree_edit` on stack garbage.
**Proof:** mechanism STATIC-PROVEN; the degenerate-reverse scenario SUSPECT (not reproduced). Verify by crafting a history entry whose `cur`/`cur_end` clamp to the same position, then Ctrl+Z under ASAN.
**Impact:** UB tree edit / crash on undo edge cases. LOW.
**Fix:** early-return in `onStateChangeTS` when `action.action == ACTION_NONE`; zero-init `edit_local`.

### TS-15 — Search: `getLineString` sizes the buffer from cached `byte_count` but writes per-char UTF-8 sizes; O(n²) scans; no multi-byte case folding

**Class:** memory safety (conditional heap overflow) / performance / correctness · **Location:** `src/advanced/intelligence/search.c:86-113` (`:90` cache sum, `:94` malloc, `:102-108` per-char writes), `:149`/`:275` (per-line `tryToReachAbsPosition` from a fixed base cursor), `:16-34` (`local_strcasestr`).

`getLineString` allocates `malloc(Σ line->byte_count + 1)` (`:90`, `:94`) but writes `Σ sizeChar_U8(ch) + 1` bytes (`:102-108`). If the hand-maintained `byte_count` caches under-count the real char bytes — the drift class proven in DM-10 (`deleteFilePart` root branch, files ≥202 lines) and shared with DM-04's precondition — the allocation is too small → heap overflow on the next search. Separately, `ilj_findNext`/`ilj_findPrev` call `tryToReachAbsPosition(fc->cursor, current_row, 0)` for **every** line from the original cursor (`:149`, `:275`; navigation cost `file_structure.c:2127-2142` is O(row distance)) → O(n²) for a full-file scan of an n-line file. `local_strcasestr` casts to `(unsigned char)` (no signed-char UB) but folds byte-wise, so case-insensitive search cannot match multi-byte letters (é vs É). The wrap-around logic (`:186-226` forward, `:319-365` backward) was re-verified **correct** in both directions, including the final partial-line pass.

**Trigger:** search (Ctrl+F / n/N) in a buffer whose `byte_count` caches drifted (after a DM-10 multi-line delete from line 1 on a ≥202-line file); or search a large file (quadratic stall).
**Proof:** STATIC-PROVEN (allocation/write mismatch; O(n²) call pattern); overflow SUSPECT pending DM-10 drift direction confirmation.
**Impact:** heap corruption in a drifted buffer; search stalls on large files; non-ASCII case-insensitive search fails. LOW.
**Fix:** size by the actual Σ `sizeChar_U8` (or add slack); keep the previous line's `LineNode*` instead of re-reaching from the base cursor; document ASCII-only case folding or fold properly.

### TS-16 — Comment toggle: `isspace` on signed `char` (UB ≥ 0x80); selection ending at column 0 over-comments the trailing line

**Class:** UB / correctness · **Location:** `src/advanced/intelligence/comments.c:71` and `:128` (`isspace(line->ch[i].t[0])`), row loop `:65-81` / `:89-152` (`end_row` inclusive at `:89`).

`line->ch[i].t[0]` is a `char` (signed on x86); bytes ≥ 0x80 (any UTF-8 lead/continuation byte) pass a negative value to `isspace` → UB (DM-15 class). And because the loop runs `r = start_row … end_row` unconditionally (`:89`), a multi-line selection that **ends at column 0 of line N** (the natural result of extending a selection down, or of `cursor_is_inside` conventions) comments/uncomments line N in its entirety even though no character of it is selected. (Purely empty trailing lines are correctly skipped by `!empty || start_row == end_row`, `:134`.) Cursor/selection column adjustments (`:105-121`, `:139-149`) were verified correct.

**Trigger:** select text ending exactly at the start of the next line, Ctrl+K (or the comment-toggle binding) → the next line gets fully commented. Files with non-ASCII bytes hit the `isspace` UB.
**Proof:** STATIC-PROVEN.
**Impact:** unexpected whole-line edits; theoretical UB on non-ASCII files. LOW.
**Fix:** cast to `(unsigned char)`; skip `end_row` when the selection end column is 0 (treat selection as half-open at the end).

### TS-17 — Auto-pairs: `char combined[9]` + unbounded `strcat` overflows with user-edited pair lengths

**Class:** memory safety (stack overflow, config-dependent) · **Location:** `src/advanced/intelligence/auto_pairs.c:37-39`, bounds at `src/config/language_feature.h:12` (`LF_PAIR_MAX_LENGTH 8`), `:48-49` (`char open[8]; char close[8];`).

```c
char combined[9] = {0};                 // :37
strcat(combined, pair->open);           // :38 — unbounded
strcat(combined, pair->close);          // :39 — unbounded
```

`len(open) + len(close) ≥ 9` overflows the 9-byte buffer (max legal config: 8+8 → 17 bytes written). The bundled `assets/languages-features.json` was verified to contain only single-char pairs across all 22 languages, so the shipped config is safe; overflow requires a user-edited config. The overtype (`:22-29`) and pair-delete (`:53-92`) logic were verified correct for single-char pairs.

**Trigger:** user configures a pair like `["(((", ")))"]`… (any total ≥ 9) and types the opener.
**Proof:** STATIC-PROVEN (bound arithmetic); safe-as-shipped verified.
**Impact:** stack overflow from a crafted config. LOW.
**Fix:** validate `strlen(open)+strlen(close) < sizeof(combined)` at config load, or use `snprintf` with rejection.

### TS-18 — `whd_insertDescriptor` reallocs to the exact size on every insert/merge + memmove → O(k²) per frame

**Class:** performance · **Location:** `src/terminal/highlight.c:252-261` (`:256-259`), `:279-288` (`:283-287`), memmoves at `:263-266`/`:292-295`; `TODO implement a cache system` at `:257`; `maximum_size_history` (`highlight.h:64`, written at `highlight.c:383-388`) is never read for pre-sizing, `last_resize` (`highlight.h:65`) is unused.

Every inserted descriptor sets `capacity = size` (exact fit) and reallocs; each insert/merge also `memmove`s the tail. Building the viewport's descriptor list is therefore O(k²) in the number of captures per frame, on top of per-capture `byteCursorToCursor` → `tryToReachAbsPosition` navigation from the predicate cursor (`tree_sitter_highlighter.c:48-49`).

**Trigger:** large files with dense highlighting (scrolling a big source file) — measurable frame-time growth with capture count.
**Proof:** STATIC-PROVEN (code pattern; the TODO acknowledges it).
**Impact:** rendering slowdown proportional to visible-token count squared. LOW.
**Fix:** grow capacity geometrically (e.g. double, seeded from `maximum_size_history`'s last-frame size).

### TS-19 — `strncpy` leaves `injection->lang_id` non-terminated when the `#set!` override is ≥ 99 chars

**Class:** memory safety (non-terminated string → OOB `strcmp`) · **Location:** `src/advanced/tree-sitter/tree_query.c:209-214` (`:213`), `:300-304` (`injection_init` zeroes only `lang_id[0]`, `:303`), `LANG_ID_LENGTH 100` (`constants.h:4`).

`strncpy(injection->lang_id, override_lang_id, LANG_ID_LENGTH - 1)` writes up to 99 bytes **without a NUL** if the override string is ≥ 99 chars; only `lang_id[0]` was zeroed, so bytes `[1..99]` are stale stack garbage → the later `strcmp(list->list[i].lang_id, language)` in `getParserForLanguage` (`tree_manager.c:44`) reads out of bounds. The capture path (`fillWithNodeContent` at `:225` → `tree_manager.c:313-319`) always NUL-terminates (`content[to_read] = '\0'`, `:318`), so only the `#set! injection.language` override path is affected. Bundled queries use short language names.

**Trigger:** user-edited query with `(#set! injection.language "<99+ chars>")`.
**Proof:** STATIC-PROVEN (strncpy semantics + partial init).
**Impact:** OOB read / wrong-language lookup from a crafted query. LOW.
**Fix:** `injection->lang_id[LANG_ID_LENGTH - 1] = '\0';` after the `strncpy` (or zero-init the whole array).

### TS-20 — No injection recursion depth cap; `uint16_t` priority overflows at depth ≥ 66

**Class:** crash (stack overflow, crafted input) / correctness · **Location:** `src/advanced/tree-sitter/tree_sitter_highlighter.c:14-15` (mutual recursion declaration), `:55-93` → `:88-89` (depth+1), `:95-120` → `:116-118`; priority at `:110`.

`executeHighlightQuery` ↔ `executeInjectionHighlightQuery` recurse without any depth limit; each level parses the injected region and runs queries on it (including the TS-12 VLAs). Bundled injection chains are bounded (markdown → html → javascript/css; lua → c; depth ≤ 2–3), but a crafted file (self-referential templates) or a user query with cyclic injections can recurse arbitrarily deep → stack overflow. Additionally `uint16_t priority = query_match.captures[index].index + injection_depth * 1000` (`:110`) wraps at depth ≥ 66 (66 000 > 65 535) → priority collisions → wrong attribute layering.

**Trigger:** deeply nested injection content (crafted file / malicious query).
**Proof:** STATIC-PROVEN (no cap anywhere in the call chain); bundled queries bounded (verified against `assets/queries/`).
**Impact:** crash on hostile content; highlight layering errors at extreme depth. LOW.
**Fix:** cap `injection_depth` (e.g. ≤ 8, skip deeper injections); clamp the priority computation.

---

## DM-04 cross-check verdict

**Question (from the audit brief):** DM-04 (`readNBytesCharAtCursor` can write up to 3 bytes past the requested length; tree-sitter callers allocate exactly `length + 1`) was left SUSPECT in `02_data_management.md` pending "a tree/buffer desync". Is such a desync reachable from the tree-sitter/intelligence side, and where exactly?

**Verdict: REACHABLE — upgrade SUSPECT → conditionally confirmed.** The desync is **not** the edit-timing race the DM report hypothesized ("stale node ranges after fast edits") — that theory is **REJECTED** — but it **is** reachable via a UTF-8 char-structure mismatch (fed by DM-06/DM-07), plus two tree-sitter-internal vectors (TS-05, TS-01).

**Exact tree-sitter call sites with exact-size buffers:**

| # | Site | Buffer | Predicate path | Bundled in |
|---|------|--------|----------------|------------|
| 1 | `tree_query.c:281` (`isStringEqualToNodeContent`, VLA at `:277`) | stack `content[content_length+1]` | `#eq?`/`#any-of?` | lua, cpp, c, javascript, make, query |
| 2 | `tree_query.c:292` (`isRegexMatchingToNodeContent`, VLA at `:288`) | stack `content[content_length+1]` | `#match?` family | query, python, go, make, lua, dart, javascript, cpp, bash, c, css, java |
| 3 | `tree_query.c:225` → `tree_manager.c:313-319` (`fillWithNodeContent`, `to_read = min(99, content_length)` at `:315`) | stack `InjectionDescriptor.lang_id[100]` (`tree_query.h:29`) | injection language capture | html, markdown, markdown_inline, lua, javascript |
| 4 | `tree_manager.c:299-311` (`getNodeContent`) via `injection_print` (`tree_query.c:313`) | heap `malloc(content_length+1)` (`:305`) | debug print only | — |

`internalReaderForTree` (`tree_manager.c:234-241`) uses `readNu8CharAtPosition` into `read_buffer[CHAR_CHUNK_SIZE_TSINPUT * 4]` = 2000 bytes for a 500-byte request → the 3-byte overshoot is benign there (confirmed).

**Why the edit-timing desync is REJECTED:** every buffer mutation synchronously records the action and invokes the callback: `saveAction` → `onEachStateChange` (`state_control.c:98-100`) → `globalOnStateChange` (`shared.c:5-12`) → `onStateChangeTS` → `ts_tree_edit` (`tree_manager.c:231`); `doReverseAction` does the same directly (`state_control.c:118-151`); `insertCharArrayAtCursorWithState`/`deleteSelectionWithState` route through `saveAction` with `globalOnStateChange` (`file_management.c:418-426`). The main loop is single-threaded (`main.c:73-114`) and `runPostProcessing` (`editor_state.c:74-80`) **reparses before `runGuiUpdate`** (`editor_render.c:10-22`) in the same iteration — so at highlight time the tree has already been edited synchronously and incrementally reparsed; there is no window in which a stale tree is queried. INSERT/DELETE/DELETE_ONE descriptors are correct for valid UTF-8 (the non-ASCII caveat is TS-05, a separate vector).

**Vector A (primary, fully user-reachable): invalid UTF-8 char-structure mismatch (DM-06/DM-07 feeders).** Clipboard paste is not UTF-8-validated (DM-06) and raw terminal/PTY bytes enter the buffer (DM-07 trigger: `printf '\xf7\xbf\xbf\xbf' > /dev/tty`). Tree-sitter decodes each invalid byte as a 1-byte `TS_DECODE_ERROR` (`lexer.c:126-135`: `lookahead_size = 1`), so node byte columns advance 1 byte per invalid byte; the editor stores the same bytes as phantom/mis-grouped `Char_U8` elements whose `utf8_size` (lead-byte derived) claims more. Node byte columns then fall **mid-element** in the buffer view. Call path: predicate match → `readNBytesAtPosition(tmp, start_point.row, start_point.column, content, content_length)` (`tree_query.c:281`/`:292`) → column walk `current_column_raw += utf8_size(ch[rel])` with **no bounds check on the inner loop** (`file_structure.c:2497-2515`) → either overshoot (`assert(current_column_raw == column_raw)` at `:2424`/`:2515` fires in debug; NULL-walk assert at `:2414`/`:2504`) or a mid-character landing in release → `readNBytesCharAtCursor` checks the bound per char (`:2468`) but emits up to 4 bytes per iteration (`:2475-2478`) → entering with `buff_length == length-1` on a 4-byte char writes `dest[length-1 .. length+2]` → **2-byte overflow of the `length+1` VLA** (stack smash in release, ASAN abort in debug).

Concrete trigger: paste Latin-1/malformed bytes (e.g. clipboard `\xf7\xbf\xbf\xbf`, or `\xed\xa0\x80`) into a **Python** or **JavaScript** file, keep a matching token in the viewport (`highlights-python.scm:6` `#match? @constructor "^[A-Z]"`; `highlights-javascript.scm:52`), let the highlighter run → ASAN debug build aborts inside `readNBytesCharAtCursor`; release build silently corrupts the stack. This is the recommended Phase-3 dynamic proof.

**Vector B: TS-05 char/byte column drift.** After editing a non-ASCII line, tree points drift (TS-05); predicate navigation toward a drifted byte column lands mid-character → same overflow. (SUSPECT — drift magnitude dependent.)

**Vector C: TS-01 truncated tree.** A parser poisoned with a stale byte window yields node points from the previous file; `readNBytesAtPosition` at those row/column values walks past the current line chain (`file_structure.c:2414`/`:2504` asserts) or mislands → mid-character reads → overflow. (SUSPECT.)

**Conclusion for the ledger:** DM-04 should be recorded as **REACHABLE (conditional)** rather than SUSPECT: the overshoot is statically proven given a desync, desync vector A is statically proven reachable from user input (paste invalid UTF-8 into any file whose language query uses `#eq?`/`#any-of?`/`#match?` — 12 of 22 bundled queries qualify), and the ASAN debug build converts it into a deterministic abort. The DM report's hypothesized "fast edits" desync should be struck.

---

## Summary table

| ID | Severity | Class | One-line | Proof |
|----|----------|-------|----------|-------|
| TS-01 | HIGH | Memory-safety-adjacent correctness | Injection sets `included_ranges` on the shared parser and never resets it → later files of that language parse inside a stale byte window | STATIC-PROVEN (poisoning); downstream SUSPECT |
| TS-02 | HIGH | Heap use-after-free | `&parser->regex_map` held across injection-triggered `parsers.list` realloc → UAF read+write on next `#match?` (Lua `cdef` trigger) | STATIC-PROVEN (stale-pointer pattern); manifestation SUSPECT (ASAN) |
| TS-03 | MEDIUM | Correctness (rendering) | `moveRight(begin)` + inclusive end → first char of every token unhighlighted, char after token highlighted (tree-sitter **and** LSP highlighters) | STATIC-PROVEN |
| TS-05 | MEDIUM | Correctness / UB-adjacent | Edit descriptors use char columns where `TSPoint.column` is bytes → tree point drift on non-ASCII lines; feeds DM-04 | STATIC-PROVEN; DM-04 linkage SUSPECT |
| TS-06 | MEDIUM | Crash | Missing query file → `loadFullFile` NULL + uninitialized length → `ts_query_new(lang, NULL, garbage)` NULL-deref | STATIC-PROVEN |
| TS-07 | MEDIUM | Correctness (uninitialized memory) | `color_n`/`color_hover_n` never set on <256-color terminals → garbage pair → style leak via failed `wattr_set` | STATIC-PROVEN |
| TS-08 | MEDIUM | Correctness (terminal capability) | `initColorsForTheme` skips `can_change_color()`; color indices exhaust after ~8 languages (20+28·8=244→272>255) | STATIC-PROVEN |
| TS-21 | MEDIUM | Correctness (feature breakage) | Valueless `#set!` rejects the whole match → JS tagged-template injection dead; `#offset!` dead + per-frame stderr | STATIC-PROVEN |
| TS-04 | LOW | Correctness (rendering, narrow) | Viewport end-row stops at the last visible row; byte/char column conflation drops last-row tokens on multi-byte-heavy lines (ASCII masked by over-wide `end.column`) | STATIC-PROVEN (mechanism) |
| TS-09 | LOW | Robustness | `exit(0)` on unknown theme attribute char — user-editable theme typo kills the editor silently | STATIC-PROVEN |
| TS-10 | LOW | Memory safety | Unbounded `%s` in theme `fscanf` → stack overflow; malformed line silently truncates theme | STATIC-PROVEN |
| TS-11 | LOW | UB / crash | `regcomp` return ignored → uninitialized `regex_t` → `regexec` UB; bundled `\d` patterns non-POSIX | STATIC-PROVEN (unchecked); libc behavior SUSPECT |
| TS-12 | LOW | Crash | VLA sized by node byte length (`tree_query.c:277/:288`) → stack overflow on large nodes | STATIC-PROVEN |
| TS-13 | LOW | Crash | No NULL-tree guards: `ts_tree_edit(NULL)` / `ts_tree_root_node(NULL)` after a failed parse | SUSPECT (guards missing: proven) |
| TS-14 | LOW | UB | `actionToChangeDescriptor` default case returns uninitialized descriptor; `doReverseAction` bypasses the `ACTION_NONE` early-return | Mechanism STATIC-PROVEN; trigger SUSPECT |
| TS-15 | LOW | Memory safety (conditional) / perf | `getLineString` mallocs Σ cached `byte_count` but writes Σ `sizeChar_U8` → heap overflow if caches under-count (DM-10 class); O(n²) scans; no multi-byte case folding | STATIC-PROVEN (mismatch); overflow SUSPECT |
| TS-16 | LOW | UB / correctness | `isspace` on signed `char` (UB ≥ 0x80); selection ending at column 0 over-comments the trailing line | STATIC-PROVEN |
| TS-17 | LOW | Memory safety (config-dependent) | `combined[9]` + unbounded `strcat` of pair open/close → stack overflow if user config has ≥9-char pairs (bundled config all single-char) | STATIC-PROVEN |
| TS-18 | LOW | Performance | `whd_insertDescriptor` reallocs to exact size + memmove per insert → O(k²)/frame; history arrays unused for pre-sizing | STATIC-PROVEN |
| TS-19 | LOW | Memory safety | `strncpy` leaves `lang_id` non-terminated for ≥99-char `#set! injection.language` overrides → OOB `strcmp` | STATIC-PROVEN |
| TS-20 | LOW | Crash / correctness | No injection recursion depth cap; `uint16_t` priority wraps at depth ≥ 66 | STATIC-PROVEN |

**DM-04 verdict:** REACHABLE (upgrade SUSPECT → conditionally confirmed); edit-timing desync theory REJECTED; primary vector = invalid UTF-8 (DM-06/DM-07) into any `#eq?`/`#match?`-predicate language file (call sites `tree_query.c:281`, `:292`, `:225`→`tree_manager.c:317`); secondary vectors TS-05, TS-01.

---

## Appendix A — investigated and cleared (no finding)

1. **`ts_tree_delete` / `ts_language_delete` on static grammars:** `ts_language_delete` is a no-op for non-wasm languages (`language.c:13-17`); `ts_tree_delete` handles NULL (`tree.c:28`). No double-free of the static `TSLanguage` objects when trees are destroyed.
2. **File close:** `destroyFileContainer` frees the tree (`file_management.c:29`) via the NULL-safe `ts_tree_delete`; no leak/double-free of `TS_Data.tree`.
3. **Language switch:** `language_popup.c:71-74` deletes the tree and NULLs it, then `setFileHighlightDatas` (`:82` → `tree_manager.c:199-206`) resets `lang_id`/`tree`/`is_active` — no tree/language mismatch window.
4. **Missing `default_path` config:** `resolvePath(NULL)` yields `""` (`tools.c:162-165`) → theme load fails → `loadNewParser` returns false with a warning (`tree_manager.c:166-171`); graceful.
5. **`notifyUser(NULL, …)`:** falls back to `active_context` (`logger.c:52-56`); no NULL deref.
6. **Byte-offset consistency for valid UTF-8:** tree-sitter consumes the raw byte stream returned by `internalReaderForTree`; node byte offsets equal buffer byte offsets (only *char grouping* can diverge — that is the DM-04/TS-05/TS-16 territory, not a tree-sitter defect).
7. **`whd_tphd_forCursorWithOffsetIndex` offset runaway:** bounded by `size` at both the entry check and the loop condition (`highlight.c:396-403`); returns NULL when the cursor is past the last descriptor. Safe.
8. **Search wrap logic:** `ilj_findNext` (`search.c:186-226`) and `ilj_findPrev` (`:319-365`) wrap-around plus final partial-line passes re-verified correct in both directions (including the "last match ≥ start_col" backward-wrap choice, which matches backward wrap order).
9. **`getCharAtCursor` at column 0:** returns `'\n'` (`file_structure.c:2144-2149`); auto-pair delete and comment helpers rely on this correctly.
10. **DM-03 popup double-record vs. tree edits:** the second `saveAction` in `tb_handleKey` passes `onEachStateChange = NULL` (quoted in `02_data_management.md:87`), so `ts_tree_edit` is applied once — the double-record bug corrupts history only, not the tree.
11. **`byteCursorToCursor` usage in the highlighter:** navigates by `byte_count`/`utf8_size` (`file_management.c:428-453`), matching `TSPoint.column`'s byte semantics — correct for valid UTF-8.
12. **Empty/inverted nodes:** `whd_insertDescriptor` with `begin > end` exits its loop immediately (`highlight.c:231`) — no insertion, no crash.
13. **`#set! injection.language` valueful path:** steps `[set!, name, value, Done]` parse and store correctly (`tree_query.c:162-178`), `extractInjectionData` reads only that key (`:232-240`) — the working injections (html/markdown/lua) are sound.

## Appendix B — out-of-scope notes (flagged for other reports; not scored here)

1. **`lsp_highlighter.c:25`:** `NCURSES_PAIRS_T color = COLOR_RED;` uses the *color constant* (1) as a *pair number*; pair 1 is `DEFAULT_COLOR_PAIR` (`constants.h:24`) → diagnostics render white/default, not red. (LSP/terminal scope.)
2. **`lsp_highlighter.c:21/:37`:** same `moveRight(begin)` off-by-one as TS-03 for diagnostic underlines and hover ranges. (Covered under TS-03 for the shared root cause; LSP report owns the module.)
3. **`editor_input.c:713-717`:** `fc`/`io_file` pointers captured before `waitForLspResponse(ctx, 200)`; the wait dispatches packets → `applyEdit` → `openNewFile` can `realloc` `ctx->files` → `saveFileContainer(fc)` at `:717` may use a stale `FileContainer*`. (LSP/core scope; consistent with report 03's findings.)
4. **`edw.c:129-131` vs `:223` / `term_handler.c:251`:** content printing starts at absolute char column `screen_x`, while cursor visibility (`edw.c:223`, `>= screen_x - 1`) and click mapping (`term_handler.c:251`, `screen_x - 1`) treat `screen_x - 1` as the left edge — a potential one-column mismatch in the viewport origin. (Terminal report 05 scope.)
5. **`edw.c:204`:** `wattr_set(context->ftw, A_NORMAL, 0, NULL)` uses pair 0 (default pair) — harmless.
6. **Missing intelligence features (not bugs):** no built-in auto-indent on Enter (`editor_input.c:746-755` — only LSP `askOnTypeFormatting` at `:754` may indent) and `handleTabInsertion` (`:471-481`) inserts `tab_size` spaces without honoring column tab-stop alignment.