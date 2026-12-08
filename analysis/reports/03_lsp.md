# 03 — Static Security & Quality Audit: the LSP subsystem

**Repo:** `/home/arno/dev/test/Alwide` · **Date:** 2026-12-06 · **Method:** static analysis only — nothing built, nothing executed, no source modified.
**Scope:** `src/advanced/lsp/` (`lsp_client.c/.h`, `lsp_handler.c`, `lsp_dispatcher.c`, `lsp_notification_dispatcher.c`, `lsp_response_dispatcher.c`, `lsp_highlighter.c`, `lsp_emitter.c`, `lsp-features/*.c`), `src/core/editor_lsp.c`, plus the immediate call-graph context needed to prove triggers (`editor_input.c`, `editor_state.c`, `file_management.c`, `tools.c`, vendored cJSON 1.7.19, `pow.c`). Cross-module buffer/history bugs already reported in `analysis/reports/02_data_management.md` (DM-01…DM-13) are **not** re-reported; where a root cause lives in that module (e.g. `closeFile`), the finding is framed from the LSP-protocol side and flagged as cross-module.

Architecture context was taken from `analysis/01_architecture.md` (not re-derived). Debug builds are `-D_SHOW_ERROR -fsanitize=address` with active `assert()`; "release" = `NDEBUG` where asserts compile out. SIGPIPE is ignored (`src/environnement/setup.c:14`), so writes to dead servers return `EPIPE` instead of killing the process. Vendored cJSON (1.7.19) is NULL-tolerant: `cJSON_GetObjectItem(NULL,…)→NULL`, `cJSON_GetArraySize(NULL)→0`, `cJSON_GetStringValue(non-string)→NULL`, but **`cJSON_GetNumberValue(non-number)→NaN`** (matters for LSP-01/LSP-16).

---

## Refuted / downgraded leads from the architecture pass

These were flagged in `01_architecture.md` and are **refuted or substantially downgraded** after verification — recorded here so they are not re-hunted:

1. **"Init handshake thread vs main loop race on pipe writes / `response_contexts`" — REFUTED.** Pipe *writes* are serialized: the init thread is the only writer while `!is_init_done`; every other sender (`LSP_sendPacket`, `lsp_client.c:576-628`) buffers into `pending_packets` under `pending_lock` until `is_init_done` flips (set by the init thread at `lsp_client.c:970` *after* the `initialized` notification and the whole queue drain). The main thread only reads (`LSP_dispatchOnReceive` → `LSP_isServerReady`, `lsp_client.c:1887`) once `is_init_done` is true, by which point the init thread performs no further pipe I/O. `response_contexts` is only touched from the main thread (request wrappers + `responseDispatcher`); the init thread never calls `LSP_addResponseContext`/`LSP_popResponseContext`. `LSP_closeLSPServer` kills the process *before* joining, so the init thread's blocking reads terminate on EOF and the join is bounded. No concrete corrupting interleaving found.
2. **"Blocking byte-wise pipe reads ⇒ hang on partial/malformed header" — DOWNGRADeD.** Every read is guarded by a `poll()` with a 1 s / 2 s timeout per *read*, so a silent server cannot hang the main thread forever on one packet (worst case ≈ 3–4 s per malformed packet). What remains real is the absence of an *overall* deadline (LSP-02) and the stream-desynchronization on rejected/short headers (LSP-05).
3. **"Stale pointers into the realloc'd `FileContainer` array" — MOSTLY MITIGATED.** `ModuleContext.files_state` stores *addresses of* `ctx->files`/`ctx->file_count` (`filesStateOf`, `file_management.c:191-194`), `handleLspServers` rebuilds the payload after every dispatch (`editor_lsp.c:30-34`), and `applyWorkspaceEditToFiles` re-fetches the array each iteration and refreshes `data->cursor` after `openNewFile` (`lsp_tools.c:147-148, 207-215`). `jumpToLocation` re-reads through the accessor after opening (`lsp_goto.c:27`). The genuine remaining defect is not realloc staleness but the **active-file vs target-file mix-up** inside response handlers (LSP-03).
4. **UTF-16 position conversion** (`LSP_tryToReachCursorForLSPPosition`, `tools.c:574-604`) — initially suspected of walking across lines, but verified correct: `LineNode` chains are **per line** (`checkFileIntegrity` requires every line-head `LineNode->prev == NULL`, `file_structure.c:1387-1396`; `FileNode.lines[]` is a slot array rebound intra-node at `:850-861`), so the walk stays inside the target line. (The surrogate-pair inaccuracy noted in report 02, A.10, still applies but is not re-reported.)
5. **Diagnostics beyond EOF / negative positions** — clamped safely: `tryToReachAbsPosition` (`file_structure.c:2127-2142`) clamps rows ≥1 and columns; NaN/`INT_MIN` rows collapse to row 1. `publishDiagnostics` for closed files is dropped at `lsp_notification_dispatcher.c:30-33`. Not bugs.

---

## HIGH

### LSP-01 — Malformed packets and orphan/duplicate responses: `assert(false)` abort in debug, uninitialized-context UB in release

**Class:** crash / memory safety (uninitialized read) · **Location:** `src/advanced/lsp/lsp_client.c:637-653`, `src/advanced/lsp/lsp_response_dispatcher.c:18-29`

