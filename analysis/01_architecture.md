# Alwide Architecture Overview

> Phase 1 deliverable (see `analysis/STATUS.md`). Repo: `/home/arno/dev/test/Alwide` — "Alwide", a TUI IDE written in C (~24,193 LOC in `src/`), binary `al`.
> Every claim below is grounded in files actually read, with `file:line` references. All paths are relative to repo root.

---

## 1. Executive Summary

- Alwide is a single-process, single-threaded (at steady state) terminal IDE built on ncurses, with two optional subsystems bolted on via child processes: **tree-sitter** syntax highlighting (statically linked Rust `.rlib` grammars through a C ABI) and **LSP** (one forked server child per language, JSON-RPC over pipes).
- The whole program is one `EditorContext` struct on `main`'s stack (`src/core/editor_context.h:18-39`), plus a handful of file-scope globals (`config`, `parsers`, `lsp_servers`, `language_features`, `workspace_settings` in `src/main.c:22-28`).
- Text storage is a hand-rolled "unrolled" doubly-linked list: `FileNode` (array of ≤200 `LineNode`s + cached byte counts) chained to `LineNode` chains of 4-byte `Char_U8` arrays (`src/data-management/file_structure.h:39-61`). All mutation funnels through a history/undo layer that notifies tree-sitter and LSP through one callback (`src/advanced/shared.c:5-11`).
- The event loop (`src/main.c:73-114`) alternates: post-processing (diff-driven GUI flags, `src/core/editor_state.c:21`) → GUI repaint (tree-sitter + LSP highlights merged into a `WindowHighlightDescriptor`, `src/core/editor_render.c:10-29`) → blocking `getch`-based input read with kitty-protocol/UTF-8 decoding (`src/core/editor_input.c:396+`) → non-blocking LSP polling via `poll()` (`src/core/editor_state.c:13-19`). The only threads are transient: one pthread per LSP server for the `initialize` handshake (`src/advanced/lsp/lsp_handler.c:153-181`).
- Rendering: three persistent ncurses windows (OFW tabs, FEW explorer, EDW = line-number + text + popup + status-bar windows) plus a linked list of toplevel popups (TPW) and an EDW-owned popup window; repaint is flag-driven and full-window (no partial invalidation); the hardware cursor is *always* simulated (`#define SIMULATED_CURSOR` unconditional, `src/environnement/constants.h:7`).
- Persistence is layered: undo history snapshots to `$XDG_STATE_HOME/alwide/state_control/` (`src/utils/tools.c:321`), per-file cursor/viewport to `~/.config/alwide/.file_history/`, workspace tab/UI state to `<dir>/.workspace_settings` (JSON), atomic saves via mkstemp+rename (`src/io-management/io_manager.c`).
- Debug builds redirect stderr to a log file and release builds to `/dev/null` (`src/environnement/setup.c`), which explains the codebase's habit of unconditional `fprintf(stderr, ...)` debug prints.
- Biggest risk concentrations: the LSP wire reader (`src/advanced/lsp/lsp_client.c`, 2,154 LOC, blocking byte-wise pipe reads + `assert(false)` on malformed packets), hand-maintained byte-count caches across the unrolled list (only ASAN/debug asserts catch drift), the init-thread/main-thread handoff of `LSP_Server`, and stale pointers into the realloc'd `FileContainer` array.
- The repo ships its own tests only as e2e Python PTY scripts (`tests/e2e/` via `make test`); in-`src/` test harnesses (`test_file.c`, `test_line.c`, `lsp_test.c`) reference a renamed directory and cannot build.

---

## 2. Module Map (every `src/` directory)

### 2.1 `src/` (root)

| File | LOC | Purpose |
|---|---|---|
| `src/main.c` | 125 | Bootstrap + main loop. Parses CLI (`--no-lsp`, `--dump-state[=path]`, `--` separator; `parseCliArgs` in `src/environnement/setup.c`), inits globals, ncurses, workspace, opens files, runs the loop (`src/main.c:73-114`), dumps state on exit (`src/main.c:118-120`). |
| `src/test_file.c` | 378 | Legacy manual test harness for file_structure. **Includes `io_management/` (underscore), which was renamed to `io-management/` → cannot compile; not built by default Makefile targets.** |
| `src/test_line.c` | 220 | Same problem as `test_file.c`. Makefile targets `test_line`/`test_file` are therefore broken. |
| `src/lsp_test.c` | 121 | Standalone LSP client smoke test (also excluded from the default build). |

Globals live here: `color_pair`, `color_index`, `config` (cJSON), `language_features`, `parsers` (ParserList), `lsp_servers` (LSPServerLinkedList), `workspace_settings` (`src/main.c:22-28`).

### 2.2 `src/core/` — editor orchestration (~1,450 LOC)

The glue layer. Owns nothing structurally; operates on `EditorContext`.

