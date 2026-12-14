# Alwide INPUT PIPELINE reference (keyboard + mouse)

Verified against **branch `fix/terminal-ui` @ `2acfdd9`** (TM-15 revert), 2026-12-13.
Every anchor below is a **function name / code snippet** (catalog line numbers are historic — do not trust them).
All statements were re-read from the CURRENT working tree.

> **HEADLINE WARNING (stale premises in the pre-loaded change list):**
> **CO-18, CO-07 (stall-deadline part) and CO-04 are NOT in this checkout.** They live on the
> unmerged `fix/core-cli` branch (`a988e4b`, `55af08d`, `fbe790a`). The current code still has:
> unconditional nav-history recording (CO-18 phantom-entry bug live), a 100 ms-gap-abortable paste
> drain with silent 4 MB truncation (pre-CO-07), and zero-timeout clipboard-poll busy-spin (pre-CO-04).
> Details in §5. Everything else on the list (TM-15 revert, TM-03, TM-17, TM-14, TM-13, CO-06 refusal)
> **is** verified in HEAD.

---

## 1. ASCII pipeline graph

### 1.1 Top-down main flow

```
PTY / terminal bytes
 │  Init modes (term_handler.c:gui_initNCurses): set_escdelay(25); raw(); keypad; noecho;
 │  curs_set(0); mousemask(0,NULL); keyok(KEY_MOUSE,FALSE); timeout(TIME_OUT_DELAY=20ms);
 │  printf "\033[?1003h\033[?1006h\033[?2004h\033[5 q"   (all-motion SGR mouse, SGR encoding,
 │  bracketed paste, beam cursor); kitty_enable() ("\033[=1u", flags 1+2).
 │  NOTE: mousemask(0)+keyok(KEY_MOUSE,FALSE) => ncurses NEVER delivers KEY_MOUSE;
 │  the app parses SGR/X10 mouse itself. The KEY_MOUSE branch in readNextInput is dead code.
 ▼
┌───────────── L1  main loop (src/main.c) ─────────────────────────────────────┐
│ while(true): runPostProcessing(&ctx); runGuiUpdate(&ctx);                     │
│ read_input: key = readNextInput(&ctx); logInput(key);  [stderr, every key]   │
└─────────────┬─────────────────────────────────────────────────────────────────┘
              ▼
 L2  readNextInput (editor_input.c)
     getRawByte(): ctx->peek_c set? ──yes──> consume peek_c   (raw-BYTE channel;
       │no                                   CO-06: packed keys round-trip exactly
       ▼                                    through normalize_legacy's keyname()-NULL
     getch()  (20 ms idle timeout)          fallback — see §5 CO-06)
       │
       ├─ ERR ────────────────────────────────────────> return ERR  (loop: EVENT_READ_INPUT)
       ▼
     byte c
       ├─ c == 27 ──yes──> L3 parseEscapeSequence [TM-13: timeout(100) around the whole
       │                     parse, restore timeout(20) after]
       │                     kitty_parse_sequence (kitty_protocol.c):
       │                       ├─ no 2nd byte within 100ms ──────> ESC (K_SPECIAL(0,27))
       │                       ├─ 2nd byte CR/LF ────────────────> Shift+Enter (H_KEY_SHIFT_ENTER)
       │                       ├─ 2nd byte other ─────────────────> ESC, 2nd byte -> ctx->peek_c
       │                       ├─ CSI/SS3 body read to terminator (A–Z a–z ~), 100ms/byte:
       │                       │    ├─ buf starts '<'  → SGR mouse (see §1.2)
       │                       │    ├─ legacy "\033[M"+3 bytes → X10 mouse (see §1.2)
       │                       │    ├─ "~" p1=200/201 → H_KEY_PASTE_START / H_KEY_PASTE_END
       │                       │    └─ other ANSI/kitty keys → kitty_translate_event
       │                       │         (release filter: only modifier-key & Ctrl releases pass;
       │                       │          functional keys → K_SPECIAL(mods,key)[|K_FLAG_RELEASE])
       │                       └─ premature end → key -2 (swallowed as garbage)
       │                     parse fail → key ERR → falls into Tier 2 below
       │no / ERR
       ├─ c == KEY_MOUSE → H_KEY_MOUSE          (DEAD under keyok(KEY_MOUSE,FALSE))
       ├─ high byte (c&0x80, c<=255) → manualUtf8Decode
       │     [TM-13: 100ms per continuation byte; DM-07: rejects >U+10FFFF, surrogates,
       │      overlong forms → ERR]
       │     └─ ERR → normalize_legacy(c)        (Tier-3 designed fallback: raw byte
       │                                          re-inserted as its Latin-1 codepoint)
       └─ else → normalize_legacy(c)  (key_management.c)
             Tier 1: ncurses shifted keys (KEY_BTAB/KEY_SRIGHT/...) → K_SPECIAL(SHIFT,..)
             Tier 2: ctrl bytes 0–31 (except 9/10/13) → K_SPECIAL(CTRL, base); 27→H_KEY_ESCAPE
             Tier 3: 9→TAB, 10/13→ENTER, 127→K_SPECIAL(0,KEY_BACKSPACE);
                     c>255 → keyname() parse (kUP/kDN/... + trailing-digit mods) else
                             K_SPECIAL(0, c)  ← CO-06 round-trip path
                     else   → printable byte as-is
       ▼
     key == H_KEY_MOUSE ? ──yes──> L5 processMouseInput (editor_input.c)
       │                            · detectComplexMouseEvents (key_management.c):
       │                              press+release in one event → CLICKED;
       │                              RELEASED/PRESSED within TIME_BETWEEN_EVENT=200ms at same
       │                              xy → CLICKED; within 2×200ms → DOUBLE_CLICKED;
       │                              TM-17(a): synthesized BUTTON4/5 releases REMOVED (dead code)
       │                            · drag coalescing: while mouse_drag && bstate==NO_EVENT_MOUSE
       │                              (== REPORT_MOUSE_POSITION == 1<<28): peek timeout(0);
       │                              motion → overwrite m_event, keep coalescing;
       │                              press/release → stop & process; non-mouse key → peek_c, stop
       ▼no
 L4/L6  runBackgroundProcess(&ctx, &key)  (editor_state.c → editor_lsp.c)
        handleLspServers: LSP_dispatchOnReceive loop over every server
          ├─ a response dispatches (e.g. goto → jumpToLocation → openNewFile)
          │     → ctx->refresh_local_vars = true
          └─ key == ERR (nothing pending) → *key = ONLY_REPAINT_INPUT
        refresh_local_vars ? ──yes──> runPostProcessing(&ctx)   [TM-03]
          │                             ★ FALL THROUGH to dispatchInput with the
          │                             already-read key (no `continue`, peek_c
          │                             untouched) — the key is NOT eaten when a
          │                             background LSP refresh jumps the loop.
          ▼no
 L7  dispatchInput(ctx, key)  (editor_input.c)
       ctx->force_quit ? ──yes──> EVENT_QUIT
       key == ERR ?     ──yes──> EVENT_READ_INPUT
       snapshot prev_loc = getActiveNavigationLocation()   (nav history, L14)
       ▼
       ┌─ pipeline (first true wins) ─────────────────────────────────────────┐
       │                                                                      │
       ├─ L8 runInternalLogic?  (editor_input.c)                            │
       │    ├─ Ctrl+Q ────────> act_Quit (editor_actions.c):                │
       │    │     close-popup active → false (let popup handle it)          │
       │    │     save-as popup active → false (idem)                       │
       │    │     quit popup active → EVENT_QUIT                            │
       │    │     any edited buffer → open quit popup, EVENT_CONTINUE       │
       │    │     else → EVENT_QUIT                                         │
       │    ├─ H_KEY_PASTE_START → act_BracketedPaste (editor_actions.c):   │
       │    │     timeout(100); drain getch() until "\033[201~" end marker  │
       │    │     ★ or ERR (a >100ms gap aborts the drain — CO-07's 2s      │
       │    │       progress-reset stall deadline is NOT in this HEAD)       │
       │    │     strip control bytes (keep \t, 0x20–0x7E; CRLF→LF);        │
       │    │     4 MB cap SILENT (CO-19/CO-07 drop-counters not merged);   │
       │    │     route result:                                             │
       │    │       hasFocusedTPW (any visible strong_focus TPW, incl.      │
       │    │         notifications!) → dispatchInputToTPW per codepoint    │
       │    │       else if focused_panel==PANEL_EDITOR → close EDW popup,  │
       │    │         delete selection, insert at cursor                    │
       │    │       else (explorer focused, no TPW) → SILENT DROP           │
       │    │     → EVENT_CONTINUE                                          │
       │    ├─ H_KEY_PASTE_END → EVENT_READ_INPUT (normally eaten by drain) │
       │    ├─ ONLY_REPAINT_INPUT → gui_updateGUI, EVENT_CONTINUE           │
       │    └─ BEGIN_MOUSE_LISTEN / MOUSE_IN_OUT / H_KEY_RESIZE             │
       │         → act_Resize (TM-07 FEW width clamp), EVENT_CONTINUE       │
       │no                                                                  │
       ├─ L9 handlePopupInput?  (editor_input.c)                            │
       │    ├─ dispatchInputToTPW (click_handler.c) — TPW list, newest first:│
       │    │    for each visible popup with on_input:                      │
       │    │      mouse: in_window = isClickInsideWindow(popup->tpw, m)    │
       │    │      (keyboard OR mouse-in-window):                           │
       │    │        closable && (ESC | Ctrl+[) → gui_closeTPW, CONSUME     │
       │    │        on_input(popup,key,m,payload) true → CONSUME           │
       │    │      (mouse OUT-of-window):                                   │
       │    │        closable && BUTTON1_PRESSED → gui_closeTPW,            │
       │    │          return FALSE (★ NOT consumed — event falls through   │
       │    │          to the editor; precedent for the §6 scroll change)   │
       │    │      if (popup->strong_focus) → return TRUE (CONSUME)         │
       │    │        ★★ GATE-A for the search-popup-scroll example (§6)     │
       │    │    ALL TPWs are strong_focus (gui_createToplevelPopup default;│
       │    │    gui_setTPWStrongFocus exists but is NEVER called):         │
       │    │    notifications included → they swallow EVERY key while      │
       │    │    visible (on_input returns false, strong_focus still true)  │
       │    └─ gui_handlePopupInput (pow.c) — EDW internal popup (show_pow):│
       │         show_pow==false/NULL → false (fall through)                │
       │         mouse outside pow rect → false (fall through)              │
       │         COMPLETION  → gui_handleCompletionInput: in-pow mouse      │
       │              consumed (wheel = list offset; click selects;         │
       │              CLICKED executes action/completion + close);          │
       │              UP/DOWN move, ENTER/TAB execute+close; else false     │
       │         GOTO_CHOICE → gui_handleGotoChoiceInput: same shape        │
       │         SIGNATURE_HELP → false (editor typing drives updates)      │
       │         DIAGNOSTICS / HOVER_DIAGNOSTICS → false (NOT consumed here)│
       │no                                                                  │
       ├─ L11 gui_handleFEWKeyboardInput?  (few.c)                          │
       │    focused_panel != PANEL_FILE_EXPLORER → false                    │
       │    explorer focused: hjkl/arrows move selection; ENTER/space open; │
       │      'a'/Ctrl+Enter, 'r', 'x'/Del → explorer context popup;        │
       │      F5/'R' reload; ESC → PANEL_EDITOR; default: CONSUME           │
       │    H_KEY_MOUSE → return FALSE (fall through to mouse routing)      │
       │no                                                                  │
       ├─ K_IS_SPECIAL(key) ──yes──> L12 runSpecialKeyHandler (editor_input.c)
       │    H_KEY_MOUSE → handleClick (see §1.2), EVENT_READ_INPUT          │
       │    ~40 hotkeys (see §4.2); default → logInput, EVENT_READ_INPUT    │
       │no                                                                  │
       └─ L13 handleCharInsertion (editor_input.c)                          │
            printable codepoint; ignores other controls; deleteSelection;   │
            auto-pairs or insertChar + saveAction; setDesiredColumn;        │
            pow_owner==DIAGNOSTICS → gui_closeEDWPopup; on-type formatting  │
            + signature/completion asks; EVENT_CONTINUE                     │
       └────────────────────────────────────────────────────────────────────┘
       ▼
 L14  if (valid_prev) handleNavigationHistoryEvent(ctx, &prev_loc, key)
      ★ UNCONDITIONAL in this HEAD — runs even for popup/FEW-consumed keys.
      ★ CO-18's `popup_consumed` skip (a988e4b, fix/core-cli) is NOT merged here:
      typing in the search popup still starts a nav typing session at the FILE
      cursor and can push a phantom back-stack entry. See §5.
      ▼
 L15  return ret_action → main loop:
        EVENT_QUIT → end; EVENT_READ_INPUT → repaint if needed, else goto read_input;
        EVENT_CONTINUE → full loop (runPostProcessing + runGuiUpdate + re-read)
        (render itself: editor_state.c:runPostProcessing viewport follow/parse,
         editor_render.c:runGuiUpdate → term_handler.c:gui_repaintGUI → doupdate)
```

