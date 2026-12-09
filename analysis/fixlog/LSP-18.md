# LSP-18 fixlog — Untitled buffers get the invalid URI `file://untitled`; their diagnostics are silently dropped

- **Status:** DONE
- **Commit:** `522e2c3` on `fix/lsp-stack` (on top of `dafffc8` / LSP-17) — exactly one commit,
  3 files (the 2 changed sources + 1 new test), +477/-0.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-18 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN both
  ways: BASE sends `didOpen(file://untitled)` and drops the server's echoed diagnostics
  ("Couldn't find the file for the current packet." in alwide.log); fixed build never requests
  anything for the untitled buffer + logs the `LSP-18:` marker).

## Design chosen: (B) disable LSP until a real path exists — reasoning

- The catalog sanctions (A) in-memory scheme URI (`untitled://alwide/<id>`) or (B) no-LSP-for-
  untitled. **(A) is invasive and buys nothing here:** every consumer of the buffer URI would
  need the new scheme (`getLocalURI`/`decodeFileURI` round-trip, didOpen/didChange/didClose
  echo matching, `getIndexFileContainerForUri` → `realpath`-based buffer lookup which can never
  resolve a synthetic URI against `path_abs`), and the editor has **no save-as flow** for
  untitled buffers at all (Ctrl+S on `FILE_STATUS NONE` prints "No specified file" and quits —
  `editor_input.c`), so a synthetic URI would only ever serve buffers that cannot become real
  files. Diagnostics for a buffer that is never written to disk are of little value; the
  honest no-op is the right product behavior.
- **(B) surgical:** one gate in the single chokepoint where LSP engagement is decided, plus a
  user-facing marker on the catalog trigger path. No URI-scheme changes, no dispatcher changes,
  no save-flow redesign (DM-01/TM-02 territory untouched).

## Where the gate lives (file-scope note)

The catalog's expected files for (B) were "primarily the language-popup/LSP-engagement path
(`language_popup.c`, `lsp_emitter.c` or `lsp_client.c`)". The gate was placed in
**`setLspDatas` (`src/advanced/lsp/lsp_handler.c`)** instead — the one function every LSP
engagement funnels through (startup `setupOpenedFiles`, `openNewFile`, and the language popup's
`apply_language_change`). Gating there covers ALL engagement paths (including the didOpen call
sites, which are each guarded by `is_enable`) with one check, instead of duplicating the
untitled test at every caller. Documented as the one file outside the catalog's "primarily"
list; `language_popup.c` is touched too (marker), as expected.

## Changes per file:function

### `src/advanced/lsp/lsp_handler.c`
- **`setLspDatas()`**: after the LSP-04 staleness-guard init, before `getLSPServerForLanguage`:
  `if (io_file.status == NONE) { lsp_data->is_enable = false; return; }` — untitled buffers
  (`setupFile` gives them the literal `path_abs = "untitled"`, `FILE_STATUS NONE`) never look up
  / spawn a server, never get a `computed` payload, and `is_enable == false` makes every LSP
  feature no-op (didOpen sites, `onStateChangeLSP`, `askFormatting`, hover/completion/goto —
  all already `is_enable`-guarded). Silent: the startup path (no-args launch) hits this gate
  once per session with no log/popup noise; the popup path logs the marker below.

### `src/terminal/windows/popups/language_popup.c`
- **`apply_language_change()`**: after `setLspDatas`, if `fc->io_file.status == NONE` and the
  picked feature declares an LSP exe (`LF_lsp_exe(new_feature)[0] != '\0'`),
  `notifyUser(NULL, LOG_INFO, "LSP-18: untitled buffer has no file path - LSP is not engaged
  for it (no requests sent).")` — greppable `LSP-18:` marker, exactly on the catalog trigger.
  Only fires on the explicit user action (not at startup), so no boot noise.
- **includes**: added `../../../utils/logger.h` (notifyUser), alphabetically placed.