| File | LOC | Purpose / public API |
|---|---|---|
| `editor_context.h/.c` | 44/3 | Defines `EditorContext` (the god-object: files array, `file_count`, `current_file_index`, `pwd` explorer, `gui_context`, `refresh_local_vars` flag, highlight descriptor, old cursor/history snapshot, mouse state, quit flags, nav history — `editor_context.h:18-39`) and `EventLoopAction {EVENT_CONTINUE, EVENT_QUIT, EVENT_READ_INPUT}` (`editor_context.h:12-16`). `getActiveFile()`. `.c` is a 3-line stub. |
| `editor_init.c` | 67 | `initDefaultContext()`: zeroes context, sets defaults. |
| `editor_state.c` | 81 | `runBackgroundProcess()` (`:13` — polls every LSP server via `handleLspServers`, expires notifications) and `runPostProcessing()` (`:21` — refresh-flag recompute: cursor row/col diff → `moveScreenToMatchCursor`, selection diff, screen_x diff → popup shift, history-frame move → tree reparse). |
| `editor_render.c` | 29 | `runGuiUpdate()` (`:10`): if `refresh_edw`, resets highlight descriptor and fills it with `TS_highlightCurrentFile` then `LSP_highlightCurrentFile`; calls `gui_repaintGUI`; then `assert(checkFileIntegrity(...))` + `assert(checkByteCountIntegrity(...))` (`:27-28`) — the *only* runtime guard for buffer index caches. |
| `editor_input.c` | 845 | The input brain. `readNextInput()` (`:396+`): `getch()`, tiered decoding (kitty CSI-u → manual UTF-8 → legacy normalize), packs result into an int (bits 0–23 codepoint, 24–27 modifiers, 28 special, 29 release; helpers in `src/terminal/key_management.h`). `dispatchInput()` (`:37`): internal logic (Ctrl keymaps at `:640-810` region: undo/redo `:647/656`, Ctrl+W close `:703`, **Ctrl+S on untitled buffer prints "No specified file" and returns `EVENT_QUIT` — i.e. quits the editor — `:708-712`**) → popup input routing (TPW toplevel first, then EDW popup) → FEW keyboard → special/char handlers. Also `askFormatting` trigger, paste handling. |
| `editor_lsp.c` | 72 | `buildModuleContext()` (`:14`) snapshots pointers into EditorContext for LSP callbacks; `handleLspServers()` (`:25`) loops servers and drains `LSP_dispatchOnReceive`, rebuilding the payload after each dispatch ("Refresh payload in case of realloc during dispatch", `:30-34`); `waitForLspResponse()` (`:51`) busy-waits 5 ms (`usleep(5000)`) up to timeout for formatting. |
| `editor_destroy.c` | 203 | `finalizeEditor()` — frees files, popups, ncurses, parsers, LSP servers; `dumpEditorStateToJson()` (`:109+`) backs `--dump-state`. |
| `features/navigation_history.c` | 374 | `NavigationHistory`: back/forward stacks of (file, cursor, viewport) entries; `restoreNavigationHistory()`, persisted via workspace_settings. |

### 2.3 `src/data-management/` — text buffer & persistence (~4,400 LOC)

The heart of the editor.

- **Key files**: `file_structure.c` 2,519 + `.h` 421 (largest file in repo); `file_management.c` 878 + `.h` 148; `state_control.c` 681; `utf_8_extractor.c` 218; `encoding/utf8.c` 74, `encoding/utf16.c` 39, `encoding/unicode.h` 11.
- **Owned structs**: `LineNode` (`file_structure.h:39-47`), `FileNode` (`:52-61`), `LineIdentifier`/`FileIdentifier`/`Cursor` (`:66-85`), `CursorDescriptor` (`:87-90`), `History`/`Action` (in `state_control.h`), `TextBuffer` (`file_management.h:14-28`), `FileContainer` (`file_management.h:35-57`), `filesState` accessor bundle (`file_management.h:61+`).
- **Public API** (representative): node insert/delete/split/merge on `LineNode`/`FileNode` chains; `getIndexForCursor` / `getCursorForIndex` byte↔position mapping (`file_structure.c:2253` / `:2283`); `openNewFile`, `closeFile`, `saveFileContainer`, `isFileEdited` (`file_management.h:59`); `saveCurrentStateControl`, `restoreStateControl`, `undo`, `redo`, `saveAction`, `optimizeHistory` (`state_control.h`); `tb_handleKey` — a **second, duplicated** key handler (`file_management.h:32`).
- **Design notes**: `FileNode` holds `lines_byte_count[200]` + `byte_count` + `absolute_byte_offset` caches that every mutation path must maintain by hand; `TextBuffer`'s fields are *duplicated verbatim* inside `FileContainer`'s anonymous union (`file_management.h:13` comment: "!! WARNING !! EVERY MODIFICATION TO TEXT_BUFFER HAS TO BE REPORTED INTO FILECONTAINER INTO THE UNION", duplication at `:38-52`). Rows are 1-based, columns 0-based; `Char_U8` is a 4-byte char (`Char_U8 ch[4]` arrays), enabling full UTF-8 in 4-byte slots.

