# 02 — Static Security & Quality Audit: `src/data-management/`

**Repo:** `/home/arno/dev/test/Alwide` · **Date:** 2026-12-06 · **Method:** static analysis only — no source file was modified, nothing was built or executed.
**Scope:** `file_structure.c/.h`, `file_management.c/.h`, `state_control.c/.h`, `encoding/utf8.c`, `encoding/utf16.c`, `utf_8_extractor.c`. Caller/context files under `src/core/`, `src/terminal/`, `src/io-management/`, `src/advanced/`, `src/utils/` were read for trigger tracing; findings are reported against scope files (root causes located in out-of-scope files are flagged as such).

This module implements the editor's in-memory buffer (a doubly-linked chain of `FileNode`s, each holding up to `MAX_ELEMENT_NODE = 200` lines in a heap-allocated `LineNode` slot array `lines[]`, where each slot heads a chain of `LineNode` segments owning a `Char_U8` array), the undo history (doubly-linked `History` list of `Action` values), the UTF-8 codec layer, and the on-disk persistence of undo history (`state_control`). Conventions verified throughout: rows are 1-based (`file_id.absolute_row >= 1`, `relative_row` in `[0, element_number]`), columns are 0-based; `FileNode.lines[]` slots are always `fixed = true`, middle chain segments are always `fixed = false` (verified: load-time `append_char`, `insertLineNodeBefore/After`, `concatNeighbordsLinesC` all create `fixed = false`). The live mutation paths that were checked (insert/delete/split/merge) do maintain `byte_count`/`lines_byte_count` caches correctly; the defects below are edge cases, latent/dead-code landmines, validation gaps, and two cross-restart logic bugs. IDs are stable identifiers assigned during investigation; sections are ordered by severity, so IDs are not monotonic in this document (see Appendix A.1 for one retracted candidate). Debug builds use ASAN and active `assert()`; "release" behavior below means `NDEBUG` builds where asserts compile out and NULL dereferences become segfaults.

---

## CRITICAL

### DM-01 — Ctrl+W silently destroys edited buffers (no save prompt, no confirmation)

**Class:** data loss · **Location:** `src/data-management/file_management.c:74-93` (`closeFile`), trigger in caller `src/core/editor_input.c:703-706`.

```c
void closeFile(FileContainer** files, int* file_count, int* current_file, bool* refresh_local_vars) {
  if (*file_count == 1) // Always need to keep one file.
  {
    return;
  }
  // Clear current file
  destroyFileContainer(*files + *current_file);   // :80
  ...
```

`destroyFileContainer` (`file_management.c:21-31`) calls `destroyFullFile(container->root)` and `destroyEndOfHistory(...)` — the buffer and its entire undo history are freed unconditionally. It only preserves the cursor position (`setlastFilePosition`, :23-24), never the content. Neither `closeFile` nor its caller checks `isFileEdited`:

```c
case K_SPECIAL(K_MOD_CTRL, 'w'):                                    // editor_input.c:703
  closeFile(&ctx->files, &ctx->file_count, &ctx->current_file_index, &ctx->refresh_local_vars);
```

**Trigger:** open two or more files, type unsaved changes into one of them, press Ctrl+W → buffer + history freed instantly, no prompt, no save, no state save. Contrast: the quit popup *does* gate on `isFileEdited` for its "Save and quit" path (`src/terminal/windows/popups/quit_popup.c:53`), and Ctrl+Q explicitly offers "Quit without saving" — Ctrl+W has no such ceremony. The `*file_count == 1` guard only spares the sole remaining buffer.

**Proof:** STATIC-PROVEN (all links verified: no `isFileEdited` check anywhere on the Ctrl+W path).
**Impact:** silent, unrecoverable loss of unsaved work with a single keystroke. CRITICAL.
**Fix:** in `closeFile` (or the caller), check `isFileEdited(*files + *current_file)`; prompt to save/discard (reuse the quit-popup pattern) or refuse to close.

---

## HIGH

### DM-02 — Undo history survives restarts and auto-restores when file mtime matches; Ctrl+Z on a fresh open deletes saved content

> **RECLASSIFIED (Rev. 2, 2026-12-07): WORKS-AS-INTENDED — not a bug.** Persistent undo across restarts is an advertised feature (README: "even undo/redo history are fully preserved"), deliberately mtime-guarded (`state_control.c:375`), and internally consistent: `file_management.c:125` syncs `saved_state_id` to the restored frame, a cross-session Ctrl+Z flips `isFileEdited` (quit popup warns), the state file is only written after a successful save, and Ctrl+Y redo recovers. The original repro's disk "loss" required forcing Ctrl+S after Ctrl+Z (undo-then-save = standard editor semantics, cf. Vim undofile). Design note only: surprising vs session-scoped-undo editors; second-granularity mtime guard. See `analysis/02_bugs.md` §5 row 21. The analysis below is retained for the record.

**Class:** logic / data loss · **Location:** `src/data-management/state_control.c:333-462` (`loadCurrentStateControl`, mtime gate at :375-378), restore call in scope at `src/data-management/file_management.c:124-125` (`setupFileContainer`).

```c
if (loaded_sec != (long)attr.st_mtime) {   // state_control.c:375
  fclose(f);
  return;
}
...
saveAction(current_state, action, NULL, NULL, NULL);   // :446 — rebuilds the full history chain
if (isCurrentState == 'y') {
  state_to_return = *current_state;                   // :447-449 — frame restored to the last-saved position
}
```

The state file (written by `saveCurrentStateControl`, `state_control.c:273-331`, called from Ctrl+S at `src/core/editor_input.c:726` and from the quit popup at `quit_popup.c:56`) records the file's `st_mtime` as its first line and the whole history chain with a marker for the current frame. On reopen, `setupFileContainer` calls `loadCurrentStateControl` unconditionally; if the file on disk still has the recorded mtime, the *entire* undo history is restored with the frame at the last action — including INSERT actions whose effects are already present in the freshly loaded buffer.

**Trigger:**
1. Open a file, type `hello`, Ctrl+S (`editor_input.c:708-729`: `saveFileContainer` writes the file; `saveCurrentStateControl` at :726 writes the state file with the new mtime).
2. Quit (Ctrl+Q popup, either option; or Ctrl+W on that buffer).
3. Reopen the file → `setupFileContainer` → `loadCurrentStateControl` restores the history; mtime matches because nothing touched the file since the save.
4. Press Ctrl+Z (`editor_input.c:644-652` → `undo`, `state_control.c:25-45`): `doReverseAction` case INSERT (:140-152) calls `deleteSelection(&tmp, &tmp_end)` — unconditionally — deleting `hello` from the fresh buffer.
5. Ctrl+S → the file on disk is now empty.

