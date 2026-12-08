# 05 — Terminal / UI Layer Audit (src/terminal/)

**Project:** Alwide (TUI IDE) — **Scope:** `src/terminal/` except `highlight.c`:
`term_handler.c/.h`, `key_management.c/.h`, `click_handler.c`, `kitty_protocol.c`, `graphics_tools.c`,
`windows/` (`ofw.c`, `edw.c`, `pow.c`, `tpw.c`, `few.c`), `windows/popups/` (search, quit, notification,
few_action, language), `windows/widgets/text_box.c`, `gui_entities.h`.
**Method:** static analysis only — no build, no run, no source modification. ncurses semantics were
verified against the local man pages and `/usr/include/ncurses.h` (allowed; the repo was not built).
Cross-module findings (root cause outside `src/terminal/`) are flagged and were explicitly requested
for the input-drop lead (`main.c:90-93`).

## ncurses semantics used in this audit (verified)

- `newwin`/`mvwin`/`wresize` fail **only on negative arguments**; `nlines==0` / `ncols==0` default to
  the *remaining* screen size (`LINES - begin_y` / `COLS - begin_x`). A window may therefore be
  created fully off-screen or with a defaulted (possibly 0) extent — it does **not** fail.
- All `mvw*` functions and `wmove` **fail safely** (return `ERR`, cursor unchanged) when the target
  coordinate is outside the window. Direct OOB-write theories via `mvw*` are therefore refuted; the
  dangerous pattern is a **stuck cursor + auto-wrap** past the window bottom (TM-01).
- `delwin(NULL)` returns `ERR` (safe). `getbegy/getmaxx/getbegyx` on `NULL` return `ERR` via the
  `NCURSES_OK_ADDR` macro (no crash).
- `mmask_t` is `unsigned` / `uint32_t` (`/usr/include/ncurses.h:237-240`) — `MEVENT.bstate` is 32-bit.
  With `NCURSES_MOUSE_VERSION 2`, `NCURSES_MOUSE_MASK(b,m) = ((mmask_t)(m) << ((b-1)*5))`
  (`ncurses.h:1970`), so `REPORT_MOUSE_POSITION = NCURSES_MOUSE_MASK(6, 0010) = 8 << 25 = 0x10000000`
  (`ncurses.h:2022`).
- Build modes (`Makefile:23-27`): release = `-DNDEBUG -O3` (asserts compiled out), debug =
  `-g -D_SHOW_ERROR -fsanitize=address` (asserts live). Noted where assert reachability matters.

## Refuted leads (checked, not bugs — recorded for completeness)

1. **"Kitty graphics/image protocol in `kitty_protocol.c`" (architecture doc claim): REJECTED.**
   The file is 573 lines of keyboard/mouse escape-sequence parsing only. `grep -i 'graphics|base64|image'`
   returns nothing. The architecture doc's claim is wrong.
2. **"`NO_EVENT_MOUSE` never matches motion events → tab-drag reorder and drag coalescing are dead":
   REJECTED.** `NO_EVENT_MOUSE` (`constants.h:10`, 268435456 = `0x10000000`) is *numerically equal* to
   `REPORT_MOUSE_POSITION` in this ncurses v2 (see above). Mouse is parsed manually (`mousemask(0)` +
   `keyok(KEY_MOUSE,FALSE)`, `term_handler.c:48-49`), and the manual SGR parser ORs
   `REPORT_MOUSE_POSITION` for motion buttons 32-35 (`kitty_protocol.c:154-156`, `:230-232`), so a plain
   left-drag produces `bstate == NO_EVENT_MOUSE` exactly. The tab-reorder branch (`click_handler.c:450`)
   and the coalescing loop (`editor_input.c:346-393`) are **live**. (`mouse_drag` is properly set on
   press / cleared on release: `click_handler.c:139-141`, `:164-167`.) Minor caveat: a drag *with*
   Shift/Ctrl/Alt held ORs modifier bits into `bstate`, so the `==` test fails and drag features are
   skipped for modified drags — arguably intended.
3. **`delwin(NULL)` at startup** (`gui_resizeFEW/OFW/EDW` before windows exist): safe — returns `ERR`.
4. **Goto-choice popup 0-item OOB:** unreachable — `receiveGotoData` handles `size == 0` with a
   fallback request and returns before the choice/jump split (`lsp_goto.c:73-96` vs `:103-108`).
5. **`mvwchgat`/`mvwprintw` OOB writes crashing:** refuted — `mv*` fail safely on out-of-window coords.
   The real hazard is TM-01 (stuck-cursor wrap), not direct OOB.
6. **`getbegy(NULL)`/`getmaxx(NULL)` crash in input handlers:** refuted — return `ERR`.
7. **`notifyUser` NULL message deref:** message is always a local/format buffer, never NULL.
8. **Search/input popup text-box cursor OOB:** guarded by `max_line_number == 1` in those popups
   (`graphics_tools.c` print loop bound), unlike the TM-01 call sites.
9. **`LF_tab_size(NULL)`:** `feature` is never NULL (`default_feature` fallback).

---

## TM-01 — `printToWindow` unbounded write: `max_line_number == 0` → `INT_MAX`, stuck-cursor wrap past window bottom → heap overflow

- **Severity:** HIGH · **Class:** memory safety (OOB write, server-controlled content)
- **Location:** `src/terminal/graphics_tools.c:61-112` (`printToWindow`), esp. `:66-68`, `:71`, `:76-96`