### 2.4 `src/advanced/` — cross-cutting services

- `shared.h/.c` (~20 LOC): `globalOnStateChange()` (`shared.c:5`) — the single mutation notifier: calls `onStateChangeTS` (tree-sitter incremental edit) and `onStateChangeLSP` (`shared.c:10-11`).

### 2.5 `src/advanced/lsp/` — LSP client (~3,300 LOC)

- **Key files**: `lsp_client.c` 2,154 + `.h` 471 (fork/pipes, packet framing, handshake, request registry); `lsp_handler.c` 181 (server lifecycle, init thread); `lsp_dispatcher.c` 120 (routes packets), `lsp_response_dispatcher.c` 77, `lsp_notification_dispatcher.c` 46; `lsp_emitter.c` 121 (didChange/didOpen/didClose emission); `lsp_highlighter.c` 47 (diagnostics → highlight); `lsp-features/`: `lsp_tools.c` 285 (shared request helpers, `workspace/applyEdit` policy `:111+`, cursor/position conversion), `lsp_completion.c` 209, `lsp_signature_help.c` 164, `lsp_goto.c` 109, `lsp_code_action.c` 109, `lsp_formatting.c` 91, `lsp_hover.c` 45.
- **Owned structs**: `LSP_Server` (`lsp_client.h:55-80`: name/language, `pid`, `inpipefd[2]`/`outpipefd[2]`, `init_result`, `request_id`, `response_contexts` linked list, init-thread + `pending_packets` queue under `pending_lock` mutex, capability cache `position_encoding`/`sync_kind`/trigger chars); `LSP_ResponseContext` (`:29-35`: id → method/file_name/payload); `LSP_PendingPacket` (`:39-45`); `LSP_PositionEncoding` enum (`:49-53`); `LSP_Data` per file (diagnostics in `computed`, `is_enable`, request bookkeeping — used by `FileContainer.lsp_datas`).
- **Public API**: `LSP_openLSPServer`, `LSP_initializeServer`, `LSP_closeLSPServer` (SIGKILL process group + waitpid + join), `LSP_sendRequest`/`LSP_sendNotification`, `LSP_readPacket` (`lsp_client.c:308-444` — blocking, byte-at-a-time with 1 s poll timeouts), `LSP_dispatchOnReceive` (non-blocking drain), `LSP_getPacketType` (`:637-653` — **`assert(false)` fallback for packets with neither id nor method**), handshake at `:874-987`; feature entry points `askCompletion`, `askHover`, `askSignatureHelp`, `askGotoDefinition` etc.

### 2.6 `src/advanced/tree-sitter/` — highlighting engine (~830 LOC)

- **Key files**: `tree_manager.c` 320 + `.h` 143 (grammar registry, parser cache); `tree_sitter_highlighter.c` 161 (runs queries over the viewport); `tree_query.c` 360 (query loading/matching, regex fallback map).
- **Owned structs**: `ParserContainer` (`tree_manager.h:44-51`: lang_id, `TSLanguage*`, `TSParser*`, `TSQuery*`, `RegexMap`, `HighlightThemeList`), `ParserList` (`:53-56`), `TS_Data` per file (`:58-62`: lang_id, is_active, `TSTree*`).
- **Public API**: `initParserList`, `initParser`/grammar load by lang id, `ts_tree_edit` (incremental reparse driven by `onStateChangeTS`, `tree_manager.c:209`), `TS_highlightCurrentFile` (viewport → highlight spans into `WindowHighlightDescriptor`), theme resolution from `HighlightThemeList`.

### 2.7 `src/advanced/intelligence/` — editing ergonomics (~770 LOC)

- `comments.c` 169 (comment/uncomment via language-features config), `auto_pairs.c` 92 (bracket auto-close/surround), `indentation.c` 139 (auto-indent, tab/space, smart dedent), `search.c` 369 (incremental in-buffer search used by the search popup; also feeds highlight spans).

### 2.8 `src/terminal/` — TUI layer (~4,600 LOC)