### 1.2 Mouse sub-graph (`handleClick`, click_handler.c)

```
handleClick(ctx)
  ├─ BUTTON8_PRESSED? ──yes──> navigateBack(ctx)      [TM-14: press-only bit; STOP]
  ├─ BUTTON9_PRESSED? ──yes──> navigateForward(ctx)   [STOP]
  ├─ BUTTON1_PRESSED && !mouse_drag → mouse_drag = true
  ▼
  routing (focus_w is STICKY: reset only on BUTTON1 release/CLICKED):
    click_in_explorer = (m.x < begx(lnw) && focus_w==NULL) || (few!=NULL && focus_w==few)
    click_in_tabs     = (m.y < ofw_height && focus_w==NULL) || (ofw!=NULL && focus_w==ofw)
    explorer checked FIRST, then tabs, else editor
  │
  ├─ explorer ──> handle_file_explorer_interaction:
  │     B1/B3 press → focus_w=few, focused_panel=PANEL_FILE_EXPLORER
  │     handleFileExplorerClick (click_handler.c):
  │       wheel up/left  → few_y_offset -= SCROLL_SPEED(2)   [shift or B6: widen +1, TM-07 clamp]
  │       wheel down/right→ few_y_offset += 2                [shift or B7: narrow -1]
  │       B3 press → select row + gui_openExplorerContextPopup
  │       B1 press → select row
  │       B1 DOUBLE_CLICKED → toggle folder / open file (open sets PANEL_EDITOR)
  │
  ├─ tabs ──> handle_opened_files_interaction:
  │     B1 press → focus_w=ofw; handleOpenedFileClick:
  │       wheel up/left/down/right → current_file_offset ∓/± (gui_updateOFW)
  │       B1 press → find_clicked_tab_index: "< | " scroll-back zone (offset>0),
  │                 right-edge overflow shifts offset, else switch file
  │       drag (bstate==NO_EVENT_MOUSE && mouse_drag) → swap tabs (reorder)
  │
  └─ editor ──> handle_editor_interaction:
        B1 press → focus_w=ftw, focused_panel=PANEL_EDITOR (+ gui_updateFEW if panel!=EDITOR)
        handleEditorClick (click_handler.c), in order:
        ① sbw (status bar) hover tracking → repaint on hover change
        ② inside sbw? → B1 press: on " < " button → gui_switchFEW + gui_switchOFW
                        else → gui_openLanguageSelectPopup;  ★ then RETURN —
                        wheel/other events over sbw are IGNORED here
        ③ clamp m.y to ftw top
        ④ inside lnw (gutter)? → handle_editor_lnw_interaction:
             row has LSP marker + diag:
               B1 CLICKED → (completion open? destroy+close) cursor→diag pos,
                            askCodeAction → return true (CONSUME)
               other events (e.g. B3, wheel) → gui_showDiagnostic → return true (CONSUME)
             ★ TM-15 REVERT (2acfdd9): non-marker row → returns FALSE →
               FALLS THROUGH to handle_editor_cursor_action (cursor placed on the
               clicked row). "lnw consumes everything" is GONE — do not re-add it.
               (Quirk kept: wheel over a MARKER row opens the diagnostic popup
               instead of scrolling — see §5 gotcha list.)
        ⑤ handle_editor_cursor_action: drag → extend selection (+close EDW popup);
           B1 press → place cursor (+close popup); B1 DOUBLE → selectWord (+close popup)
        ⑥ handle_editor_scrolling: wheel up/left/down/right → screen_y/screen_x
           ∓/± SCROLL_SPEED(2), shift = horizontal; clamped; gui_updateEDW
        ⑦ inside ftw? → handle_editor_content_interaction: record lastMousePosition;
           Ctrl+B1 CLICKED → LSP_requestGoto; Ctrl hover → request/resume hover popup
           else if show_pow && owner ∈ {DIAGNOSTICS, HOVER_DIAGNOSTICS}
             → gui_closeEDWPopup   [TM-17(c): real close, outside-event dismiss]
  cleanup: B1 RELEASED or CLICKED → focus_w = NULL; mouse_drag = false
```

