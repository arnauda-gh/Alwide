# LSP-09 fixlog — No workspace confinement: malicious server can open + modify ANY absolute file

- **Status:** DONE
- **Commit:** `a2caca2` on `fix/lsp-stack` (on top of `34d7215` / LSP-08) — exactly one commit,
  4 files, +636/-1.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-09 (MEDIUM, security, 📖STATIC-PROVEN → now
  ⚡DYNAMIC-PROVEN both ways: fixed build refuses, BASE opens + modifies).
- **Expected-file note:** source changes confined to the expected
  `src/advanced/lsp/lsp-features/lsp_tools.c` + `src/advanced/lsp/lsp-features/lsp_goto.c`;
  **exception:** `src/advanced/lsp/lsp-features/lsp_tools.h` also touched (the shared confinement
  helper `LSP_isServerTargetInWorkspace` needed a declaration; `lsp_goto.c` includes it). No
  `tools.c` change was needed (URI decoding stays as-is — confinement happens after decoding).
  New committed test: `tests/e2e/test_lsp_workspace_confinement.py`.

## Workspace-root concept (discovery)

The editor's root folder: `EditorContext.pwd` (`ExplorerFolder.path`, `char[PATH_MAX]`),
initialized in `setupFileExplorer` (`src/core/editor_init.c:60-67`) from
`workspace_settings.is_used ? workspace_settings.dir_path : getenv("PWD")` (HOME fallback) —
i.e. `al <dir>` uses the given directory, `al <files...>` uses $PWD. This is the **same source**
`sendInit` sends to every server as `rootUri`/`rootPath`/`workspaceFolders`
(`src/advanced/lsp/lsp_handler.c:233-238`), so the confinement root always matches what the
server was told the workspace is. Both bug sites receive `ModuleContext* data` with
`data->editor_context` (set by `buildModuleContext`), so no new plumbing was needed.

## Confinement design (deny + notify)

New shared helper `LSP_isServerTargetInWorkspace(struct EditorContext*, const char*)` in
`lsp_tools.c` (declared in `lsp_tools.h`):

- **Resolve:** `realpath(target)` — symlinks are followed, so a symlink escape inside the
  workspace resolves to its outside target and is refused. The workspace root is realpath'd too
  (tolerates `$PWD`/`al <dir>` being non-canonical); trailing slashes stripped.
- **Boundary-respecting prefix check:** allowed iff `resolved == root` or
  `strncmp(resolved, root, root_len) == 0 && resolved[root_len] == '/'`. `<root>/x` is inside;
  `<root>2/x` / `<root>X/x` are NOT (the root string is a prefix but the boundary char isn't `/`).
- **Fail closed:** NULL ctx/target, non-absolute target, or `realpath(root)` failure → deny.
- **Nonexistent-target policy (documented decision):** if `realpath(target)` fails, the **parent
  directory** is resolved (`dirname` on a copy) and the same confinement check applied to it.
  The target itself still must exist to be opened/modified — the callers' existing
  `stat`/`S_ISREG` checks are unchanged — so applyEdit file *creation* remains unsupported,
  exactly as pre-fix (an in-workspace nonexistent target reaches the old "Refused to open
  non-regular LSP edit target." path; an out-of-workspace one gets the LSP-09 marker).
- **Behavior on refusal:** `notifyUser(LOG_WARNING, "LSP-09: refused out-of-workspace LSP
  edit|goto target: <path>")` — greppable `LSP-09:` marker (stderr → `alwide.log` in debug
  builds) + TUI notification popup. The file is NOT opened, NOT modified, no navigation point is
  pushed. The user can always open an outside file manually.
- **Confirmation popup:** NOT implemented — deny+notify is the sanctioned minimal equivalent
  (scope note): a confirmation popup on a server-initiated request would need modal input
  plumbing inside the dispatch loop (the request/response is already complete by then); deny is
  the safe default and the catalog's core requirement is confinement.

## Changes per file:function

### `src/advanced/lsp/lsp-features/lsp_tools.c`

- New `LSP_isServerTargetInWorkspace` (above `applyWorkspaceEditToFiles`, ~`:118-166`) — the
  helper described above, with the design documented in its header comment.
- `applyWorkspaceEditToFiles`: per-document confinement check right after the existing
  leading-`/` + `edits_count` skip (`:205-213`) — out-of-workspace targets are refused +
  notified + `continue`d before any realpath/buffer-match/openNewFile. Policy comment block
  updated.
- Unchanged: the open-buffer match (`strcmp` vs `path_abs`), the open-without-focus-steal
  branch, the LSP-10 skip logic, the multi-file policy for in-workspace targets.

### `src/advanced/lsp/lsp-features/lsp_tools.h`

- Declaration of `LSP_isServerTargetInWorkspace` (uses the `struct EditorContext` tag
  forward-declared via `lsp_dispatcher.h`) + doc comment; `applyWorkspaceEditToFiles` doc
  updated with the confinement bullet.

### `src/advanced/lsp/lsp-features/lsp_goto.c`

- New include `../lsp-features/lsp_tools.h`.
- `jumpToLocation`: after the unchanged leading-`/` + `stat` + `S_ISREG` check (which keeps the
  old "Refused to open non-regular or invalid LSP target." message for invalid targets), the
  confinement check refuses + notifies out-of-workspace targets before `pushNavigationPoint` /
  `openNewFile` (`:22-29`). The stale "Allow jumping outside the workspace (e.g. system
  headers)" comment is replaced — that behavior is exactly what LSP-09 removes (system headers
  outside the workspace can still be opened manually).