- **Key files**: `term_handler.c` 274 (ncurses setup/teardown, window creation, repaint orchestration, `gui_repaintGUI`); `key_management.c` 338 + `.h` 166 (key packing/unpacking, `K_SPECIAL`, modifier macros, kitty legacy mapping); `click_handler.c` 612 (SGR mouse event → target resolution; `dispatchInputToTPW` routes mouse to toplevel popups); `highlight.c` 443 + `.h` 93 (`WindowHighlightDescriptor` + color-pair allocation); `kitty_protocol.c` 573 (kitty keyboard CSI-u encoding/decoding + graphics protocol primitives); `graphics_tools.c` 131 (image drawing helpers); `windows/`: `edw.c` 524 (editor window: gutter LNW + text FTW + popup POW + status bar SBW; full repaint per `refresh_edw`; simulated cursor via `printEditor_printCursor` — `edw.c:315-317`; the `#else` physical-cursor branch at `:318-320` references undeclared identifiers and would not compile), `pow.c` 599 (popup window paint/routing for DIAGNOSTICS/COMPLETION/HOVER/GOTO/SIGNATURE owners), `few.c` 365 (file explorer window), `ofw.c` 102 (opened-file tabs; height 0 disables), `tpw.c` 257 (toplevel popup linked list management); `gui_entities.h` 126 (`gui_TPW` with paint/input/destroy callbacks + expiry `:13-32`; `gui_OFW` `:35-45`; `gui_FEW` `:47-59`; `PopupOwner` enum `:62`; `gui_EDW` `:64-87`; `Notification` `:93-100`; `gui_Context` `:104-123`); `popups/`: `few_action_popup.c` 727 (file ops menu: new/rename/delete/etc.), `notification_popup.c` 238, `language_popup.c` 197 (manual language picker), `search_popup.c` 194, `quit_popup.c` 99; `widgets/text_box.c` 62 (tiny reusable input box).
- **Public API**: `gui_initNCurses` (raw mode, keypad, **mousemask off** — mouse is raw SGR mode `\033[?1003h\033[?1006h`, bracketed paste `\033[?2004h`, kitty keyboard `\033[=1u`), `gui_repaintGUI`, `gui_updateEDW/OFW/FEW`, `gui_doesGUINeedRepaint`, popup open/close APIs, `notifyUser`.

### 2.9 `src/io-management/` — files on disk & workspace (~1,050 LOC)

- **Key files**: `io_manager.c` 427 (read/write files, atomic save via mkstemp + rename/link `:286+`, `IO_FileID` with `status == NONE` for untitled buffers, `saveFileContainer`/`loadFileContainer` glue); `workspace_settings.c` 378 (`.workspace_settings` JSON in project dir: open tabs, FEW/OFW/UI state, nav history; `setupWorkspace()`); `viewport_history.c` 102 (per-file cursor/viewport persistence to `~/.config/alwide/.file_history/<hash>`); `io_explorer.c` 136 (directory tree scan for FEW, `ExplorerFolder`/`setupFileExplorer`).
- **Owned structs**: `IO_FileID`, `ExplorerFolder`, `WorkspaceSettings`, viewport-history records.

### 2.10 `src/config/` — configuration (~525 LOC)

- `config.c` 156 + `.h`: `loadConfig()` reads `~/.config/alwide/config` (JSON), resolves `default_path` → assets dir, honors `ALWIDE_ASSETS_PATH` env override.
- `language_feature.c` 365 + `.h` 123: `LF_loadLanguageFeatures()` parses `languages-features.json` (extension → lang id, tab size, comment syntax, auto-pairs, LSP exe/args, trigger chars); `LF_getFeatureById`, accessors `LF_tab_size`, `LF_tab`, etc. `LF_LanguageFeatureList` is the global `language_features` (`src/main.c:25`).

### 2.11 `src/utils/` — helpers (~1,060 LOC)

- `tools.c` 604 + `.h`: string/path utils, `getAlwideStateDir()` (`:321`: `$XDG_STATE_HOME/alwide` else `~/.local/state/alwide`), LSP position conversion helpers (cursor ↔ 0-based LSP pos, UTF-8/16/32 encoding), time helpers, private dir creation.
- `logger.c` 58 + `.h`: file-scope `active_context` (`setActiveContext`) so log helpers can reach the editor; `logInput()`.
- `clipboard_manager.c` 400 + `.h` 13: OSC 52 copy/paste + external clipboard fallbacks.

### 2.12 `src/environnement/` (sic) — global constants & env setup (~115 LOC)

- `constants.h` 46: **`#define SIMULATED_CURSOR` unconditional at `:7`**; UI constants (`FILE_EXPLORER_WIDTH 30` `:15`, `MAX_SIZE_FILE_LOGIC 4000000` `:39`), color-pair ids `:23-35`.
- `global_variables.h` 17: `extern` declarations of the globals defined in `main.c`.
- `setup.c` 46: `setupProgramEnvironnemnt()` (sic): ignores SIGPIPE, **redirects stderr to a log file (debug) or `/dev/null` (release)**, sets locale; `parseCliArgs()`.

---

## 3. Core Data Structures (quoted)

**EditorContext** — the single aggregate everything operates on (`src/core/editor_context.h:18-39`):

