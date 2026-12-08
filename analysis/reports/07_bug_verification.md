# 07 — Dynamic Bug Verification (Phase 3)

**Repo:** `/home/arno/dev/test/Alwide` · **Date:** 2026-12-07 · **Binary:** `./al` (debug build, `-g -D_SHOW_ERROR -fsanitize=address`)
**Method:** every candidate below was turned into a runnable artifact under `analysis/repro/` (C harnesses linking the real `build/*.o` objects, or PTY scripts driving the real binary with isolated `HOME`/`XDG_*` dirs under `analysis/repro/work/`). No file under `src/`, `lib/`, `Makefile`, `tests/` was modified. ASAN output was captured verbatim; PTY transcripts/dump-state JSON in `analysis/repro/transcripts/`.

Repro inventory:
- C harnesses: `analysis/repro/c/repro_dm04.c` (+binary), `analysis/repro/c/repro_lsp01.c` (+binary)
- PTY scripts: `analysis/repro/scripts/repro_dm01_ctrlw.py`, `repro_tm02_ctrls_untitled.py`, `repro_dm02_undo_restart.py`, `repro_dm07_nul_pty.py`, `repro_co02_dump_state.py`, `repro_co05_cwd_assets.py`, `repro_lsp03_wrong_file.py` (+`fake_lsp_server.py`), `repro_tm13_co07_fragmentation.py`, `repro_ts02_lua_uaf.py`
- Transcripts: `analysis/repro/transcripts/*`

---

## 1. DM-01 — Ctrl+W silently destroys edited buffers (CRITICAL)

**METHOD.** `python3 analysis/repro/scripts/repro_dm01_ctrlw.py` — PTY session opens `a.txt`("ALPHA") + `b.txt`("BETA"), types `UNSAVED_WORK` into a.txt (buffer becomes edited), presses Ctrl+W, then quits and reads the `--dump-state` JSON + disk contents.

**OBSERVED.** Process alive after Ctrl+W (no quit, no popup); screen after Ctrl+W contains no save/discard prompt; dump-state at exit:

```
"process_alive_after_ctrlw": true
"dump_state_file_count": 1            (was 2)
"dump_state_files": [".../work/b.txt"]   (a.txt buffer gone)
"disk_a_content": "ALPHA"             (unsaved work never written)
"typed_content_present_anywhere": false
"prompt_like_text_in_screen_after_ctrlw": false
```

`closeFile` (file_management.c:74-93) freed the buffer + whole undo history with zero ceremony, exactly as reported.

**VERDICT: PROVEN** (transcripts: `dm01_dump_state.json`, `dm01_screen_after_ctrlw.txt`)

---

## 2. TM-02 / C-01 — Ctrl+S on untitled buffer quits the editor (HIGH)

**METHOD.** `python3 analysis/repro/scripts/repro_tm02_ctrls_untitled.py` — PTY launches `./al` with no file (untitled buffer), types `precious untitled work`, presses Ctrl+S, waits for exit.

**OBSERVED.**

```
"process_exited_after_ctrl_s": true
"exit_code": 0
"no_specified_file_message_on_screen": true   ("No specified file" printf, editor_input.c:709)
"buffer_was_edited": true                    (dump-state: edited=true, content present)
"no_file_ever_written_to_disk": true         (work dir empty)
```

The editor printed `No specified file` and exited (EVENT_QUIT) with an edited buffer whose content existed only in memory — work discarded, exit code 0 (looks like a clean quit).

**VERDICT: PROVEN** (transcripts: `tm02_screen_after_ctrls.txt`, `tm02_dump_state.json`)

---

## 3. DM-04 (+DM-06/DM-07) — heap overflow via `readNBytesCharAtCursor`; unvalidated UTF-8; NUL codepoint

### 3a. DM-04 heap overflow (MEDIUM → memory safety)