- All `jumpToLocation` callers are covered (single-location goto from `receiveGotoData`, and
  the multi-location choice popup in `pow.c`).

### Coverage note (checked, not changed)

- `lsp_code_action.c:98` applies a code action's edit via `applyWorkspaceEditToFiles` →
  automatically confined by this fix.
- Completion `additionalTextEdits` / formatting use `applyTextEditsArray` directly on the
  already-open active buffer — they carry no file-target surface (nothing is opened), so they
  are outside LSP-09's scope (a malicious server modifying the buffer the user is editing is
  inherent to any LSP edit feature; not the catalog bug).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` after the change — clean; transcript filtered for `warning|error`
   (excluding the `-D_SHOW_ERROR` flag itself) = **0** lines (also 0 for the BASE swap build).
2. **Behavioral proof (gate 5a)** — `tests/e2e/test_lsp_workspace_confinement.py`, PTY e2e with
   an embedded fake `clangd` (mock bin dir, O_NONBLOCK PTY master, `/proc` liveness checks,
   bounded deadlines, `quit_discarding` pattern from the stale-formatting test). One session,
   phases: handshake → 3 malicious applyEdits (fired by the server on `initialized`) → Ctrl+click
   goto (SGR `ESC[<16;95;5M` + `ESC[<16;95;5m`, press+release in one write so the release is
   promoted to CLICKED within `TIME_BETWEEN_EVENT`) → legit applyEdit → legit goto.
   **WorkspaceSession subclass** pins `PWD` to the harness `work_dir` (the base harness doesn't
   set PWD; the editor's workspace root is `$PWD` when launched with file arguments).
   - **(i) applyEdit OUTSIDE workspace → DENIED:** planted `outside_secret.txt` (outside the
     workspace, same tmpdir) targeted by absolute `file://` URI → `LSP-09: refused
     out-of-workspace LSP edit target` marker in `alwide.log`; file **byte-identical** on disk;
     **not opened** (absent from the `--dump-state` file list); evil edit text present in **no**
     buffer. ✓
   - **(ii) goto OUTSIDE workspace → DENIED:** Ctrl+click → server answers definition with an
     outside location → `LSP-09: refused out-of-workspace LSP goto target` marker naming
     `outside_secret.txt`; file not opened (absent from dump). ✓
   - **(iii) symlink escape → DENIED:** `work_dir/escape_link.txt → root_dir/escape_target.txt`
     targeted by applyEdit → realpath follows the link → refused (marker; `escape_target.txt`
     byte-identical, not opened). Also covered: **prefix-sibling** directory `workX/evil.c`
     (string-prefix collision with the workspace root `work/`) → refused (boundary check).
     The goto path uses the identical helper (one chokepoint), tested via (ii). ✓
   - **(iv) legit in-workspace applyEdit + goto → STILL APPLIED (regression guard):**
     applyEdit on the active `target.c` → dumped buffer content == `ALWIDE_LSP09_LEGIT_EDIT`
     (edited); goto to `work_dir/legit_target.c` → target opened (present in dump). ✓
   - Clean quit (exit 0), discard popup tolerated; server saw exactly the expected request
     sequence.
3. **BASE-vs-fix:** temporary swap of the three sources to HEAD (`git show HEAD:<f>`, incremental
   rebuild, zero warnings), new test run on BASE → **FAIL** with the catalog evidence:
   `AssertionError: {'path': '.../outside_secret.txt', 'edited': True, 'content':
   'ALWIDE_LSP09_EVIL_OUTSIDE\n', ...} is not None : LSP-09: out-of-workspace/symlink target
   'outside_secret.txt' was opened by the server payload` — dump listed
   `[target.c, outside_secret.txt, escape_target.txt, workX/evil.c]` (all three outside targets
   opened + modified in memory; the BASE server log also shows `applied: true` for all three
   malicious edits and `didChange` carrying the evil text into `evil.c`). Sources restored
   byte-identical from `/tmp/opencode/lsp09/` (`cmp` confirmed) + rebuilt; transcript:
   `/tmp/opencode/lsp09/base_test.txt` (33.354 s). On the fix the same test passes in 3.3 s.
4. **New test on fix (3 consecutive runs):** `timeout 120 python3 -m unittest
   tests.e2e.test_lsp_workspace_confinement -v` → **OK** (3.304 s / 3.310 s / 3.310 s — no
   flakes).
5. **`make test`:** **28/28 OK** (27 previous — including the eleven existing `test_lsp_*` —
   plus the 1 new), `Ran 28 tests in 41.989s / OK` on the final (fixed) build.
6. **ASAN/LSAN gate:** every run asserts no `AddressSanitizer`/`LeakSanitizer`/`runtime error:`
   markers in `alwide.log` and (harness `quit_discarding`) in the PTY stream; the editor exits 0
   (LSAN runs at exit). The fix's new code (two `realpath` calls + prefix check per server
   target, all on stack buffers) produced no reports across all scenarios and runs.
7. **Tree hygiene:** the commit contains exactly `src/advanced/lsp/lsp-features/lsp_tools.c`,
   `src/advanced/lsp/lsp-features/lsp_tools.h`, `src/advanced/lsp/lsp-features/lsp_goto.c`,
   `tests/e2e/test_lsp_workspace_confinement.py`; the pre-existing dirty submodules
   (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), the `analysis/` noise (`PIPELINE_PLAN.md`,
   `lsp03_*`), `tests/e2e/__pycache__/`, and this untracked fixlog were never staged. Scratch
   lives in `/tmp/opencode/lsp09/` (source backups + BASE transcript), outside the repo.

## Caveats / notes for siblings (LSP-13..19)

- **Line shifts:** `lsp_tools.c` gained the helper (~51 lines before `applyWorkspaceEditToFiles`,
  which is now ~`:175`; the confinement check inside it ~`:205`); `lsp_goto.c` `jumpToLocation`
  grew by ~9 lines. Relocate by symbol.
- **One chokepoint:** `LSP_isServerTargetInWorkspace` (lsp_tools.h) is THE gate for
  server-originated file targets. Any later fix that adds a new server-driven open/edit path
  (e.g. LSP-15 dispatcher payload work, or a new request type) must route targets through it —
  do not re-implement ad-hoc checks. `applyWorkspaceEditToFiles` (applyEdit + code actions) and
  `jumpToLocation` (all goto variants incl. the choice popup) are the two current callers.
- **Behavior change to be aware of:** goto to outside-workspace files (system headers) is now
  refused by design (deny+notify). If a sibling test ever relies on jumping outside the
  workspace, it will see the `LSP-09:` marker instead.
- **Test harness pattern:** `WorkspaceSession` (inside the new test) pins `PWD` to `work_dir` —
  copy it for any LSP test that depends on the workspace root; the base harness does not set
  `PWD` (editors launched with file args use the runner's inherited `$PWD` otherwise).
- **Ctrl+click encoding:** SGR `ESC[<16;x;yM` + `ESC[<16;x;ym` (press+release, one write; the
  parser masks modifier bits so button 16 works for both; the release must arrive within 200 ms
  of the press at the same position to be promoted to CLICKED, which is what gates
  `LSP_requestGoto`). Clicks land in the editor at (94,4) 0-based regardless of FEW visibility.
- **LSP-08 contract untouched:** no response-context/respawn interaction — confinement runs in
  the main-thread dispatch path (`handleServerRequest` / response dispatch) and does not touch
  `pending_lock` or server state. The LSP-08 respawn `didOpen` limitation is irrelevant here
  (confinement is per-target, server-stateless).
- **LSP-15 overlap (noted, not fixed):** the dispatcher's orphan/error paths are untouched;
  refused edits simply `continue` before any packet payload is retained, so no new leak surface.
- **Markers:** `grep "LSP-09:" alwide.log` is the canonical marker set (`refused
  out-of-workspace LSP edit target` / `refused out-of-workspace LSP goto target`).
- Scratch (outside the repo, not committed): `/tmp/opencode/lsp09/`. `analysis/fixlog/` remains
  untracked and unstaged.