---

## 2. Layer-by-layer table

| # | Layer | File : function (content anchor) | Consumes | Passes down | Exceptions / notes |
|---|-------|----------------------------------|----------|-------------|--------------------|
| L0 | Terminal mode setup | `term_handler.c:gui_initNCurses` | — | — | `?1003h ?1006h ?2004h` + kitty `=1u`; `mousemask(0)`+`keyok(KEY_MOUSE,FALSE)` (ncurses never decodes mouse); idle timeout 20 ms (`TIME_OUT_DELAY`); escdelay 25 |
| L1 | Event loop | `main.c` (`read_input:` label, `loopEnd` switch) | loop control | L2…L15 | `EVENT_READ_INPUT` → re-read without render; `EVENT_CONTINUE` → full loop; `EVENT_QUIT` → `end:` |
| L2 | Byte read / peek | `editor_input.c:readNextInput` + `getRawByte` | one byte (or `peek_c`) | L3/L4 | `peek_c` is a raw-byte channel; CO-06 round-trip holds via `normalize_legacy` `keyname()`-NULL fallback |
| L3 | Sequence decode | `editor_input.c:parseEscapeSequence` / `manualUtf8Decode`; `kitty_protocol.c:kitty_parse_sequence` / `kitty_translate_event` | ESC-led sequences, UTF-8 multibyte | unified key | **TM-13**: `SEQUENCE_ASSEMBLY_TIMEOUT` 100 ms per assembly byte (idle stays 20 ms); DM-07 value rejects; release filter in translate |
| L4 | Legacy normalization | `key_management.c:normalize_legacy` | single bytes | unified key | 3 tiers; `c>255` → `keyname()` parse else `K_SPECIAL(0,c)`; undecodable high bytes → Latin-1 re-insert (designed fallback) |
| L5 | Mouse preprocess | `editor_input.c:processMouseInput`; `key_management.c:detectComplexMouseEvents` | `H_KEY_MOUSE` | `H_KEY_MOUSE` + filled `ctx->m_event` | click/double synthesis (200 ms / 400 ms windows); drag coalescing over `NO_EVENT_MOUSE`(=1<<28=`REPORT_MOUSE_POSITION`); **TM-17(a)** synthetic wheel releases removed |
| L6 | Background / LSP timing | `editor_state.c:runBackgroundProcess`; `editor_lsp.c:handleLspServers`; `main.c` TM-03 block | pending LSP responses | key (possibly rewritten to `ONLY_REPAINT_INPUT`) | **TM-03**: on `refresh_local_vars`, run `runPostProcessing` NOW and fall through with the already-read key |
| L7 | Dispatch | `editor_input.c:dispatchInput` | one key | pipeline stage | `force_quit`/`ERR` short-circuits; snapshots `prev_loc` BEFORE pipeline |
| L8 | Internal logic | `editor_input.c:runInternalLogic`; `editor_actions.c:act_Quit` / `act_BracketedPaste` / `act_Resize` | Ctrl+Q, paste markers, repaint, resize | — | paste drain = `timeout(100)` + break-on-ERR (pre-CO-07); paste routing: focused TPW → per-char TPW dispatch, editor panel → insert, explorer → silent drop |
| L9 | Popup routing | `editor_input.c:handlePopupInput`; `click_handler.c:dispatchInputToTPW`; `pow.c:gui_handlePopupInput` (+`gui_handleCompletionInput`/`gui_handleGotoChoiceInput`) | keys for focused TPW; in-pow mouse for COMPLETION/GOTO | rest | out-of-window left-press closes closable TPW **without consuming**; `strong_focus` swallows everything else; **every TPW is strong_focus** (incl. notifications) |
| L10 | (folded into L9) | — | — | — | DIAGNOSTICS/HOVER/SIGNATURE pow do NOT consume → fall through |
| L11 | Explorer keyboard | `few.c:gui_handleFEWKeyboardInput` | all keys while `PANEL_FILE_EXPLORER` except mouse | mouse (`return false`) | default consumes; ESC returns focus to editor |
| L12 | Special keys / mouse | `editor_input.c:runSpecialKeyHandler`; `click_handler.c:handleClick` + sub-handlers | `H_KEY_MOUSE` + ~40 hotkeys | — | side buttons 8/9 first (**TM-14** press-only); focus-sticky routing; **TM-15 revert** gutter fall-through; sbw early-return |
| L13 | Char insertion | `editor_input.c:handleCharInsertion` | printable codepoints | — | closes DIAGNOSTICS pow; auto-pairs; LSP on-type asks |
| L14 | Nav history | `navigation_history.c:handleNavigationHistoryEvent` | every key (HEAD: unconditional) | — | Ctrl+U/P skipped; file-switch push; typing sessions (3 s gap, significance gate row>1/col>10); **CO-18 skip NOT merged** |
| L15 | Post-process / render | `editor_state.c:runPostProcessing`; `editor_render.c:runGuiUpdate`; `term_handler.c:gui_repaintGUI` | dirty flags | — | viewport follows cursor; pow re-anchors (`gui_adaptEDWPopup`); tree reparse |