```c
if (max_line_number == 0) {
    max_line_number = INT_MAX;          // "unbounded" sentinel
}
...
wmove(w, offset_y, offset_x);           // fails silently if OOB; cursor unchanged
...
while (current_ch_index < length && current_row < max_line_number) {
    ...
    if (current_line_length + charPrintSize(tmp_ch, tab_size) > line_length) {
        current_line_length = 0;
        current_row++;
        wmove(w, offset_y + current_row, offset_x);   // FAILS once row >= window height
        ...
```

**Mechanism.** With `max_line_number == 0` the loop has no bound. `wmove` to a row past the window
bottom fails (cursor unchanged — verified ncurses semantics), so every subsequent character is written
at the *stuck* cursor; ncurses auto-wraps the cursor through the window's slack rows below the bottom.
Content longer than the slack space overflows the heap buffer allocated for the window. The loop only
stops when the *string* ends — nothing stops it at the window edge.

**Triggers (all pass `max_line_number = 0` or a computed value that can be 0):**

1. **Signature popup label** — `pow.c:364` (`printToWindow(context->pow, sig->label, -1, 0, 0, width, 0, tab_size)`)
   and the highlight path `pow.c:338/346/354` (all `max = 0`). The popup height is capped at 15 rows
   (`lsp_signature_help.c:62-63`), but labels are server-controlled and can be kilobytes (generated
   bindings; cf. report 03/LSP-11). A label wrapping past row 15 → stuck cursor → unbounded wrap.
2. **Signature documentation** — `pow.c:374`: `max = height - (cur_y + 1)` where `cur_y = r_all + 1`
   (`r_all` = uncapped label rows). When the label fills/exceeds the popup, `max ≤ 0` → `INT_MAX` →
   the whole documentation prints unbounded.
3. **Hover popup** — `pow.c:271`: `max = height - current_y - 1`, which is `0` when
   `current_y == height - 1` (the loop bound at `:265` allows `current_y` up to `height-1`). Hover
   popups are routinely under-allocated: `gui_openHoverPopup` computes rows at a width of up to 10000
   (`pow.c:51-55`), then `gui_showGenericPopup` clamps the width to the screen (`pow.c:98`), so more
   rows are needed than the popup has; with the cursor near the screen bottom the last content block
   gets `max == 0` and prints unbounded.

The diagnostic popup (`pow.c:155`, `max = 0`) is **safe**: its height is computed by `countStringFrame`
to fit the content exactly at the same width (`pow.c:121-129`).

**Proof:** STATIC-PROVEN for the unbounded loop + failing-`wmove` logic (call path above). The exact
heap-corruption extent is SUSPECT — verify with the ASan build (`make` debug mode, `Makefile:27`)
using a mock LSP server returning a ~4 KB signature label (or a long hover doc) on a narrow terminal;
expect a heap-buffer-overflow on `waddnstr`.

**Impact:** heap corruption / crash; the input crosses the trust boundary (a malicious or buggy LSP
server controls label/hover content), so this is security-relevant, not just a crash bug.

**Fix:** never map `0 → INT_MAX`; require callers to pass the true remaining row count and drop the
sentinel; abort `printToWindow` as soon as `wmove` fails; size popups from content measured at the
*final* (clamped) width.

---

## TM-02 — Ctrl+S on an untitled buffer prints raw text and quits the editor, discarding all unsaved work *(cross-module: `src/core/editor_input.c`)*

- **Severity:** HIGH · **Class:** data loss + TUI corruption
- **Location:** `src/core/editor_input.c:708-712`

```c
case K_SPECIAL(K_MOD_CTRL, 's'):
    if (io_file->status == NONE) {
        printf("\r\nNo specified file\r\n");
        return EVENT_QUIT;
    }
```

**Trigger.** Open a new/untitled buffer (`io_file.status == NONE`), type something, press Ctrl+S (the
universal save reflex) → `printf` writes raw text into the alternate screen (corrupting the TUI), then
`EVENT_QUIT` → `main.c:102-103` `goto end` → `destroyEditorContext` frees every container. **No quit
popup is shown** (that path exists only for Ctrl+Q, `editor_input.c:224-246`), so *all* unsaved work —
untitled buffers and edited on-disk files alike — is lost.

**Proof:** STATIC-PROVEN (full path: `dispatchInput` → `runSpecialKeyHandler` → `EVENT_QUIT` → `main.c` `goto end`; destroy path saves nothing).

**Impact:** total loss of unsaved work on a save keystroke.

**Fix:** on `NONE` status, show a notification / save-as flow; never return `EVENT_QUIT` from a save action.

---

## TM-03 — Documented input drop on `refresh_local_vars` is REAL and reachable: keystrokes are silently eaten when a background LSP response opens/switches files *(cross-module: `src/main.c`, root cause partly `src/data-management/file_management.c`)* — lead #1 CONFIRMED

- **Severity:** MEDIUM · **Class:** input loss (logic)
- **Locations:** `src/main.c:87-93` (drop point), `src/core/editor_lsp.c:25-38` (background dispatch),
  `src/advanced/lsp/lsp-features/lsp_goto.c:103-104` + `:23-25`, `src/data-management/file_management.c:41` + `:191`