### Not touched (documented decisions)
- **`src/utils/tools.c` `decodeFileURI` / `getLocalURI`**: unchanged. LSP-18 design (B) never
  builds a URI for an untitled buffer, so the leading-'/' requirement stays as-is; LSP-17's
  `getLocalURI` NULL→empty-URI contract is preserved byte-for-byte.
- **`lsp_notification_dispatcher.c`**: unchanged — with (B) no notification can ever carry an
  untitled URI (nothing is requested), so the drop path stays unreachable for this scenario.
- **`io_manager.c` `setupFile`**: unchanged — `path_abs = "untitled"` stays as the internal
  marker; `FILE_STATUS NONE` is the authoritative untitled signal consumed by the gate.
- **Save flow**: untouched (Ctrl+S on untitled still prints "No specified file" and quits —
  pre-existing behavior, batch B's DM-01/TM-02 territory).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`). Scratch: `/tmp/opencode/lsp18/` (fixed/base source snapshots, `al_fixed`,
`al_base`, build log), outside the repo.

1. **Build:** `make` after the change — clean; build log filtered for `warning|error`
   (excluding `-D_SHOW_ERROR`) = **0** lines.
2. **BASE snapshot (source swap):** `dafffc8` versions of the two files restored via
   `git show dafffc8:<path>`, `make` → `/tmp/opencode/lsp18/al_base`; fixed sources restored
   from `/tmp/opencode/lsp18/fixed_src/` and `cmp`-verified byte-identical; `make` →
   `/tmp/opencode/lsp18/al_fixed` cmp-verified.
3. **Discrimination (gate 5a)** — `tests/e2e/test_lsp_untitled_buffer.py` (PTY e2e, O_NONBLOCK
   PTY master, `/proc` liveness checks, bounded waits, `quit_discarding` pattern; fake `clangd`
   in the mock bin dir that echoes every didOpen URI back as publishDiagnostics):
    - **FIXED** (`fix_test.txt` via the standalone run): **OK** — 2 tests in 2.215 s. Untitled
      scenario: `LSP-18:` marker in alwide.log, fake server **never spawned** (log absent → no
      `untitled` URI ever reached it), no drop marker, exit 0. Saved-file regression: didOpen
      (real path) + diagnostics published + **no** drop marker + no spurious gate marker, exit 0.
    - **BASE** (`base_test.txt`): **FAILED** in 12.269 s — `test_untitled_buffer_never_engages_
      lsp` FAIL (no `LSP-18:` marker), `test_saved_file_diagnostics_still_flow` ok. The captured
      editor log carries the exact cataloged dynamic proof:
      `textDocument/didOpen ... "uri": "file://untitled", "languageId": "c"` →
      `<<< textDocument/publishDiagnostics ... "uri": "file://untitled"` →
      `[DEBUG] ... LSP Notification: Couldn't find the file for the current packet.`
      (decode failure → silent drop). All three discriminating assertions fail on BASE.
4. **`make test`:** **34/34 OK** (32 previous — including the sixteen existing `test_lsp_*` —
   plus the 2 new), `Ran 34 tests in 51.697s / OK` (`make_test.txt`).
5. **ASAN gate:** the test asserts no `AddressSanitizer`/`LeakSanitizer`/`runtime error:`
   markers in `alwide.log` AND in the PTY stream; the editor exits 0 (LSAN runs at exit). No
   sanitizer output in any fixed-build run.
6. **Tree hygiene:** commit contains exactly `src/advanced/lsp/lsp_handler.c`,
   `src/terminal/windows/popups/language_popup.c`,
   `tests/e2e/test_lsp_untitled_buffer.py`; pre-existing dirty submodules
   (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), `analysis/` noise (`PIPELINE_PLAN.md`,
   `STATUS.md`, `lsp03_*`), `tests/e2e/__pycache__/`, and this untracked fixlog were never
   staged.