Layer count: **16 rows (L0–L15, L10 folded into L9)** — 15 functional layers.

---

## 3. Mouse matrix (current HEAD behavior)

Legend: **H** = handled/consumed by target; **F** = falls through to next layer (listed); **I** = ignored (no state change).
"TPW" = any toplevel popup (search/save-as/quit/close/language/explorer popups/notifications) — all `strong_focus`.

| Event | Gutter lnw | Text ftw | Explorer few | Tabs ofw | Status bar sbw (+ " < " btn) | Completion/Goto pow | Diag/Hover pow | TPW popup | Notification |
|---|---|---|---|---|---|---|---|---|---|
| **B1 press** | non-marker: **F**→ cursor placed on clicked row (**TM-15 revert**); marker row: H → non-left branch → **diagnostic popup** (the goto needs the CLICKED bit) | H: place cursor, close EDW popup | H: focus+select | H: focus+switch tab | H: press on button → toggle FEW+OFW / open language popup; then RETURN | H (select item) | F→ editor cursor path (pow not consumed) | H: in-window → popup on_input; out-of-window → close (closable) + **F** (not consumed) | out-window: close + **F**; in-window: H (swallowed) |
| **B1 click** (synth. press+release ≤200 ms) | marker row: H → cursor→diag pos + askCodeAction (if completion open: destroy+close first); non-marker: F→cursor | H: place cursor | H: select (press path already ran) | H: switch | H (same as press) | H: CLICKED executes action/completion + close | F | H / close+F as press | in-window H |
| **B1 double-click** | non-marker: F→ selectWord via cursor path (double handled in `handle_editor_cursor_action`) | H: selectWord | H: toggle folder / open file | I | I | H: select | F | I (catch-all consumes keyboard only; mouse double has no handler → `strong_focus` swallows) | swallowed |
| **B1 drag/move** (`NO_EVENT_MOUSE`) | F→ extend selection (drag branch) | H: extend selection, close popup | I (motion ignored) | H: tab reorder (swap) | I | I (bstate!=0 guard skips; completion mouse branch `return true` anyway → swallowed if in-pow) | F | swallowed (strong_focus) | swallowed |
| **B1 release** | cleanup only (focus=NULL, drag=false) | cleanup only | cleanup only | cleanup only | cleanup | — | — | — | — |
| **B2 (middle)** | I | I | I | I | I | I | I | swallowed | swallowed |
| **B3 press/click** | marker row: H (non-left → `gui_showDiagnostic`); non-marker: F | I (no right handler) | H: select + open explorer context popup | I | I | swallowed/ignored | F | swallowed | swallowed |
| **B4/B5 wheel ±** | marker row: **H → opens diagnostic popup (no scroll!)**; non-marker: **F**→ editor vertical scroll | H: vertical scroll (screen_y ±2, clamped) | H: few_y_offset ±2 | H: tab offset shift | **I** (sbw early-return) | H: list offset scroll | F→ editor scroll path (+ outside-ftw closes pow, TM-17(c)) | **swallowed both in- and out-of-window** (Gate-A `strong_focus`; Gate-B search catch-all — §6) | swallowed |
| **B6/B7 wheel horiz** | F→ editor horizontal scroll | H: horizontal scroll (shift+B4/5 also horizontal) | H: resize width ±1 (TM-07 clamp `COLS-20`) | H: offset shift | I | I | F | swallowed | swallowed |
| **Shift+wheel** | F→ editor horizontal | H: horizontal | H: resize | I | I | — | F | swallowed | swallowed |
| **B8 press** | H: `navigateBack` (early, before routing) — **unless swallowed by a strong_focus TPW first** | same | same | same | same | swallowed by TPW | same | swallowed by TPW | swallowed |
| **B9 press** | H: `navigateForward` (idem) | same | same | same | same | swallowed | same | swallowed | swallowed |