```c
// main.c:87-93
runBackgroundProcess(&ctx, &key);
// if a background process ask to refresh local_vars we have to execute post processing
if (ctx.refresh_local_vars) {
    // !! WARNING !!: careful we may drop an input doing this jump. We consider this drop non important.
    continue;                      // <-- `key` is never re-queued: DROPPED
}
```

**Exact call path (verified end-to-end):**
1. `main.c:81` `readNextInput` reads key `K`.
2. `main.c:87` `runBackgroundProcess` → `handleLspServers` (`editor_lsp.c:25-38`) dispatches **all**
   pending LSP responses synchronously (`LSP_dispatchOnReceive` loop).
3. A goto definition/reference/declaration/implementation response with exactly one location →
   `receiveGotoData` (`lsp_goto.c:103-104`) → `jumpToLocation` (`:104`) → `openNewFile` with
   `files_state.refresh_local_vars`, which is `&ctx->refresh_local_vars` (`editor_lsp.c:17` via
   `filesStateOf`, `file_management.c:191`; passed at `lsp_goto.c:23-25`).
4. `openNewFile` sets `*refresh_local_vars = true` at `file_management.c:41` — **before** the
   already-open duplicate check (`:47-53`), so the flag is set even when jumping to a file that is
   already open.
5. Back in `main.c:90-93`: `continue` — `K` was read but never dispatched and never re-queued
   (`ctx.peek_c` is not set) → **the keystroke is silently dropped**.

The same happens via workspace-edit responses that open not-yet-open files (`applyWorkspaceEditToFiles`
→ `openNewFile`, see report 03). Refinement of the lead: notification expiry does **not** trigger this
(`gui_checkNotificationsExpiry`, `notification_popup.c:227-238`, never sets `refresh_local_vars`); only
file-opening dispatch paths do. Note `handleLspServers` even has a partial mitigation for the *other*
direction (`*key = ONLY_REPAINT_INPUT` when `key == ERR`, `editor_lsp.c:31-33`) — but a real key read
in the same iteration is lost.

**Proof:** STATIC-PROVEN (complete chain). Runtime demo: open `a.py` referencing a symbol defined in
`b.py`, press Ctrl+] (or F12-style goto) and type rapidly — characters typed while the response lands
disappear.

**Impact:** silent keystroke loss during LSP response windows (noticeable for heavy goto/refactor users).

**Fix:** re-queue the key before dropping (`ctx.peek_c = key; continue;`), or dispatch the key first and
process the refresh afterwards. Optionally: don't set the flag in `openNewFile` when the file is already
open and only the cursor moves (the repaint still needs a trigger, so re-queueing is the robust fix).

---

## TM-04 — Deleting/renaming a folder in the explorer leaves open buffers stale; later saves resurrect deleted files at old paths

- **Severity:** MEDIUM · **Class:** data integrity (state desync)
- **Location:** `src/terminal/windows/popups/few_action_popup.c:556-598` (`execute_delete_action`),
  `:357-408` (rename flow), `:67-83` (`syncFileDeleted`)

```c
// execute_delete_action, directory branch (:560-577):
if (remove_directory_recursive(path) == 0) { ... }   // no buffer sync at all
...
reloadFolder(&state->ctx->pwd);                       // :597 — tree only
```

**Mechanism.**
- **Directory delete:** `syncFileDeleted` is only called for single-file deletes (`:590`), and it
  matches buffers by *exact* `path_abs` (`:69`). Open `FileContainer`s for files *inside* the deleted
  folder are never closed or marked. `reloadFolder` rebuilds the in-memory explorer tree from disk, but
  the buffers survive.
- **Folder rename:** `rename()` (`:389`) + `reloadFolder` (`:403-405`) update the tree, but
  `syncFileRenamed` is files-only (`:391-393`, `:85-97`) — buffers inside the renamed folder keep the
  old `path_abs`.

**Trigger.** Open `a.py` inside `f/`; delete `f/` via the explorer context popup (confirm); the buffer
remains; press Ctrl+S → `saveFileContainer` writes the old path → `f/a.py` is **recreated** (ghost
file). Same with rename: the buffer saves to the pre-rename location, diverging from the tree.

**Proof:** STATIC-PROVEN.

**Impact:** deleted files resurrect on save; renamed files fork; confusing integrity failures.

**Fix:** on directory delete/rename, iterate `ctx->files` and close/sync every buffer whose `path_abs`
shares the affected path prefix (not just exact matches).

---

## TM-05 — Quit popup "Save and quit" silently skips untitled buffers and ignores save failures

- **Severity:** MEDIUM · **Class:** data loss (logic)
- **Location:** `src/terminal/windows/popups/quit_popup.c:49-63`

```c
if (key == K_SPECIAL(K_MOD_CTRL, 's')) {
    for (int i = 0; i < ctx->file_count; i++) {
        FileContainer* fc = &ctx->files[i];
        if (isFileEdited(fc) && fc->io_file.status != NONE) {   // untitled edited buffers SKIPPED
            saveFileContainer(fc);                              // return value IGNORED
            ...
    }
    ctx->force_quit = true;                                     // quits regardless
```

**Trigger.** (a) An edited **untitled** buffer fails the `status != NONE` filter → discarded after the
user explicitly chose "Save and quit". (b) An on-disk file whose save **fails** (read-only fs, ENOSPC,
permissions): `saveFileContainer` returns failure — ignored — and the app quits anyway.