```c
typedef struct EditorContext {
  FileContainer* files;
  int file_count;
  int current_file_index;
  ExplorerFolder pwd;
  gui_Context gui_context;
  bool refresh_local_vars;

  WindowHighlightDescriptor highlight_descriptor;
  History* old_history_frame;
  PayloadStateChange payload_state_change;
  Cursor old_selected_cursor;

  MEVENT m_event;
  int peek_c;
  bool mouse_drag;

  bool quit_popup_active;
  bool force_quit;

  NavigationHistory nav_history;
} EditorContext;
```

**Buffer model** (`src/data-management/file_structure.h:39-85`):

```c
typedef struct LineNode_ {
  bool fixed;                       // in-array "source" segment flag
  struct LineNode_* next;
  struct LineNode_* prev;
  Char_U8* ch;                     // 4-byte codepoints
  int current_max_element_number;
  int element_number;
  int byte_count;
} LineNode;

typedef struct FileNode_ {
  struct FileNode_* next;
  struct FileNode_* prev;
  LineNode* lines;
  int current_max_element_number;
  int element_number;
  int lines_byte_count[MAX_ELEMENT_NODE];  // ≤200 cached per-line byte counts
  int byte_count;
  int absolute_byte_offset;        // cross-FileNode offset cache
} FileNode;

typedef struct { FileIdentifier file_id; LineIdentifier line_id; } Cursor;
```

(`FileIdentifier` = {relative_row, absolute_row, `FileNode*`}; `LineIdentifier` = {relative_column, absolute_column, `LineNode*`} — `file_structure.h:66-79`. Rows 1-based, columns 0-based.)

**FileContainer** (`src/data-management/file_management.h:35-57`): `IO_FileID io_file` + anonymous union duplicating all 14 `TextBuffer` fields + `TextBuffer buffer` alias (`:37-54`, with the warning comment at `:13`), plus `TS_Data highlight_data` and `LSP_Data lsp_datas` (`:55-56`).

**History/undo** (`src/data-management/state_control.h`): `History` is a doubly-linked list of `Action {INSERT/DELETE/DELETE_ONE, time, cur/cur_end CursorDescriptors, byte_start/byte_end}`; 300 ms coalescing in recursive undo/redo + `optimizeHistory` merges contiguous edits.

**LSP_Server** (`src/advanced/lsp/lsp_client.h:55-80`) and `LSP_ResponseContext` (`:29-35`) — quoted in §2.5; the response registry is a per-server linked list keyed by request id.

**GUI** (`src/terminal/windows/gui_entities.h`): `gui_TPW` callback-popup (`:13-32`), `gui_EDW` (`:64-87`), `gui_Context` (`:104-123`).

**Tree-sitter** (`src/advanced/tree-sitter/tree_manager.h:44-62`): `ParserContainer`/`ParserList`/`TS_Data` (quoted in §2.6).

---

## 4. Control Flow

### 4.1 Bootstrap (`src/main.c:31-70`)

1. `parseCliArgs` — `--no-lsp`, `--dump-state[=path]`, `--` then file list.
2. `setupProgramEnvironnemnt()` — SIGPIPE ignored, stderr → logfile/devnull, locale.
3. `loadConfig()` (`~/.config/alwide/config`; `ALWIDE_ASSETS_PATH` override) → `LF_loadLanguageFeatures()` (`languages-features.json` from assets dir) → `initParserList(&parsers)` + `initLSPServerList(&lsp_servers)`; `setLSPServersDisabled` if `--no-lsp` (`main.c:42-45`).
4. `EditorContext ctx` on stack; `initDefaultContext`; `setActiveContext(&ctx)` (logger); `whd_init` (`main.c:48-52`).
5. `gui_initGUIContext` + `gui_initNCurses` (raw, keypad, raw SGR mouse, bracketed paste, kitty keyboard) (`main.c:56-58`).
6. `setupWorkspace()` reads `<dir>/.workspace_settings` (dir = workspace or `$PWD`); if used, `restoreNavigationHistory` (`main.c:61-64`).
7. `setupOpenedFiles` opens CLI files into `ctx.files`; `setupFileExplorer(&ctx)` scans `$PWD` (`main.c:67-70`).

### 4.2 Event loop (`src/main.c:73-114`)

```
while (true):
  runPostProcessing(ctx)        # editor_state.c:21 — flags, cursor/selection/viewport diffs,
                                #   tree reparse when history_frame moved
  runGuiUpdate(ctx)             # editor_render.c:10 — highlights → gui_repaintGUI → integrity asserts
  read_input: key = readNextInput(ctx)   # editor_input.c:396 — blocking getch + kitty/UTF-8 decode
  runBackgroundProcess(ctx,&key)  # editor_state.c:13 — LSP poll (non-blocking) + notification expiry
  if (ctx.refresh_local_vars) continue   # !! documented possible input drop (main.c:90-93)
  loopEnd = dispatchInput(ctx, key)      # editor_input.c:37
  switch: EVENT_QUIT → goto end | EVENT_READ_INPUT → continue or goto read_input
          | EVENT_CONTINUE → continue | default → assert(false)
end: dumpEditorStateToJson? ; finalizeEditor(&ctx)
```