Notes:
- BUTTON8/9 bits are redefined to 29/24 (`key_management.h`, **TM-14**) and SGR-gated to press events (`kitty_protocol.c`: `terminator == 'M'` check for base 128/129). The legacy X10 path sets them unconditionally (no M/m distinction there).
- Wheel bytes: SGR `button 64/65/66/67` (+32/16/8 modifier bits). Motion = button 32–35 → `REPORT_MOUSE_POSITION` only.
- `handle_editor_scrolling` runs for ANY event reaching it (wheel is the only producer of B4–7 bits) — position is irrelevant inside the editor branch, so wheel over gutter OR text scrolls the editor (marker-row gutter is the exception above).
- Focus stickiness: `focus_w`/`focused_panel` survive wheel and motion events; only B1 release/CLICKED clears `focus_w`. `focused_panel` additionally only flips back via editor click, ESC-in-explorer, or file open — after clicking the explorer, keyboard stays in explorer mode until then.

---

## 4. Keyboard routing

### 4.1 Routing order (per key, after decode)

1. `force_quit` → quit. `ERR` → re-read.
2. **runInternalLogic**: Ctrl+Q (`act_Quit` guards), `H_KEY_PASTE_START/END`, `ONLY_REPAINT_INPUT`, resize/listen keys.
3. **handlePopupInput**: TPW chain (newest first; `strong_focus` gate) → EDW pow chain.
4. **gui_handleFEWKeyboardInput** (only when `focused_panel == PANEL_FILE_EXPLORER`; mouse → false).
5. `K_IS_SPECIAL` → **runSpecialKeyHandler**; else **handleCharInsertion**.
6. `handleNavigationHistoryEvent` — unconditional (HEAD).

### 4.2 Hotkeys (runSpecialKeyHandler, current)