**Proof:** STATIC-PROVEN (`saveFileContainer` returns a status — cf. its checked use at
`editor_input.c:717`).

**Impact:** silent loss of unsaved work against the user's explicit save intent.

**Fix:** check `saveFileContainer`'s return value and abort the quit + notify on failure; for
`NONE`-status edited buffers, prompt save-as or refuse to quit with a warning.

---

## TM-06 — Invisible strong-focus popup captures all keyboard input when `newwin` fails (small terminals)

- **Severity:** MEDIUM · **Class:** UX / input lockout (with side-effect risk)
- **Locations:** `src/terminal/windows/tpw.c:6-44` (`gui_createToplevelPopup`),
  `src/terminal/click_handler.c:575-609` (`dispatchInputToTPW`),
  `src/terminal/windows/popups/language_popup.c:189-195`,
  `src/terminal/windows/popups/few_action_popup.c:296-304`

```c
// tpw.c:15-31 — popup is registered EVEN IF newwin failed:
tpw_context->tpw = newwin(height, width, y, x);   // NULL when y/x negative
...
tpw_context->visible = true;
tpw_context->strong_focus = true;
gui_showTPW(gui_context, tpw_context);            // prepended to the list
```

**Mechanism.** `newwin` fails on negative `y`/`x`, but the popup node is still linked with
`visible && strong_focus`. `dispatchInputToTPW` routes **every** non-mouse key to the first visible
popup regardless of whether its window exists (`click_handler.c:576-609`), and `strong_focus` makes it
consume the key (`:605-607`). Painting is skipped (`tpw.c:55` checks `tpw != NULL`), so the popup is
invisible: the app looks frozen. Recovery exists (ESC closes since `closable`; a left-click anywhere
closes via `:598-601`; `'q'` for the language popup) — but see side effect below.

**Triggers.**
- **Language popup** (`gui_openLanguageSelectPopup`, opened by clicking the status bar,
  `click_handler.c:343`): `popup_h = language_features.size + 2 = 24` (22 languages),
  `popup_y = LINES - 1 - popup_h` (`language_popup.c:190-191`) → **negative when `LINES < 25`**
  (common: split terminals); `popup_x = COLS - 25` → negative when `COLS < 25`. Side effect: while
  "frozen", **Enter applies a language change to the current file** (`language_popup.c:134-137`).
- **Explorer context popup** (`few_action_popup.c:299-304`): `popup_h = 6` → `y = LINES - 7 < 0` when
  `LINES < 7`; `popup_w = 16` → `x < 0` when `COLS < 17`.

`getbegy(NULL)` in the popup handlers returns `ERR` (no crash).

**Proof:** STATIC-PROVEN (geometry + registration + routing chain).

**Impact:** UI appears hung; possible unintended language change.

**Fix:** if `newwin` returns NULL, free the popup and do not register it; clamp geometry to fit the
screen (`max(0, ...)` and shrink-to-fit).

---

## TM-07 — Unbounded FEW width pushes the editor fully off-screen; terminal resize never re-clamps it

- **Severity:** MEDIUM · **Class:** UX (editor invisible)
- **Locations:** `src/terminal/click_handler.c:511-527` (FEW widen/shrink),
  `src/terminal/windows/few.c:29-51` (`gui_resizeFEW` re-lays out EDW),
  `src/terminal/windows/edw.c:61-64` (`ftw`/`lnw` begin_x),
  `src/core/editor_input.c:263-271` (`KEY_RESIZE` handler)

```c
// click_handler.c:513 — widen has NO upper bound (shrink IS bounded at :524):
gui_resizeFEW(gui, few->few_width + 1);
// edw.c:61-64 — editor windows start AFTER the explorer:
context->ftw = newwin(height, 0, ofw_height, context->length_line_number + 1 + few_context.few_width);
context->lnw = newwin(height, context->length_line_number + 1, ofw_height, few_context.few_width);
```

**Mechanism.** Scroll-left/shift-scroll widens the file explorer by +1 per event with no cap
(`few_width` can exceed `COLS`). `gui_resizeFEW` re-lays out EDW, so `ftw`/`lnw` `begin_x` grows with
`few_width`; `newwin` only fails on *negative* args, so once `few_width ≥ COLS` the editor windows are
created **fully off-screen** — the editor becomes invisible (only the explorer is visible). The
`KEY_RESIZE` path (`editor_input.c:263-271`) re-lays out OFW/EDW but **never re-clamps `few_width`**,
so shrinking the terminal below the explorer width hides the editor the same way. Recoverable via
Ctrl+E (`gui_switchFEW` closes the explorer) or scroll-right.

**Proof:** STATIC-PROVEN.

**Impact:** user believes the editor/file vanished; disorienting.

**Fix:** cap `few_width` (e.g. `≤ COLS - 20`) in the widen path; re-clamp `few_width` in the resize
handler before re-laying out.

---

## TM-08 — Terminal state not restored on abnormal exit (crash leaves mouse/paste/kitty modes on)

- **Severity:** MEDIUM · **Class:** robustness / UX
- **Locations:** `src/core/editor_destroy.c:22-33` (`finalizeTerminal`, called only at `:202` on the
  normal-exit path), `src/environnement/setup.c:14` (only `SIGPIPE` ignored),
  `src/terminal/term_handler.c:51-52` (modes enabled at startup)