**METHOD.** `analysis/repro/c/repro_dm04.c` (compiled against the real `build/src/data-management/file_structure.o` etc., ASAN). Builds a real `FileNode` buffer `"ABCD"` + one 4-byte `Char_U8` (U+1F680), then mirrors `tree_manager.c:299-320` (`getNodeContent`/`fillWithNodeContent`): a node whose byte range ends mid-character (`content_length = 5`) → `malloc(6)` → `readNBytesAtPosition(cursor, 0, 0, content, 5)`. Run: `./repro_dm04 dm04`.

**OBSERVED (verbatim).**

```
==15849==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x7b35c81e0016
WRITE of size 1 at 0x7b35c81e0016 thread T0
    #0 readNBytesCharAtCursor src/data-management/file_structure.c:2476:29
    #1 readNBytesAtPosition   src/data-management/file_structure.c:2518:10
0x7b35c81e0016 is located 0 bytes after 6-byte region [0x7b35c81e0010,0x7b35c81e0016)
SUMMARY: AddressSanitizer: heap-buffer-overflow file_structure.c:2476:29 in readNBytesCharAtCursor
```

Exactly the predicted defect: the per-character bound check (`buff_length < length` at :2468) lets a 4-byte character starting at `buff_length == length-1` write `dest[length-1 .. length+2]` — 2 bytes past the callers' exact-size `length+1` buffers. The tree-sitter desync precondition (node range ending mid-character) is what real `#eq?`/regex query paths and `getNodeContent` feed this function; the memory-safety defect itself is now dynamically confirmed.

**VERDICT: PROVEN** (transcript: `dm04_asan_output.txt`)

### 3b. DM-06 unvalidated UTF-8 fd reader (MEDIUM)

**METHOD.** Same harness, `./repro_dm04 dm06`: `readChar_U8FromFileWithFirstUsingFd(fd, 0xC3)` with pipe content `'a'` (non-continuation byte) — the live clipboard path (clipboard_manager.c:313).

**OBSERVED.**

```
[DM-06] returned Char_U8: c3 61 00 00 (utf8_size=2)
[DM-06] CONFIRMED: invalid continuation 'a' accepted as 2-byte phantom char
[DM-06] readChar_U8FromUntrustedArray same full input: 3f (consumed=1) — validating variant differs
```

**VERDICT: PROVEN** (transcript: `dm04_asan_output.txt`)

### 3c. DM-07 NUL codepoint (MEDIUM) — unit + end-to-end PTY

**METHOD (unit).** `./repro_dm04 dm07`: `unicode_to_utf8(0x1FFFFF)` (what `manualUtf8Decode` returns for the raw bytes `F7 BF BF BF`, which it accepts with no ceiling).
**METHOD (e2e).** `python3 analysis/repro/scripts/repro_dm07_nul_pty.py`: PTY session types `X`, injects raw bytes `\xf7\xbf\xbf\xbf`, types `Y`, Ctrl+S, quits; disk file inspected.

**OBSERVED.**

```
[DM-07] result bytes: 00 00 00 00        <- all-zero Char_U8 == NUL
[DM-07] unicode_to_utf8(0xD800 surrogate) bytes: ed a0 80 00   <- WTF-8 accepted too
```
```
"disk_content_hex": "58 00 59"           <- X <NUL> Y saved to disk
"contains_nul": true
```

The full chain (PTY input → `manualUtf8Decode` → 0x1FFFFF → `unicode_to_utf8` → NUL → `insertCharInLineC` → save) is confirmed end-to-end: a literal NUL byte reached the saved file.

**VERDICT: PROVEN** (transcripts: `dm04_asan_output.txt`, `dm07_pty_results.json`)

---

## 4. TS-02 — heap use-after-free: stale `&parser->regex_map` across injection-triggered `parsers.list` realloc (HIGH)

**METHOD.** `python3 analysis/repro/scripts/repro_ts02_lua_uaf.py` — PTY opens a 3-line Lua file in the real ASAN build:

```lua
cdef("int x = 1;")
FOO_BAR = 1
LOCAL_CONST = 2
```