| Key | Action | Key | Action |
|---|---|---|---|
| Ctrl+Q | quit (L8 `act_Quit`; the L12 `EVENT_QUIT` case is normally shadowed) | Ctrl+C / Ctrl+X / Ctrl+V | copy / cut / paste (clipboard) |
| Ctrl+Z / Ctrl+Y | undo / redo | Ctrl+A | select all |
| **Ctrl+U / Ctrl+P** | **navigateBack / navigateForward** (nav history) | **Ctrl+F** | **act_Search → search popup** |
| Ctrl+W | close buffer (`act_CloseBuffer`, DM-01 popup guard) | Ctrl+S | `act_SaveNoneStatus` (untitled → save-as popup) else `act_Save` |
| Ctrl+R | format (LSP) | Ctrl+Space | completion popup |
| Ctrl+E | toggle explorer (`gui_switchFEW`) | Ctrl+B | toggle sidebar/status bar (`gui_switchSBW`) |
| Ctrl+L | toggle tabs (`gui_switchOFW`) | Ctrl+_ / Ctrl+Shift+: | toggle comment |
| Arrows / Ctrl+h j k l | move | Shift+arrows | select-move |
| Ctrl+arrows | word move/select | Ctrl+Shift+arrows | word-select / prev-next file |
| Home/End (+Ctrl+;) | begin/end | Shift+End | select-to-end |
| Enter / Shift+Enter | newline (Shift+Enter → goToEnd first) | Tab / Shift+Tab | indent / deindent |
| Backspace / Suppr / Ctrl+H / Ctrl+Del | delete backward | Ctrl+D | delete line |
| ESC / Ctrl+[ | `act_Dismiss` (close EDW popup + deselect) — after TPW/pow had their chance | | |

### 4.3 Per-target keyboard behavior

- **Editor (normal)**: table above + printable insertion (L13). Typing closes DIAGNOSTICS pow (`handleCharInsertion`); movement closes SIGNATURE_HELP pow; ENTER on COMPLETION/GOTO pow is consumed by the pow handler BEFORE the editor sees it.
- **Search popup** (`input_search_popup`): Ctrl+G toggles case-sensitivity (+incremental search); ENTER = find next; Ctrl+P = find prev; everything else → `tb_handleKey` (text cursor/selection/undo/copy/cut/paste on the query buffer) then **catch-all `return true`** (consumes all other keys incl. mouse — §6). ESC/Ctrl+[ closes via the generic `closable` path in `dispatchInputToTPW`.
- **Save-as popup**: Enter/Ctrl+S → `act_SaveAsCommit` (empty name → warning, popup stays); Esc/Ctrl+Q/Ctrl+[ → cancel continuation `done(ctx,i,false)`; `tb_handleKey` delegation; catch-all. **`closable=false`** (explicit) so the generic esc/outside-click path cannot bypass the cancel callback.
- **Quit popup**: `q` cancel; Ctrl+S save-and-quit (untitled → save-as chain first); Ctrl+Q quit-without-saving; catch-all. **Close-buffer popup**: Ctrl+S / `d` / `q` (+Ctrl+Q); catch-all.
- **Language popup**: q, Up/Down (wrap), Enter apply; mouse rows select/apply; catch-all.
- **Explorer popups** (context/input/confirm): option navigation + Enter; mouse button rows hover/click (input/confirm popups); context popup returns false for out-of-range mouse (moot under `strong_focus`); input/confirm catch-all consume.
- **Explorer focus (few)**: see L11 — hjkl/arrows/enter/space/a/r/x/F5/ESC; **all other keys consumed** (final `return true`), mouse falls through.
- **Notifications**: `input_notification_popup` returns false always, but `strong_focus=true` → **every key is swallowed while a notification is visible** (2–12 s by level); ESC closes it (consumed); out-window left-click closes it without consuming.

### 4.4 Special sequences

- **ESC alone**: kitty parser waits 100 ms for a second byte; none → `H_KEY_ESCAPE`. TPW `closable` popups consume ESC to close themselves first; otherwise `act_Dismiss`.
- **Bracketed paste** (`?2004h` on): `\033[200~`→`H_KEY_PASTE_START` → `act_BracketedPaste` raw-drains until `\033[201~` (100 ms/byte timeout, abort on ERR) — **current HEAD aborts on any >100 ms gap** (CO-07's 2 s progress-reset deadline unmerged) and truncates silently at 4 MB. Residual bytes after an abort go through the NORMAL decode pipeline (control-byte commands — the pastejacking class CO-07 fixed on the other branch).
- **Ctrl+V** (unbracketed): `act_Paste` → clipboard helper (`loadFromClipBoard`) — helper poll is still **zero-timeout busy-spin** in HEAD (CO-04 unmerged).
- **Kitty extended**: flags 1+2 enabled; releases filtered in `kitty_translate_event` (only modifier-key and Ctrl release events pass, flagged `K_FLAG_RELEASE`); functional keys → `K_SPECIAL`.
- **Side buttons 8/9**: SGR base 128/129, press-only gate (TM-14), bits 29/24; handled at the TOP of `handleClick` (before popup-independent routing, but AFTER popup routing in `dispatchInput`).
- **TM-13 assembly timeout**: 100 ms (`SEQUENCE_ASSEMBLY_TIMEOUT`) around `kitty_parse_sequence` and UTF-8 continuation reads; idle poll stays 20 ms. Fragmented CSI bodies / multibyte chars survive; fragmented PASTES do not (paste drain uses its own 100 ms timeout).

---

## 5. Exceptions & gotchas (recent TM/CO touches — current state)

| ID | Pre-loaded claim | Current-HEAD verdict | One-liner (so you don't re-break it) |
|----|------------------|-----------------------|--------------------------------------|
| **TM-15 revert** (`2acfdd9`, HEAD) | lnw non-scroll clicks fall through to `handle_editor_cursor_action` | ✅ VERIFIED | Gutter clicks on non-marker rows place the cursor on the clicked row; `handle_editor_lnw_interaction` returns true ONLY for LSP-marker rows. User ruling 2026-12-13 — do NOT re-add "lnw consumes everything". |
| **CO-18** (`a988e4b`) | dispatchInput stage propagation; popup-consumed keys skip nav history | ❌ **NOT IN HEAD** (unmerged `fix/core-cli`) | `dispatchInput` calls `handleNavigationHistoryEvent` unconditionally; typing in the search popup/rename box still pushes phantom back-stack entries (Ctrl+U no-op/jarring jump). The `popup_consumed` gate exists only on the other branch. |
| **CO-07** (`55af08d`) | paste drains to END marker **or 2 s progress-reset stall deadline** | ⚠️ **PARTIAL — not in HEAD** | HEAD `act_BracketedPaste`: drain-until-`201~` exists, but the deadline is a fixed `timeout(100)` + break-on-ERR (a >100 ms gap aborts the drain; residual control bytes hit the normal pipeline). No truncation warning, no explorer-focus paste notification (silent drop). |
| **TM-03** (`620ece6`, HEAD) | key typed during LSP-response arrival is not eaten | ✅ VERIFIED | `main.c`: on `refresh_local_vars`, `runPostProcessing` runs NOW and the loop FALLS THROUGH to `dispatchInput` with the already-read key; `peek_c` untouched. |
| **TM-17** (`781e145` + `90c5f95` restore, HEAD) | synthesized BUTTON4/5 releases removed (dead code); outside-click closes diag/hover via real `gui_closeEDWPopup`; per-repaint stderr prints + `printEventList` **restored per user ruling 2026-12-13** | ✅ VERIFIED | `detectComplexMouseEvents` TM-17(a) comment + restored print block at function top; `handleEditorClick` else-branch TM-17(c). `printEventList` + `print EDW/FEW/OFW/TPW` are LIVE again (debug builds redirect stderr→alwide.log). Residual stderr noise NOT covered by TM-17: `main.c` `logInput` (every key) and `pow.c:gui_resumeHoverInformation` prints remain. |
| **CO-06** | REFUSED — packed keys round-trip via `normalize_legacy` keyname()-NULL fallback | ✅ CONSISTENT (no code change) | `peek_c` stays a raw-byte channel; `K_SPECIAL(0, c)` re-ORs the flag — round-trip exact. If that fallback ever gains a code-preserving path that strips flag/mods, CO-06 becomes live again (ready fix shape: separate `peek_key` slot — designed & reverted on the F4 branch). |
| **TM-14** (`a644f7a`, HEAD) | side buttons 8/9 = bits 29/24, press-only SGR gating | ✅ VERIFIED | `key_management.h` `#undef`+redefine; `kitty_protocol.c` `terminator=='M'` gates for base 128/129 (SGR). X10 legacy path sets them unconditionally (no release encoding there). Pinned by `tests/c/test_tm14_side_buttons.c`. |
| **CO-04** (`fbe790a`) | clipboard helper poll = 50 ms timeout + 2 s stall deadline | ❌ **NOT IN HEAD** (unmerged) | `clipboard_manager.c` still `poll(fds,1,0)` busy-spin while the child lives (event-loop freeze with a stalled xclip/wl-paste); `waitpid` error paths unchanged. |
| **TM-13** (`07102c9`, HEAD) | 100 ms sequence-assembly timeout; idle poll 20 ms | ✅ VERIFIED | `SEQUENCE_ASSEMBLY_TIMEOUT` around `kitty_parse_sequence` + `manualUtf8Decode` continuations; `TIME_OUT_DELAY` 20 ms idle. |

**Additional gotchas found in current code (not on the pre-loaded list):**

1. **Notifications swallow all input** while visible: TPW default `strong_focus=true`, `input_notification_popup` returns false, yet `dispatchInputToTPW`'s strong_focus check consumes the key anyway. Any `notifyUser` (save OK, LSP-18 info, …) locks keyboard for 2–12 s. `gui_setTPWStrongFocus` exists but is **never called** anywhere.
2. **Wheel over a gutter LSP-marker row opens the diagnostic popup instead of scrolling** (`handle_editor_lnw_interaction`'s non-left branch fires for any mouse event on a marker row).
3. **Wheel over the status bar is ignored** (`handleEditorClick` sbw branch returns unconditionally after handling left-press).
4. **Paste routing uses `hasFocusedTPW`** — a visible *notification* counts as focused → bracketed paste gets dispatched per-char into the notification (swallowed). With explorer focused and no TPW, paste is **silently dropped**.
5. **`readNextInput`'s `KEY_MOUSE` branch is dead** (`keyok(KEY_MOUSE,FALSE)`); all mouse arrives via self-parsed SGR/X10 into `ctx->m_event`.
6. **`dispatchInputToTPW` out-of-window left-press close returns FALSE** (event continues to the editor) — the only non-consuming mouse path today; the §6 change should follow this precedent.
7. **`runSpecialKeyHandler`'s Ctrl+Q case** (`return EVENT_QUIT`) is normally unreachable — `runInternalLogic`/`act_Quit` handles Ctrl+Q first and only defers to popups.
8. **Focus stickiness**: `focused_panel` stays `PANEL_FILE_EXPLORER` after `focus_w` is cleared (release/cleanup), so keyboard keeps navigating the explorer until an editor click / ESC / file open.
9. **Drag coalescing + `peek_c`**: non-mouse keys encountered mid-drag are stashed into `peek_c` packed — safe only via the CO-06 round-trip (gotcha 6 in the CO-06 row).
10. **Stale `tests/e2e/__pycache__/*.pyc`** for `test_co04/co06/co07/co18/tm15` exist from the other branch — those tests are NOT in this tree; don't chase them.

---

## 6. "Where to change" guide

### 6.1 EXAMPLE FIRST — "let the scroll stay available while the search popup is opened"

**Current trace of a wheel event (BUTTON4/5) with the search popup open:**

```
wheel SGR bytes → readNextInput → H_KEY_MOUSE (m_event filled, processMouseInput coalescing)
→ dispatchInput → runInternalLogic (no) → handlePopupInput → dispatchInputToTPW
```

Inside `dispatchInputToTPW` (click_handler.c), the search popup (newest TPW, visible, `strong_focus=true`, `closable=true`):

- **Wheel INSIDE the popup rect** (5×50 bottom-right): `in_window=true` → not ESC → `input_search_popup` (search_popup.c): no Ctrl+G/ENTER/Ctrl+P match → `tb_handleKey` returns **false** for `H_KEY_MOUSE` (mouse is not in its switch, `K_IS_SPECIAL` → not printable → falls to `return false`) → **catch-all `return true`** ⇒ **CONSUMED**. ★ **Gate-B**.
- **Wheel OUTSIDE the popup rect**: `in_window=false` → out-of-window branch: `closable && BUTTON1_PRESSED`? wheel is not a left press → no close → `if (popup->strong_focus) return true;` ⇒ **CONSUMED**. ★ **Gate-A**.

**Result today: 100 % of wheel events are swallowed while the search popup is open — neither the editor nor the popup scrolls.** The popup's query field is a single-line `TextBuffer` rendered with `renderTextBuffer(..., max_line_number=1)` — it has **no vertical scroll concept at all** (long queries move horizontally via the cursor/`desired_column`). "Scroll available" therefore means: let the wheel fall through to the editor's viewport (`handle_editor_scrolling`), which is meaningful because search hits already move the editor viewport (`moveScreenToMatchCursor`) behind the popup.

**Precise gates to modify:**

1. **Gate-A — `click_handler.c:dispatchInputToTPW`**, the `if (popup->strong_focus) { return true; }` block (and the out-of-window branch above it): let wheel-only mouse events return **false** (not consumed) before the strong_focus consumption — mirror the existing out-of-window-left-press precedent (`// we don't consume the mouse event.`). Gate on `key == H_KEY_MOUSE` **and** `bstate` carrying only `BUTTON4/5/6/7_PRESSED` bits. Placing this check in `dispatchInputToTPW` (rather than in the search popup) also fixes the case where a **notification is head-of-list** above the search popup (gotcha §5.1) — the loop swallows at the first strong_focus node regardless of which popup "owns" scrolling.
2. **Gate-B — `search_popup.c:input_search_popup`**, the trailing catch-all `return true` ("Consume any other key inputs..."): return **false** for wheel-only mouse events before the catch-all (so in-window wheels also escape).
3. No further change needed downstream: after fall-through the event goes `gui_handlePopupInput` (no pow / mouse-outside-pow → false) → `gui_handleFEWKeyboardInput` (`H_KEY_MOUSE → false`) → `K_IS_SPECIAL` → `runSpecialKeyHandler` → `handleClick` → position routing → `handle_editor_scrolling` (editor area) / explorer scroll / tab offset — the same as with no popup open. Wheel over sbw stays ignored (sbw early-return); wheel over a marker-row gutter still opens the diagnostic popup (gotcha §5.2 — decide whether that's in scope).

**Fall-through pitfalls (TM-15 / CO-18 style):**

- **TM-15 lesson**: the gutter fall-through is *intended* behavior (user ruling). Do not "fix" it while touching mouse routing, and do not solve this example by re-consuming mouse broadly — gate on wheel bits ONLY.
- **Do NOT extend the fall-through to BUTTON1**: a left-click falling through while the popup is open would place the editor cursor *under* the popup and (with CO-18 merged elsewhere) feed nav history. Keep click handling exactly as-is (out-window left-press → close + not-consumed already exists).
- **CO-18 lesson**: on THIS HEAD nav-history runs for every dispatched key, but wheel fall-through is nav-safe anyway (`is_edit_key(H_KEY_MOUSE)` is false and the wheel doesn't move the cursor → no typing-session push). If CO-18 is later merged, keep the new fall-through consistent with the `popup_consumed` skip (it will be skipped automatically since the pipeline no longer "handled" it).
- **Save-as popup invariant**: its `closable=false` + explicit Esc/Ctrl+Q cancel exists so continuations (`quit_save_as_done` etc.) learn about cancels. A wheel fall-through must not accidentally close it — wheel is not ESC and not a left press, so both existing guards stay intact; just don't add new close paths.
- **Notifications**: if you only patch `input_search_popup` (Gate-B) without Gate-A, notification-head-of-list still swallows the wheel — patch both, or patch only the dispatcher-level Gate-A + Gate-B.

**Tests that pin/touch current behavior here:**

- **No existing test pins search-popup wheel behavior** (grep of `tests/` for scroll/wheel/search-popup found none targeting this path) — a new e2e is needed, not an update. Pattern for raw SGR bytes: `tests/e2e/test_tm07_explorer_widen_cap.py` (`WHEEL_LEFT = b"\x1b[<66;5;10M"`) and `tests/e2e/test_tm14_side_button_navigates_back.py` (`os.write(s.pty_fd, b"\x1b[<128;60;2M")`); wheel-up = `\x1b[<64;x;yM`, wheel-down = `\x1b[<65;x;yM`. Suggested discriminator: open a long file, Ctrl+F, wheel over the editor area, assert `screen_y` moved (dump state) while the popup stays open.
- Keep-green suite if the change touches `dispatchInputToTPW` generally: `tests/e2e/test_quit_save.py`, `test_save_as.py`, `test_close_buffer.py`, `test_save_untitled.py`, `test_untitled_persistence.py`, `test_tm06_language_popup_small_term.py`, `test_tm04_folder_buffer_sync.py`, `test_clipboard_and_paste.py`, `test_editing.py`; `tests/c/test_tm06_tpw_guard.c` (TPW guard), `tests/c/test_tm17_pow_outside_click.c` (handleEditorClick-level, wheel-over-gutter scenario).

### 6.2 Other likely change points (quick index)

| Want to change… | Touch (content anchor) | Watch out |
|---|---|---|
| Hotkey map | `editor_input.c:runSpecialKeyHandler` switch | `is_edit_key` in `navigation_history.c` must learn new edit-keys, else nav-history mis-classifies |
| Paste drain robustness | `editor_actions.c:act_BracketedPaste` | CO-07 on `fix/core-cli` is the reference design (2 s progress-reset deadline, drop counters, explorer-focus notify) — cherry-pick rather than reinvent |
| Popup keyboard contract | per-popup `input_*` in `src/terminal/windows/popups/` + `dispatchInputToTPW` | every TPW is strong_focus; catch-all `return true` is the norm; ESC-close is generic for `closable` popups |
| Nav-history policy | `navigation_history.c:handleNavigationHistoryEvent` + the unconditional call in `dispatchInput` | CO-18 (unmerged) is the phantom-entry fix; merging it changes "who records" |
| Mouse click synthesis windows | `key_management.c:detectComplexMouseEvents` (`TIME_BETWEEN_EVENT` 200 ms) | CLICKED/DOUBLE_CLICKED feed the click/double handlers in §3 |
| Decode tiers | `key_management.c:normalize_legacy`, `kitty_protocol.c` | TM-13 timeouts + CO-06 round-trip invariant + DM-07 rejects |
| Popup close on outside event | `click_handler.c:handleEditorClick` TM-17(c) branch | only DIAGNOSTICS/HOVER owners; `gui_closeEDWPopup` is a no-op for others |

---

## 7. Test coverage map (input behavior, current tree)

Harness: `tests/e2e/harness.py` — `AlwideSession` (PTY, `Keys` constants = canonical byte sequences, `send`, `write_file`, dump-state). Raw SGR bytes via `os.write(s.pty_fd, ...)`.

| Layer / area | e2e (`tests/e2e/`) | C probes (`tests/c/`) |
|---|---|---|
| L0 terminal modes (mouse/paste/kitty/cursor restore on signals) | `test_tm08_signal_restores_terminal.py` | — |
| L2–L4 decode (UTF-8, ctrl mapping, fragmentation) | `test_tm13_fragmented_utf8.py` | `test_dm06_utf8_readers.c`, `test_dm07_utf8_ceiling.c`, `test_dm15_iscntrl_cast.c`, `test_dm17_strict_lead.c` |
| L5 mouse preprocess / side buttons / outside-click | `test_tm14_side_button_navigates_back.py`, `test_tm07_explorer_widen_cap.py` (wheel) | `test_tm14_side_buttons.c` (bit-value lock), `test_tm17_pow_outside_click.c` (TM-17(c), wheel-over-gutter) |
| L6 LSP-response timing (TM-03) + LSP suite | `test_tm03_key_not_dropped_on_lsp_refresh.py`, `test_lsp_*.py` (goto/completion/formatting lifecycle) | — |
| L8–L13 editor keys / popups / paste | `test_editing.py`, `test_clipboard_and_paste.py`, `test_quit_save.py`, `test_save_as.py`, `test_close_buffer.py`, `test_save_untitled.py`, `test_untitled_persistence.py`, `test_tm06_language_popup_small_term.py`, `test_tm04_folder_buffer_sync.py` | `test_dm03_paste_undo.c` (paste = one undo action), `test_tm06_tpw_guard.c` (TPW NULL-window guard), `test_tm12_status_bar.c` (headless newterm pattern) |
| Search internals (not routing) | — | `test_ts15_search_buffer.c` (buffer sizing probe) |
| **Absent on this branch** (stale `__pycache__` artifacts only) | `test_co18_popup_typing_nav`, `test_co07_fragmented_paste`, `test_co04_clipboard_stall`, `test_co06_drag_key_not_dropped`, `test_tm15_gutter_click` — all on `fix/core-cli`, NOT in HEAD | — |

---

*Doc generated 2026-12-13 from a full read of the current tree (branch `fix/terminal-ui` @ `2acfdd9`, tree clean). No source/test/Makefile files were modified.*