```c
// term_handler.c:51-52 — enabled at startup:
printf("\033[?1003h\033[?1006h\033[?2004h\033[5 q");  // all-motion mouse, SGR, bracketed paste, beam
kitty_enable();                                        // kitty keyboard flags
```

**Mechanism.** `finalizeTerminal` (which sends `?1003l ?1006l ?2004l`, cursor reset, `kitty_disable`,
`endwin`) runs **only** on normal exit. There is no `atexit` or signal handler (grep-verified: only
`SIGPIPE` ignored in `setup.c:14`; the `atexit` hits are in unrelated `test_*.c` files). On
assert/segfault/SIGTERM the terminal stays in raw mode with **mouse tracking on** (every subsequent
click/scroll in the shell emits escape sequences into the command line), bracketed paste, kitty
keyboard flags, and a beam cursor — broken until `reset`/`stty sane`. ncurses does not auto-restore.

**Trigger.** Any crash. Debug builds (asserts live, `Makefile:27`) have reachable asserts, e.g.
`editor_input.c:438` (`assert(codepoint == key)`) and `editor_input.c:724`
(`assert(io_file->status == EXIST)` after a failed save). Release builds (`-DNDEBUG`) crash only via
segfault/ signals.

**Proof:** STATIC-PROVEN (absence of handlers) + documented ncurses behavior.

**Impact:** host terminal left broken after any crash.

**Fix:** register `atexit` + signal handlers (SIGSEGV/SIGABRT/SIGTERM/SIGINT) that run
`finalizeTerminal`/`endwin` + mode reset.

---

## TM-09 — `countStringFrame` never resets `*current_column` on soft wrap (returns total chars, not last-row column)

- **Severity:** MEDIUM · **Class:** logic / render corruption (aggravates TM-01)
- **Location:** `src/terminal/graphics_tools.c:19-44`, esp. `:33-41`

```c
(*current_column)++;                                  // :33 — counts CHARS, never reset on wrap
if (current_line_length + charPrintSize(tmp_ch, tab_size) > line_length) {
    ...
    current_line_length = 0;
    (*current_row)++;                                // :39 — row advances, column does NOT reset
}
```

`*current_column` is reset only on `'\n'` (`:22`). After processing, it holds the number of chars since
the last `'\n'` — i.e., the **total** char count for a wrapped string without newlines — not the column
on the last row. It also counts **chars, not display cells** (a wide char counts 1 despite
`charPrintSize == 2`).

**Consumers / triggers.**
- `gui_printSignatureHelpPopup` (`pow.c:342-354`): `c_pre`/`c_param` are passed as `offset_x` to
  `printToWindow` → `wmove(w, r, c)` fails when `c ≥ width` → the highlighted parameter/suffix print at
  the stuck cursor position (overlap/missing content), and feed TM-01's stuck-cursor path with
  `max = 0`. Trigger: signature with an active parameter whose prefix wraps (long label, narrow terminal).
- Status bar (`edw.c:487`, `:502`) passes `screen_max_width = NULL` → char-count semantics → TM-12.

**Proof:** STATIC-PROVEN.

**Impact:** popup layout corruption; misaligned status bar; amplifies TM-01.

**Fix:** reset `*current_column = 0` on soft wrap; accumulate display cells (`charPrintSize`) when the
caller needs cell columns.

---

## TM-10 — Dead `#else` branch does not compile (lead #2 CONFIRMED); `move_physical_cursor` dead; SIMULATED_CURSOR unconditional

- **Severity:** LOW · **Class:** build landmine / dead code
- **Location:** `src/terminal/windows/edw.c:314-320`; `src/environnement/constants.h:7`

```c
#ifdef SIMULATED_CURSOR
  printEditor_printCursor(context, fc->cursor, fc->screen_x, fc->screen_y, highlight_descriptor, line_count,
                          column_count, LF_tab_size(fc->feature));
#else
  move_physical_cursor(context, cursor, screen_x, screen_y, line_count, column_count, tab_size);
#endif
```

`gui_repaintEDW`'s parameters are `(context, fc, highlight_descriptor)` — `cursor`, `screen_x`,
`screen_y`, `tab_size` are **undeclared in this scope**, so the `#else` branch cannot compile.
`SIMULATED_CURSOR` is defined unconditionally (`constants.h:7`), so the branch is dead today; anyone
undefining it gets a build error. Consequently `move_physical_cursor` (`edw.c:256-269`) is dead code.
Runtime note: the simulated cursor costs a `wchgat` per visible char per repaint (`edw.c:251`) —
correct, but wasteful versus a physical cursor.

**Proof:** STATIC-PROVEN (scope analysis).

**Impact:** latent build break; dead code.

**Fix:** fix the `#else` to use `fc->cursor` / `fc->screen_x` / `fc->screen_y` / `LF_tab_size(fc->feature)`,
or delete it.

---

## TM-11 — Ghost text: `ftw` is never cleared between repaints; shortened lines keep stale characters

- **Severity:** LOW (visible rendering defect) · **Class:** render correctness
- **Location:** `src/terminal/windows/edw.c:272-334` (`gui_repaintEDW` — only `wmove(ftw, 0, 0)` at
  `:277`, no erase), `:126-215` (`printEditor_printFileContent` stops at end-of-line)

