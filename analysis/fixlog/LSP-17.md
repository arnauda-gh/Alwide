# LSP-17 fixlog — `sendInit` passes `getenv("PWD")` which may be NULL → `strncpy(NULL)` segfault

- **Status:** DONE
- **Commit:** `dafffc8` on `fix/lsp-stack` (on top of `42c6a95` / LSP-16) — exactly one commit,
  3 files (the 2 expected sources + 1 new test), +356/-2.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-17 (LOW, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN both
  ways: BASE init thread SIGSEGVs in `strncpy` ← `getLocalURI` tools.c:185 ← `buildInitPacket`
  lsp_client.c:1241 ← `LSP_initializeServer` ← `sendInit` (ASAN report captured); fixed build
  skips the launch, logs the marker, exits 0).

## Policy chosen: SKIP the LSP launch (not a `"/"` fallback) — reasoning

- **`"/"` is a security regression under LSP-09:** the workspace root IS the confinement boundary
  (`LSP_isServerTargetInWorkspace` confines every server-originated edit/goto target to it). A
  `"/"` root would tell servers the workspace is the whole filesystem → every absolute target
  becomes "in workspace" → LSP-09's deny gate becomes a no-op. Unacceptable.
- **Skip keeps the editor fully usable:** opening/editing/saving/navigating all work; only LSP
  features no-op for the session (`getLSPServerForLanguage` returns NULL → `is_enable = false` →
  `LSP_isServerReady` gates every feature). The user is told why, once, via a `LOG_ERROR`
  notification ("LSP-17: no workspace path ($PWD unset, no workspace settings) — LSP servers are
  not launched for this session.") — greppable `LSP-17:` marker in `alwide.log`.
- **Where the skip happens matters:** in `loadNewLSPServer` BEFORE `LSP_openLSPServer` — the
  server process is never spawned at all (no orphan server waiting forever for an `initialize`
  that will never come). `sendInit` additionally re-checks at consumption time (defense in depth;
  closes any env-change window between spawn and init thread).
- **No HOME fallback added** (deliberate, documented): `setupFileExplorer` falls back PWD→HOME
  for `EditorContext.pwd`, but `sendInit` historically used bare `$PWD`. Adding a HOME fallback
  would change rootUri semantics (a feature change, not NULL-safety) and make the server's
  workspace silently become `$HOME`. A NULL-PWD session is an anomalous service/PTY launch;
  skipping LSP with a clear notification is the conservative choice. Note the confinement root
  (`ctx->pwd`, HOME-fallback) is unaffected and still fails closed if it is unusable (realpath
  failure → deny).

## Changes per file:function

### `src/advanced/lsp/lsp_handler.c`
- **NEW `getLSPWorkspacePath()`** (static, above `sendInit`): single source of truth —
  `workspace_settings.is_used ? workspace_settings.dir_path : getenv("PWD")` — same expression as
  the old inline site; may return NULL, documented contract: every consumer NULL-checks.
- **`loadNewLSPServer()`**: after the feature check, before `LSP_openLSPServer` — if
  `getLSPWorkspacePath() == NULL`: one-time (latched `static bool`; `loadNewLSPServer` runs on the
  main/UI thread only, same contract as LSP-08's `recoverDeadLSPServer`) `notifyUser(NULL,
  LOG_ERROR, "LSP-17: ...")` and `return false`. No server spawned; `getLSPServerForLanguage`
  frees the cell and returns NULL (existing path).
- **`sendInit()`**: resolves the path via the helper; NULL → `return 0` (abort handshake) instead
  of passing NULL into `LSP_initializeServer`. Unreachable in practice (the load gate fires
  first); `markServerDead` is `static` in `lsp_client.c` so it is NOT called here — a server
  spawned in the impossible window is reaped at editor shutdown by `LSP_closeLSPServer`.

### `src/utils/tools.c`
- **`getLocalURI()`**: NULL-input guard at the top — `uri[0] = '\0'; return;` instead of
  `realpath(NULL)` → fallback `strncpy(abs_path, NULL, ...)` (the cataloged crash at old `:185`).
  Defense in depth: the only caller that can pass NULL (`buildInitPacket`'s rootUri via
  `sendInit`) is gated upstream, so this is not a behavior change. The other 6 call sites pass
  buffer `path_abs` (never NULL).

### Not touched (documented decision)
- **`lsp_client.c` `buildInitPacket`** (LSP-16 fixlog line-shift note): the `rootPath` line
  (`cJSON_AddStringToObject(init_params, "rootPath", current_workspace_path)`) is a SECOND latent
  NULL site — vendored cJSON `cJSON_CreateString(NULL)` → `cJSON_strdup(NULL)` → segfault. It is
  unreachable with NULL after this fix (`sendInit` returns before `LSP_initializeServer`), so no
  third file was touched (expected-files scope kept). If a sibling ever adds a new
  `LSP_initializeServer` caller, NULL-check at that caller or guard `buildInitPacket`.
- **Confinement (`lsp_tools.c`)**: consumes `ctx->pwd`, not the sendInit source; HOME-fallback +
  fail-closed realpath already safe. No change.
- **`src/lsp_test.c:48`** (separate `lsp_test` binary scaffold, not linked into `al`): has the
  same bare `getenv("PWD")` pattern — out of scope (not part of the editor binary or the e2e
  suite); noted for a future cleanup.
- **LSP-18 territory (untitled-buffer URI scheme)**: untouched — no overlap beyond `getLocalURI`
  (LSP-18's scheme work should keep the NULL guard or replace it with an equivalent check).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`). Scratch: `/tmp/opencode/lsp17/` (BASE binary snapshot `al_base`,
transcripts, `evidence.py`), outside the repo.

