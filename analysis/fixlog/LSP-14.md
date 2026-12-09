# LSP-14 fixlog — `closeFile` never sends `textDocument/didClose`; reopen re-sends `didOpen` at version 1

- **Status:** DONE
- **Commit:** `4a35d28` on `fix/lsp-stack` (on top of `114c260` / LSP-19) — exactly one commit,
  6 files, +672/-1.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-14 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Expected-file exception:** the catalog's suggested fix is "notify didClose in `closeFile`",
  but `closeFile` (`src/data-management/file_management.c`) is the BATCH-B collision zone —
  DM-01 (save prompt) and TM-02 modify it next. This fix uses the **call-site seam** instead:
  both `closeFile` call sites notify the server *before* calling `closeFile`; `closeFile` and
  `file_management.c` are untouched entirely. New test: `tests/e2e/test_lsp_did_close.py`.

## What changed and why

### `src/advanced/lsp/lsp_handler.h` / `.c` — NEW `LSP_notifyLspFileDidCloseForBuffer`

Single entry point for "a buffer is going away, tell its server":

- **Guards:** `lsp_datas == NULL`, `!is_enable`, or NULL/empty `path_abs` → return. Covers
  LSP-18 (untitled buffers never engaged LSP — no didOpen was ever sent for them) plus
  `--no-lsp` sessions and languages without a configured server.
- **Deliberately does NOT use `getLSPServerForLanguage`:** that helper lazily respawns dead
  servers (LSP-08) — closing a buffer must not resurrect a server just to notify it (a dead
  server already forgot the document; a capped one stays quiet). The helper walks
  `lsp_servers.head` directly and skips NULL/missing and `is_dead` cells → the send is a safe
  no-op for dead/capped servers, with **no respawn trigger**.
- Sends via the existing `LSP_notifyLspFileDidClose` and logs a greppable marker to stderr
  (lands in `alwide.log`): `LSP-14: textDocument/didClose sent for '<path>' (language '<lang>').`

### `src/advanced/lsp/lsp_client.c` — didOpen version (`LSP_notifyLspFileDidOpen`, ~:2556)

- Added `extern int global_version;` (defined in `lsp_emitter.c:9`, init `2`; `didChange`
  already bumps the same counter at `lsp_emitter.c:129`).
- Hardcoded version `1` → `global_version++`. A document reopened after didClose now gets a
  version strictly greater than any version the server already saw for that URI —
  session-monotonic, satisfying the catalog's "non-regressing" requirement under both server
  interpretations without a per-document version subsystem (the sanctioned minimal fix; a full
  per-document map is intentionally out of scope).

### `src/core/editor_input.c` — Ctrl+W call site (~:704)

- Added `#include "../advanced/lsp/lsp_handler.h"`.
- In the `K_SPECIAL(K_MOD_CTRL, 'w')` case: guard `ctx->file_count > 1` — mirrors
  `closeFile`'s "always keep one buffer" early return, so the last buffer never sends a close
  it will never honor — then `LSP_notifyLspFileDidCloseForBuffer(&fc->lsp_datas,
  fc->io_file.path_abs)` **before** `closeFile` destroys the buffer.
- **DM-01 seam (handoff, marked in code):** a save prompt inserted at this seam must gate BOTH
  this notification and the `closeFile` call below it — cancel ⇒ neither runs; save ⇒ both.

### `src/terminal/windows/popups/few_action_popup.c` — explorer delete-sync call site (~:76)

- Added `#include "../../../advanced/lsp/lsp_handler.h"`.
- `syncFileDeleted` else-branch (file deleted on disk, buffer really is closed via
  `closeFile`): notify **before** `closeFile`, while the `lsp_datas` are still alive. The
  `file_count == 1` branch above only marks `DONT_EXIST` (no `closeFile`) → no notification
  there, correctly.

### `tests/e2e/test_lsp_did_close.py` (new committed regression test, 4 tests)

PTY e2e with an embedded fake LSP server logging `DIDOPEN_URI: <uri> VERSION: <v>`,
`DIDCLOSE_URI: <uri>`, `DIDCHANGE_URI: <uri> VERSION: <v>` (harness pattern of
`test_lsp_untitled_buffer.py`: O_NONBLOCK master, `/proc/<pid>/stat` liveness, no existing
test modified):

1. `test_close_sends_didclose_and_reopen_version_consistent` — Ctrl+W closes buffer a:
   server sees **exactly one** didClose for a's URI; reopening a through the file explorer
   (Ctrl+E → click row → ENTER → `openNewFile` → didOpen) re-sends didOpen with a version
   strictly greater than any version previously sent for that URI.
2. `test_language_change_then_close_does_not_double_send` — switch the buffer's language via
   the popup (which sends its own didClose to the OLD server), then Ctrl+W: the NEW server
   receives exactly one didClose. Proves the language_popup path and the new call-site path
   never double-send (after a language change `lsp_datas.lang_id` points at the new server,
   so a later close notifies exactly that server, once).
3. `test_untitled_buffer_close_sends_nothing` — untitled buffer (LSP-18 territory): closing
   sends no didClose at all.
4. `test_dead_server_close_noops_without_respawn` — fake server exits after didOpen
   (`EXIT_ON_DIDOPEN` mode), then the buffer is closed: no crash, no respawn, editor stays
   healthy (LSP-08 composition).

**Harness notes for siblings writing explorer-driven tests:**