`grep` verifies **no `werase`/`wclear`/`redrawwin` on `ftw` anywhere in `src`** (only `sbw` at
`edw.c:492`). Lines are drawn only up to their end (`tryToReachAbsColumn` clamps at end-of-line,
`file_structure.c:671-675`), and no padding is written when `hasElementAfterLine` is false
(`edw.c:209-212`). The window buffer therefore persists across repaints.

**Trigger.** Type `hello world`, delete `world` → the repaint draws `hello ` over columns 0-5, but
columns 6-10 still hold `world` from the previous frame → the screen still shows `hello world`. Same
after vertical scrolling onto shorter lines, or horizontal scrolling with ragged right edges.

**Proof:** STATIC-PROVEN.

**Impact:** deleted/shortened text appears to persist — users may think edits failed (or redo them).

**Fix:** pad each drawn line with spaces to `column_count - 3`, or `werase(ftw)` at repaint start.

---

## TM-12 — Status bar: char-count width, negative/overflowing `wmove`, unbounded left string

- **Severity:** LOW · **Class:** render corruption (safe — `mvw*` fail gracefully)
- **Location:** `src/terminal/windows/edw.c:484-519` (`gui_repaintSBW`)

```c
countStringFrame(status_str, strlen(status_str), &rows, &cols, NULL, tab_size);  // :487 — NULL width:
int str_len = cols;                                                              //   counts CHARS, wide=1
...
mvwprintw(context->sbw, 0, button_cols + 1, "%s%s", left_str, ...);              // :515 — unbounded
wmove(context->sbw, 0, width - str_len);                                         // :518 — can be < 0
waddstr(context->sbw, status_str);
```

**Mechanism/trigger.** `str_len` underestimates display width for wide chars (CJK filenames: 1 per
char vs 2 cells) and `width - str_len` can go **negative** on narrow terminals → `wmove` fails → the
status overwrites the left text at the stuck cursor; with wide chars the string overflows the right
edge and wraps (clipped). The left path (`:515`) is unbounded → a long file name overwrites the
right-aligned status.

**Proof:** STATIC-PROVEN (render-only).

**Impact:** status bar corruption on narrow terminals / CJK file names.

**Fix:** measure display cells (sum `charPrintSize`), clamp the target column to `[0, width - str_len]`,
truncate `left_str` to fit.

---

## TM-13 — 20 ms per-byte `getch` timeout splits multibyte/escape input on fragmented links (comment promises 100 ms)

- **Severity:** LOW · **Class:** input corruption (transport-dependent) — **SUSPECT**
- **Locations:** `src/terminal/term_handler.h:20` (`TIME_OUT_DELAY 20`),
  `src/core/editor_input.c:307-340` (`manualUtf8Decode`), `:414-418` (ERR fallback),
  `src/terminal/kitty_protocol.c:26-27` & `:56-58` (comments claim "up to 100ms"), `:71-77` (swallow)

**Mechanism.** Every `getch` in sequence assembly uses the global 20 ms timeout. If continuation bytes
arrive >20 ms apart (high-latency SSH, some multiplexers, pty stress tests), `manualUtf8Decode` bails
(`valid = false` → `ERR`) → the lead byte is re-inserted as a raw char via `normalize_legacy`
(`editor_input.c:416-418` → mojibake, e.g. U+00C3), and the continuation bytes later arrive as separate
garbage keys. A split CSI body → `key_code = -2` swallow (`kitty_protocol.c:71-77`). The comments at
`kitty_protocol.c:26/56` promise 100 ms — the code delivers 20 ms.

**Proof:** SUSPECT — the logic is static-proven, but real-world triggering depends on terminal/transport
behavior. To verify: feed UTF-8 bytes to a pty with >20 ms gaps mid-sequence (e.g. a Python pty writer
with sleeps, or `printf '\xc3' ; sleep 0.05 ; printf '\xa9'` through a pty) and observe mojibake/garbage
keys; or test over a degraded SSH link.

**Impact:** corrupted input on slow/fragmented connections.

**Fix:** use the promised 100 ms timeout during sequence assembly (`timeout(100)` around the assembly
`getch` loop, restore after), or re-queue partial sequences instead of dropping them.

---

## TM-14 — Mouse buttons 8/9 (side buttons → back/forward) rest on undefined behavior; 32-bit `bstate` cannot represent them

- **Severity:** LOW · **Class:** dead feature / UB
- **Locations:** `src/terminal/key_management.h:151-156` (64-bit fallbacks),
  `/usr/include/ncurses.h:237-240` (`mmask_t` = 32-bit), `:1970` (`NCURSES_MOUSE_MASK` casts to
  `mmask_t` **before** shifting by `(b-1)*5`), `src/terminal/kitty_protocol.c:124-129`,
  `src/terminal/click_handler.c:55-56`, `:130-137`

**Mechanism.** `MEVENT.bstate` is 32-bit, but button 8/9 masks require bits ≥ 35
(`NCURSES_MOUSE_MASK(8, m) = m << 35` on a 32-bit type = **UB**). On gcc/x86 the shift count is masked
to 5 bits, so `BUTTON8_PRESSED` (2<<35) evaluates to `2<<3 = 16` and `BUTTON9_PRESSED` to `2<<8 = 512`
— aliasing unused BUTTON1-2 event bits, so side-button navigation *happens to work* on that toolchain
by accident. On other compilers/toolchains the check can be always-false or alias live bits. Alwide's
own 64-bit fallback constants (`0x100000000ULL`, `key_management.h:152-156`) are dead code: ncurses
defines `BUTTON8_PRESSED` first, so the `#ifndef` never fires — and a 64-bit value ORed into the 32-bit
`bstate` would truncate to 0 anyway.