Input packing (`key_management.h`): bits 0–23 = codepoint, 24–27 = modifiers (Ctrl/Alt/Shift), 28 = special, 29 = key-release. Decoding tiers in `readNextInput`: kitty CSI-u first, manual UTF-8 sequences second, legacy terminal normalization third.

### 4.3 Threading model

- Steady state: **single thread**. All LSP I/O is main-thread, `poll()`-based (`LSP_dispatchOnReceive` never blocks beyond zero).
- The *only* threads: during `loadNewLSPServer`, one pthread per server runs `sendInit` → `LSP_initializeServer` (`lsp_handler.c:153-181`), which blocks reading the `initialize` response, then flushes any `pending_packets` under `pending_lock`. Status flags `is_init_done`/`is_dead`/`is_closing` and the pending queue are mutex-guarded; **writes to pipes occur outside the lock**, and `response_contexts` is not synchronized at all.
- Server children get `prctl(PR_SET_PDEATHSIG, SIGTERM)`; shutdown = SIGKILL to the process group + `waitpid` + `pthread_join`.

### 4.4 Rendering pipeline

Flag-driven full repaints: `refresh_ofw/refresh_few/refresh_edw` booleans in `gui_Context` (`gui_entities.h:40,52,72`) → each `gui_update*` marks dirty → `gui_repaintGUI` (`term_handler.c`) redraws tabs (OFW), explorer (FEW, width 30), and EDW: LNW gutter line numbers, FTW text with highlight descriptor, POW popup if owned, SBW status bar → `wnoutrefresh` each → `doupdate`. When `refresh_edw`, `runGuiUpdate` first recomputes highlights from scratch (`editor_render.c:13-22`) — there is no partial invalidation. Cursor: since `SIMULATED_CURSOR` is always defined (`constants.h:7`), `printEditor_printCursor` (`edw.c:315-317`) draws it by re-encoding the char with reverse attribute (`wchgat`); the `#else` physical-cursor branch (`edw.c:318-320`) is dead code referencing undeclared identifiers (would not compile if ever enabled). Kitty graphics protocol (`kitty_protocol.c`, 573 LOC) supports inline images; `graphics_tools.c` wraps it.

---

## 5. Data Flows

### 5.1 Keystroke → render

`getch` (or raw SGR mouse bytes / kitty CSI-u) → `readNextInput` decodes+packs int (`editor_input.c:396+`) → `runBackgroundProcess` (may set `refresh_local_vars` → `continue`, potentially dropping the key, `main.c:90-93`) → `dispatchInput` (`editor_input.c:37`): popup owners intercept first (TPW chain, then EDW POW), else FEW keyboard, else internal Ctrl-keymap, else char handler → char insertion calls `saveAction(..., globalOnStateChange, ...)` (`editor_input.c:456` etc.) → `saveAction` mutates the unrolled list (maintaining `lines_byte_count`/`absolute_byte_offset` caches) and records History → `globalOnStateChange` (`advanced/shared.c:5`) → `onStateChangeTS` (tree-sitter incremental edit) + `onStateChangeLSP` (didChange, `lsp_emitter.c:26`) → flags set (`refresh_edw`, `refresh_local_vars`) → next iteration: `runPostProcessing` diffs cursor/viewport, `runGuiUpdate` recomputes TS+LSP highlights → `gui_repaintGUI` → `doupdate`.

### 5.2 File open → highlight → render

CLI file (or explorer click) → `openNewFile` → `io_manager` reads bytes → `LF_getFeatureById` picks language features by extension → `initTextBuffer` builds `FileNode`/`LineNode` chain (`Char_U8` decode) → `viewport_history` restores cursor/viewport → tree-sitter: parser for lang id cached in `parsers` (`ParserContainer`), full parse into `TS_Data.tree` → first `runGuiUpdate`: `TS_highlightCurrentFile` walks the tree with queries over the visible rows only (`tree_sitter_highlighter.c`) → `WindowHighlightDescriptor` spans → EDW repaint colors via allocated color pairs (`highlight.c`). Diagnostics from LSP merge into the same descriptor afterwards (`editor_render.c:21`).

### 5.3 LSP request → response → UI