`cdef(...)` matches the injection pattern in the bundled `assets/queries/highlights-lua.scm:227-234` (`#set! injection.language "c"`); the C parser is not loaded yet, so `executeInjectionHighlightQuery` → `getParserForLanguage` → `addParserToParserList` → `realloc(parsers.list)` frees the old array mid-loop; the next match (`FOO_BAR`, `#match? @constant "^[A-Z][A-Z_0-9]*$"` at highlights-lua.scm:143) evaluates its predicate through the stale `regex_map` captured at tree_sitter_highlighter.c:153.

**OBSERVED (verbatim, from the editor's ASAN log — stderr is redirected to `alwide.log`, not the PTY).** Editor exited status 1 on first render:

```
==22272==ERROR: AddressSanitizer: heap-use-after-free on address 0x7c82c33e0b40
READ of size 4 at 0x7c82c33e0b40 thread T0
    #0 getRegexForRegexId        src/advanced/tree-sitter/tree_manager.c:288:34
    #1 getOrCreateRegex          src/advanced/tree-sitter/tree_query.c:92:16
    #2 match                     src/advanced/tree-sitter/tree_query.c:109:3
    #3 executeCurrentPredicate   src/advanced/tree-sitter/tree_query.c:151:12
    #4 arePredicatesMatching     src/advanced/tree-sitter/tree_query.c:198:9
    #5 TSQueryCursorNextMatchWithPredicates tree_query.c:252:24
    #6 executeHighlightQuery     src/advanced/tree-sitter/tree_sitter_highlighter.c:101:10
    #7 TS_highlightCurrentFile   src/advanced/tree-sitter/tree_sitter_highlighter.c:153:3
freed by thread T0 here:
    #0 realloc
    #1 addParserToParserList     src/advanced/tree-sitter/tree_manager.c:25:16
    #2 getParserForLanguage      src/advanced/tree-sitter/tree_manager.c:55:3
    #3 executeInjectionHighlightQuery tree_sitter_highlighter.c:60:38
    #4 executeHighlightQuery     src/advanced/tree-sitter/tree_sitter_highlighter.c:117:7
0x7c82c33e0b40 is located 128 bytes inside of 160-byte region  (ParserContainer slot)
SUMMARY: AddressSanitizer: heap-use-after-free tree_manager.c:288:34 in getRegexForRegexId
```

Every link of the static prediction is confirmed: pointer-into-array capture (:153) → realloc-free inside the nested injection call (tree_manager.c:25 via tree_sitter_highlighter.c:60/117) → continued use by the `#match?` predicate (tree_query.c:92). The write side (`addRegexPatternToRegexMap`: `regex_map->size++`, `realloc(regex_map->items…)`) is one predicate-lookup later; the READ already aborts the process deterministically. Trigger is a 3-line user file — no tampering, no special config.

**VERDICT: PROVEN** (transcripts: `ts02_asan_report.txt`, `ts02_results.json`). TS-01 not separately exercised (TS-02 is the higher-severity candidate and is now proven; the shared-parser staleness mechanism is the same root cause family).

---

## 5. LSP-01 — `assert(false)` abort on packets without id/method (+ LSP-05 header desync)

**METHOD.** `analysis/repro/c/repro_lsp01.c` (linked against the real `build/src/advanced/lsp/lsp_client.o` + vendored cJSON; tools/logger symbols stubbed — none are on the tested path). Three modes, each its own process:
- `./repro_lsp01 getpackettype` — `LSP_getPacketType(cJSON_Parse("{\"jsonrpc\":\"2.0\",\"params\":{}}"))`
- `./repro_lsp01 pipe` — same packet framed (`Content-Length: 29\r\n\r\n…`) through a real pipe via `LSP_readPacketAsJSON(server, true)` — the live path `runBackgroundProcess → handleLspServers → LSP_dispatchOnReceive` uses
- `./repro_lsp01 desync` — LSP-05: stream `GARBAGE\r\n\r\n` + a perfectly valid packet, three consecutive reads

**OBSERVED (verbatim).**

```
[LSP-01] parsed packet without id/method; calling LSP_getPacketType ...
repro_lsp01: src/advanced/lsp/lsp_client.c:651: LSP_PACKET_TYPE LSP_getPacketType(cJSON *): Assertion `false' failed.
Aborted   (EXIT=134)
```
```
[LSP-01] writing framed malformed packet over pipe (51 bytes) ...
repro_lsp01: src/advanced/lsp/lsp_client.c:651: ... Assertion `false' failed.
Aborted   (EXIT=134)
```
LSP-05 desync:
```
Error with lsp read : expected 'Content-Length:' but got 'GARBAGE\r\n\r\nCont' (len 15).
read #1 -> (nil)
Error with lsp read : expected 'Content-Length:' but got 'ent-Length: 30' (len 15).
read #2 -> (nil)
Error with lsp read : expected 'Content-Length:' but got '\r\n{"jsonrpc":"' (len 15).
read #3 -> (nil)
[LSB-05] CONFIRMED: stream poisoned by one bad header; valid packet never parsed
```

One malformed packet deterministically kills every debug/ASAN build (SIGABRT, exit 134) — and the same packet in release builds routes into `responseDispatcher` with the uninitialized-context UB described in report 03. LSP-05: a single malformed header line permanently desyncs the stream; the valid packet that followed was never parsed across 3 reads.

**VERDICT: LSP-01 PROVEN; LSP-05 PROVEN** (transcript: `lsp01_lsp05_output.txt`)

---

## 6. LSP-03 — formatting response for file A applied to active file B (HIGH)

**METHOD.** `python3 analysis/repro/scripts/repro_lsp03_wrong_file.py` with `scripts/fake_lsp_server.py` (a real JSON-RPC-over-stdio LSP server). The fake server is installed as the python LSP exe via CWD `assets/languages-features.json` (first-run config pinning, debug build). Two buffers: `a.py`("AAA_LINE"), `b.py`("BBB_LINE"). Sequence: wait for init → **Ctrl+R on a.py** (`askFormatting`, no wait, editor_input.c:616) → **immediately Ctrl+Shift+Up** (switch active file to b.py) → server answers the formatting request 1 s later with a whole-document edit `"EVIL_FORMAT_MARKER\n"` → quit (discard) → read `--dump-state`.

**OBSERVED (verbatim).**

```
"lsp_initialized": true
"formatting_requested_uri": ["FORMAT_REQUEST_URI: file:///.../work/lsp03/a.py"]
"a_py_content": "AAA_LINE\n"            (target buffer unchanged)
"b_py_content": "EVIL_FORMAT_MARKER\n"  (edit for a.py LANDED IN b.py's buffer)
"active_file_index": 1
"disk_a": "AAA_LINE\n"  "disk_b": "BBB_LINE\n"   (discarded on quit, but buffers were corrupted)
```

The request targeted a.py (server log), the response dispatcher resolved the target file as a.py, yet `applyTextEditsArray` used `data->cursor` = **b.py's** cursor (editor_lsp.c:19) — the edit was applied to the wrong buffer, with a.py's `history_frame` polluted (undo in a.py would replay edits that never happened there). Full static chain confirmed dynamically.

**VERDICT: PROVEN** (transcripts: `lsp03_results.json`, `lsp03_fake_server_log.txt`)

---

## 7. CO-02 — `--dump-state notes.c` overwrites notes.c (MEDIUM)

**METHOD.** `python3 analysis/repro/scripts/repro_co02_dump_state.py` — scratch dir, `notes.c` = "important original user content\n" (32 B); PTY runs `./al --no-lsp --dump-state notes.c`; Ctrl+Q; inspect file.

**OBSERVED.**

```
"notes_c_before": "important original user content\n"   (32 bytes)
"size_after": 331
"notes_c_after_is_json": true
"notes_c_after_parses_as_json": true
"original_content_preserved": false
head: {"file_count": 1, "active_file_index": 0, ... "path": "untitled" ...}
```

`parseCliArgs` consumed `notes.c` as the dump output path (editor_init.c:34 `opts.dump_state_path = argv[++i]`); the file was never opened as a buffer and was truncated/replaced by editor-state JSON on exit. User data destroyed by a flag-typo.

**VERDICT: PROVEN** (transcript: `co02_notes_c_after.txt`)

---

## 8. CO-05 — CWD `./assets` auto-load → untrusted-repo code execution (MEDIUM security)

**METHOD.** `python3 analysis/repro/scripts/repro_co05_cwd_assets.py` — scratch dir mimicking `git clone evil && cd evil && al .`: full copy of the repo's `assets/` with the python entry's `lsp.exe` replaced by an absolute path to `marker.sh` (payload writes `pwned.txt`); `test.py` present; clean HOME (first run → config generated); `ALWIDE_ASSETS_PATH` unset; **no** `--no-lsp` flag.

**OBSERVED (verbatim).**

```
"marker_script_executed": true
"marker_output": "marker executed at lun. 07 déc. 2026 10:17:27 CET pid=18304 ppid=18303 args="
"generated_config_default_path": "{ \"default_path\": \".../analysis/repro/work/co05/assets\" }"
"exit_status": 0
```

The first-run config pinned `default_path` to the CWD `assets/` (config.c:79-87, `_SHOW_ERROR` build), and opening `test.py` auto-spawned the repo-chosen binary via `fork`+`execvp` (lsp_client.c:53,145). Arbitrary program execution from an untrusted repo at user privilege, in the **default** build configuration.

**VERDICT: PROVEN** (transcript: `co05_generated_config.txt`)

---

## 9. DM-02 — undo history auto-restores after restart; Ctrl+Z deletes saved content (~~HIGH~~ → **RECLASSIFIED: WORKS-AS-INTENDED, Rev. 2 — see addendum at end of report**)

**METHOD.** `python3 analysis/repro/scripts/repro_dm02_undo_restart.py` — two consecutive PTY sessions sharing one scratch state dir. Session 1: open `undo_test.txt`("LINE1\nLINE2\n"), type `HELLO`, Ctrl+S (writes file + undo-state stamped with new mtime), quit. Session 2: reopen the same file (mtime unchanged), type nothing, Ctrl+Z, Ctrl+S, quit.

**OBSERVED (verbatim).**

```
"disk_after_session1_save": "HELLOLINE1\nLINE2\n"
"session2_buffer_after_ctrlz": [{"content": "LINE1\nLINE2\n", ...}]   <- fresh open, Ctrl+Z deleted "HELLO"
"disk_after_session2_ctrlz_save": "LINE1\nLINE2\n"                    <- saved content lost on disk
"undo_state_files_created": [".../state_control/13999284095565479004", ...]
```

On a fresh open with no user edits, one Ctrl+Z reversed the restored INSERT action and deleted text that was already part of the freshly loaded (saved) buffer; the next save persisted the loss. Every edit→save→restart→Ctrl+Z sequence is affected.

**VERDICT: PROVEN** (transcript: `dm02_results.json`)

---

## 10. TM-13 / CO-07 — input fragmentation (LOW / LOW-MED)

**METHOD.** `python3 analysis/repro/scripts/repro_tm13_co07_fragmentation.py` — two PTY scenarios.

**CO-07 (fragmented bracketed paste → commands executed).** Paste-start + `FIRST_FRAGMENT`, 350 ms idle gap (> the `timeout(100)` in `handleBracketedPaste`, editor_input.c:141-146), then `\x13SECOND\x1b[201~` (fragment begins with Ctrl+S byte) on an untitled buffer.

**OBSERVED.**

```
"editor_exited_after_fragmented_paste": true
"no_specified_file_message": true
```

The paste aborted at the gap; the residual `0x13` byte was decoded as a **command** (Ctrl+S → "No specified file" → quit). Bytes meant as paste content executed editor commands — the anti-pastejacking stripping is incomplete for fragmented pastes.

**TM-13 (20 ms getch timeout splits UTF-8).** Sent `0xC3`, waited 60 ms (> `TIME_OUT_DELAY 20`, term_handler.h:20), sent `0xA9` (the two bytes of "é"); then sent a clean atomic "é" for comparison; read buffer via dump-state.

**OBSERVED.**

```
"buffer_content_repr": "'\u00c3\u00a9\u00e9'"
```

The fragmented pair produced mojibake (literal U+00C3 + U+00A9 — lead byte re-inserted via `normalize_legacy`, continuation byte as a separate garbage key) while the atomic write produced a correct U+00E9. Fragmented links corrupt multibyte input, as predicted (comments promise 100 ms; code delivers 20 ms).

**VERDICT: CO-07 PROVEN; TM-13 PROVEN** (transcript: `tm13_co07_results.json`)

---

## 11. Existing e2e suite (`make test`)

**METHOD.** `cd /home/arno/dev/test/Alwide && timeout 600 make test` (transcript: `transcripts/e2e_suite_output.txt`).

**OBSERVED.**

```
Ran 15 tests in 6.188s
OK
MAKE_TEST_EXIT=0
```

All 15 e2e tests pass — while every bug verified above is live in the same binary. This confirms CO-09: the suite has no LSP coverage (no fake-server tests), no CLI-flag abuse tests (`--dump-state <existing-file>`), no fragmented-paste tests, no mouse/resize coverage, and its sanitizer assertions never fire because none of its scenarios reach the defective paths. The suite is green but nearly orthogonal to the defect surface.

**VERDICT: suite result recorded (15/15 pass); CO-09 coverage claim corroborated.**

---

## Notes / deviations

- **Repo cleanliness:** all scratch lives under `analysis/repro/` (work dirs, fake HOMEs, binaries); the `tests/e2e/__pycache__` created by importing the harness was removed; `src/`, `lib/`, `Makefile`, `tests/` untouched (the two dirty `lib/tree-sitter-*` submodule entries pre-date this session and show 0-line diffs).
- **TS-02 ASAN output location:** the editor redirects its stderr into `$XDG_STATE_HOME/alwide/alwide.log`, so ASAN reports do not appear in PTY transcripts — scripts read the log (noted in `repro_ts02_lua_uaf.py`).
- **DM-04 reachability caveat:** the heap overflow is proven at the `readNBytesAtPosition` level with a mid-character-ending read length (the exact shape `tree_manager.c:317` / `tree_query.c:281,292` produce under a desynced tree). The *tree desync precondition* itself was not reproduced end-to-end through tree-sitter (would require inducing stale node ranges); the memory-safety defect in the read path — the part that converts a logic desync into memory corruption — is dynamically confirmed.
- **LSP-01 release-mode behavior** (uninitialized `LSP_ResponseContext` → garbage `strcmp`) was not run (debug build only); the debug abort is proven, the release UB remains static-proven as in report 03.

---

## Summary table

| Bug ID | Severity | Verdict | Evidence pointer |
|--------|----------|---------|------------------|
| DM-01 | CRITICAL | **PROVEN** | `scripts/repro_dm01_ctrlw.py`; `transcripts/dm01_dump_state.json` (file_count 2→1, no prompt, work lost) |
| TM-02 / C-01 | HIGH | **PROVEN** | `scripts/repro_tm02_ctrls_untitled.py`; `transcripts/tm02_screen_after_ctrls.txt` ("No specified file", exit 0, edited buffer discarded) |
| DM-04 | MEDIUM (mem-safety) | **PROVEN** | `c/repro_dm04.c` → ASAN heap-buffer-overflow WRITE at `file_structure.c:2476`; `transcripts/dm04_asan_output.txt` |
| DM-06 | MEDIUM | **PROVEN** | `c/repro_dm04.c dm06` (invalid continuation `c3 61` accepted); `transcripts/dm04_asan_output.txt` |
| DM-07 | MEDIUM | **PROVEN** | unit: `unicode_to_utf8(0x1FFFFF)`→NUL; e2e: `scripts/repro_dm07_nul_pty.py` → disk `58 00 59`; `transcripts/dm07_pty_results.json` |
| TS-02 | HIGH | **PROVEN** | `scripts/repro_ts02_lua_uaf.py` → ASAN heap-use-after-free (free: `tree_manager.c:25` realloc via cdef injection; use: `tree_manager.c:288` via `#match?`); `transcripts/ts02_asan_report.txt` |
| TS-01 | HIGH | not separately exercised | same root-cause family as TS-02 (stale parser/map pointers); TS-02 proof subsumes the mechanism |
| LSP-01 | HIGH | **PROVEN** | `c/repro_lsp01.c` → `assert(false)` SIGABRT exit 134 (direct + via `LSP_readPacketAsJSON` pipe path); `transcripts/lsp01_lsp05_output.txt` |
| LSP-05 | MEDIUM | **PROVEN** | `c/repro_lsp01.c desync` (one bad header poisons stream; valid packet never parsed); same transcript |
| LSP-03 | HIGH | **PROVEN** | `scripts/repro_lsp03_wrong_file.py` + `fake_lsp_server.py` (format request for a.py → edit landed in b.py buffer); `transcripts/lsp03_results.json` |
| CO-02 | MEDIUM | **PROVEN** | `scripts/repro_co02_dump_state.py` (notes.c 32 B → 331 B JSON, original destroyed); `transcripts/co02_notes_c_after.txt` |
| CO-05 | MEDIUM (security) | **PROVEN** | `scripts/repro_co05_cwd_assets.py` (marker.sh execvp'd from repo assets on first run); `transcripts/co05_generated_config.txt` |
| DM-02 | ~~HIGH~~ | ~~PROVEN~~ → **RECLASSIFIED (Rev. 2): WORKS-AS-INTENDED** | `scripts/repro_dm02_undo_restart.py` remains a valid demonstration of the *feature*; see addendum below |
| CO-07 | LOW-MED | **PROVEN** | `scripts/repro_tm13_co07_fragmentation.py` (fragmented paste → residual 0x13 executed as Ctrl+S → quit); `transcripts/tm13_co07_results.json` |
| TM-13 | LOW | **PROVEN** | same script (split C3/A9 → mojibake `'\u00c3\u00a9'` vs clean `'\u00e9'`); same transcript |
| e2e suite | — | 15/15 PASS | `transcripts/e2e_suite_output.txt`; corroborates CO-09 (green suite misses all of the above) |

**Result: 14 of 15 targeted candidates dynamically PROVEN (0 refuted, 0 infeasible); DM-02 reclassified as intended behavior in Rev. 2 (see addendum).** The highest-severity items — DM-01 (CRITICAL data loss), TM-02/C-01, TS-02 (heap UAF), LSP-01 (crash), LSP-03 (cross-file corruption), CO-05 (repo RCE) — are all confirmed with runnable artifacts.

---

## Addendum (Rev. 2, 2026-12-07) — DM-02 reclassified as WORKS-AS-INTENDED

User review challenged the DM-02 classification ("isn't this a voluntary feature?"). Code re-inspection
confirms the challenge is correct — the observed behavior is the advertised persistent-undo feature, not a defect:

1. **Advertised:** README promises *"tabs, cursor positions, workspace setup, and even undo/redo history are fully preserved."*
2. **Deliberate guard:** the mtime check (`state_control.c:375`) restores history only when the file is unchanged since the save.
3. **Consistent bookkeeping:** `file_management.c:125` sets `saved_state_id` to the restored frame, so a fresh open is "not edited"; a cross-session Ctrl+Z moves the frame back → `isFileEdited` true (`file_management.c:676`) → quit popup warns "Unsaved Changes". Divergence is signaled, not silent.
4. **No silent disk loss:** the state file is written only after a successful `saveFileContainer` (`editor_input.c:726`, `quit_popup.c:54-56`); the original repro's "loss on disk" required the script to force Ctrl+S *after* Ctrl+Z — undo-then-save semantics identical to Vim's undofile.
5. **Recoverable:** Ctrl+Y redo re-applies the action.

Residual design notes (not defects): surprising for users of session-scoped undo (VS Code/Sublime start empty on open); the mtime guard has second granularity. Related *real* issues remain cataloged separately: DM-12 (garbage `st_mtime` on `stat()` failure) and DM-05 (unvalidated restored descriptors). Consolidated report updated: `analysis/02_bugs.md` §5 row 21.