**Proof:** STATIC-PROVEN (type widths + macro expansion; UB confirmed by inspection).

**Impact:** side-button back/forward is toolchain-dependent; fragile.

**Fix:** track side-button state outside `bstate` (e.g. a parallel field alongside `m_event`), or drop
the feature.

---

## TM-15 — Gutter (line-number) click with no diagnostic marker jumps the cursor to the viewport's left edge

- **Severity:** LOW · **Class:** UX quirk
- **Location:** `src/terminal/click_handler.c:357-366`; `src/terminal/term_handler.c:250-271`
  (`getLineIdForScreenX`)

```c
if (isClickInsideWindow(gui->edw_context.lnw, m)) {
    if (handle_editor_lnw_interaction(gui, *screen_y, m, file, whd)) {
        return;                       // only returns when a diagnostic marker was hit
    }
}
...
handle_editor_cursor_action(...);    // falls through for plain gutter clicks
```

**Mechanism.** A gutter click without an LSP marker falls through to `handle_editor_cursor_action` with
`m->x` still inside `lnw` → `calculate_cursor_from_click` → `getLineIdForScreenX(..., x_click < 0, ...)`:
the advance loop never runs, so it returns `tryToReachAbsColumn(line, screen_x - 2)` → the cursor jumps
to the leftmost visible column of the clicked row.

**Proof:** STATIC-PROVEN.

**Impact:** unexpected cursor movement on gutter clicks.

**Fix:** consume/ignore `lnw` clicks unconditionally (return regardless of marker hit).

---

## TM-16 — Wide-char edge replacement accounting off by one (`// size = 1;` commented out)

- **Severity:** LOW · **Class:** cosmetic
- **Location:** `src/terminal/windows/edw.c:147-151`, `:192`, `:209-212`, `:251`

```c
// If a char of size 2 is at the end of the line replace it by '_' to avoid line overflow.
if (size >= 2 && screen_x + column_count - 4 < column) {
    ch = readChar_U8FromCharArray("_");
    // size = 1;        <-- commented out
}
```

The 1-cell `_` replacement keeps `size = 2`, so `column += size` (`:192`) overshoots by one column →
the loop exits one column early; `wchgat(size=2)` (`:251`) recolors the adjacent (stale) cell; the `>`
continuation marker (`:209-212`) is misplaced by one column on lines ending in a wide char.

**Proof:** STATIC-PROVEN (cosmetic).

**Fix:** uncomment `size = 1;`.

---

## TM-17 — Dead code leftovers: synthesized BUTTON4/5 releases, debug prints, commented-out popup close

- **Severity:** LOW · **Class:** dead code / debug noise
- **Locations:** `src/terminal/key_management.c:126-142` (`tmp_event` built and discarded — scroll
  release never synthesized; harmless because handlers only test `*_PRESSED`), `:66-70` (per-event
  `fprintf(stderr)`), `src/terminal/click_handler.c:373-376` (commented-out popup close for
  DIAGNOSTICS/HOVER clicks — those popups never close on outside click), `edw.c:276`, `tpw.c:50`,
  `ofw.c:33` (per-repaint `fprintf(stderr, "print ...")` — stderr noise in normal operation)