```c
// lsp_client.c:637-653
LSP_PACKET_TYPE LSP_getPacketType(cJSON* content) {
  cJSON* id_obj = cJSON_GetObjectItem(content, "id");
  cJSON* method_obj = cJSON_GetObjectItem(content, "method");
  ...
  // If there something wrong with server happened. Or something not handled.
  assert(false);            // :651  — packet with neither "id" nor "method"
  return LSP_RESPONSE;
}

// lsp_response_dispatcher.c:18-29
void responseDispatcher(cJSON* packet, LSP_Server* lsp, ModuleContext* data) {
  LSP_PacketID id = LSP_getPacketID(packet);
  LSP_ResponseContext context;                                   // :21 UNINITIALIZED
  bool pop_result = LSP_popResponseContext(lsp, id, &context);
  assert(pop_result);                                            // :23
  int index = getIndexFileContainerForName(data, context.file_name);  // :25 garbage if pop failed
```

**Trigger (two concrete paths):**
1. *Packet with neither `id` nor `method`* (e.g. `{"jsonrpc":"2.0"}`, or a truncated-then-resynced stream that happens to parse): `runBackgroundProcess` (`editor_state.c:15`) → `handleLspServers` (`editor_lsp.c:29`) → `LSP_dispatchOnReceive` → `LSP_readPacketAsJSON` (`lsp_client.c:467`) calls `LSP_getPacketType` on **every** received packet → `assert(false)` → **SIGABRT in every debug/ASAN build**. In release it returns `LSP_RESPONSE` → `responseDispatcher` → `LSP_getPacketID` (`lsp_client.c:996-1002`) reads a missing/NaN id → pop fails → `context` is **stack garbage**: `strcmp` over `context.file_name` (4096 uninitialized bytes, `lsp_response_dispatcher.c:25`) and `context.method` (:34, :45) runs until a segfault or misroutes/prints garbage via `notifyUser` (:75).
2. *Duplicate/orphan response*: a server that answers the same request id twice (buggy retry logic, or a replayed packet). First response pops the context; the second finds `response_contexts` empty → `assert(pop_result)` aborts debug / uninitialized `context` UB in release, exactly as above. Note the client has **no request timeout/cancellation**, so any late duplicate lands here.