## Caveats / notes for siblings (LSP-19, LSP-14 next)

- **Untitled gate contract:** `FILE_STATUS NONE` buffers (`path_abs == "untitled"`) never
  engage LSP: `setLspDatas` returns with `is_enable = false` and `computed == NULL` BEFORE any
  server lookup. Any new code asking "may I send LSP stuff for this buffer?" must keep
  checking `is_enable` (all existing call sites do).
- **`LSP-18:` marker set:** `grep "LSP-18:" alwide.log` → `untitled buffer has no file path -
  LSP is not engaged for it (no requests sent).` — logged at most once per language-popup
  assignment of an LSP-declaring feature to an untitled buffer (never at startup; the startup
  gate is silent).
- **LSP-17 contracts intact:** `getLocalURI` NULL→empty-URI guard and the `getLSPWorkspacePath`
  single source untouched; the LSP-18 gate sits BEFORE the server lookup, so with a NULL
  workspace path nothing changes (no server either way).
- **LSP-19 context:** the init-thread handshake is only reached for real-path buffers now via
  the popup path too (untitled assignment no longer spawns servers).
- **LSP-14 context:** `closeFile`/didClose paths: `apply_language_change`'s didClose is
  `is_enable`-guarded, so an untitled buffer never sends didClose("untitled") — unchanged from
  before in effect, now guaranteed by the gate.
- **Save-as does not exist** for untitled buffers (Ctrl+S quits with "No specified file"); when
  DM-01/TM-02 add a real save-as, the LSP engagement for a newly-pathed buffer must re-run
  `setLspDatas` (status flips NONE→DONT_EXIST/EXIST) — the gate then engages LSP normally.
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp18/`. `analysis/fixlog/` remains
  untracked and unstaged.

## Verification tails

### FIXED — standalone new-test run (`fix_test.txt`, 2 tests)
```
test_saved_file_diagnostics_still_flow (tests.e2e.test_lsp_untitled_buffer.TestLspUntitledBuffer.test_saved_file_diagnostics_still_flow) ... ok
test_untitled_buffer_never_engages_lsp (tests.e2e.test_lsp_untitled_buffer.TestLspUntitledBuffer.test_untitled_buffer_never_engages_lsp) ... ok

----------------------------------------------------------------------
Ran 2 tests in 2.215s

OK
```

### BASE — same test file (`base_test.txt`), failure tail (discriminating proof)
```
FAIL: test_untitled_buffer_never_engages_lsp ...
AssertionError: 'LSP-18:' not found in '...
 ================ textDocument/didOpen ================>>>
{ "textDocument": { "uri": "file://untitled", "languageId": "c", "version": 1, "text": "" } }
 <<< ================ textDocument/publishDiagnostics ================
{ ... "uri": "file://untitled", "diagnostics": [{ ... "message": "ALWIDE_LSP18_DIAG_MARKER_7kq2" ...}] }
[DEBUG] 2026-12-09 14:15:54 - LSP Notification: Couldn't find the file for the current packet.
...
Ran 2 tests in 12.269s
FAILED (failures=1)
```
(BASE sent `didOpen(file://untitled)` and silently dropped the echoed diagnostics — the exact
cataloged symptom; the fixed build requests nothing and logs the `LSP-18:` marker.)

### `make test` on the fixed tree (`make_test.txt`)
```
test_multiple_files_dump_state (test_security_and_cli.TestSecurityAndCli.test_multiple_files_dump_state) ... ok

----------------------------------------------------------------------
Ran 34 tests in 51.697s

OK
```

### Restore proof (source swap)
```
RESTORE_BYTE_IDENTICAL   (cmp of both fixed sources vs /tmp/opencode/lsp18/fixed_src/)
AL_BIN_IDENTICAL         (cmp of rebuilt al vs /tmp/opencode/lsp18/al_fixed snapshot)
```