**Proof:** STATIC-PROVEN. **Impact:** none functional; stderr noise; one missing UX behavior (outside
click doesn't close diagnostic/hover popups). **Fix:** delete or implement.

---

## TM-18 — Popup height computes to 0 when the cursor is on the last visible editor row → popup silently missing

- **Severity:** LOW · **Class:** UX
- **Location:** `src/terminal/windows/pow.c:95-110` (`gui_showGenericPopup`),
  `src/terminal/windows/edw.c:338-350` (`gui_showEDWPopup`: `begin_y = y_arg - height + getbegy(ftw)`
  = `y + getbegy(ftw)`)

```c
int height = min(getmaxy(gui_context->edw_context.ftw) - y, prefered_height);   // :97
```

**Mechanism.** When the cursor is on the last visible editor row, `y == getmaxy(ftw)` → `height = 0` →
`gui_showEDWPopup(..., 0, width, ...)` → `newwin(0, width, LINES, x)`: ncurses defaults `nlines` to the
*remaining* screen rows (0 here), so the window either fails to create or is empty → hover/completion/
signature/goto-choice popups silently do not appear (or appear empty but "open").

**Proof:** STATIC-PROVEN for the `height == 0` computation; the `newwin` result is fail-or-empty (either
way the popup is unusable).

**Fix:** clamp `height ≥ 1` and anchor above the cursor when there is no room below.

---

## Cross-module notes (out of `src/terminal/` scope, recorded while tracing)

- **`executeLSPCompletion` has no NULL-server check** (`pow.c:439-441`, `:485-488` →
  `lsp_completion.c:30-56`): if `getLSPServerForLanguage` returns NULL (server unregistered while the
  completion popup is open), `getReplaceRange`/`LSP_range_from_cursor` may NULL-deref. LSP-side; needs
  verification of `LSP_range_from_cursor` NULL handling. `LSP_isServerReady(NULL)` is safe
  (`lsp_client.c:262-269`), but it is not checked on these paths.
- **`basename()` on stored paths** (`ofw.c:53`, `few.c:116`, `click_handler.c:398`/`:541`,
  `few_action_popup.c:572`/`:589`/`:608`, `io_explorer.c:68`/`:88`): POSIX permits in-place
  modification of the argument. Alwide builds paths without trailing slashes, so glibc's non-modifying
  behavior makes this benign today — portability risk on other libcs.
- **X10 legacy mouse path** (`kitty_protocol.c:164-239`): X10 button code 3 is mapped to
  `BUTTON1_RELEASED` (X10's motion/release ambiguity); if any of the 3 payload `getch()` calls returns
  ERR the bytes are consumed and the event is mis-parsed as a generic CSI. Only relevant if a terminal
  ignores `?1006h` (SGR) despite being requested.
- **`gui_resizeOFW` with OFW disabled** (`ofw.c:22`): `newwin(0, 0, 0, few_width)` defaults to a
  full-screen-sized window (`LINES × (COLS - few_width)`) even when `ofw_height == 0`. Harmless (never
  painted while disabled — `gui_repaintOFW` early-returns) but wasteful.
- **Architecture doc correction:** the claimed "kitty graphics protocol primitives" do not exist
  (see refuted lead #1).

---

## Summary table (ranked by severity)

| ID | Severity | Class | One-line | Proof |
|----|----------|-------|----------|-------|
| TM-01 | HIGH | Memory safety | `printToWindow` `max_line_number==0`→`INT_MAX`: unbounded write, stuck-cursor wrap past window bottom → heap overflow (server-controlled signature/hover content) | STATIC-PROVEN (logic); heap extent SUSPECT — ASan run needed |
| TM-02 | HIGH | Data loss *(cross-module: core/editor_input.c)* | Ctrl+S on an untitled buffer prints raw text and `EVENT_QUIT`s the whole editor, discarding all unsaved work | STATIC-PROVEN |
| TM-03 | MEDIUM | Input loss *(cross-module: main.c / file_management.c)* — lead #1 | Keystroke read before `runBackgroundProcess` is silently dropped when a goto/workspace-edit response sets `refresh_local_vars` (flag set even for already-open files); never re-queued | STATIC-PROVEN |
| TM-04 | MEDIUM | Data integrity | Folder delete/rename in explorer doesn't sync open buffers → later Ctrl+S resurrects deleted files at old paths | STATIC-PROVEN |
| TM-05 | MEDIUM | Data loss | Quit popup "Save and quit" skips untitled edited buffers and ignores `saveFileContainer` failures | STATIC-PROVEN |
| TM-06 | MEDIUM | UX / input lockout | Popup registered with `strong_focus` even when `newwin` fails → invisible popup swallows all keys on `LINES<25`/`COLS<25` (language popup via status-bar click); Enter can apply a language change | STATIC-PROVEN |
| TM-07 | MEDIUM | UX | FEW widen unbounded (+ no re-clamp on resize) → editor windows created fully off-screen | STATIC-PROVEN |
| TM-08 | MEDIUM | Robustness | No atexit/signal handler → crash leaves terminal with mouse/SGR/paste/kitty modes + raw on (broken until `reset`) | STATIC-PROVEN (absence) |
| TM-09 | MEDIUM | Logic / render | `countStringFrame` never resets `*current_column` on soft wrap → wrong `offset_x` in signature popup (wmove fails, content misplaced; feeds TM-01) | STATIC-PROVEN |
| TM-10 | LOW | Build landmine — lead #2 | Dead `#else` branch references undeclared vars → won't compile if `SIMULATED_CURSOR` undefined; `move_physical_cursor` dead | STATIC-PROVEN |
| TM-11 | LOW | Render | `ftw` never erased between repaints → ghost text on shortened/ragged lines (deleted text appears to persist) | STATIC-PROVEN |
| TM-12 | LOW | Render | Status bar: char-count width (wide=1), negative/overflow `wmove`, unbounded left string | STATIC-PROVEN |
| TM-13 | LOW | Input (transport) | 20 ms per-byte timeout (comment promises 100 ms) splits UTF-8/CSI on fragmented input → mojibake/garbage keys | SUSPECT — pty/degraded-link test needed |
| TM-14 | LOW | Dead feature / UB | Buttons 8/9 masks need bits ≥35 but `bstate` is 32-bit; works only via gcc/x86 shift-masking UB; app's 64-bit fallbacks dead | STATIC-PROVEN |
| TM-15 | LOW | UX | Gutter click without diagnostic marker falls through → cursor jumps to viewport left edge | STATIC-PROVEN |
| TM-16 | LOW | Cosmetic | Wide-char edge replacement keeps `size=2` (`// size = 1;`) → column overshoot, `>` misplaced | STATIC-PROVEN |
| TM-17 | LOW | Dead code | Synthesized BUTTON4/5 releases discarded; per-event/per-repaint stderr debug prints; commented-out outside-click popup close | STATIC-PROVEN |
| TM-18 | LOW | UX | Popup height `min(getmaxy(ftw)-y, prefered)` = 0 on last editor row → popup silently missing/empty | STATIC-PROVEN (height); newwin result fail-or-empty |