Trigger (e.g. typing after trigger chars, Ctrl+Space, hover, goto) → `lsp-features/*` builds JSON-RPC via `LSP_sendRequest` → packet framed with `Content-Length:` header, written to server's `outpipefd` → request id registered in `server->response_contexts` (id → method/file/payload, `lsp_client.h:29-35`) → main loop's `runBackgroundProcess` → `handleLspServers` (`editor_lsp.c:25`) → `LSP_dispatchOnReceive` non-blocking `poll()` → `LSP_readPacket` (`lsp_client.c:308-444`) parses header+body → `lsp_dispatcher.c` routes: response → `lsp_response_dispatcher.c` pops context **by id (asserts on pop)** → feature handler (completion list → POW popup owned by COMPLETION, sorted, `current_prefix` static; hover; signature; goto with definition→references→declaration→implementation fallback chain `lsp_goto.c:73-96`) or notification → `lsp_notification_dispatcher.c` (publishDiagnostics stored per-file in `LSP_Data.computed`) → UI update flags → repaint. Server→client requests (`workspace/applyEdit`) handled with a multi-file policy in `lsp_tools.c:111+`. Formatting is special: Ctrl+S triggers `askFormatting` + `waitForLspResponse` busy-wait loop (`editor_lsp.c:51-60`) *before* the disk save (`editor_input.c:713-717`).

### 5.4 Persistence

- **Save (Ctrl+S)**: optional LSP format + wait → `saveFileContainer` → atomic write via mkstemp+rename (`io_manager.c:286+`) → `saveCurrentStateControl` snapshots undo history to `$XDG_STATE_HOME/alwide/state_control/<hash>` guarded by file mtime (`getAlwideStateDir`, `tools.c:321`) → `saved_state_id` updated.
- **Per-file state**: cursor/viewport to `~/.config/alwide/.file_history/<hash>` (`viewport_history.c`).
- **Workspace**: on exit/state change, `.workspace_settings` JSON in project dir (tabs, UI toggles, nav history) (`workspace_settings.c`).
- **Debug**: `--dump-state` → `dumpEditorStateToJson` (`editor_destroy.c:109+`).

---

## 6. Module Dependency Graph (from real `#include` evidence)

Compiled from `grep '#include "'` across all `.c` files (e.g. `main.c:3-19`, `editor_input.c` header block, `editor_render.c:5-7`, `advanced/shared.c:2`, `term_handler.c` includes).

```mermaid
graph TD
  main[main.c] --> core[core/]
  main --> cfg[config/]
  main --> env[environnement/]
  main --> term[terminal/]
  main --> dm[data-management/]
  main --> tsl[advanced/tree-sitter/]
  main --> iom[io-management/]
  main --> util[utils/]

  core --> dm
  core --> term
  core --> iom
  core --> tsl
  core --> lg[advanced/lsp/]
  core --> intel[advanced/intelligence/]
  core --> env
  core --> util

  core_state[core/editor_state.c] --> lg
  core_render[core/editor_render.c] --> tsl
  core_render --> lg
  core_render --> term
  core_input[core/editor_input.c] --> intel
  core_input --> lg
  core_input --> dm
  core_input --> term
  core_input --> iom
  core_input --> util

  lg --> shared[advanced/shared.c]
  shared --> lg
  shared --> tsl
  lg --> util
  lg --> dm
  lg --> term
  lg --> env

  tsl --> term
  tsl --> util
  tsl --> env

  intel --> dm
  intel --> term

  term --> core
  term --> dm
  term --> env

  dm --> cfg
  dm --> iom
  dm --> term
  dm --> util

  iom --> cfg
  iom --> term
  iom --> util
  iom --> dm

  cfg --> util
  util --> env
```

Notes: cycles exist — `core ⇄ terminal` (`term_handler.c` includes `core/editor_context.h`; core includes `terminal/*`), `core ⇄ lsp` (via `editor_state.c`/`editor_render.c` vs `lsp_dispatcher.c` includes `terminal/term_handler.h`), and `dm ⇄ term` (`file_management.c` includes `terminal/term_handler.h`, `term_handler.c` includes `data-management/file_management.h`). `advanced/shared.c` is the only node both tree-sitter and LSP hang off.

---

## 7. External Dependencies & Assets

- **ncurses** (windows, colors, mouse) — the entire TUI.
- **cJSON** — vendored under `lib/` (built by Makefile) for config, `.workspace_settings`, `languages-features.json`, LSP JSON-RPC, state dumps.
- **tree-sitter C runtime** — vendored under `lib/tree-sitter-*` or system lib via `USE_SYSTEM_*` flags (Makefile); grammars are 21 **Rust `.rlib` submodules** under `lib/` compiled by cargo and linked through the tree-sitter C ABI (`tree_manager.c` loads `TSLanguage*` per lang id).
- **pthread** (init threads only), standard POSIX: `fork/execvp`, pipes, `poll`, `prctl(PR_SET_PDEATHSIG)`, `mkstemp/rename`, `waitpid`.
- **Assets**: `languages-features.json` (lang ids, extensions, tab size, comment syntax, auto-pairs, LSP exe/args, trigger chars) shipped to `DATADIR = $(PREFIX)/share/alwide` and located via config `default_path` or `ALWIDE_ASSETS_PATH` env override.
- **External LSP servers**: resolved per language from `languages-features.json` (`feature->lsp.exe`, `lsp_handler.c:162-166`); nothing bundled.
- **User state dirs**: `~/.config/alwide/` (config, `.file_history`), `$XDG_STATE_HOME/alwide/` (state_control), `<project>/.workspace_settings`.

