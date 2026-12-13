# LSP-08 fixlog — Server crash is terminal for the session: no restart, zombies, leaked contexts

- **Status:** DONE
- **Commit:** `34d7215` on `fix/lsp-stack` (on top of `ae94fbc` / LSP-07) — exactly one commit,
  4 files, +651/-32.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-08 (MEDIUM, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Expected-file note:** source change confined to `src/advanced/lsp/lsp_client.c` +
  `src/advanced/lsp/lsp_handler.c`; **exception:** `src/advanced/lsp/lsp_handler.h` was also
  touched (the `LSPServerLinkedList_Cell` struct — where the per-language respawn counters live
  — is defined there; they must NOT live on `LSP_Server` because `LSP_resetServerStruct` memsets
  that struct on every (re)spawn, which would wipe the cap counter and defeat it).
  `lsp_client.h` did not need changes (no new public API). New committed test:
  `tests/e2e/test_lsp_server_crash_recovery.py`.

## Recovery design (cap + semantics)

- **Cap:** `LSP_MAX_SERVER_RESPAWNS = 3` respawn attempts per language per session (initial
  spawn + 3 respawns = 4 total process starts for a crash-looping server). Counters
  (`respawn_attempts`, `death_notified`) live on the list **cell**, initialized at both cell
  allocation sites. When the cap is hit: the cell stays dead, the user is notified exactly once
  (`death_notified` latch prevents notify spam on every later LSP call), and features no-op via
  `LSP_isServerReady` as before — but with a logged reason.
- **Backoff:** none needed — recovery is **lazy**: it only runs when an LSP feature asks for the
  server (`getLSPServerForLanguage`), and every attempt already costs a full fork/exec +
  initialize handshake, so a crash-looping server is naturally rate-limited by LSP usage. There
  is no timer/spawn loop anywhere in the fix.
- **Trigger point:** `getLSPServerForLanguage` (the chokepoint every LSP feature calls before
  use). When it finds an existing cell with `is_dead` set, it calls the new static
  `recoverDeadLSPServer(cell)` (main/UI thread only). This also covers the LSP-02 interaction:
  a **deadline-marked** server (wedged but still running) is recovered too — the respawn path
  kills + reaps it via `LSP_closeLSPServer` before spawning the replacement.
- **Respawn mechanics:** `LSP_closeLSPServer(server)` (kills/reaps the child — SIGKILL to the
  process group covers the wedged case — joins the init thread, frees pending packets, response
  contexts, pipes, destroys the lock) then `loadNewLSPServer(server, language)` (fresh fork/exec
  + init thread). The cell is reused, so `LSP_Server*` pointers handed out earlier stay valid.
  **Aliasing hazard handled:** the language string is snapshotted into a local buffer before
  teardown — `LSP_openLSPServer` memsets the struct before re-copying `language`, so passing
  `&server->language` back in would alias a zeroed buffer (and silently lose the language id).
- **Death detection paths all funnel through `markServerDead` now:** the three places in
  `LSP_initializeServer` that used to set `is_dead`/free packets inline (failed send, init read
  failure, post-init flush write failure) call `markServerDead` instead, so init-time deaths get
  context cleanup + reap as well. The `is_closing` branch of the flush loop keeps its old quiet
  cleanup (deliberate close is not a death).

## Changes per file:function

### `src/advanced/lsp/lsp_client.c`

- `markServerDead`: now (under `pending_lock`) sets `is_dead`, clears `is_init_done`, frees
  pending packets **and calls `LSP_clearResponseContext`** (hover/goto/completion payloads ride
  on those contexts; pre-fix they leaked for the rest of the session since a dead server never
  answers them). After unlocking: logs the greppable marker
  `LSP-08: LSP server for language '<lang>' (pid <pid>) marked dead.`, then reaps the child with
  `waitpid(pid, &status, WNOHANG)`; on a successful reap it sets `pid = -1` (under the lock) and
  logs `LSP-08: reaped dead LSP server pid <pid>.` — clearing the pid guarantees a later
  `LSP_closeLSPServer` can never `kill()` a recycled pid. If the child is still alive (LSP-02
  deadline path) `waitpid` returns 0 and the child is left to the respawn path's
  kill+waitpid. Note: a microsecond-wide race exists (pipe EOF observed between `exit_files` and
  the zombie transition → WNOHANG returns 0); the respawn path then reaps it, worst case the
  zombie lives until the next user LSP action. Not worth blocking the UI thread with retries.
- `LSP_initializeServer`: the three inline death paths above → `markServerDead` (uniform
  cleanup/reap); flush-loop restructured into `closing` / `!ok` branches with identical old
  semantics otherwise.
- `LSP_addResponseContext`, `LSP_popResponseContext`, `LSP_hasPendingRequest`,
  `LSP_hasPendingRequestForFile`, `LSP_dropResponseContexts`: guarded with `pending_lock`
  (when `lock_initialized`). Rationale: `markServerDead` can now clear the whole context list
  from the **init thread** (init-time death) while the main thread registers/pops contexts —
  the clear introduced by this fix would otherwise be a new data race on the list. No lock
  nesting: `LSP_hasPendingRequest` keeps its `LSP_isServerReady` check outside the lock;
  `LSP_clearResponseContext` stays lock-free by contract (documented at its definition: callers
  hold the lock — `markServerDead` — or run single-threaded — `LSP_closeLSPServer` after the
  init-thread join).
- Not touched: refuse-new queue contract (LSP-07), orphan-drop semantics (LSP-01), deadlines
  (LSP-02).

### `src/advanced/lsp/lsp_handler.h`

- `LSPServerLinkedList_Cell`: new fields `int respawn_attempts;` + `bool death_notified;`
  (documented: on the cell, not the server struct, because of the reset-memset).

### `src/advanced/lsp/lsp_handler.c`

- New includes: `<stdio.h>`, `../../utils/logger.h` (notifyUser).
- `allocateNewLSPServerToLSPServerList` + the new-cell path of `getLSPServerForLanguage`:
  initialize the two new cell fields.
- `getLSPServerForLanguage`: `else if (cell->lsp_server.is_dead)` → `recoverDeadLSPServer(cell)`
  before returning. (Relaxed read of `is_dead` is deliberate and commented; worst case recovery
  kicks in one event-loop tick later.)
- New `#define LSP_MAX_SERVER_RESPAWNS 3` + `static void recoverDeadLSPServer(cell)`:
  cap latch → `notifyUser` "giving up" (LOG_ERROR); otherwise attempts++,
  `notifyUser` "LSP-08: LSP server for language '<lang>' died — respawning (attempt N of 3)."
  (LOG_WARNING), `LSP_closeLSPServer` + `loadNewLSPServer` (language snapshotted first); a
  failed respawn logs `LSP-08: could not respawn ...` (the exe-not-found case is already
  reported by `LSP_openLSPServer`; the struct stays reset → features no-op, matching pre-fix
  spawn-failure behavior).
- All notifications carry the greppable `LSP-08:` marker; `notifyUser` also raises the TUI
  notification popup (level ≥ threshold), i.e. the user is genuinely notified, not just logged.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` after the change — clean; transcript filtered for `warning|error`
   (excluding the `-D_SHOW_ERROR` flag itself) = **0** lines (also 0 for the BASE swap build).
2. **Behavioral proof (gate 5a)** — `tests/e2e/test_lsp_server_crash_recovery.py`, PTY e2e with
   an embedded fake `clangd` (mock bin dir, O_NONBLOCK PTY master, `/proc` liveness checks,
   bounded deadlines — orphan-test pattern):
   - **Scenario 1 (`crash_first`)**: server completes the handshake, then `os._exit(1)`s on the
     first request-with-id (a response context is pending at that point). Test proves:
     `LSP-08: ... marked dead` marker in `alwide.log`; boot-1 child **reaped** (no `/proc`
     entry + `LSP-08: reaped dead LSP server pid <pid>` marker); next keystroke notifies +
     respawns (`respawning (attempt 1 of 3)`); respawned server (boot=2) is up and its
     `window/logMessage` marker is processed by the editor (dispatch loop alive on the new
     server); a subsequent completion request reaches boot=2 (LSP functional again); clean quit
     (exit 0); no sanitizer markers.
   - **Scenario 2 (`crash_always`)**: every boot dies 0.3 s after READY. Test drives the cap:
     exactly **4** `SERVER START` lines (1 initial + 3 respawns), `respawning (attempt 3 of 3)`
     seen, then the cap notification `respawn cap of 3 attempt(s) per session reached` and **no**
     `attempt 4`; editor alive, clean quit.
   - **On BASE** (temporary swap of the three LSP sources from HEAD `ae94fbc`, incremental
     rebuild, sources restored byte-identical from `/tmp/opencode/lsp08/` afterwards — `cmp`
     confirmed): both tests **FAIL** — `Timed out ... waiting for: LSP-08 'marked dead' marker`
     / `death detection for boot=1` (no markers exist pre-fix). Plus an explicit BASE probe
     (`/tmp/opencode/lsp08/base_probe.py`, run against the BASE build):
     `PROBE BASE: boot1_pid=31717 proc_state_after_death=Z` (zombie left behind) and
     `PROBE BASE: server_starts_after_keystroke=1` (no respawn ever). Transcript:
     `/tmp/opencode/lsp08_base_test.txt`.
3. **New test on fix:** `timeout 120 python3 -m unittest
   tests.e2e.test_lsp_server_crash_recovery -v` → **OK** in 2.388 s; two further consecutive
   runs: OK / OK (no flakes across respawn timing).
4. **`make test`:** **27/27 OK** (25 previous — including the ten existing `test_lsp_*` — plus
   the 2 new), `Ran 27 tests in 38.668s / OK`. Run again after the BASE-swap restore: 27/27 OK.
5. **ASAN/LSAN gate:** every test run asserts no `AddressSanitizer`/`LeakSanitizer`/
   `runtime error:` markers in `alwide.log` and (harness `quit()`) in the PTY stream; the editor
   exits 0 (LSAN runs at exit — a leak would abort/report). The fix's cleanup paths (context
   clear in `markServerDead`, full teardown in the respawn) produced no reports across the two
   scenarios × repeated runs. LSAN at exit also proves the respawn path leaves nothing behind
   (old server fully closed before the new one spawns).
6. **Tree hygiene:** the commit contains exactly `src/advanced/lsp/lsp_client.c`,
   `src/advanced/lsp/lsp_handler.c`, `src/advanced/lsp/lsp_handler.h`,
   `tests/e2e/test_lsp_server_crash_recovery.py`; the pre-existing dirty submodules
   (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), the `analysis/` noise
   (`PIPELINE_PLAN.md`, `lsp03_*` transcripts), `tests/e2e/__pycache__/` (created by direct
   unittest runs; never staged), this untracked fixlog, and the gitignored scratch
   (`/tmp/opencode/lsp08/`) were never staged.

## Caveats / notes for siblings (LSP-09 next)

- **Line shifts in `lsp_client.c`:** `markServerDead` is now ~`:196-240` (was `:196-205`);
  everything below shifts (~+100 lines net). Relocate by symbol.
- **Response-context locking:** the five public context functions now take `pending_lock`
  (non-recursive). **Do not call them (or `LSP_isServerReady`/`LSP_getServerSyncState`) while
  already holding `pending_lock`** — that deadlocks. `LSP_clearResponseContext` stays
  lock-free by contract (comment at its definition). LSP-15 (dispatcher payload leaks) works
  in `lsp_response_dispatcher.c`, which pops contexts without holding any lock — unaffected.
- **LSP-15 overlap (noted, not fixed):** `responseDispatcher`'s orphan/error return paths can
  still leak the *parsed packet* payloads — separate from the death-time context clear done
  here. If LSP-15 evicts contexts, keep the lock contract above and the `id == 0` == never-sent
  (refuse-new, LSP-07) contract.
- **Respawn re-registers nothing per-file:** a respawned server gets no `didOpen` for
  already-open buffers until the user's next edit/feature call (pre-existing emitter behavior:
  `onStateChangeLSP` sends full text while `!is_init_done`, and `LSP_getServerSyncState` gates
  on aliveness). Full document re-sync after respawn is a known limitation, out of catalog
  scope; LSP-09 (workspace confinement) should not assume respawned servers saw `didOpen`.
- **LSP-02 interaction verified:** the deadline test (`test_lsp_deadline.py`) stays green —
  after a deadline-marked death, that test performs no further LSP calls, so no respawn
  happens; the dribbling server is only killed+reaped if the user later touches an LSP feature
  (then it is replaced, as designed: "a deadline-killed server should be able to come back").
- **Cap observation:** `grep "LSP-08:" alwide.log` is the canonical marker set
  (`marked dead` / `reaped dead LSP server pid` / `respawning (attempt N of 3)` /
  `respawn cap of 3`). Changing the cap only requires touching `LSP_MAX_SERVER_RESPAWNS`
  (update the two scenario assertions in lockstep if it changes).
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp08/` (source backups, BASE test
  transcript, base probe). `analysis/fixlog/` remains untracked and unstaged.