**Proof:** STATIC-PROVEN (every link verified; `undo` applies the action without consulting whether it was already applied at load time).
**Impact:** user-visible "undo does something wrong" immediately after opening, escalating to full data loss on the next save. Any edit→save→restart→Ctrl+Z sequence is affected. HIGH.
**Fix:** do not restore the history frame on open (start every session at the root), or only restore it when the buffer is rehydrated in the same session; alternatively clear restored actions' replay eligibility.

### DM-03 — Popup Ctrl+V records the paste twice; one Ctrl+Z deletes the pasted range twice

**Class:** logic / data loss · **Location:** `src/data-management/file_management.c:815-829` (`tb_handleKey`, Ctrl+V branch) together with `file_management.c:418-426` (`insertCharArrayAtCursorWithState`); coalescing recursion in `src/data-management/state_control.c:40-42`.

```c
case K_SPECIAL(K_MOD_CTRL, 'v'):                                        // file_management.c:815
  deleteSelectionWithState(&tb->history_frame, &tb->cursor, &tb->select_cursor, state_change);
  tmp_desc = cursor_to_desc(tb->cursor);
  {
    char paste_buf[4096];
    int len = getClipboardText(paste_buf, sizeof(paste_buf));
    if (len > 0) {
      tb->cursor = insertCharArrayAtCursorWithState(&tb->history_frame, tb->cursor, paste_buf, state_change,
                                                    &tb->feature->tabulation);          // :822
      saveAction(&tb->history_frame, createInsertAction(tb->cursor, tmp_desc), NULL, &tb->cursor,
                 (void*)state_change);                                                  // :824-825
    }
  }
```

`insertCharArrayAtCursorWithState` already records the insertion itself:

```c
CursorDescriptor tmp_desc = cursor_to_desc(cursor);                        // file_management.c:420
cursor = insertCharArrayAtCursor(cursor, chs, tab);
saveAction(history_p, createInsertAction(cursor, tmp_desc), globalOnStateChange, &cursor,
           payload_state_change);                                          // :422-423
```

Both `saveAction` calls therefore append an *identical* INSERT action covering `[tmp_desc → cursor_after_paste]` (same row/column descriptors, same `timeInMilliseconds()` value). Undo coalescing then collapses them into a single Ctrl+Z:

```c
*history_p = history->prev;                                                // state_control.c:38
if (diff2Time(history->action.time, history->prev->action.time) < TIME_CONSIDER_UNIQUE_UNDO) {
  return undo(history_p, cursor, onEachStateChange, payload, tab);        // :40-42 — recurses
}
```

Since both actions were created in the same keypress, `diff2Time == 0 < 300 ms`, so the recursive undo applies *both* reversals: the first deletes the pasted range, the second deletes the same range again — which now covers the original text that followed the paste point.

**Trigger:** search popup (`src/terminal/windows/popups/search_popup.c:150`) or rename/file-action popup (`few_action_popup.c:509`) call `tb_handleKey(&state->query_buffer, key, NULL)`. With a working clipboard: type `def`, press Home, Ctrl+V with clipboard `XY` → buffer `XYdef`, history `[INSERT 0→2, INSERT 0→2]`. One Ctrl+Z → first reversal deletes `XY` (`def`), recursive second reversal deletes `def`'s first two chars → buffer `f`. In the rename popup this feeds a wrong name into a filesystem operation. (The main editor's Ctrl+V, `editor_input.c:688-695`, uses `loadFromClipBoard` + a single `saveAction` and is *not* affected; bracketed paste at :214 likewise.)

**Proof:** STATIC-PROVEN for the code path (double record is deterministic whenever `getClipboardText` returns `len > 0`); the trigger additionally requires a functioning clipboard backend.
**Impact:** buffer corruption on undo in popups; undo becomes untrustworthy exactly where it matters (rename targets, search queries). HIGH.
**Fix:** delete the second `saveAction` at `file_management.c:824-825` — `insertCharArrayAtCursorWithState` already records the action.

---

## MEDIUM

### DM-04 — `readNBytesCharAtCursor` can write up to 3 bytes past the requested length; tree-sitter callers allocate exactly `length + 1`

**Class:** memory safety (stack/heap overflow) · **Location:** `src/data-management/file_structure.c:2437-2487` (`readNBytesCharAtCursor`; per-char bound check at :2468, multi-byte write at :2475-2478), reached via `readNBytesAtPosition` (:2489-2518, dispatch at :2518).

```c
while (buff_length < length) {                                                     // :2441
  ...
  while (cursor.line_id.relative_column < cursor.line_id.line->element_number && buff_length < length) {  // :2468
    if (ASCII) { dest[buff_length] = temp_char; buff_length++; }                   // 1 byte
    else {
      for (int i = 0; i < utf8_size(...); i++) {                                   // up to 4 bytes
        dest[buff_length] = cursor.line_id.line->ch[...].t[i];                     // :2476
        buff_length++;                                                             // :2477
      }
    }
```

The bound is checked *per character*, but each iteration can emit up to 4 bytes: entering the inner loop with `buff_length == length - 1` and a 4-byte character writes `dest[length-1 .. length+2]` — 3 bytes beyond a buffer sized `length`, 2 bytes beyond the `length + 1` buffers used by callers.

**Callers (exact-size buffers):**
- `src/advanced/tree-sitter/tree_query.c:275-284` (`isStringEqualToNodeContent`): `char content[content_length + 1];` (VLA, :277) then `readNBytesAtPosition(tmp, start_point.row, start_point.column, content, content_length);` (:281). Same pattern in `isRegexMatchingToNodeContent` (:286-298). Stack overflow.
- `src/advanced/tree-sitter/tree_manager.c:299-320`: `char* content = malloc(content_length + 1);` (:305) → `fillWithNodeContent(..., content, content_length + 1)` (:309) → `to_read = min(length - 1, content_length) == content_length` (:315) → `readNBytesAtPosition(..., content, to_read)` (:317). Heap overflow.