1. **Build:** `make` after the change — clean; build log filtered for `warning|error` (excluding
   `-D_SHOW_ERROR`) = **0** lines (`build_fixed.txt`).
2. **BASE snapshot:** HEAD's `al` snapshotted to `/tmp/opencode/lsp17/al_base` BEFORE editing.
3. **Discrimination (gate 5a)** — `tests/e2e/test_lsp_null_pwd.py` (PTY e2e, `NoPwdSession` =
   harness env with `PWD` popped; fake `clangd` in the mock bin dir; O_NONBLOCK PTY master,
   `/proc` liveness checks, bounded waits, `quit_discarding` pattern):
   - **BASE** (`base_test.txt`): **FAILED** in 5.1 s — ASAN `SEGV ... in __strnlen_avx2` with
     stack `#1 strncpy #2 getLocalURI tools.c:185 #3 buildInitPacket lsp_client.c:1241 #4
     LSP_initializeServer #5 sendInit lsp_handler.c:235 #6 asan_thread_start`, thread created by
     `loadNewLSPServer lsp_handler.c:251 (pthread_create)` ← `setLspDatas` ← `setupOpenedFiles` ←
     `main` — the exact cataloged path; `==54847==ABORTING`, exit 1. Fake server log present:
     **True** (BASE spawns the server before the crash).
   - **FIXED** (`fix_test.txt`): **OK** in 0.15 s — editor starts, survives, `LSP-17:` marker in
     `alwide.log`, **no** server spawned (log file absent), clean quit exit 0, `target.c` still in
     the dumped state. 2 further consecutive runs: OK / OK (no flakes).
   - **Evidence script** (`evidence.py`, both binaries): FIXED → `editor_alive=True,
     marker_seen=True, server_spawned=False, exit_status=0` (+ the full marker line captured);
     BASE → `editor_alive=False, marker_seen=False, server_spawned=True, exit_status=1`.
4. **`make test`:** **32/32 OK** (31 previous — including the fifteen existing `test_lsp_*` —
   plus the 1 new), `Ran 32 tests in 46.876s / OK` (`make_test.txt`).
5. **ASAN gate:** the test asserts no `AddressSanitizer`/`LeakSanitizer`/`runtime error:` markers
   in `alwide.log` AND in the PTY stream; the fixed editor exits 0 (LSAN runs at exit). No
   sanitizer output in any fixed-build run.
6. **Tree hygiene:** commit contains exactly `src/advanced/lsp/lsp_handler.c`,
   `src/utils/tools.c`, `tests/e2e/test_lsp_null_pwd.py`; pre-existing dirty submodules
   (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), `analysis/` noise (`PIPELINE_PLAN.md`,
   `STATUS.md`, `lsp03_*`), `tests/e2e/__pycache__/`, and this untracked fixlog were never
   staged.

## Caveats / notes for siblings (LSP-18/19, LSP-14 next)

- **`getLocalURI` NULL contract:** NULL input now yields an empty URI (`uri[0]='\0'`), never a
  crash. LSP-18 (untitled-buffer URI scheme) touches URI construction — if it replaces/extends
  `getLocalURI`, keep a NULL-safe path or an equivalent upstream check.
- **Skip policy contract:** with NULL workspace path, `loadNewLSPServer` returns false and logs
  `LSP-17:` at most once per session (latched static bool, main-thread-only). Tests grepping
  `LSP-17:` can rely on ≤1 occurrence per session. `--no-lsp` (`list->disabled`) short-circuits
  BEFORE the check — no marker in that mode (by design).
- **`getLSPWorkspacePath()` is the single source** for the server workspace path in
  `lsp_handler.c` — future LSP code needing the workspace root should use it (and NULL-check)
  rather than re-reading `workspace_settings`/`getenv("PWD")` inline.
- **LSP-08/09 contracts untouched:** no response-context/respawn/confinement interaction. The
  skip happens before any server state exists. `sendInit` still runs on the init thread; the
  re-check is a plain re-read of the same env source (no locks needed).
- **LSP-19 context:** unaffected — the init-thread handshake path is only reached when a server
  was spawned, which now requires a non-NULL workspace path.
- **LSP-14 context:** `closeFile`/didClose paths consume buffer `path_abs` (never the workspace
  path); `getLocalURI` call sites there are unchanged and safe.
- **Marker set:** `grep "LSP-17:" alwide.log` → `no workspace path ($PWD unset, no workspace
  settings) — LSP servers are not launched for this session.`
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp17/`. `analysis/fixlog/` remains
  untracked and unstaged.