- The editor's workspace root is `getenv("PWD")` (`setupFileExplorer`, `editor_init.c:60-67`)
  and the harness copies the runner's environment — `PWD` must be pointed at `s.work_dir`
  *before* `s.start()` (the env is captured synchronously; restore right after, since
  `make test` shares one process across modules), otherwise the explorer shows the repo tree
  and test files never appear.
- FEW reopen recipe: Ctrl+W → ESC → `b"\x05"` (Ctrl+E — `Keys` has no CTRL_E constant) → SGR
  click on the file row (`\x1b[<0;11;2M\x1b[<0;11;2m`; row 0 = root folder because
  `pwd.open = true`, row 1 = first file; press+release in one write coalesces to
  BUTTON1_CLICKED) → ENTER opens the selection.
- Typing `x` triggers a completion request, but an empty/null completion response does NOT
  open a popup (`lsp_completion.c:200-206`), so there is no popup interception mid-test.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** clean — touched all five modified sources + `make`, transcript filtered for
   `warning|error`: **0** lines (re-verified after the BASE restore).
2. **BASE-vs-fix discrimination (gate 5a):** temporarily replaced the five modified sources
   with `git show 114c260:...` (parent = pre-fix HEAD), rebuilt (0 warnings), ran the new
   test: `Ran 4 tests in 26.417s / FAILED (failures=2)`:
   - test 1: `LSP-14: closing the buffer never sent textDocument/didClose` — the BASE server
     log shows both startup didOpen at hardcoded `"version": 1` and **no** didClose after
     Ctrl+W (the cataloged defect verbatim).
   - test 2: `LSP-14: closing the language-changed buffer sent no didClose to its (new)
     server` — the BASE pylsp log shows only didOpen v1.
   - Tests 3–4 pass on both sides by design (guard / no-op tests).
   Transcript: `/tmp/opencode/lsp14_base_test.txt`. Restored the fixed sources,
   `cmp`-verified all five byte-identical (`CMP OK` ×5), rebuilt (0 warnings).
3. **New test on fix:** `timeout 200 python3 -m unittest tests.e2e.test_lsp_did_close` →
   **OK**, repeated 3× consecutively (plus 2 more runs during debugging): stable, no flakes.
4. **`make test`:** **39/39 OK** — the 35 pre-existing (incl. all eighteen prior `test_lsp_*`
   and the LSP-06/18/19 tests) plus the 4 new ones; `Ran 39 tests in 58.972s / OK`.
5. **ASAN gate:** the default debug build is `-fsanitize=address`, so `make test` ran under
   ASAN; additionally an explicit `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` run of the new
   test file → **OK**. Tests assert no `AddressSanitizer`/`LeakSanitizer`/`runtime error:`
   markers in `alwide.log` and the PTY stream; the editor exits cleanly. The fix adds no
   persistent allocations (the helper only reads the server list; the version counter is a
   pre-existing global).
6. **Tree hygiene:** the commit contains exactly the five source files + the new test; the
   pre-existing dirty submodules (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`),
   `analysis/repro/transcripts/lsp03_*` noise, `analysis/PIPELINE_PLAN.md`/`STATUS.md`, and
   this untracked fixlog were never staged.

## Caveats / notes for siblings

- **DM-01 handoff (BATCH-B):** the save prompt must be inserted at the Ctrl+W seam in
  `editor_input.c` and must gate BOTH `LSP_notifyLspFileDidCloseForBuffer` and `closeFile`
  (cancel ⇒ neither; save ⇒ both). If TM-02 later moves the didClose notification into
  `closeFile` itself, REMOVE the two call-site helper calls to avoid a double didClose (or
  make the notification idempotent per buffer).
- **No double-send with `language_popup`:** `language_popup.c` sends its own didClose when a
  buffer switches language; that path is byte-untouched and composes with this fix (test 2
  proves it). Do not add a second notification to the language-change path.
- **LSP-08 interaction:** keep the direct `lsp_servers` walk — never reroute the helper
  through `getLSPServerForLanguage` (respawn side effect). Dead-server cells (`is_dead`, set
  by LSP-08's `marked dead` marker) are skipped; capped servers stay quiet. The close path
  logs no `respawning` marker.
- **LSP-18 interaction:** untitled buffers never engage LSP (`is_enable == false`), so the
  helper no-ops. If untitled buffers ever get a real server, re-check the guard: a non-empty
  `path_abs` of `"untitled"` would send `file://untitled` — consistent with what didOpen now
  sends, but verify against LSP-18's `decodeFileURI` handling before relying on it.
- **Version semantics:** `global_version` (`lsp_emitter.c:9`, init `2`) is session-wide and
  shared with didChange; there is deliberately NO per-document reset. If a server ever
  demands strict 1..n per document, a per-document counter in `LSP_Data` is the place to
  add it — not a global reset.
- **Line shifts:** `lsp_handler.c` +36 (helper directly after `destroyLspDatas`, entry at
  `:66`); `lsp_handler.h` +7 (after `destroyLspDatas`, ~:71-77); `lsp_client.c` +8/-1
  (extern + version in `LSP_notifyLspFileDidOpen`, ~:2553-2570); `editor_input.c` +10
  (include ~:17, Ctrl+W case `:704`); `few_action_popup.c` +6 (include ~:12,
  `syncFileDeleted` else-branch ~:76-80). Relocate by symbol.
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp14_fixed/` (fixed-source
  backup), `/tmp/opencode/lsp14_base_test.txt` (BASE discrimination transcript),
  `/tmp/opencode/lsp14_few_probe*.py` (FEW reopen probes),
  `/tmp/opencode/lsp14_commit_msg.txt`. `analysis/fixlog/` remains untracked and unstaged.