**Proof strength:** STATIC-PROVEN (both call paths fully traced; glibc `strcmp` on non-terminated garbage is a read-until-crash).
**Impact:** crash (debug: deterministic abort on one malformed packet; release: segfault or garbage-driven misrouting). Any misbehaving server can kill the editor.
**Suggested fix:** in `LSP_getPacketType`, log+return an `LSP_PACKET_UNKNOWN` sentinel instead of `assert(false)` and have `dispatcher()` drop it; in `responseDispatcher`, zero-init `context` (`= {0}`) and `return` when `pop_result == false` (notify once, don't abort).

---

### LSP-02 — No overall deadline in `LSP_readPacket`: a dribbling/stalled server freezes the whole UI indefinitely

**Class:** hang / DoS · **Location:** `src/advanced/lsp/lsp_client.c:308-444` (body loop `:421-440`; unguarded first read `:313`)

```c
// lsp_client.c:421-436 — per-READ timeout, resets on every successful read
content[0] = '{';
size_t bytes_read = 0;
while (bytes_read < content_length - 1) {
  if (poll(&(struct pollfd){.fd = server->inpipefd[0], .events = POLLIN}, 1, 2000) != 1) {
    fprintf(stderr, "LSP timeout while reading body.\n");
    break;
  }
  ssize_t r = read(server->inpipefd[0], content + 1 + bytes_read, content_length - 1 - bytes_read);
```

**Trigger:** a malicious or stuck server sends `Content-Length: 67108864\r\n\r\n` (the max accepted, `lsp_client.c:302,366`) and then trickles **≥1 byte every <2 s**. Each `poll` succeeds, the 2000 ms timeout never fires, `bytes_read` grows asymptotically slowly — the main thread sits inside `LSP_readPacket` for hours/days. During this time the event loop (`main.c:73-114`) never reaches `getch`, never repaints: **the entire editor is frozen**. Even without malice: a genuinely huge diagnostics packet from a slow server blocks input for the whole transfer; a server that sends a header then stalls costs ≈3–4 s of freeze per packet (3×1000 ms header-phase polls `:334/:375/:396` + 2000 ms body poll). Additionally the very first read (`:313`) has **no poll at all**: on the init thread (`block=true`, `lsp_client.c:446-458` skips the pre-poll) a server that accepts the connection but never answers `initialize` blocks that thread indefinitely (editor stays usable, but that language's LSP is silently dead — see LSP-08 — and `LSP_closeLSPServer`'s join only completes because it SIGKILLs first, `lsp_client.c:209-226`).

**Proof strength:** STATIC-PROVEN (loop structure; no cumulative deadline anywhere in the read path).
**Impact:** hang — full UI freeze, unrecoverable without killing the editor; trivially weaponized by a compromised server.
**Suggested fix:** track an absolute deadline (e.g. `start + 10 s`) across all phases of `LSP_readPacket` and abort (marking the server dead) when exceeded; cap `LSP_MAX_PACKET_SIZE` to something sane and pre-poll the first read.

---

### LSP-03 — Response handlers mix the *target* file with the *active* file's cursor/history/payload → cross-file buffer corruption

**Class:** logic / memory corruption · **Location:** `src/advanced/lsp/lsp_response_dispatcher.c:25-31`, `src/core/editor_lsp.c:14-23`, `src/advanced/lsp/lsp-features/lsp_formatting.c:32-33`

```c
// editor_lsp.c:14-23 — payload always points at the ACTIVE file
FileContainer* fc = &ctx->files[ctx->current_file_index];
payload.cursor = &fc->cursor;                          // :19  active file's cursor
payload.payload_state_change = &ctx->payload_state_change;  // :20 active file's TS/LSP payload

// lsp_response_dispatcher.c:25-31 — target file resolved BY NAME from the request context
int index = getIndexFileContainerForName(data, context.file_name);
FileContainer* file = (*data->files_state.files) + index;   // may NOT be the active file

// lsp_formatting.c:32-33 — three different files mixed in one call:
applyTextEditsArray(lsp, data->cursor, edits, edits_size, &file->history_frame,
                    data->payload_state_change, LF_tab(file->feature));
```

**Trigger:** open `a.py` and `b.py` (same language → same server). In `a.py` press Ctrl+R (`editor_input.c:616-618` → `askFormatting`, **no wait at all**) or Ctrl+S (`editor_input.c:713-717`, 200 ms budget — real formatters routinely exceed it). Immediately switch tab to `b.py` (Ctrl+Maj+Down / OFW click, `editor_input.c:600-615`). When the formatting response arrives, `responseDispatcher` finds `a.py`'s container (`file`), but `data->cursor` is **`b.py`'s cursor** and `data->payload_state_change` points at **`b.py`'s** `LSP_Data`/`TS_Data` (refreshed in `runPostProcessing`, `editor_state.c:27`). `applyTextEditsArray` then: (a) clamps `a.py`'s absolute edit ranges **inside `b.py`'s buffer** and deletes/inserts there (`lsp_tools.c:14-23`); (b) records those actions in **`a.py`'s** `history_frame` — so undoing in `a.py` later replays edits that never happened there, corrupting `a.py`; (c) fires `globalOnStateChange` → `onStateChangeLSP` sends a `didChange` for **`b.py`'s URI** describing `a.py`'s change (`lsp_emitter.c:120`, `data->path_abs`), diverging `b.py`'s server-side document. Same root cause weakens completion (items stored in `a.py`'s `computed`, popup anchored to `b.py`'s cursor/screen — `lsp_completion.c:208`) and goto-choice popups (`lsp_goto.c:107`).

**Proof strength:** STATIC-PROVEN (every link verified; no staleness/version check exists anywhere in the response path).
**Impact:** corruption — wrong buffer edited, poisoned undo history, server document divergence; silent.
**Suggested fix:** in `responseDispatcher`/feature handlers, refuse to apply text edits when `file != activeFile` (or rebuild a ModuleContext bound to `file`); store the cursor descriptor with the request context and validate it before applying.

---

### LSP-04 — Stale responses applied with no cancellation/validation: late formatting silently overwrites user edits; Ctrl+S saves *before* formatting lands

**Class:** logic / data loss · **Location:** `src/core/editor_input.c:708-729`, `src/core/editor_lsp.c:51-61`, `src/advanced/lsp/lsp-features/lsp_formatting.c:11-40`, `src/advanced/lsp/lsp_client.c:1955-1973`

```c
// editor_input.c:713-717 — Ctrl+S
if (lsp_data->is_enable) {
  askFormatting(fc);
  waitForLspResponse(ctx, 200);      // 200 ms — far below real formatter latency
}
if (saveFileContainer(fc)) { ... }   // saves UNFORMATTED buffer

// editor_lsp.c:53-59 — busy-wait gives up after the budget; request stays registered
while (diff2Time(timeInMilliseconds(), start) < timeout_ms) {
  handleLspServers(ctx, &key);
  if (!hasPendingFormatting()) break;
  usleep(5000);
}
```

**Trigger:** (1) Ctrl+S a moderately large file: the formatter takes >200 ms (typical), so `waitForLspResponse` expires, **the unformatted buffer is written to disk**, and `saved_state_id` is stamped. When the response lands (next background pass), `receiveFormattingData` (`lsp_formatting.c:11-40`) applies the full-document edit set to the now-"saved" buffer → buffer ≠ disk, file shows modified although the user just saved. (2) Worse: after the timeout the user keeps typing; the late full-document formatting edits — computed by the server against the *pre-typing* text — are applied over the new text, **silently discarding the typed edits**. (3) Ctrl+R (`editor_input.c:616-618`) is fully async with no de-duplication (`askFormatting`, `lsp_formatting.c:42-61`, never checks for an already-pending formatting request): repeated presses stack multiple full-document edit sets, each applied whenever it arrives, each able to clobber intervening edits. (4) Completion is requested on **every keystroke/arrow** (`editor_input.c:468→askOnCharTypeLspInfos→askCompletion`, `:515/:528`) with **no `$/cancelRequest`** for the superseded request — out-of-order responses can repopulate the popup with results for older text (the popup is then re-anchored/sorted against the current cursor, `lsp_completion.c:172-208`).

**Proof strength:** STATIC-PROVEN (timeout value, apply-on-arrival path, and absence of any version/staleness check are all in code); the overwrite itself requires the user to edit during the response latency window — a normal sequence.
**Impact:** data loss (typed edits overwritten), wrong save state, stale completion popups.
**Suggested fix:** tag formatting requests with a buffer revision; discard responses whose revision predates the current buffer state; on timeout either cancel (`$/cancelRequest`) or drop the response context; de-dup pending formatting/completion requests.

---

## MEDIUM

### LSP-05 — Packet-stream desynchronization: header parse consumes bytes then abandons the stream on short reads, wrong header order, BOM, or rejected lengths

**Class:** protocol correctness · **Location:** `src/advanced/lsp/lsp_client.c:308-413`

```c
ssize_t n = read(server->inpipefd[0], buf, header_size);   // :313 — up to 15 bytes, may be short
...
if (n != header_size || strcmp(HEADER_FIRST_FIELD, buf) != 0) {   // :324
  ...
  return NULL;          // n bytes already CONSUMED — stream position lost
}
...
if (errno == ERANGE || endptr == len_start || ... ||
    parsed_len == 0 || parsed_len > LSP_MAX_PACKET_SIZE) {   // :364-366
  ...
  return NULL;          // body bytes left in pipe — next "packet" starts mid-body
}
```

**Trigger (several concrete cases):**
- *Short first read:* `poll(0)` says POLLIN, but the server's header has only partially landed (multi-`write()` server, or a >pipe-buffer packet mid-delivery): `read` returns 1–14 bytes → `strcmp` fails → NULL, **bytes consumed** → the next `LSP_readPacket` parses header remainder as a header → NULL → cascade; every packet until the next 15-byte-aligned `Content-Length:` is lost (lost responses → context leaks, lost diagnostics → stale UI).
- *Header order / BOM:* the parser hard-assumes `Content-Length:` is the first 15 bytes (`HEADER_FIRST_FIELD`, `:301`). A server emitting `Content-Type: application/vscode-jsonrpc; charset=utf-8` first (some Eclipse JDT LS/gateway configurations) or a UTF-8 BOM (`EF BB BF`) before the first packet fails the `strcmp` at `:324` and desyncs identically.
- *Rejected length:* `Content-Length: 0` or `> 64 MiB` (`:366`) → NULL returned **without consuming the body** → the body is parsed as headers forever after; the connection is permanently broken (all subsequent LSP features silently no-op — no restart path, see LSP-08).
- *`{`-scan limit:* `:393-413` gives up after 255 non-`{` bytes and returns NULL after consuming them.

Note the body read itself (`:428`) correctly handles short reads — only the header path is fragile.

**Proof strength:** STATIC-PROVEN (every `return NULL` path above returns after consuming ≥1 stream byte).
**Impact:** protocol corruption — cascading packet loss, permanently dead LSP connection, lost responses (leaks per LSP-15), stale diagnostics/completions.
**Suggested fix:** buffer headers line-by-line until the blank `\r\n\r\n` terminator (tolerating order + extra headers), retry short reads until a full header is available, and on any parse rejection drain/skip exactly `content_length` body bytes (or mark the server dead and restart it).

---

### LSP-06 — Unbounded recursion on `window/logMessage` ⇒ stack overflow; server requests during init dropped without response

**Class:** crash (memory safety) / protocol correctness · **Location:** `src/advanced/lsp/lsp_client.c:462-478` (recursion), `:904-920` (init loop)

```c
// lsp_client.c:467-474
if (LSP_getPacketType(at_return) != LSP_RESPONSE) {
  if (strcmp("window/logMessage", LSP_getPacketMethod(at_return)) == 0) {
    ...
    return LSP_readPacketAsJSON(server, block);   // :473 — ONE STACK FRAME PER LOG MESSAGE
  }
}
```

**Trigger:** a server streaming log messages. Init path (`block=true`): the server emits `window/logMessage` every <1 s (each read beats the per-phase poll timeout) → recursion never bottoms out → after ~10⁵ messages (8 MB main stack ÷ ~64 B/frame) → **SIGSEGV**; the whole editor dies. Main-loop path (`block=false`): each level does `poll(0)` first, so depth grows only while the pipe stays non-empty — a producer writing in a tight loop sustains that indefinitely. Separately, the init handshake loop (`:904-920`) **deletes server-originated requests without answering them** (`:918-919`): a server that sends `window/workDoneProgress/create` or `client/registerCapability` *during* `initialize` and waits for the response stalls → the client never gets the init result within its read cadence → `is_dead` → that language's LSP is gone for the session (no restart, LSP-08).

**Proof strength:** STATIC-PROVEN (recursion has no depth counter; init loop provably never responds to requests).
**Impact:** crash (malicious server kills the editor) / LSP permanently disabled (protocol stall).
**Suggested fix:** replace recursion with a `while` loop; in the init loop, answer server requests (or at least respond `null`/error) instead of deleting them.

---

### LSP-07 — Unbounded pending queue + full-text `didChange` on every keystroke while the server is initializing

**Class:** resource exhaustion · **Location:** `src/advanced/lsp/lsp_client.c:594-615`, `src/advanced/lsp/lsp_emitter.c:44-51`

```c
// lsp_client.c:595-615 — no cap, no coalescing
if (!is_initialize && !server->is_init_done) {
  LSP_PendingPacket* new_packet = malloc(sizeof(LSP_PendingPacket));   // :596 unchecked
  new_packet->params = strdup(params ? params : "{}");
  ... append to queue ...
  return (int)packet_id;
}

// lsp_emitter.c:44-51 — before init completes, EVERY change dumps the FULL file text
if (!is_init_done || sync_kind == 1) {
  char* full_text = dumpSelection(...INT_MAX...);
  cJSON_AddStringToObject(change, "text", full_text);
```

**Trigger:** open a 5 MB file whose LSP server takes minutes to initialize (rust-analyzer/jdtls on cold cache are notorious). Every keystroke produces a `didChange` whose `params` embed the **entire buffer** → the queue grows ~5 MB/keystroke → hundreds of MB and OOM in under a minute. When init finally completes, the flush loop (`lsp_client.c:955-986`) writes all of them back-to-back, flooding the server with thousands of stale full-document snapshots (the server re-parses each → CPU meltdown). The response contexts allocated for these queued requests (`lsp_client.c:1967-1970` etc.) also all stay registered.

**Proof strength:** STATIC-PROVEN (queue has no bound; full-dump branch triggers on `!is_init_done`).
**Impact:** memory exhaustion / hang; degrades every "open a big file while the server warms up" session.
**Suggested fix:** coalesce pending `didChange`s per URI (keep only the latest full text), cap queue length, and/or skip change notifications until `initialized` was sent.

---

### LSP-08 — Server crash is terminal for the session: no restart, zombie children, leaked response contexts

**Class:** resource leak / logic (robustness) · **Location:** `src/advanced/lsp/lsp_handler.c:125-151`, `src/advanced/lsp/lsp_client.c:194-203, 213`

```c
// lsp_handler.c:129-148 — a dead server cell is returned forever; only NEW languages spawn
LSPServerLinkedList_Cell* cell = list->head;
while (cell != NULL && strcmp(cell->lsp_server.language, language) != 0) cell = cell->next;
if (cell == NULL) { ... loadNewLSPServer ... }
return &cell->lsp_server;        // is_dead cells included — no revival, no respawn
```

`markServerDead` (`lsp_client.c:194-203`) sets `is_dead` and frees pending packets but **never clears `response_contexts`** (payloads — hover `LSP_Position*`, goto `GotoContext*` — leak until `LSP_closeLSPServer`), and never `waitpid`s: a server that dies mid-session becomes a **zombie** (reaping exists only in `LSP_closeLSPServer:213`), and every LSP feature for that language silently no-ops (`LSP_isServerReady` false) for the rest of the session — no user notification, no respawn attempt. OOM-killed or crashing servers (common with rust-analyzer on huge workspaces) therefore disable LSP invisibly.

**Proof strength:** STATIC-PROVEN.
**Impact:** LSP silently dead after one server crash; zombie accumulation; small payload leaks.
**Suggested fix:** on `is_dead`, notify the user and offer/attempt respawn (reset the cell via `LSP_resetServerStruct` + `loadNewLSPServer`); clear response contexts in `markServerDead`; `waitpid` on death detection (or install a SIGCHLD reaper).

---

### LSP-09 — No workspace confinement: a malicious server can silently open and modify arbitrary readable files

**Class:** security · **Location:** `src/advanced/lsp/lsp-features/lsp_tools.c:179-203`, `src/advanced/lsp/lsp-features/lsp_goto.c:12-35`

```c
// lsp_tools.c:179-203 — applyWorkspaceEditToFiles, unopened target branch
struct stat st;
if (stat(canonical_path, &st) != 0 || !S_ISREG(st.st_mode)) { ... refuse ... }
int saved_active = *data->files_state.current_file_index;
openNewFile(canonical_path, ...);            // :187 — ANY absolute regular file
...
applyTextEditsArray(lsp, &new_fc->cursor, doc_edit->edits, ...);   // :197 — modified in memory
```

**Trigger:** a compromised/malicious LSP server (supply-chain: servers are downloaded per `languages-features.json`) sends `workspace/applyEdit` (or a code action) with `file:///home/arno/.ssh/id_rsa` or `~/.bashrc`. The only validations are `file_name[0] == '/'` (`lsp_tools.c:137`) and `S_ISREG` (`:181`) — `realpath` even *follows symlinks* to resolve them. The file is opened into the editor without focus theft and **modified in memory**; a user who later saves persists the modification. `jumpToLocation` (`lsp_goto.c:12-19`) likewise opens any absolute regular file on goto (the comment says this is intentional for system headers, but there is no prefix check against the workspace root, and the apply-edit path goes beyond "view" into "modify"). `decodeFileURI` (`tools.c:462-510`) does reject NUL injection and non-`file://` schemes — good — but permits `..` and any absolute path.

**Proof strength:** STATIC-PROVEN.
**Impact:** security — arbitrary file disclosure (secrets rendered in the editor) and in-memory modification of arbitrary files (persistable via Ctrl+S), gated only on compromising the LSP server itself.
**Suggested fix:** confine apply-edit/goto targets to the workspace root (prefix check after `realpath`) or at least require explicit user confirmation before opening/modifying files outside it; refuse symlink escapes.

---

### LSP-10 — `strdup(NULL)` crash: text edits without `newText` (completion, formatting, code actions)

**Class:** crash · **Location:** `src/advanced/lsp/lsp_client.c:1158-1163, 1177-1180`

```c
LSP_TextEdit LSP_getTextEditOf(LSP_Range range, char* new_text) {
  ...
  text_edit.new_text = strdup(new_text);    // :1161 — glibc strdup(NULL) ⇒ SIGSEGV
}
LSP_TextEdit LSP_getTextEditFromJSON(cJSON* json) {
  LSP_Range range = LSP_getRangeFromJSON(cJSON_GetObjectItem(json, "range"));
  return LSP_getTextEditOf(range, cJSON_GetStringValue(cJSON_GetObjectItem(json, "newText")));  // :1179 NULL if missing
}
```

**Trigger:** any server response carrying a `TextEdit`/`textEdit` without a `newText` key (malformed server; also happens in the wild with servers emitting `{"range":…}` placeholders). Reachable from four request types: completion items (`lsp_client.c:1664`, `:1672` additionalTextEdits), formatting results (`lsp_formatting.c:29`), workspace/code-action edits (`lsp_client.c:1194`, `:1240`). The missing-`range` variant is also unguarded: `LSP_getRangeFromJSON(NULL)` → `LSP_getPositionFromJSON(NULL)` → `cJSON_GetNumberValue(NULL)` → NaN → `(int)` UB (x86: `INT_MIN`), which then clamps — but `newText` has no such path: `strdup(NULL)` segfaults before any clamping.

**Proof strength:** STATIC-PROVEN (glibc `strdup(NULL)` dereferences the pointer; universally crashes).
**Impact:** crash on malformed server output; one packet kills the editor.
**Suggested fix:** `new_text = cJSON_GetStringValue(...); if (!new_text) new_text = "";` (or skip the edit), and validate `range` presence in `LSP_getTextEditFromJSON`.

---

### LSP-11 — Unterminated fixed-size buffers from oversized server strings (signature help labels/docs)

**Class:** memory safety (over-read) · **Location:** `src/advanced/lsp/lsp_client.c:1809, 1814, 1817, 1834, 1853, 1856`

```c
// lsp_client.c:1807-1817 (representative)
cJSON* label = cJSON_GetObjectItem(sig_json, "label");
if (cJSON_IsString(label)) {
  strncpy(sig->label, label->valuestring, MESSAGE_LENGTH - 1);   // :1809 — no NUL if src ≥ 4091 chars
}
```

`MESSAGE_LENGTH` is 4092 and `sig->label`/`documentation`/`param->label` are exactly `char[MESSAGE_LENGTH]`. `strncpy(dst, src, 4091)` with `strlen(src) ≥ 4091` fills all 4091 bytes with non-NUL data and leaves `dst[4091]` **uninitialized** — the buffer is not terminated. Consumers then run unbounded scans: `strlen(sig->label)` (`lsp_signature_help.c:38`), `strchr(sig->label, '(')` (`:67`), `countStringFrame`, and popup printing (`pow.c:370-375`) — reading past the struct into adjacent heap until a stray NUL: information leak into the popup or segfault. Same pattern for parameter labels (`:1834`) and docs (`:1814/:1817/:1853/:1856`). (The `snprintf`-based parsers elsewhere — diagnostics, completion — are correctly bounded.)

**Proof strength:** STATIC-PROVEN (code); exploitation needs a server emitting ≥4 KB signature labels — trivial for a malicious one.
**Impact:** crash / heap info leak via malformed server response.
**Suggested fix:** use `snprintf(dst, sizeof(dst), "%s", src)` everywhere, or `strncpy` + explicit `dst[sizeof-1] = '\0'`.

---

### LSP-12 — Completion `detail` is parsed from the wrong JSON object; label-less items abort debug builds

**Class:** logic (wrong UI) / crash (debug) · **Location:** `src/advanced/lsp/lsp_client.c:1605-1620, 1602`

```c
cJSON* tmp_item;
if ((tmp_item = cJSON_GetObjectItem(json, "labelDetails")) != NULL) {   // :1607
  ... detail/description copied from labelDetails ...
}
// fill if present detail
if ((tmp_item = cJSON_GetObjectItem(tmp_item, "detail")) != NULL) {     // :1618  ← queries labelDetails (or NULL!), NOT json
  snprintf(item->detail, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(tmp_item));
}
```

**Trigger:** any completion response using the (far more common) **top-level** `detail` field without `labelDetails` — e.g. gopls, rust-analyzer, pyright item details. The second block re-queries the `labelDetails` sub-object (double-copying its detail) or NULL, so `item->detail` stays empty → the completion popup never shows item details. Additionally `assert(cJSON_GetObjectItem(json, "label") != NULL)` (`:1602`) aborts debug/ASAN builds on a label-less item (release prints `(null)` via `snprintf("%s", NULL)`). Minor: `description` is `char[MESSAGE_LENGTH]` but copied with `METHOD_MAX_LENGTH` (200) at `:1613` — gratuitous truncation.

**Proof strength:** STATIC-PROVEN.
**Impact:** wrong UI (missing detail text); debug-build abort on malformed items.
**Suggested fix:** `cJSON_GetObjectItem(json, "detail")` at `:1618`; replace the label assert with a default/skip; use `sizeof(item->description)`.

---

## LOW

### LSP-13 — `compareTextEdit` qsort comparator never returns 0 → UB + nondeterministic ordering of same-position edits

**Class:** logic / UB · **Location:** `src/advanced/lsp/lsp-features/lsp_tools.c:227-238`

```c
return e1->range.pos1.column <= e2->range.pos1.column ? 1 : -1;   // :237 — equal elements ⇒ 1, never 0
```

Edits with identical start row+column (servers do emit these in refactors: e.g. replace-line + insert-at-line-start) compare "inconsistent" (violates strict weak ordering → undefined behavior for `qsort`, and the application order between equal-position edits is arbitrary). Since `applyTextEditsArray` applies bottom-to-top relying on this order (`lsp_tools.c:31-32`), two same-position edits can be applied in either order → the second edit's range is evaluated against already-modified text → corrupted result. Crash risk with glibc qsort is low; wrong-output risk is real.
**Proof:** comparator defect STATIC-PROVEN; crash SUSPECT (run a formatting/code-action response with two edits sharing a start position under ASAN to confirm ordering).
**Impact:** wrong edit application for overlapping/same-position edits.
**Fix:** return 0 for equal positions and use a stable secondary key (e.g. end position).

### LSP-14 — `closeFile` never sends `textDocument/didClose`; reopen re-sends `didOpen` at hardcoded version 1 *(cross-module root cause)*

**Class:** protocol correctness · **Location:** `src/data-management/file_management.c:74-93` (no didClose), `src/advanced/lsp/lsp_client.c:1913` (`LSP_getJSONTextDocumentItem(file_name, lsp->language, 1, file_content)`)

Ctrl+W (`editor_input.c:703-706` → `closeFile`) destroys the buffer but notifies no server — only the language-change popup sends `didClose` (`language_popup.c:66`). Consequences: (a) the server keeps every closed document open forever (server-side memory leak) and keeps publishing diagnostics for it (discarded client-side at `lsp_notification_dispatcher.c:30-33`, wasted traffic); (b) reopening the same path sends `didOpen` with version **1** while the server still believes the document lives at version N → version regression / stale-document state on most servers; (c) `global_version` (`lsp_emitter.c:9`) never resets, so subsequent `didChange`s jump far ahead of the reopened document's v1 baseline.
**Proof:** STATIC-PROVEN. **Impact:** server-side resource leak, stale/incorrect diagnostics after reopen.
**Fix:** call `LSP_notifyLspFileDidClose` in `closeFile` for LSP-enabled buffers; track per-document versions instead of a hardcoded 1.

### LSP-15 — Error/orphan responses leak the popped context's payload

**Class:** resource leak · **Location:** `src/advanced/lsp/lsp_response_dispatcher.c:26-29, 33-43, 74-76`

`LSP_popResponseContext` transfers `context.payload` ownership to the stack struct (`lsp_client.c:677`). Three early-return paths never free it: file-not-found (`:26-29`), server `error` responses (`:33-43` — hover payload `LSP_Position*`, goto payload `GotoContext*` leak on **every** errored hover/goto), and unknown-method (`:74-76`). Bounded leak per request, but a server that errors on every hover request leaks steadily.
**Proof:** STATIC-PROVEN. **Impact:** small unbounded-over-time leak.
**Fix:** `free(context.payload)` before each early return (and in the unknown-method branch).

### LSP-16 — String request ids (legal in JSON-RPC) break id matching → failed handshake / orphan dispatch

**Class:** protocol correctness · **Location:** `src/advanced/lsp/lsp_client.c:996-1002, 915`

`LSP_getPacketID` does `(unsigned long)cJSON_GetNumberValue(id_obj)`; cJSON 1.7.19 returns **NaN** for non-numbers, and `(unsigned long)NaN` is UB (x86-64: `0xFFFFFFFF80000000`). A server that answers `initialize` with a **string** id (permitted by JSON-RPC 2.0 and used by some server stacks) never matches `tmp_id` → the init loop (`:904-920`) spins until the 1 s read cadence expires → server marked dead (LSP-08). String ids on responses hit the same mismatch → pop failure → LSP-01's abort/UB path.
**Proof:** STATIC-PROVEN (modulo the exact UB value; verify by feeding `{"id":"1",...}` through a stub server).
**Impact:** handshake failure / orphan-response crash with id-using-string servers.
**Fix:** compare ids as cJSON items (or stringify both sides) instead of numeric cast.

### LSP-17 — `sendInit` passes `getenv("PWD")` which may be NULL → `strncpy(NULL)` segfault

**Class:** crash (edge) · **Location:** `src/advanced/lsp/lsp_handler.c:155-156`, `src/utils/tools.c:182-190`

`sendInit` uses `workspace_settings.is_used ? workspace_settings.dir_path : getenv("PWD")`. With no workspace settings and `PWD` unset (e.g. `env -u PWD al file.py`, some service/PTY launchers), `buildInitPacket` → `getLocalURI(NULL, …)` → `realpath(NULL,…)` fails → fallback `strncpy(abs_path, NULL, PATH_MAX-1)` (`tools.c:185`) → segfault on the init thread.
**Proof:** STATIC-PROVEN (path), precondition rare. **Impact:** crash at first LSP server launch.
**Fix:** NULL-check the workspace path (fall back to `"/"` or skip LSP init) and guard `getLocalURI` against NULL.

### LSP-18 — Untitled buffers get the invalid URI `file://untitled`; their diagnostics are silently dropped

**Class:** logic · **Location:** `src/io-management/io_manager.c:425` (`path_abs = "untitled"`), `src/advanced/lsp/lsp_client.c:1097-1104` (`getLocalURI`), `src/utils/tools.c:462-510` (`decodeFileURI` requires `/`)

Assigning an LSP language to an untitled buffer (language popup) makes `setLspDatas` enable LSP with `path_abs == "untitled"` → `didOpen`/requests carry URI `file://untitled` (relative, invalid). The server may still complete against it, but any `publishDiagnostics` echoing that URI fails `decodeFileURI` (no leading `/`) → `getIndexFileContainerForUri` returns -1 → diagnostics silently dropped (`lsp_notification_dispatcher.c:30-33`).
**Proof:** STATIC-PROVEN. **Impact:** half-broken LSP on untitled buffers (no diagnostics, bogus URI on the wire).
**Fix:** use an in-memory scheme URI (e.g. `untitled://alwide/<id>`) or disable LSP requests until the buffer has a real path.

### LSP-19 — Server-originated requests answered incorrectly or ignored

**Class:** protocol correctness · **Location:** `src/advanced/lsp/lsp_dispatcher.c:36-40`, `src/advanced/lsp/lsp_client.c:918-919`

Unknown server requests get `LSP_sendResponse(lsp, id, NULL)` → `{"result": null}` instead of a JSON-RPC **error** (`-32601 MethodNotFound`) — spec-violating and can confuse servers that distinguish success/null. `window/showMessageRequest`, `client/registerCapability`, `$/progress` etc. are never answered (notification dispatcher logs "NOT SUPPORTED", `lsp_notification_dispatcher.c:43-45`), and during init they are deleted outright (LSP-06). Servers that block awaiting these responses can stall.
**Proof:** STATIC-PROVEN. **Impact:** interoperability stalls with chatty servers.
**Fix:** respond `-32601` for unsupported requests; implement `window/showMessageRequest` (respond `null`) and `client/registerCapability` (ack).

---

## Notes (verified, not bugs)

- **SIGPIPE**: ignored process-wide (`setup.c:14`) — writes to dead servers return `EPIPE` and are handled (`lsp_client.c:529-538`).
- **Child fd hygiene** in `LSP_openLSPServer` (`lsp_client.c:101-147`): correct, including the `> STDERR_FILENO` guards and `O_NOFOLLOW` stderr log; `prctl(PR_SET_PDEATHSIG)` has the classic pre-prctl parent-death race (negligible).
- **cJSON NULL tolerance** (1.7.19): `GetObjectItem(NULL)→NULL`, `GetArraySize(NULL)→0`, `GetStringValue(non-string)→NULL`; `fprintf("%s", NULL)` prints `(null)` on glibc — cosmetic only. Unchecked `malloc`s exist throughout (pending packets `lsp_client.c:596`, contexts `:661`, feature arrays `lsp_formatting.c:27`, `lsp_code_action.c:34`, `lsp_client.c:1191/1218/1227/1457/1581/1670/1726/1798/1822`) — OOM-only NULL-deref surface, same class as DM-13 in report 02, not re-listed.
- **Position encoding**: client advertises utf-8/16/32 (`lsp_client.c:748-751`) and all three conversion paths exist; UTF-16 default matches most servers.
- `allocateNewLSPServerToLSPServerList` (`lsp_handler.c:110-116`) is dead code (no callers) with an unchecked malloc.

---

## Summary table

| ID | Severity | Class | One-line | Proof |
|----|----------|-------|----------|-------|
| LSP-01 | HIGH | crash / mem-safety | Packets without id+method `assert(false)`-abort debug builds; orphan/duplicate responses dispatch an **uninitialized** `LSP_ResponseContext` in release (garbage `strcmp` → segfault) | STATIC-PROVEN |
| LSP-02 | HIGH | hang | `LSP_readPacket` has per-read but no overall timeout — a server dribbling a 64 MiB body freezes the UI indefinitely; init-thread first read is fully unguarded | STATIC-PROVEN |
| LSP-03 | HIGH | corruption | Response handlers apply the target file's edits through the **active** file's cursor/history/payload (tab switch while a request is pending) → wrong buffer edited, poisoned undo, diverged server docs | STATIC-PROVEN |
| LSP-04 | HIGH | logic / data loss | No cancellation/staleness checks: Ctrl+S's 200 ms budget expires → unformatted save, late full-document formatting overwrites edits typed in the meantime; Ctrl+R stacks un-deduped formatting; per-keystroke completions never cancelled | STATIC-PROVEN |
| LSP-05 | MEDIUM | protocol | Header parse consumes bytes then abandons stream on short reads, wrong header order/BOM, or rejected `Content-Length` → cascading packet loss / permanently desynced connection | STATIC-PROVEN |
| LSP-06 | MEDIUM | crash / protocol | Unbounded recursion per `window/logMessage` → stack-overflow SIGSEGV; server requests during init deleted without response → servers stall, init fails | STATIC-PROVEN |
| LSP-07 | MEDIUM | resource exhaustion | Pending queue unbounded while `!is_init_done`; every keystroke buffers a **full-text** `didChange` → OOM on slow-init + big files, server flood on flush | STATIC-PROVEN |
| LSP-08 | MEDIUM | leak / robustness | Dead server never restarted (features silently no-op for the session), children become zombies (waitpid only at close), `markServerDead` leaks response-context payloads | STATIC-PROVEN |
| LSP-09 | MEDIUM | security | No workspace confinement: `workspace/applyEdit` and goto silently open+modify **any** absolute regular file (symlinks followed) — malicious server can touch `~/.ssh/id_rsa` etc. | STATIC-PROVEN |
| LSP-10 | MEDIUM | crash | `strdup(NULL)` in `LSP_getTextEditOf` when a `textEdit` lacks `newText` (completion/formatting/code actions) → segfault | STATIC-PROVEN |
| LSP-11 | MEDIUM | mem-safety | `strncpy(…, MESSAGE_LENGTH-1)` leaves signature labels/docs/param-labels unterminated for ≥4091-char server strings → over-read leaks/crash in popup code | STATIC-PROVEN |
| LSP-12 | MEDIUM | logic / crash(debug) | Completion `detail` read from the `labelDetails` sub-object instead of the item root → details never shown; label-less items abort debug builds | STATIC-PROVEN |
| LSP-13 | LOW | logic / UB | `compareTextEdit` never returns 0 → qsort UB + nondeterministic order for same-position edits → corrupted edit application | STATIC-PROVEN (crash SUSPECT) |
| LSP-14 | LOW | protocol | `closeFile` never sends `didClose` (cross-module); reopen sends `didOpen` v1 against a server at version N → server-side doc leak, stale diagnostics | STATIC-PROVEN |
| LSP-15 | LOW | leak | Error/orphan/unknown-method response paths pop the context but never `free(context.payload)` | STATIC-PROVEN |
| LSP-16 | LOW | protocol | String request ids (JSON-RPC-legal) → NaN→`unsigned long` cast → handshake/response id matching fails → dead server or LSP-01 path | STATIC-PROVEN |
| LSP-17 | LOW | crash (edge) | `getenv("PWD") == NULL` (no workspace, PWD unset) → `strncpy(NULL)` segfault in init thread | STATIC-PROVEN |
| LSP-18 | LOW | logic | Untitled buffers use invalid URI `file://untitled`; their diagnostics are silently dropped (decode requires leading `/`) | STATIC-PROVEN |
| LSP-19 | LOW | protocol | Unknown server requests answered `result:null` instead of `-32601`; `showMessageRequest`/`registerCapability` ignored → server stalls | STATIC-PROVEN |

*End of report 03. Refuted leads (init-thread race, stale FileContainer pointers, per-read hang, UTF-16 walk) are documented at the top so subsequent phases don't re-investigate them.*