**Trigger precondition:** the overflow needs the char boundary to fall at `length - k` (1 ≤ k ≤ 3), i.e. the tree-sitter node's byte range must end *mid-character* relative to the actual buffer — a tree/buffer desync (stale node ranges after fast edits, point/byte mapping drift; WTF-8/NUL garbage from DM-07 is one way to induce it). Under a consistent tree, node ranges end at char boundaries and the totals match exactly.

**Proof:** SUSPECT. The overshoot is statically proven for a desynced tree; reaching a desync state was not proven. To verify: instrument `readNBytesCharAtCursor` to log `max(buff_length) - length`, then exercise hover/goto-definition and `#eq?`/regex query predicates (`isStringEqualToNodeContent`) on buffers with multibyte characters after edits that precede tree updates; or run the ASAN debug build under the same sequence. Note: `readNu8CharAtCursor` (:2348-2398) carries the identical per-char pattern (:2379-2394) but its only caller (`tree_manager.c:239`, `internalReaderForTree`) uses a 4×-sized buffer (`read_buffer[CHAR_CHUNK_SIZE_TSINPUT * 4]`, :234), so it is benign today.
**Impact:** 2–3-byte stack/heap overflow (VLA smash / heap metadata corruption) when triggered; ASAN-detectable. MEDIUM.
**Fix:** stop the inner loop when `buff_length + utf8_size(...) > length` (emit nothing or clamp), or have callers allocate `length + 4`.

### DM-05 — Restored undo history accepts unvalidated row/column descriptors; first Ctrl+Z crashes or corrupts

**Class:** crash (assert/NULL-deref) / data corruption via malformed persistence · **Location:** `src/data-management/state_control.c:398-449` (`loadCurrentStateControl` descriptor parsing) consumed at `state_control.c:112-113, 131-132, 141-144` (`doReverseAction`) → `src/data-management/file_structure.c:402-423` (`moduloLineIdentifierR`).

The loader scans `row`/`column`/`byte_start` with `%d` and never validates them against the buffer (the payload length *is* guarded — `str_len` capped at 16 MiB at :406, scan counts checked, corruption cleanly discarded at :456-461 — but the descriptors are not):

```c
case DELETE:
  if (fscanf(f, "%d%c%d%c%d%c", &action.cur.row, &scan_separtor, &action.cur.column, ...  // :400
```

`tryToReachAbsRow` (`file_structure.c:1559-1599`) clamps rows into the file, but `moduloLineIdentifierR` trusts the column:

```c
while (column < 0 || (column == 0 && line->prev != NULL)) {
  assert(line->prev != NULL); // Index out of range                          // :406
  ...
while (column > line->element_number) {
  column -= line->element_number;
  assert(line->next != NULL); // Index out of range                          // :413
  line = line->next;                                                         // :414 — NULL in release
}
```

**Trigger:** (1) edit + Ctrl+S to create `~/.local/state/alwide/state_control/<hash>`; (2) tamper the file (keep the first mtime line intact) setting some action's `column` to e.g. `999999`, or negative; (3) reopen the file — history restored because the mtime matches; (4) Ctrl+Z → `doReverseAction` → `moduloLineIdentifierR(line, 999999)` walks off the end of the line chain: `assert(line->next != NULL)` aborts in debug/ASAN builds; in release `line` becomes NULL and the loop condition dereferences it (segfault). Negative columns hit :406 identically. Columns that are *in range* but point at the wrong line silently misapply the edit (corruption). Aggravating factor: the state file authenticates only by filename hash + mtime — it stores no path or content hash, so a hash collision plus matching mtime (`touch -r`) applies one file's history to another.