---

## 8. Build System

- **Makefile** (root): default target `al` built with clang; **debug mode**: `-g -D_SHOW_ERROR -fsanitize=address`; **`make release`**: `-O3 -DNDEBUG` (stderr → `/dev/null` via `setup.c`). Sources globbed from `src/`; vendored cJSON + tree-sitter C sources compiled in-tree unless `USE_SYSTEM_CJSON` / `USE_SYSTEM_TREE_SITTER`. Grammars: each `lib/*.rlib` grammar submodule built via `cargo` and linked; `DATADIR=$(PREFIX)/share/alwide`, `make install` copies binary + assets.
- **Tests**: `make test` → Python `unittest` over `tests/e2e/` PTY-driven scripts (spawns `al`, drives it with terminal input, asserts on screen content). In-`src/` harnesses `test_file.c`/`test_line.c`/`lsp_test.c` exist but `test_file.c`/`test_line.c` include the pre-rename `io_management/` path → their Makefile targets are broken; `lsp_test.c` is not wired to the default build either.
- **CI**: `.github/workflows/editor-compilation.yml` — builds (debug + release) and runs e2e suite on ubuntu 22.04/24.04. `.github/workflows/release.yml` — on tag `v*`, builds and publishes release assets consumed by `install.sh`.
- **install.sh**: downloads the published GitHub release binary + assets (does not build).

---

## 9. Design Smells & Doc Divergences

### Design smells (candidates for later phases — not proven bugs)

- **Unconditional `#define SIMULATED_CURSOR`** (`constants.h:7`) with a non-compiling `#else` branch in `edw.c:318-320` (undeclared `move_physical_cursor` args) — dead code masquerading as an option.
- **Duplicated struct definitions**: `TextBuffer` fields copy-pasted into `FileContainer`'s anonymous union (`file_management.h:13-57`) with a "keep in sync" comment instead of a mechanism.
- **Duplicated input logic**: `tb_handleKey` (`file_management.h:32`) reimplements parts of `editor_input.c`'s key handling.
- **Hand-maintained byte caches** (`lines_byte_count`, `absolute_byte_offset`, `byte_count`) across every insert/delete/slide path; only debug-build asserts (`editor_render.c:27-28`) detect drift.
- **`assert(false)` as error handling** on unexpected LSP packets (`lsp_client.c:637-653`) and unknown loop actions (`main.c:112`) — debug builds crash where release builds silently misbehave.
- **Ctrl+S on an untitled buffer returns `EVENT_QUIT`** (`editor_input.c:708-712`) — save shortcut quits the editor.
- **Unconditional `fprintf(stderr, ...)` debug logging** (edw "print EDW" `edw.c:276`, all LSP packet dumps) relying on stderr redirection to stay clean.
- **Busy-wait `waitForLspResponse`** (5 ms `usleep` loop, `editor_lsp.c:51-60`) blocks input handling during formatting.
- **Documented input drop** on the `refresh_local_vars` path (`main.c:90-93`).
- Stale-pointer surface: `FileContainer` array is realloc'd by open/close while `ModuleContext` holds raw pointers (mitigated by payload rebuilds, `editor_lsp.c:30-34`, `lsp_tools.c:207-215`).
- Recursive undo/redo implementation; `exit(0)` on unknown theme attribute (`theme.c:84`); test harnesses inside `src/`; header guards still say `WISHWIM` (old project name); directory misspelled `environnement`; misspelled function `setupProgramEnvironnemnt`; `H_KEY_DELETE` aliases backspace; `NO_EVENT_MOUSE 268435456` magic number (`constants.h:10`).

### Divergences between `doc/*.md` and code

- Docs describe state under `/tmp/al/state_control/`; code uses `$XDG_STATE_HOME/alwide` or `~/.local/state/alwide` (`getAlwideStateDir`, `src/utils/tools.c:321`).
- Docs describe a `select()`-based wait; code uses `poll()` (LSP dispatch) and blocking `getch` for input.
- Doc function names differ from code, e.g. `ft_loadLanguageFeatures` vs actual `LF_loadLanguageFeatures` (`src/main.c:40`); other doc identifiers similarly stale.
- Docs predate the `io_management/` → `io-management/` rename (which is why `src/test_file.c`/`src/test_line.c` no longer compile).

---

*End of Phase 1 report. Bug candidates flagged here (assert-false paths, byte-cache drift, untitled-buffer Ctrl+S quit, init-thread handoff, LSP header parsing assumptions) are inputs for Phase 2 bug-hunt subagents; none are proven here.*