**Proof:** STATIC-PROVEN for the crash path (tamper required; no runtime validation exists anywhere between `fscanf` and `moduloLineIdentifierR`).
**Impact:** local crash of the editor on open+undo, or silent buffer corruption, from a tampered/corrupted state file; also a collision-amplification vector. MEDIUM.
**Fix:** at load time, validate each descriptor against the live buffer bounds (row ≤ last row, column within the line's byte/char extent) and drop the whole history on any invalid descriptor; store the absolute path (or a content hash) in the state file and verify it on load.

### DM-06 — Unvalidated UTF-8 readers: malformed clipboard bytes enter the buffer as phantom multibyte characters

**Class:** input validation / data integrity · **Location:** `src/data-management/utf_8_extractor.c:19-36` (`readChar_U8FromFile`), `:38-53` (`readChar_U8FromFileWithFirst`), `:55-70` (`readChar_U8FromFileWithFirstUsingFd`); live trigger via `src/utils/clipboard_manager.c:313-314`.

These three readers consume `utf8_size()` worth of bytes without ever checking that the continuation bytes are actually `0x80-0xBF`:

```c
Char_U8 readChar_U8FromFileWithFirstUsingFd(int fd, char c) {   // :55
  Char_U8 ch;
  ch.t[0] = c;
  int size = utf8_size(ch);
  for (char i = 1; i < size; i++) {
    if (read(fd, ch.t + i, 1) != 1) { break; }                  // :61 — no 0x80-0xBF validation
  }
  ...
```

Contrast `readChar_U8FromUntrustedArray` (:99-147), which validates continuation bytes (:131-141) and substitutes `?` for stray/invalid bytes (:112-115, :122-129, :133-134). The fd variant is live: `clipboard_manager.c:313` uses it to decode external-clipboard bytes (`xclip`/`xsel` output) and :314 inserts the result. The two `FILE*` variants currently have **no callers** (latent), and file loading is safe — `io_manager.c:164` uses the validating `readChar_U8FromUntrustedArray`.

**Trigger:** Ctrl+V (main editor `editor_input.c:688-695` → `loadFromClipBoard`, or popup path) with a clipboard containing invalid UTF-8 — e.g. Latin-1 `café` exported as `caf\xe9`, or a lone continuation byte `0x80`. The reader swallows following bytes as "continuations": `0xC3` + `0x61` becomes one 2-byte "character" with a garbage codepoint (`utf8_to_unicode` → 0x71-ish), inflating `byte_count` caches, misplacing every downstream column, and breaking the save/load round-trip (on reload, `readChar_U8FromUntrustedArray` maps the invalid bytes to `?`).

**Proof:** STATIC-PROVEN code path (no validation exists; trigger requires a clipboard with malformed UTF-8, which external tools produce routinely for non-UTF-8 locales).
**Impact:** silent buffer corruption, wrong LSP/tree-sitter columns, broken round-trip; pairs with DM-17 (misclassified lead bytes) and can feed DM-04's desync precondition. MEDIUM.
**Fix:** route all three readers through `readChar_U8FromUntrustedArray` (it already implements the correct policy), or delete the unused `FILE*` variants and make the fd variant validate continuation bytes.

### DM-07 — `unicode_to_utf8` returns a NUL character for codepoints > 0x10FFFF and encodes surrogates; `manualUtf8Decode` has no upper bound

**Class:** data integrity / UTF-8 correctness · **Location:** `src/data-management/encoding/utf8.c:3-25` (`unicode_to_utf8`), `src/data-management/encoding/utf8.c:47-58` (see DM-17); trigger decoder in caller `src/core/editor_input.c:307-340` (`manualUtf8Decode`), insertion at `editor_input.c:433-458` (`handleCharInsertion`) and `file_management.c:864-874` (`tb_handleKey` printable branch).

```c
Char_U8 unicode_to_utf8(Unicode c) {
  Char_U8 ch = {{0, 0, 0, 0}};
  if (c <= 0x7F) { ... }
  else if (c <= 0x7FF) { ... }
  else if (c <= 0xFFFF) { ... }          // :13 — includes surrogates 0xD800-0xDFFF
  else if (c <= 0x10FFFF) { ... }        // :18
  return ch;                             // :24 — c > 0x10FFFF falls through: all-zero Char_U8 == NUL
}
```

The input-side decoder accepts 4-byte sequences up to `0x1FFFFF` with no ceiling: `(first & 0xF8) == 0xF0` matches leads `0xF0-0xF7` (`editor_input.c:320-323`), so the byte sequence `F7 BF BF BF` decodes to `0x1FFFFF`. `handleCharInsertion` filters only `< 32`/`127` (:441), calls `unicode_to_utf8(codepoint)` (:452) → all-zero `Char_U8` → `insertCharInLineC` inserts a literal NUL byte into the buffer (:455). Surrogate leads (`ED A0 80`) likewise pass `manualUtf8Decode` and are encoded as WTF-8 by the `c <= 0xFFFF` branch.

**Trigger:** any terminal/PTY feeding raw bytes `F7 BF BF BF` (or `ED A0 80`) at the editor — trivially injectable (`printf '\xf7\xbf\xbf\xbf' > /dev/tty`, scripted PTY, or a hostile ssh session). The NUL then: truncates `strlen`-based tooling (a delete-action dump containing it can record as `ACTION_NONE`, making the deletion unundoable — `createDeleteAction`, `state_control.c:183-190`), is written to disk on save, and is *skipped* on load (`io_manager.c:136`/`:157-160` treat it as a skipped control char) → buffer/file divergence; tree-sitter and LSP byte accounting desync (a DM-04 feeder). Surrogate/WTF-8 chars round-trip through `readChar_U8FromUntrustedArray` (it validates continuation bytes but not surrogates/overlongs) into `mbtowc`/`wcwidth` (`utf_8_extractor.c:191-196`) and tree-sitter, which expect valid UTF-8.

**Proof:** STATIC-PROVEN for the defect chain (decoder ceiling, missing default branch, insertion without validation all verified). End-to-end reproduction requires injecting the crafted bytes into the PTY — see trigger.
**Impact:** buffer/file corruption with embedded NULs, unundoable edits, downstream parser desync. MEDIUM.
**Fix:** in `unicode_to_utf8`, reject `c > 0x10FFFF` and `0xD800 ≤ c ≤ 0xDFFF` (return `?` or an error); optionally also ceiling `manualUtf8Decode` at `0x10FFFF` and rejecting surrogate/overlong forms.

### DM-10 — `deleteFilePart` root branch zeroes `element_number` *before* the destroy loop: leak + stale cache + abnormal empty root node (reachable)

**Class:** resource leak / cache drift (+ suspect follow-on NULL-deref) · **Location:** `src/data-management/file_structure.c:1628-1639` (root branch of `deleteFilePart`, :1602-1679); live caller `bulkDelete` at `file_structure.c:2116-2117`.

```c
else {
  // If the node is fixed.
  // assert(false);
  file_id.file->element_number = 0;                 // :1631 — zeroed FIRST
  file_id.file->byte_count = 0;
  file_id.file->current_max_element_number = 0;
  for (int i = 0; i < file_id.file->element_number; i++) {   // :1634 — condition re-read: 0 iterations
    destroyFullLine(file_id.file->lines + i);
  }
  free(file_id.file->lines);                       // :1637 — frees the slot array, not the contents
  file_id.file->lines = NULL;
}
```

Because `element_number` is zeroed at :1631 before the loop at :1634 re-reads it, `destroyFullLine` never runs: every `LineNode` chain's `ch` arrays and non-fixed segment nodes leak. `lines_byte_count[]` is left stale (contrast `initEmptyFileNode`, :822-834, which zeroes all 200 entries). `checkByteCountIntegrity` (:1500-1541) bounds its sums by `element_number`, so the drift passes the render-time assert (`src/core/editor_render.c:28`) silently.

**Reachability (correcting an earlier note that called this unreachable):** `bulkDelete`'s multi-line branch calls `deleteFilePart(tryToReachAbsRow(cursor.file_id, cursor.file_id.absolute_row), select_row - cursor_row - 1)` (:2116-2117). A cursor at row 1, column 0 normalizes to `(root FileNode, relative_row 0, prev == NULL)`; `MAX_ELEMENT_NODE = 200` (`file_structure.h:29`), so for a file with ≥ 202 lines, selecting from (1,0) down to row ≥ 202 and pressing Delete/Ctrl+X gives `length ≥ 200 == element_number` → the root branch executes. (`tryToReachAbsRow` with row ≥ 1 *can* return `relative_row == 0` — exactly at a node boundary — which is the case here.)

**Trigger:** open a ≥ 202-line file; place the cursor at line 1 col 0; extend the selection to line 202+ (Shift+Down ×201, mouse shift-click, etc.); Delete or Ctrl+X.
**Proof:** STATIC-PROVEN for the leak, the stale `lines_byte_count`, and the resulting persistent empty root node (`lines == NULL`, `element_number == 0`, stale count table). SUSPECT for follow-on crashes: row references that land on the empty root (`moduloFileIdentifierR`, :1173-1193, keeps `relative_row == 0` at a `prev == NULL` node) reach `getLineForFileIdentifier` (:1377-1384), whose `relative_row == 0` branch dereferences `file->prev->lines` — NULL here (the hazard is even acknowledged by the commented-out assert at :1380). Verify with an ASAN build: perform the trigger, then Ctrl+Home / arrow navigation / further typing.
**Impact:** per-occurrence leak (~200 lines of char arrays + segment nodes), silent byte-cache drift, and an out-of-invariant empty root node with plausible NULL-deref on subsequent row-1 operations. MEDIUM (raised from LOW: earlier "unreachable" assessment was wrong — `bulkDelete` reaches it on ordinary large-file edits).
**Fix:** destroy the lines *before* zeroing `element_number` (iterate `lines` with the saved count, then zero it), and zero `lines_byte_count[]` (reuse `initEmptyFileNode` semantics minus the prev/next reset).

---

## LOW

### DM-08 — `getCursorForIndex` returns 0-based rows/columns, violating the 1-based cursor convention (dead code)

**Class:** logic (latent) · **Location:** `src/data-management/file_structure.c:2283-2346` (`getCursorForIndex`; `abs_row = 0` at :2285, results at :2337-2343).

```c
cursor_at_index.file_id.absolute_row = abs_row;      // :2337 — starts at 0, never +1
cursor_at_index.file_id.relative_row = i;            // :2339 — 0-based
cursor_at_index.line_id.relative_column = j;         // :2343
```

Everywhere else rows are 1-based (`getLineForFileIdentifier` expects `relative_row >= 1`; `tryToReachAbsRow` clamps to ≥ 1). A cursor from this function would index `lines + relative_row - 1` one slot too low, and row 0 is out of convention entirely.

**Trigger:** none today — the only caller is `readNu8CharAtIndex` (:2431-2434), which itself has no callers (declaration only, `file_structure.h:413`). Dead + incorrect.
**Proof:** STATIC-PROVEN (convention violation verified against `getLineForFileIdentifier` :1377-1384 and `tryToReachAbsRow` :1559-1599; deadness verified by repo-wide grep).
**Impact:** none until wired up; then off-by-one cursor placement / OOB slot access. LOW.
**Fix:** make it 1-based (`abs_row = 1`, `relative_row = i + 1`) or delete the function and its declaration.

### DM-09 — `deleteLineAtCursor` single-line branch frees line content without updating byte caches (dead code)

**Class:** cache drift (latent) · **Location:** `src/data-management/file_management.c:285-294` (`deleteLineAtCursor`).

```c
Cursor deleteLineAtCursor(Cursor cursor) {
  if (cursor.file_id.absolute_row != 1 || hasElementAfterFile(cursor.file_id)) {
    cursor = removeLineInFileC(cursor);
  }
  else {
    destroyFullLine(cursor.line_id.line);            // :290 — frees ch arrays / non-fixed segments
    cursor.line_id = moduloLineIdentifierR(getLineForFileIdentifier(cursor.file_id), 0);
  }
  return cursor;
}
```

`destroyFullLine` (`file_structure.c:759-778`) frees content but never touches `FileNode.lines_byte_count[]` or `byte_count` (the fixed slot is reset in place, so the :291 re-derivation is not a UAF). The caches then over-count the destroyed line's bytes.

**Trigger:** none today — no callers exist (`file_management.h:108` declaration only; the non-building `test_file.c` uses the separate `deleteCharAtCursor`). If ever used on a single-line file: drift → wrong LSP byte indices, and `checkByteCountIntegrity`'s `file_total`/`table_sum` checks (:1521-1535) would fail → render assert at `editor_render.c:28`.
**Proof:** STATIC-PROVEN (cache-unawareness of `destroyFullLine` verified; deadness verified by grep).
**Impact:** latent cache corruption if the function is ever wired up. LOW.
**Fix:** recompute `lines_byte_count[0]`/`byte_count` after destruction (or delete the function).

### DM-11 — `insertNewLineInLineC` fixed-next branch re-initializes the wrong node (double-ownership landmine, dead code)

**Class:** memory safety (latent) · **Location:** `src/data-management/file_structure.c:1884-1890`, inside the `relative_column == element_number` branch (:1849-1891).

```c
if (line_id.line->next->fixed == false) {
  free(line_id.line->next);                          // :1881 — normal case: free the stolen node
  line_id.line->next = NULL;
}
else {
  initEmptyLineNode(line_id.line);                   // :1888 — WRONG NODE: resets the LEFT node
  line_id.line->fixed = true;                        // :1889
}
```

Earlier in the branch, `newLine` has *stolen* `line_id.line->next`'s `ch`/`element_number`/`byte_count` (:1855-1859). If that node were `fixed` (uncannable), the correct cleanup would reset `line_id.line->next` (the node whose content was taken). Instead :1888 resets `line_id.line` — erasing the pre-cursor content that should stay on the upper line — while the fixed next node keeps a pointer to the stolen `ch` array: double ownership, eventual double-free, and content loss. Compare the `relative_column == 0` branch (:1815-1847), where resetting `line_id.line` *is* correct because that node's own content was stolen (:1821-1825) and the assert at :1837 proves it must be fixed there.

**Trigger:** none today — a middle chain segment is never `fixed` (verified: `append_char` load path, `insertLineNodeBefore/After`, `concatNeighbordsLinesC` all create `fixed = false`; only `FileNode.lines[]` slots and freshly inserted line heads are fixed, and an end-of-segment cursor always sees a non-fixed `next`). Dead code.
**Proof:** STATIC-PROVEN (wrong-node init verified by data-flow; unreachability verified by `fixed`-assignment audit).
**Impact:** if the invariant ever changes (e.g. a fixed mid-chain segment is introduced), double-free + content erasure on Enter at a segment boundary. LOW.
**Fix:** `initEmptyLineNode(line_id.line->next)` (and clear/adjust links accordingly), or `assert(false)` + documented unreachability.

### DM-12 — `saveCurrentStateControl` ignores `stat()` failure and persists an uninitialized `st_mtime`

**Class:** error handling / logic · **Location:** `src/data-management/state_control.c:298-300`.

```c
struct stat attr;
stat(fileName, &attr);                    // :299 — return value unchecked
fprintf(f, "%ld\n", (long)attr.st_mtime); // :300 — uninitialized on failure
```

If `stat` fails (file deleted/unreadable between save decision and write), a garbage `st_mtime` is persisted as the state file's mtime guard. On a later open, `loadCurrentStateControl` compares against the real `st_mtime` (:363-378): garbage usually won't match (history silently dropped — benign), but it can match by chance, or the file may not exist at all (then `stat` fails in the loader too and it bails). The reverse case matters more: a *successful* save whose `stat` raced a concurrent write can persist a stale mtime, weakening the persistent-undo restore gate (DM-05; note DM-02 itself was reclassified as intended behavior in Rev. 2).

**Trigger:** Ctrl+S on a file that is being deleted/replaced concurrently (rare), or any `stat` failure (EBADF/EACCES/ENOENT race).
**Proof:** STATIC-PROVEN (unchecked return; uninitialized use on the failure path).
**Impact:** weak/corrupt mtime guard in the state file; weakens the persistent-undo restore gate (see DM-05; DM-02 reclassified as intended behavior, Rev. 2). LOW.
**Fix:** check `stat`'s return; on failure skip the save (return false) — the caller (`editor_input.c:726-728`) already handles failure.

### DM-13 — Unchecked allocations across the module (OOM → NULL-deref / UB instead of graceful failure)

**Class:** crash (memory exhaustion) · **Locations** (all verified unchecked):
- `file_management.c:58` — `*files = realloc(*files, *file_count * sizeof(FileContainer));` (`openNewFile`): on NULL, :61 `setupFileContainer(file_path, *files + *file_count - 1)` does NULL arithmetic → crash. Note: realloc also moves the array, invalidating every outstanding `FileContainer*` (known design smell; `setupLocalVars`-style re-fetching mitigates it in the main loop).
- `file_management.c:91` — `closeFile`'s shrinking `realloc`, unchecked.
- `file_management.c:108` — `container->history_root = malloc(sizeof(History));` (`setupFileContainer`): NULL → :109 `history_frame = history_root` → NULL-deref at :125/`undo`.
- `file_management.c:165` — `*files = malloc(sizeof(FileContainer) * max(1, *file_count));` (`setupOpenedFiles`): NULL → :170 `setupFileContainer(file_names[i], *files + i)` crash.
- `state_control.c:85-87` — `history->next = malloc(sizeof(History));` guarded only by `assert(history->next != NULL)`; release build derefs NULL at :88 (`history->next->state_id = ...`). Ordering nit: :82 `assert(history->next == NULL)` derefs `history` before the explicit `assert(history != NULL)` at :84 (in practice `destroyEndOfHistory` at :81 checks it internally at :250).
- `state_control.c:524` / `:531` — `mergeDeleteActions`' `malloc`/`realloc` unchecked: NULL `malloc` → NULL write at :525; failed `realloc` → `memmove(NULL + 1, ...)` at :532.

**Trigger:** allocation failure under memory pressure (large buffers, many open files).
**Proof:** STATIC-PROVEN (each site inspected; no NULL handling).
**Impact:** crash/UB instead of clean failure under OOM. LOW (requires OOM).
**Fix:** check every allocation; on failure, abort the operation with an error return (the module already has `bool`-returning save paths to model after).

### DM-14 — `selectLine` clamps to the *previous* line's end on the last line, selecting the wrong range

**Class:** logic / UX · **Location:** `src/data-management/file_management.c:553-565` (`selectLine`); live caller `src/core/editor_input.c:811-815` (Ctrl+D).

```c
void selectLine(Cursor* cursor, Cursor* select_cursor) {
  Cursor tmp = cursorOf(cursor->file_id, moduloLineIdentifierR(getLineForFileIdentifier(cursor->file_id), 0));
  select_cursor->file_id = tryToReachAbsRow(cursor->file_id, cursor_row(*cursor) + 1);
  if (cursor_row(*select_cursor) == cursor_row(*cursor)) {   // :556 — no next line (current is last)
    tmp = moveLeft(tmp);                                     // :557 — jumps to END of PREVIOUS line
    select_cursor->line_id = getLastLineNode(getLineForFileIdentifier(cursor->file_id));
  }
  ...
  *cursor = tmp;
}
```

Normal case: selection = [start of line R, start of line R+1) = line R + its newline — correct. Clamped case (last line, R > 1): `moveLeft` at a line start walks to the previous line's last column (`moveLeft`, :222-237, via `sizeLineNode`), so the selection becomes [end of line R-1, end of line R] — it includes the newline separator and starts at the wrong anchor. Ctrl+D on the last line of a multi-line file therefore deletes the line *plus* the preceding newline boundary in a way that differs from the same operation on any other line (on line 1 of a 1-line file it happens to be correct, since `moveLeft` stays put).

**Trigger:** open a file with ≥ 2 lines; Ctrl+Home; navigate to the last line; Ctrl+D.
**Proof:** STATIC-PROVEN (clamp branch + `moveLeft` semantics verified).
**Impact:** wrong selection/deletion range on the last line; inconsistent Ctrl+D behavior. LOW.
**Fix:** in the clamp branch keep `tmp` at the line start (or select [line begin, line end]) instead of `moveLeft(tmp)`.

### DM-15 — `iscntrl(c)` called with a signed `char` for bytes ≥ 0x80 (UB per C standard)

**Class:** undefined behavior · **Location:** `src/data-management/file_management.c:373` (`insertCharArrayAtCursor`).

```c
while ((c = chs[index++]) != '\0') {
  ...
  if (iscntrl(c)) {          // :373 — c is `char` (signed on this platform)
```

`iscntrl` requires its argument to be representable as `unsigned char` or `EOF`; passing a negative value is UB (glibc's table-based implementation tolerates it in practice, but it is non-conforming and can misbehave under other libcs/hardening). Every non-ASCII insert through `insertCharArrayAtCursor` (paste, undo of non-ASCII deletions, `doReverseAction` DELETE case at `state_control.c:133`) feeds bytes ≥ 0x80 here. Note the codebase already does it correctly elsewhere: `io_manager.c:136` uses `iscntrl((unsigned char)c)`.

**Trigger:** paste/undo any non-ASCII text (e.g. `é`, CJK) — bytes ≥ 0x80 reach :373 on every such operation.
**Proof:** STATIC-PROVEN (signedness + missing cast verified; correct pattern exists in-repo for contrast).
**Impact:** UB in practice benign on glibc; portability/hardening defect. LOW.
**Fix:** `iscntrl((unsigned char)c)`.

### DM-16 — `fetchSavedCursorPosition`: unchecked `fscanf` + `assert(loaded_row >= 1)` crashes on corrupted `.file_history` (root cause out of scope; in-scope caller trusts it)

**Class:** crash · **Location (root cause, out of scope):** `src/io-management/viewport_history.c:50` (unchecked `fscanf`) and `:82-98` (`fetchSavedCursorPosition`, asserts at :89-90). **In-scope caller:** `src/data-management/file_management.c:122` (`setupFileContainer` uses the result without validation).

```c
fscanf(f, " %d %d %d %d", row, column, screen_x, screen_y);   // viewport_history.c:50 — return unchecked
...
getLastFilePosition(file.path_abs, &loaded_row, &loaded_column, screen_x, screen_y);
// if assert don't pass file_history is corrupted.
assert(loaded_row >= 1);                                       // :89 — aborts on corrupted history
assert(loaded_column >= 0);                                    // :90
```

A truncated/corrupted `~/.config/alwide/.file_history` entry leaves `loaded_row`/`loaded_column`/`screen_*` uninitialized (stack garbage). Debug builds abort on the assert when opening *any* file with such an entry; release builds feed garbage columns into `moduloLineIdentifierR` (:94) — the same unvalidated-column crash primitive as DM-05 — and garbage `screen_x/y` into the viewport. `setupFileContainer` (in scope) calls this at :122 and trusts the outcome.

**Trigger:** corrupt/truncate one `.file_history` entry (crash during a previous write, disk full, manual edit); open the corresponding file.
**Proof:** STATIC-PROVEN (unchecked `fscanf` + assert verified; caller trust verified). Root-cause file is out of scope — reported here because the in-scope `setupFileContainer` path consumes the unchecked result.
**Impact:** editor aborts on open (debug) or crash/misposition (release) for affected files. LOW (requires corrupted history file).
**Fix:** check `fscanf`'s return count in `getLastFilePosition` and fall back to (1, 0); clamp loaded values to file bounds in `fetchSavedCursorPosition` instead of asserting.

### DM-17 — `utf8_size`/`utf8_to_unicode` misclassify stray continuation bytes and overlong leads (defensive layer)

**Class:** UTF-8 correctness (defensive) · **Location:** `src/data-management/encoding/utf8.c:47-58` (`utf8_size`), `:27-45` (`utf8_to_unicode`, single-byte branch :32-34).

```c
int utf8_size(Char_U8 ch) {
  if ((ch.t[0] >> 7 & 0b1) == 0) { return 1; }
  if ((ch.t[0] >> 5 & 0b1) == 0) { return 2; }   // :51-52 — 0x80-0xBF (stray continuation) and
                                                  //          0xC0/0xC1 (overlong) classified as size 2
  ...
```

`utf8_size` classifies by lead-byte prefix only: stray continuation bytes (`0x80-0xBF`) are reported as 2-byte starts, and overlong leads `0xC0/0xC1` as 2-byte; `utf8_to_unicode` returns `t[0]` (≥ 0x80) as a "codepoint" for any size-1 result and computes garbage for the misclassified forms. If such bytes ever enter the buffer (today only via the DM-06 clipboard path — file loading is validated), every consumer of `utf8_size` inflates byte caches by the phantom byte, `countStringFrame`/LSP columns go wrong, and rendering misbehaves.

**Trigger:** only reachable through DM-06 (invalid clipboard bytes) or future unvalidated input paths; no live path today injects `0x80-0xBF`/`0xC0-0xC1` leads.
**Proof:** STATIC-PROVEN (classification logic verified; `readChar_U8FromUntrustedArray` :99-147 shows the intended strict policy).
**Impact:** cache/column corruption contingent on DM-06; otherwise latent. LOW.
**Fix:** validate like `readChar_U8FromUntrustedArray` (reject stray continuations/overlongs at the entry points), or make `utf8_size` return an error/-1 for invalid leads and handle it at call sites.

---

## Appendix A — Investigated and cleared (no bug found)

**A.1 — `mergeDeleteActions` stale `byte_end` (retracted candidate; occupied the DM-12 slot in earlier working notes).** The suspicion was that `mergeDeleteActions` (`state_control.c:521-540`) updates `byte_start` (:539) but not `byte_end`, persisting a stale value. Re-derivation shows this is incorrect: `canMergeDeletes` (:487-499) requires `current->cur.column - 1 == next->cur.column`, i.e. `current` is the *rightmost* action of the contiguous run; the merged range is `[next.byte_start, current.byte_end)`, so `current->byte_end` already *is* the correct right edge (verified for `DELETE_ONE`+`DELETE_ONE` and `DELETE`+`DELETE_ONE`, including chained multi-merges and multibyte cases). Moreover `saveCurrentStateControl` does not persist `byte_end` for DELETE/DELETE_ONE at all (:309, :314 write only `byte_start`), and historical actions' byte values are never consumed (`doReverseAction` recreates actions with fresh values; `actionToChangeDescriptor` sees only new actions). The proposed "fix" (`byte_end = byte_start + strlen(ch)`) is an identity. Remaining genuine nits at the same site (unchecked `malloc`/`realloc`, leftover `unique_ch` after `DELETE_ONE`→`DELETE` promotion — verified unconsumed) are folded into DM-13 / noted here. The missing `current->unique_ch == '\n'` guard was also examined: merging a newline-delete with an adjacent char-delete still undoes correctly because `insertCharArrayAtCursor` re-inserts the `\n` (`file_management.c:374-378`).

**A.2 — `insertCharInLine` ignores the slide-right return value** (`file_structure.c:435-501`): benign — the right-slide only moves characters at/after the insertion point, and node-insertion precedes the slide when all neighbors are full; no content is lost.

**A.3 — `bulkDelete` cursor-line-pointer UAF** (`file_structure.c:2081-2124`): `deleteLinePart` never frees the cursor's start segment (the head slot is `fixed` → cleared in place; boundary cursors sit on the preceding segment with `relative == element_number`); no dangling `cursor.line_id.line`.

**A.4 — `undo()`/`redo()` `prev`/`next` dereferences** (`state_control.c:38-42`, `:56`, `:64-66`): safe — the root node always holds `ACTION_NONE` (`initHistory`, :17-23) and `undo` returns at :30-32 before dereferencing `prev`; `redo` checks `next == NULL` at :52 before dereferencing.

**A.5 — Navigation history** (`src/core/features/navigation_history.c`): stores flat row/column locations, no buffer pointers → unaffected by realloc/undo.

**A.6 — `loadFile` integer overflow of `byte_count`:** capped — `MAX_LOAD_FILE_SIZE = 256 MB` (`io_manager.c:17`, enforced at :112), so `int` byte counts cannot overflow on load.

**A.7 — Dead EOF checks** at `file_structure.c:2367` and `:2456` (`absolute_row + 1 == old_cur_row`): harmless no-ops in current control flow.

**A.8 — Unused `Cursor test`** at `file_structure.c:2100` (`bulkDelete`): dead variable, no effect.

**A.9 — `ACTION_NONE` actions with uninitialized `ch`** (`state_control.c:162-165`, `:219-223`): never consumed — `saveAction` returns early (:77-79), `destroyAction` guards (:243-245), `saveCurrentStateControl` handles the case (:321-322), `optimizeHistory` filters by action type.

**A.10 — `getUTF16Length`** declared (`utf_8_extractor.h:107`, marked deprecated) but never defined: a link error if ever called; no callers exist. `utf16_length` (`utf16.c:5`) counts surrogate pairs' halves as 1 UTF-16 unit each — minor LSP column inaccuracy for surrogate input, related to DM-07.

**A.11 — State-file format robustness:** `loadCurrentStateControl` validates `fscanf` counts, caps the DELETE payload at 16 MiB (:406), NUL-terminates (:417), and discards corrupted files cleanly (:456-461). Format-level corruption is handled; the residual risk is descriptor *values* (DM-05).

## Appendix B — Out-of-scope observations (noted, not scored)

- **Save-path normalization** (`src/io-management/io_manager.c`): CRLF is silently normalized to LF (load skips `\r` via `iscntrl`, :136/:157-160; save writes `\n`); control chars other than `\n`/`\t` are skipped on load; a BOM round-trips as a U+FEFF character. Behavioral notes for files with mixed line endings.
- **Save atomicity:** the primary path uses mkstemp+rename+fsync with mode preservation, but the EACCES fallback (`io_manager.c:361-372`) is a non-atomic `O_TRUNC` rewrite — a crash mid-fallback can corrupt the target file.
- **DM-16's root cause** lives in `viewport_history.c` (io-management), reported above because the in-scope `setupFileContainer` consumes its unchecked result.
- **`iscntrl` casting** is done correctly at `io_manager.c:136` — the in-repo fix pattern for DM-15.
- **`printEditor_printCursor`** (`src/terminal/windows/edw.c:230`) dereferences `cursor.line_id.line`; no in-scope path was found that hands it a non-modulo cursor.

---

## Summary table

| ID | Severity | Class | One-line description | Proof |
|----|----------|-------|----------------------|-------|
| DM-01 | CRITICAL | Data loss | Ctrl+W destroys an edited buffer with no save prompt or confirmation (`closeFile` never checks `isFileEdited`) | STATIC-PROVEN |
| DM-02 | ~~HIGH~~ → **RECLASSIFIED: WORKS-AS-INTENDED (Rev. 2)** | Feature (persistent undo) | Undo history persists across restarts, mtime-guarded; cross-session Ctrl+Z flips `isFileEdited` (popup warns), redo recovers; repro's disk "loss" required forced Ctrl+S after Ctrl+Z | FEATURE — see note at section head |
| DM-03 | HIGH | Logic / data loss | Popup Ctrl+V records the paste twice; undo coalescing makes one Ctrl+Z delete the pasted range twice | STATIC-PROVEN |
| DM-04 | MEDIUM | Memory safety | `readNBytesCharAtCursor` can write up to 3 bytes past `length`; tree-sitter callers allocate exactly `length+1` (needs tree desync) | SUSPECT |
| DM-05 | MEDIUM | Crash / corruption | Restored-history row/column descriptors are unvalidated → assert/NULL-deref in `moduloLineIdentifierR` on first Ctrl+Z (tampered state file) | STATIC-PROVEN |
| DM-06 | MEDIUM | Input validation / integrity | Unvalidated UTF-8 file/fd readers let malformed clipboard bytes enter the buffer as phantom multibyte characters | STATIC-PROVEN |
| DM-07 | MEDIUM | Data integrity / UTF-8 | `unicode_to_utf8` returns NUL for codepoints > 0x10FFFF and encodes surrogates; `manualUtf8Decode` has no ceiling → NUL/WTF-8 chars enter the buffer | STATIC-PROVEN |
| DM-10 | MEDIUM | Leak / cache drift | `deleteFilePart` root branch zeroes `element_number` before the destroy loop → content leak + stale cache + abnormal empty root node; reachable via multi-line delete from line 1 on ≥ 202-line files | STATIC-PROVEN (leak/drift); follow-on crash SUSPECT |
| DM-08 | LOW | Logic (dead code) | `getCursorForIndex` returns 0-based rows/columns, violating the 1-based cursor convention | STATIC-PROVEN |
| DM-09 | LOW | Cache drift (dead code) | `deleteLineAtCursor` frees line content without updating `lines_byte_count`/`byte_count` | STATIC-PROVEN |
| DM-11 | LOW | Memory safety (dead code) | `insertNewLineInLineC` fixed-next branch re-initializes the wrong node → double-ownership/double-free landmine | STATIC-PROVEN |
| DM-12 | LOW | Error handling | `saveCurrentStateControl` ignores `stat()` failure and persists an uninitialized `st_mtime` guard | STATIC-PROVEN |
| DM-13 | LOW | Crash (OOM) | Unchecked `malloc`/`realloc` in `openNewFile`, `closeFile`, `setupOpenedFiles`, `setupFileContainer`, `saveAction`, `mergeDeleteActions` | STATIC-PROVEN |
| DM-14 | LOW | Logic / UX | `selectLine` clamp on the last line selects [prev-line-end, line-end] instead of the current line | STATIC-PROVEN |
| DM-15 | LOW | Undefined behavior | `iscntrl(c)` with signed `char` for bytes ≥ 0x80 (non-conforming; glibc tolerates) | STATIC-PROVEN |
| DM-16 | LOW | Crash | Unchecked `fscanf` + `assert(loaded_row >= 1)` in `fetchSavedCursorPosition` aborts/corrupts on corrupted `.file_history` (root cause in io-management; in-scope caller trusts it) | STATIC-PROVEN |
| DM-17 | LOW | UTF-8 correctness (defensive) | `utf8_size` classifies stray continuation/overlong leads as multibyte; `utf8_to_unicode` mishandles them | STATIC-PROVEN |

*ID note: DM-09 was retracted during this audit (see Appendix A.1); remaining IDs kept stable, hence the gap. 17 findings total: 1 CRITICAL, 2 HIGH, 5 MEDIUM, 9 LOW.*