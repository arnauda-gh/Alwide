# 06 — Core / IO-Management / Config / Utils / Build-System Audit

**Project:** Alwide (TUI IDE, binary `al`) — final bug-hunt batch.
**Scope:** `src/core/` (editor_input.c, editor_init.c, editor_state.c, editor_render.c, editor_lsp.c,
editor_destroy.c, editor_context.c, features/navigation_history.c), `src/io-management/` (io_manager.c,
io_explorer.c, workspace_settings.c, viewport_history.c), `src/config/` (config.c, language_feature.c),
`src/utils/` (tools.c, clipboard_manager.c, logger.c), `src/environnement/` (setup.c, constants.h,
global_variables.h), `src/main.c`, build system (Makefile, install.sh, flake.nix, PKGBUILD,
`.github/workflows/*`, `tests/e2e/*`), plus `src/lsp_test.c` / `src/test_file.c` / `src/test_line.c`.
**Method:** static analysis only — nothing built or run, no source modified. Cross-module code
(`src/data-management/`, `src/advanced/`) was read only where needed to validate core-side leads;
findings already reported in `analysis/reports/02..05` are **not** re-reported (dedup check done against
their summary tables).

**Known leads disposition (requested):**

- **C-00 (parseCliArgs)** — CONFIRMED and fully characterized → **CO-02**. There is no `--help`/`-h`;
  any unknown flag (`al --help`, `al -x`) is compacted into the file list and opened as a buffer named
  `--help` (Ctrl+S on it then creates that file in cwd). Flags *are* accepted after file arguments
  (`al file.c --no-lsp` works — the loop only stops option parsing at `--`). Duplicate flags are
  idempotent (`--no-lsp`) or last-wins (`--dump-state=a --dump-state=b`). `--dump-state` **with no
  following argument** silently no-ops (path stays NULL). `--dump-state=` (empty value) silently no-ops
  (`dumpEditorStateToJson` rejects `out_path[0]=='\0'`, editor_destroy.c:110). The serious variant —
  `--dump-state` greedily consuming the *next* argument, including a filename — is CO-02's data-loss path.
- **C-01 / TM-02** (Ctrl+S on untitled buffer → `EVENT_QUIT`, editor_input.c:708-712) — skipped as
  instructed (already reported as TM-02).
- **arch pass: broken `test_file.c`/`test_line.c` includes** — CONFIRMED → **CO-14**. Both include
  `io_management/...` (underscore) which no longer exists (dir is `io-management/`); the Makefile's
  `test_file`/`test_line` targets (Makefile:220-224) therefore cannot compile. `lsp_test.c` includes are
  current but it is not wired into any default target.

## Refuted / non-bugs (so later phases don't re-investigate)

- **No shell anywhere**: `system(`/`popen`/`/bin/sh` appear only in commented-out debug code
  (state_control.c:611/628/654). LSP launch is `whereis()` + `fork` + `execvp(path, argv)`
  (lsp_client.c:53,145); clipboard helpers use `execv`/`execl` on `whereis`-resolved absolute paths
  (clipboard_manager.c:101,198,213). Commit 4d236d8 verified complete.
- **`.workspace_settings` is NOT in the project dir** (architecture doc §5.4 is stale): settings live in
  `~/.config/alwide/.workspace_settings/<FNV-1a-64-hash-of-realpath(cwd)>` (workspace_settings.c:78,
  111). Cloning a repo therefore cannot plant workspace state; the hash is 64-bit FNV-1a
  (tools.c:72-83), collision-infeasible. The residual risk is only the *restore* path (CO-01) and the
  non-atomic save (CO-11).
- `setupOpenedFiles` always creates ≥1 buffer (file_management.c:181-188) and `closeFile` keeps one
  (file_management.c:75-78) → `ctx->files[ctx->current_file_index]` in runPostProcessing/runGuiUpdate
  cannot be NULL-indexed at startup.
- `history_root` is always `malloc`'d (file_management.c:108) → `**history_root` at editor_input.c:726
  is safe even for a never-edited file.
- `assert(codepoint == key)` in handleCharInsertion (editor_input.c:438) / askOnCharTypeLspInfos
  (editor_lsp.c:66) is **not** reachable with modifier bits: kitty translate marks ctrl/alt/super keys
  `K_FLAG_SPECIAL` (kitty_protocol.c:548-564) and filters ordinary key releases (kitty_protocol.c:365-373);
  legacy/UTF-8 paths return bare codepoints.
- `appendPasteByte` capacity math is correct; the NUL at `paste_buf[paste_len]` always fits
  (editor_input.c:95-113, 196).
- `raw()` in ncurses disables IXON, so Ctrl+S/Ctrl+Q reach the app (consistent with the TM-02 live
  observation) — not a tty-eaten-key bug.
- Clipboard double-fork (b06960d/5445322) verified as described: intermediate child `_exit(0)`s, parent
  `waitpid`s it (no zombie), grandchild intentionally has no PDEATHSIG (clipboard_manager.c:69-108).
  Remaining clipboard issues are CO-04/CO-13/CO-19.
- `make test` **does** run in CI (editor-compilation.yml "Run E2E tests", line 56-57) — but only against
  the debug binary (see CO-09).
- nixpkgs ref `26.05` in flake.nix resolves (tag `refs/tags/26.05` exists on NixOS/nixpkgs) — not a bug.
- `parseCliArgs`'s in-place argv compaction cannot clobber an unread argument (write index `1+file_count`
  ≤ read index `i`).

---

## CO-01 — Unbounded nav-history restore overflows fixed 100-entry stacks (memory safety)

**Location:** `src/core/features/navigation_history.c:340-350`; unbounded source at
`src/io-management/workspace_settings.c:259-293`; bound at `src/core/features/navigation_history.h:8,18-21`;
call site `src/main.c:62-64`.

```c
void restoreNavigationHistory(NavigationHistory* nh, struct WorkspaceSettings* settings) {
  nh->back_stack.size = settings->nav_back_size;
  for (int i = 0; i < settings->nav_back_size; i++) {
    nh->back_stack.items[i] = settings->nav_back_items[i];   // items is NavigationLocation[100]!
  }
  ...
```

**Class:** memory safety (stack buffer overflow) / crash; secondary NULL-deref.

**Trigger:** `al` in any directory whose `~/.config/alwide/.workspace_settings/<hash>` file contains a
`"nav_back"` (or `"nav_forward"`) JSON array with **more than 100 entries** (hand-crafted, corrupted by
sync tooling, or written by a future/older version). `JSONToWorkspaceSettings`
(workspace_settings.c:261-263) sets `nav_back_size = cJSON_GetArraySize(...)` with **no clamp to
`MAX_NAV_HISTORY`** and mallocs a heap array of exactly that size — so the copy source is large enough,
but the destination `nh->back_stack.items` is a fixed `NavigationLocation[100]` (4,112 bytes/entry)
inside `EditorContext ctx`, which lives **on main's stack** (main.c:48). Entry 101 writes ~4 KB past the
stack array; with attacker-chosen `file_path[4096]` content this is a classic controllable stack smash.
Secondary: `malloc` at workspace_settings.c:263/299 is unchecked — a huge array (JSON file up to 16 MB →
~1M entries → multi-GB malloc) fails → `nav_back_items == NULL` with `nav_back_size > 0` → NULL deref in
the loop above.

**Proof:** `STATIC-PROVEN` (missing bound + fixed destination, both quoted). Exploitability beyond crash
is `SUSPECT` (ASLR/stack canaries; run under ASan with a 200-entry `nav_back` file to confirm the OOB
write).

**Impact:** crash at startup on corrupted settings; potential code execution if the settings file can be
influenced by a less-privileged party (note: writer requires HOME write access, which caps realistic
severity at MEDIUM). Also breaks the "one bad file shouldn't kill the editor" property that the *files*
array parsing does enforce (workspace_settings.c:213-253 clamps `file_count` properly — the nav arrays
were simply missed).

**Suggested fix:** in `restoreNavigationHistory`, clamp: `size = min(settings->nav_back_size,
MAX_NAV_HISTORY)` (and check `nav_back_items != NULL`); or clamp `nav_back_size` to `MAX_NAV_HISTORY`
in `JSONToWorkspaceSettings` right after `cJSON_GetArraySize`.

---

## CO-02 — CLI: `--dump-state` eats the next argument (file overwrite via O_TRUNC); no `--help`

**Location:** `src/core/editor_init.c:32-41` (greedy value), `src/core/editor_destroy.c:176` (O_TRUNC),
`src/core/editor_init.c:9-46` (no `--help`; unknown flags → files at :42).

```c
    if (!stop_opts && strcmp(argv[i], "--dump-state") == 0) {
      if (i + 1 < argc) {
        opts.dump_state_path = argv[++i];   // consumes ANY next arg, including a filename
      }
      continue;
    }
```

**Class:** data loss / logic (CLI contract).

**Trigger (concrete):**
1. `al --dump-state notes.c` — intent "dump state and open notes.c". `notes.c` is consumed as the dump
   path, **not opened** (file_count=0 → untitled buffer instead). On exit, `dumpEditorStateToJson`
   opens `notes.c` with `O_WRONLY|O_CREAT|O_TRUNC` (editor_destroy.c:176) and **overwrites the user's
   source file with a JSON state dump**. Silent data loss.
2. `al --dump-state --no-lsp` — `--no-lsp` becomes the dump path; at exit a file named `--no-lsp` is
   created in cwd; LSP stays *enabled*.
3. `al --dump-state` (last arg) — silently does nothing (no dump, no warning).
4. `al --help` / `al -x` — no help exists; the string becomes a buffer filename; Ctrl+S then creates a
   file literally named `--help` in the project dir.
5. `al a.c a.c` — duplicate args open **two independent buffers for the same file** (setupOpenedFiles,
   file_management.c:163-189, has no dedup, unlike `openNewFile` file_management.c:47-54); saving one
   leaves the other stale; both get persisted to workspace settings.
6. `al somedir/` on the CLI — no `S_ISREG` guard on the CLI open path (unlike `openNewFile`
   file_management.c:36-38): `loadFile` rejects non-regular files (io_manager.c:112) and you silently
   get an empty buffer named after the directory.

**Proof:** `STATIC-PROVEN` (all paths quoted; the O_TRUNC overwrite is unconditional).

**Impact:** silent destruction of user files via a plausible CLI invocation; poor UX (no help, cryptic
"file named --help" buffers).

**Suggested fix:** require `--dump-state=<path>` form (or only accept the next arg if it is not an
existing file / looks like a path), refuse to dump onto a file that was opened as a buffer, and add a
`--help` branch printing usage; dedup CLI file args by realpath.

---

## CO-03 — `assert(io_file->status == EXIST)` aborts the editor when a save fails (debug builds)

**Location:** `src/core/editor_input.c:717-728`.

```c
      if (saveFileContainer(fc)) {
        gui_updateEDW(&ctx->gui_context);
        notifyUser(ctx, LOG_INFO, "File saved successfully.");
      }
      else {
        notifyUser(ctx, LOG_ERROR, "Failed to save file!");
      }
      assert(io_file->status == EXIST);
```

**Class:** crash (assert-as-error-handling) / logic.

**Trigger:** open a new buffer whose directory is read-only (or fill the disk, or win the
DONT_EXIST race: `saveFile` returns false when `lstat` shows the target appeared, io_manager.c:291-295),
press Ctrl+S. `saveFileContainer` fails → the "Failed to save file!" notification is shown → then
`assert(io_file->status == EXIST)` fires because status is still `DONT_EXIST` → **debug build aborts**
(SIGABRT), losing the terminal session state. The default `make` target is debug
(Makefile:26-28, no `-DNDEBUG`), and the README documents `make` as the default workflow. In release
builds the assert vanishes, but the code then proceeds to `setlastFilePosition` +
`saveCurrentStateControl` for a file that was *not* saved (persisting undo state keyed to an unsaved
path — weakens the persistent-undo restore gate; see DM-12).

**Proof:** `STATIC-PROVEN` (control flow quoted; save-failure returns are enumerated in io_manager.c).

**Impact:** editor crash on a recoverable error (worst in the default debug configuration); in release,
spurious undo-state persistence for unsaved files.

**Suggested fix:** `if (saved) { setlastFilePosition(...); saveCurrentStateControl(...); }` — move the
post-save bookkeeping inside the success branch and delete the assert.

---

## CO-04 — Clipboard paste can hang the editor forever; `exit(-1)` on transient errors

**Location:** `src/utils/clipboard_manager.c:262-285` (`loadFromClipBoard`), `:352-380`
(`getClipboardText`); trigger sites `src/core/editor_input.c:691` (Ctrl+V) and
`src/data-management/file_management.c:815-827` (Ctrl+V inside search/rename popups via `tb_handleKey`).

```c
  while ((are_byte_remaining = poll(fds, 1, 0)) != 0 || child_is_dead == false) {
    ...
    if (are_byte_remaining == false) {
      if (child_is_dead == false) {
        pid_t terminated_pid = waitpid(child_pid, &child_status, WNOHANG);
        ...
      }
      continue;          // <-- no timeout, no escape: busy-spin while child lives
    }
```

**Class:** hang (availability) / crash (`exit(-1)` from library code).

**Trigger:** Ctrl+V when the clipboard helper stalls: `xclip -out` blocks until the X selection exists;
`wl-paste -n` blocks until a clipboard owner responds (clipboard_manager.c:198, 213). With a stalled or
dead-but-unreaped X/Wayland helper, `poll` returns 0 every round, the child is alive, and the loop spins
**forever with no timeout** — the entire event loop is blocked inside the key handler: no rendering, no
input, terminal appears frozen (only an external SIGINT/SIGKILL recovers it, and since there is no signal
handler/atexit — TM-08 — the terminal is left in raw+mouse+paste modes). Separately, `poll`/`waitpid`
errors call `exit(-1)` (clipboard_manager.c:263-266, 274-278): the editor dies without
`finalizeEditor()` — unsaved work lost, terminal left broken.

**Proof:** `STATIC-PROVEN` (loop structure quoted; `exit(-1)` paths quoted). Hang manifestation
SUSPECT-only in the sense that it needs a misbehaving helper — run `xclip` against a dead X server and
Ctrl+V to reproduce.

**Impact:** full UI freeze (DoS) on any system where the configured clipboard tool stalls; abrupt
`exit(-1)` converts a transient error into data loss + broken terminal.

**Suggested fix:** give `poll` a real timeout (e.g. 50–100 ms per round) with an overall deadline
(~2 s), treat expiry as "kill child (SIGKILL) + break", and replace `exit(-1)` with `break`/return of
the unchanged cursor.

---

## CO-05 — Debug builds auto-load `./assets` from CWD → untrusted-repo RCE via `languages-features.json`; `ALWIDE_ASSETS_PATH` ignored after first run

**Location:** `src/config/config.c:79-87` (CWD assets, debug-only), `:52`+`:75` (env override read only
inside the `configExist()==false` branch); exec chain: `src/config/language_feature.c:200-232` (exe +
arguments parsed) → `src/advanced/lsp/lsp_handler.c:135-148` (auto-spawn on demand) →
`src/advanced/lsp/lsp_client.c:53,145` (`whereis` + `execvp`).

```c
#ifdef _SHOW_ERROR
      /* Only allow CWD ./assets in debug builds to prevent untrusted-repo config RCE in release. */
      // 1. Check local assets (for developers)
      char cwd[PATH_MAX];
      if (access("assets/languages-features.json", F_OK) == 0 && getcwd(cwd, sizeof(cwd)) != NULL) {
        snprintf(default_assets_path, sizeof(default_assets_path), "%s/assets", cwd);
      }
```

**Class:** security (arbitrary program execution from untrusted input).

**Trigger:** the **default** build (`make`, Makefile:4,26-28 — debug, `-D_SHOW_ERROR`) generates
`~/.config/alwide/config` on **first run only**. If that first run happens inside a freshly cloned
untrusted repo that ships `assets/languages-features.json`, the config pins `default_path` to the
repo's assets. That JSON's per-language `"lsp": {"exe": ..., "arguments": [...]}` is then `execvp`'d
whenever a file of that language is opened (`setupOpenedFiles` → `LSP_notifyLspFileDidOpen` →
`getLSPServerForLanguage` auto-spawn, file_management.c:172-178) — i.e. `git clone evil && cd evil &&
al .` executes the repo's chosen binary with the repo's chosen arguments at user privilege. The code
comment acknowledges the risk but restricts it to debug — while debug is the documented default workflow
(README:172-186).
**Second, independent defect:** README:203-207 claims `ALWIDE_ASSETS_PATH` has top precedence, but
`getenv("ALWIDE_ASSETS_PATH")` (config.c:52) is consulted **only while generating the default config**;
after that, `default_path` is baked into `~/.config/alwide/config` and `tree_manager.c:158-160` also
reads the baked value. Changing the env var on any later run is silently ignored.

**Proof:** `STATIC-PROVEN` (all quoted).

**Impact:** code execution from a cloned repo in the default build configuration; broken documented
asset-override behavior (developers iterating on assets must delete their config each time).

**Suggested fix:** in `loadConfig`, always re-check `ALWIDE_ASSETS_PATH` (env overrides the persisted
`default_path`); gate CWD-assets behind an explicit opt-in flag (e.g. `--dev-assets`) instead of the
build mode, or refuse relative CWD assets entirely.

---

## CO-06 — Packed key stored into `peek_c` (raw-byte slot) → keystroke silently dropped after mouse drag

**Location:** `src/core/editor_input.c:381-384` (store), `:282-289` (`getRawByte` consumer),
`:396-431` (`readNextInput` decode tiers), `src/terminal/key_management.c:214-277` (`normalize_legacy`).

```c
            else if (key != ERR) {
              ctx->peek_c = key;      // 'key' here is a FULLY PACKED key (bit 28 special, mods, ...)
              break;
            }
```

**Class:** logic / input loss.

**Trigger:** `ctx->peek_c` is documented/used as a *raw byte* (`getRawByte` feeds it straight into
`readNextInput`'s decoder). In `processMouseInput`'s drag-coalescing loop (active while
`mouse_drag==true`, set on left-press, click_handler.c:139-140), a queued byte starting with ESC that
parses as a non-mouse kitty event is **translated to a packed key** (`kitty_translate_event`) and stored
into `peek_c` at :382. Next `readNextInput`: `c` = packed value (e.g. `K_SPECIAL(0,27)` = 0x1000001B);
it is not 27, not ≤255, so `normalize_legacy(0x1000001B)` → `keyname()` (NULL) →
`K_SPECIAL(0, 0x1000001B)` → `runSpecialKeyHandler` default → **ignored**. Concrete sequence: hold left
button, move (drag), press Escape or an arrow/function key while still dragging → that key is swallowed
(selection not cancelled, popup not closed). The other three `peek_c` writes (:298, :362, :389) store
genuine raw bytes and are fine — only :382 violates the contract.

**Proof:** `STATIC-PROVEN` (store/consumer/decode chain quoted).

**Impact:** silent loss of one keystroke in a plausible mouse+keyboard interaction; hard to diagnose.

**Suggested fix:** at :382, don't re-pack — either push the key through a proper re-injection queue
consumed at the top of `dispatchInput`, or re-encode: only raw bytes may go into `peek_c`
(e.g. store the original `next_c==27` plus parsed remainder), or simply drop the coalesced key.

---

## CO-07 — Bracketed paste aborts on 100 ms idle → residual paste bytes are executed as commands; silent 4 MB truncation

**Location:** `src/core/editor_input.c:141-146, 190` (`timeout(100)` + `break` on ERR), `:95-99`
(`appendPasteByte` silent cap), `:131-221` (whole handler).

```c
  timeout(100);
  while (true) {
    int raw = getch();
    if (raw == ERR) {
      break;                 // paste "ended" only because input paused 100 ms
    }
```

**Class:** input integrity / security-adjacent (pastejacking mitigation is incomplete).

**Trigger:** any paste that arrives in fragments with a >100 ms gap — large paste over SSH, terminal
flow control, a busy multiplexer. `handleBracketedPaste` returns at the gap; **the remaining paste bytes
stay in the tty queue** and are then decoded by the normal pipeline: `normalize_legacy` maps control
bytes 1–31 to `K_SPECIAL(K_MOD_CTRL, ...)` (key_management.c:175-201), so e.g. a 0x11/0x13/0x03 byte
in the residual fragment triggers quit-popup / save / copy commands — exactly what bracketed-paste
stripping (commit f9eae1e, tested by `test_bracketed_paste_anti_pastejacking`) is meant to prevent; the
test only covers a single-write atomic paste. Additionally, pastes >4 MB are **silently truncated**
(`appendPasteByte` returns without appending or notifying, editor_input.c:97-99), and a paste while
`focused_panel == PANEL_EXPLORER` is silently dropped (no `else` branch at :198-218).

**Proof:** mechanism `STATIC-PROVEN`; fragmented-paste manifestation `SUSPECT` (inject a paste split
across two writes 200 ms apart — the tail bytes should show up as commands/garbage).

**Impact:** commands executed from pasted content on slow links (the very injection class the feature
was added to stop); silent data truncation on huge pastes.

**Suggested fix:** on mid-paste ERR, keep draining (raise timeout / loop until the `\033[201~` marker is
seen or the queue is quiescent), or buffer raw bytes until the end marker; warn on truncation; handle
the PANEL_EXPLORER case explicitly.

---

## CO-08 — Makefile mode-tracking: `make install` ships a debug+ASAN binary on a fresh tree; silent release→debug downgrades; DATADIR never tracked

**Location:** `Makefile:7-9, 16-21, 24-28, 59-64, 243-245`; README.md:193-198 (`sudo make install`
recommended without `make release` first).

```make
ifeq ($(MAKECMDGOALS),release)      # exact whole-string match!
  MODE = release
endif
...
LAST_MODE := $(shell cat $(MODE_FILE) 2>/dev/null)
ifneq ($(filter install,$(MAKECMDGOALS)),)
  ifneq ($(LAST_MODE),)
    MODE = $(LAST_MODE)
  endif
endif
...
$(shell echo '$(CFLAGS)' | cmp -s - $(TRACK_FILE) || echo '$(CFLAGS)' > $(TRACK_FILE))
```

**Class:** build correctness / packaging.

**Findings (all in the one mechanism):**
1. **Fresh clone + `make install`** (the README's documented sudo flow): `build/.mode` doesn't exist →
   `LAST_MODE` empty → `MODE` stays `debug` → installs an **ASAN-instrumented debug binary** with
   `-D_SHOW_ERROR` into `$(PREFIX)/bin/al`. No guard, no warning.
2. **`MAKECMDGOALS` exact match**: `make release install` / `make release test` do **not** match
   `ifeq ($(MAKECMDGOALS),release)` → those invocations build debug (unless a stale `.mode` rescues
   them via the install branch).
3. **Any non-install goal rewrites `.mode`**: after `make release`, running `make test` (or plain
   `make`, `make clean_all`…) sets `MODE=debug`, rewrites `.mode`/`.cflags`, and **silently downgrades +
   fully rebuilds** the tree — the release binary is gone; a subsequent `make install` then installs
   debug (compounds with #1).
4. **TRACK_FILE records an empty DATADIR**: line 64's parse-time `$(shell echo '$(CFLAGS)' …)` expands
   `$(CFLAGS)` — including `$(DATADIR)` — **before** line 245 assigns `DATADIR ?= $(PREFIX)/share/alwide`
   (GNU make parses top-level `$(shell)` sequentially). So `build/.cflags` contains `-DDATADIR=\"\"`,
   and changing `PREFIX` never changes TRACK_FILE → `make PREFIX=/opt install` after a default build
   reuses objects with the **old** DATADIR baked in (runtime asset fallback points at the wrong dir).
   Side effect: parse-time writes make `sudo make` create root-owned `build/` in the user's tree, after
   which user-level mode tracking silently fails.

**Proof:** #1–#3 `STATIC-PROVEN` (make semantics: sequential parse, exact `ifeq`, recursive expansion).
#4 `STATIC-PROVEN` mechanism (expand-order), `SUSPECT` for the stale-DATADIR consequence (verify:
`make` then `make -n install PREFIX=/opt` — compile line should show old DATADIR while `.cflags` shows
empty).

**Impact:** system installs of a slow, sanitizer-laden debug binary; CI/local release builds silently
downgraded; wrong baked-in asset path after PREFIX override.

**Suggested fix:** make `make install` refuse (or force) an explicit `MODE=release`; match goals with
`$(filter release,$(MAKECMDGOALS))`; only rewrite `.mode`/`.cflags` when a build target actually runs;
compute TRACK_FILE after all variables are defined (e.g. in a one-time `$(eval)` at EOF or use
`$(value)`-based comparison).

---

## CO-09 — E2E harness: sanitizer assertions are dead code; broad coverage gaps (no LSP, CLI-error, workspace, nav-history, resize/mouse/popup tests)

**Location:** `tests/e2e/harness.py:317-319` (sanitizer scan), `src/environnement/setup.c:15-25`
(stderr → log file in debug builds), `tests/e2e/harness.py:208-209` (`--no-lsp` always),
`Makefile:229-230` (`test:` target).

```python
        for sanitizer_marker in ("AddressSanitizer", "LeakSanitizer", "ERROR: LeakSanitizer", "runtime error:"):
            if sanitizer_marker in output_text:
                raise AssertionError(f"Sanitizer error detected during Alwide run:\n{output_text[-3000:]}")
```

**Class:** test gap / harness bug (assertion that can never fire).

**Findings:**
1. **Dead sanitizer check**: every test runs the *debug* binary, whose `setupProgramEnvironnemnt`
   redirects **stderr to `$XDG_STATE_HOME/alwide/alwide.log`** (setup.c:15-25) before ncurses starts.
   ASan/LSan reports go to fd 2 → the log file → they never appear in PTY `output_text`. The harness
   never inspects `state_home/alwide/alwide.log` (or `lsp.log`). Crashes are still caught indirectly
   (non-zero exit / signal at harness.py:321-322), so leaks/ASAN-diagnostics pass silently unless the
   process aborts. `runtime error:` (UBSan) is doubly dead — UBSan isn't compiled in anywhere.
2. **Coverage gaps** (vs. this report's findings): no test for unknown flags/`--help` behavior (CO-02),
   no `--dump-state` collision test, no save-failure/read-only-dir test (CO-03), no workspace-settings
   restore or corrupted-settings test (CO-01/CO-11), no navigation-history (Ctrl+U/P) test, **all tests
   pass `--no-lsp`** so the entire LSP path (auto-spawn, CO-05) is untested, no resize/mouse/popup
   (search/language/few_action) tests, no config-generation test, no fragmented-paste test (CO-07).
3. Minor: `send()`/`quit()` rely on fixed sleeps (0.02–0.08 s) — flaky under CI load;
   `wait_for_mock_clipboard` can match a stale `mock_clipboard_path` from an earlier copy in the same
   session (no per-copy epoch); `pty_output` grows unbounded.
4. `make test` runs only the Python suite; the in-tree C harnesses are excluded (and broken — CO-14),
   and CI never builds/tests the **release** configuration (editor-compilation.yml builds debug only).

**Proof:** `STATIC-PROVEN` (stderr redirection quoted; scan target is PTY output only).

**Impact:** memory-safety regressions in the default debug build can ship undetected (the exact
configuration CI runs); several of this report's bug classes have zero automated coverage.

**Suggested fix:** after each session, also scan `state_home/alwide/alwide.log` for sanitizer markers
(and fail on any ASan report regardless of exit code); add tests for the CLI error cases, workspace
restore (including a >100-entry nav_back file), save-failure, and at least one LSP-enabled run with a
mock server.

---

## CO-10 — `saveFile` read-only-dir fallback follows symlinks (`O_TRUNC` without `O_NOFOLLOW`); EXIST saves replace symlink targets

**Location:** `src/io-management/io_manager.c:359-372` (fallback), `:343-352` (stat/rename path).

```c
  /* Fallback when the parent directory is read-only ... */
  if (errno == EACCES || errno == EPERM) {
    int fd = open(file->path_abs, O_WRONLY | O_TRUNC);     // <-- no O_NOFOLLOW
```

**Class:** security (symlink-following write) / hardening gap left by 84b554a+9672577.

**Trigger:** file with `status==EXIST` in a **read-only directory** (mkstemp fails EACCES), whose path
has been swapped for a symlink pointing at a victim file the user can write (e.g.
`~/.ssh/authorized_keys`, another project's config). The fallback `open(O_WRONLY|O_TRUNC)` follows the
link and **truncates/overwrites the victim** with the buffer. Even without an attacker: if the user's
file is a symlink they maintain, the normal path `rename(tmp, path_abs)` (io_manager.c:352) **replaces
the symlink itself** with a regular file, silently breaking their link layout (the pre-save `stat` at
:344 follows the link, so the code can't distinguish the cases).

**Proof:** `STATIC-PROVEN` (missing `O_NOFOLLOW` quoted; fallback reachability quoted). Exploit
`SUSPECT` (requires read-only dir + pre-planted symlink — run: chmod 555 dir, replace file with symlink
to a sentinel, Ctrl+S, observe sentinel truncated).

**Impact:** potential destruction of files outside the project on save; silent symlink destruction in
the benign case.

**Suggested fix:** add `O_NOFOLLOW` to the fallback open (fail closed if the target is a link); in the
EXIST path, `lstat` first and either refuse or write through the link explicitly with a warning.

---

## CO-11 — Workspace settings saved non-atomically (truncate-then-print can empty the file); untitled buffers persist as phantom `./untitled` file refs

**Location:** `src/io-management/workspace_settings.c:78-95` (save), `src/io-management/io_manager.c:421-426`
(untitled `path_abs`), `src/core/editor_destroy.c:41-49` (save-all-files incl. untitled).

```c
  FILE* f = fopen(abs_dir_path, "w");          // truncates IMMEDIATELY
  ...
  cJSON* json_settings = WorkspaceSettingsToJSON(settings);
  char* json_text = cJSON_Print(json_settings);
  if (json_text != NULL) {                     // if NULL: file left EMPTY
    fprintf(f, "%s", json_text);
```

**Class:** data loss / logic.

**Trigger:** (a) any exit where `cJSON_Print` fails (OOM) or the process is killed between `fopen` and
`fclose` → `.workspace_settings` is empty/corrupt → next start loses all tabs/UI/nav state silently
(`loadWorkspaceSettings` returns false, defaults used). No temp+rename (unlike the file-save path), no
`O_NOFOLLOW`, no directory fsync. (b) Edit an untitled buffer (type something, never save), quit,
relaunch in the same dir: `finalizeWorkspace` persisted its `path_abs` — the literal string `"untitled"`
(io_manager.c:425) — so the next session opens a buffer referencing `./untitled` (DONT_EXIST); a later
Ctrl+S **creates a file named `untitled` in the project directory** out of a scratch buffer the user
never intended to persist.

**Proof:** `STATIC-PROVEN` (both quoted).

**Impact:** silent workspace-state loss on crash/OOM; surprising file creation from scratch buffers.

**Suggested fix:** write settings via mkstemp+rename like `saveFile`; skip `status==NONE` buffers in
`getWorkspaceSettingsForCurrentDir`.

---

## CO-12 — `tabulation.size` from `languages-features.json` is unvalidated → Tab/file-open/clipboard loops hang or OOM

**Location:** `src/config/language_feature.c:164` (parse), consumers:
`src/io-management/io_manager.c:151-153` (loadFile tab expansion), `src/core/editor_input.c:476-479`
(`handleTabInsertion`), `src/utils/clipboard_manager.c:305-308` (paste tab expansion),
`src/core/editor_state.c:41` (`moveScreenToMatchCursor`).

```c
    lang->tabulation.size = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(tab, "size"));
```

**Class:** robustness / DoS (config-trusted value).

**Trigger:** a `languages-features.json` (user-customizable per README:213-219, or repo-shipped assets
— see CO-05) with `"tabulation": {"size": 1000000000}`. Pressing Tab (or opening any file containing a
tab character, or pasting a tab) enters `for (int i = 0; i < tab_size; i++) insertCharInLineC(...)` →
effectively infinite insertion → hang/OOM (no cap anywhere; `MAX_SIZE_FILE_LOGIC` is dead code — unused,
constants.h:39). Negative/zero sizes cause no-op tabs or inverted loops elsewhere.

**Proof:** `STATIC-PROVEN` (parse line has no bounds; consumer loops quoted).

**Impact:** editor freeze/OOM from a plausible-but-broken config file; also corrupts screen metrics via
`moveScreenToMatchCursor`.

**Suggested fix:** clamp at parse: `size = max(1, min(size, 16))` (or 64); reject non-integer/NaN.

---

## CO-13 — `last_clip` truncate race between consecutive copies corrupts clipboard content

**Location:** `src/utils/clipboard_manager.c:125-133` (O_TRUNC open), `:69-108` (detached reader),
`:163-170` (spawn).

**Class:** race / data integrity.

**Trigger:** copy something (Ctrl+C), then copy again **before the first detached grandchild finished
reading** `last_clip` (the mock in the e2e suite deliberately sleeps 60 ms to model slow helpers —
harness.py:137-138). The second `saveToClipBoard` opens the same file `O_TRUNC` while the first
`wl-copy`/`xclip` still has it open for reading → the first child feeds a **truncated/interleaved**
buffer to the real clipboard; both clipboard writes can interleave. The grandchild is fully detached
(no synchronization possible from the parent), so the window is unbounded on a slow system.

**Proof:** `SUSPECT` (timing-dependent; reproduce by adding `sleep` to the mock wl-copy and issuing two
rapid Ctrl+C copies, then checking the mock's captured content).

**Impact:** wrong clipboard content delivered to other applications (integrity, not confidentiality).

**Suggested fix:** use a unique temp file per copy (`last_clip.<pid>.<seq>`) and unlink after the child
exits, or serialize copies through a single long-lived helper.

---

## CO-14 — `test_file.c` / `test_line.c` include the pre-rename `io_management/` path → Makefile targets broken; 598 lines of dead test code

**Location:** `src/test_file.c:15-16`, `src/test_line.c:12` (`#include "io_management/..."`),
`Makefile:220-224` (targets), `src/lsp_test.c` (orphaned).

**Class:** build breakage / test gap.

**Trigger:** `make test_file` or `make test_line` → clang fatal error: `io_management/io_manager.h: No
such file` (directory renamed to `io-management/`; verified no such path exists). These were the only
in-tree C unit harnesses (378 + 220 LOC); they are not part of `make test` (which runs only the Python
e2e suite), so nothing detects their rot. `lsp_test.c` (121 LOC) has current includes but is wired to
no default target either.

**Proof:** `STATIC-PROVEN` (includes quoted; target paths verified absent — arch-pass lead confirmed).

**Impact:** false sense of test coverage; broken documented-ish targets (`clean` at Makefile:236 even
lists their binaries).

**Suggested fix:** either repair the includes (and wire them into `make test` behind a flag) or delete
the files and their Makefile targets.

---

## CO-15 — Release workflow: assets zip is x86_64-only; an arm64-only release breaks `install.sh` for everyone; `fail_on_unmatched_files: false` hides it

**Location:** `.github/workflows/release.yml:92-94` (zip only on x86_64), `:100-106`
(`fail_on_unmatched_files: false`), `:8-26` (two matrix jobs publishing to the same tag),
`install.sh:56-62` (hard dependency on `alwide-assets.zip`).

**Class:** CI/release correctness.

**Trigger:** tag a release where the **x86_64 job fails** (e.g. AppImage/linuxdeploy step) but the
**arm64 job succeeds**: the release is created by arm64 with tarball/AppImage/deb/rpm but **no
`alwide-assets.zip`** (its `files:` entry matches nothing and `fail_on_unmatched_files:false` swallows
the miss). `install.sh` then fails for *all* users (`ASSETS_URL` empty → "Could not find release
assets", install.sh:59-62) even though x86_64 users could have used the editor. Conversely, when both
jobs race to create the same tag, the first creator wins and the second uploads into it — assets end up
present only if the x86_64 job completed. Additionally, `install.sh` performs **no checksum/signature
verification** of the downloaded binary.

**Proof:** `STATIC-PROVEN` (workflow + script quoted).

**Impact:** broken installer for a whole release; supply-chain trust rests entirely on TLS+GitHub.

**Suggested fix:** publish the assets zip from the arm64 job too (or once, from a dedicated job that
must succeed); set `fail_on_unmatched_files: true` where appropriate; ship SHA256SUMS and verify in
install.sh.

---

## CO-16 — flake.nix: `make release` inside the nix sandbox runs 21 `cargo build`s with no network → `nix build` fails; no tests; hardcoded version

**Location:** `flake.nix:39-46` (buildPhase/installPhase), `:21` (`cargoSetupHook` listed but unused),
`Makefile:210-211` (`%.rlib: cargo build --release` per grammar).

**Class:** build breakage (platform-specific).

**Trigger:** `nix build` / `nix develop` + build: the derivation is a plain `stdenv.mkDerivation` whose
buildPhase shells out to `make release`, which compiles **21 Rust grammar submodules via cargo**. The
default nix sandbox **blocks network access**, and no `fetchCargoVendor`/`cargoDeps`/`cargoBuildHook`
is used (`pkgs.rustPlatform.cargoSetupHook` sits in `nativeBuildInputs` inertly) → the first
`cargo build --release` fails fetching crates from crates.io. (The nixpkgs `26.05` ref itself is valid —
verified it exists as a tag.) Also: `version = "0.1.0"` is hardcoded (stale); there is no `checkPhase`
running the e2e suite; `src = ../.` depends on submodules being populated in the working tree.

**Proof:** `SUSPECT` (mechanism certain; confirm by running `nix build` — expect a cargo network error
inside the sandbox). README itself says Nix is "*Not fully tested*".

**Impact:** the advertised Nix install path does not work out of the box.

**Suggested fix:** use `rustPlatform.buildRustPackage`-style dependency fetching (or `fetchzip` the
cargo vendor tree), derive `version` from the tag, and add a `checkPhase` running `make test`.

---

## CO-17 — `isDir()` reads uninitialized `stat` buffer on failure; explorer/workspace root taken from spoofable `$PWD` instead of `getcwd`

**Location:** `src/utils/tools.c:192-196` (`isDir`), `src/core/editor_init.c:60-67`
(`setupFileExplorer`), `src/io-management/workspace_settings.c:336` (`getenv("PWD")`).

```c
bool isDir(char* path) {
  struct stat file_info;
  stat(path, &file_info);                 // return ignored; file_info uninitialized on failure
  return S_ISDIR(file_info.st_mode);
}
```

**Class:** UB / robustness / logic.

**Trigger:** `isDir(NULL)` — reachable when `al` is launched with no file args and `PWD` is unset
(workspace_settings.c:336) — or on any stat failure (EACCES/ELOOP): `file_info.st_mode` is stack
garbage and `S_ISDIR` on it is UB; a garbage-true result sends `setupWorkspace` down the workspace path
with `dir_path=NULL`/wrong path (`loadWorkspaceSettings` then bails via realpath, and
`setupFileExplorer`'s `initFolder` snprintf's the NULL/garbage path — glibc prints "(null)", so no
crash, but the explorer silently shows nothing). Independently, `setupFileExplorer` prefers
`getenv("PWD")` over `getcwd`: a stale or spoofed `PWD` (e.g. `env PWD=/tmp al`, or a chdir'd script)
makes the file explorer display a directory other than the process's actual cwd — inconsistent with
workspace hashing (which uses realpath) and with relative CLI paths.

**Proof:** `STATIC-PROVEN` (code quoted; NULL reachability quoted). Crash impact none on glibc
(`SUSPECT` for other libcs' `snprintf("%s", NULL)`).

**Impact:** workspace/explorer misdirection; UB that happens to be benign on glibc.

**Suggested fix:** `isDir`: initialize `file_info = {0}` and check `stat`'s return; use `getcwd` (with
`$PWD` only as fallback after validating it matches).

---

## CO-18 — Navigation history records keys consumed by popups → back-stack pollution

**Location:** `src/core/editor_input.c:47-75` (`handleNavigationHistoryEvent` called unconditionally
after the dispatch pipeline), `src/core/features/navigation_history.c:214-338` (`is_edit_key`/typing
sessions).

**Class:** logic / UX.

**Trigger:** open the search popup (Ctrl+F) or a rename text box and type there: every character is
consumed by the popup (`handlePopupInput` → true), but `dispatchInput` still calls
`handleNavigationHistoryEvent(ctx, &prev_loc, key)` (editor_input.c:73-75). `is_edit_key('a')` is true
→ a typing session starts and `typing_start_location` (the **file cursor's** current position) is pushed
onto the back stack (navigation_history.c:255-281). The user never moved the cursor; later Ctrl+U
(navigateBack) pops these phantom entries, producing no-op/jarring jumps, and the back stack fills with
positions generated by popup typing. Same for any popup-consumed control key not in the exclusion list
(:219-221 excludes only Ctrl+U/Ctrl+P).

**Proof:** `STATIC-PROVEN` (call site unconditional; typing-session push quoted).

**Impact:** degraded back/forward navigation after any popup use.

**Suggested fix:** skip `handleNavigationHistoryEvent` when `handlePopupInput` consumed the key
(propagate which pipeline stage handled it), or require the cursor to have actually moved.

---

## CO-19 — Clipboard paste reader: signed-char `EOF` check truncates on 0xFF bytes; no size cap; signed `iscntrl`

**Location:** `src/utils/clipboard_manager.c:259` (`char c;`), `:287-291` (`c == EOF` break),
`:294` (`iscntrl(c)`), `:312-315` (insert without bound).

**Class:** robustness / input integrity (distinct from DM-06, which covers invalid-UTF-8 injection).

**Trigger:** paste any clipboard content containing byte `0xFF` (binary blobs, some encodings):
`char c` is signed → `0xFF` reads as `-1` → `c == EOF` → **the paste silently stops mid-stream**.
There is also no size limit on `loadFromClipBoard` (unlike the 4 MB bracketed-paste cap): pasting a
multi-hundred-MB file via `wl-paste` allocates it straight into the unrolled buffer (Char_U8 = 4 B/char
+ node overhead) → OOM. `iscntrl(c)` with a negative non-EOF `char` is UB (glibc tolerates; cf. DM-15).

**Proof:** `STATIC-PROVEN` (code quoted; 0xFF→EOF truncation follows from the signed `char`).

**Impact:** silently truncated pastes; OOM on huge clipboards.

**Suggested fix:** use `unsigned char` for the read byte and compare against 255/-1 only from `read()`'s
return value; enforce a paste size cap consistent with `MAX_SIZE_FILE_LOGIC`.

---

## CO-20 — Debug builds log every keystroke and LSP packet to `alwide.log` (sensitive content, unbounded within a session)

**Location:** `src/main.c:82` (`logInput(key)` unconditional), `src/terminal/key_management.c:283-338`
(per-key dump), `src/environnement/setup.c:15-25` (stderr → `$XDG_STATE_HOME/alwide/alwide.log`,
0600, O_TRUNC), `src/utils/logger.c:42-49`.

**Class:** security (sensitive data at rest) / robustness (unbounded growth).

**Trigger:** any debug build (the default `make`): every key — including passwords, tokens, and secret
content typed into the editor — is written to `~/.local/state/alwide/alwide.log` (or
`$XDG_STATE_HOME/...`), together with full LSP packet dumps (editor_lsp/LSP debug `fprintf(stderr)`).
The file is 0600 and truncated per run (limits exposure), but a session is unbounded in length: a long
debug session grows the log without limit (no rotation/size cap), and anything that collects crash logs
receives the full keystroke record. Release builds redirect stderr to `/dev/null` (setup.c:36-42), so
this is debug-only — but debug is the documented default (README:172-186).

**Proof:** `STATIC-PROVEN` (call chain quoted).

**Impact:** secrets at rest on disk in the default configuration; unbounded log growth.

**Suggested fix:** gate `logInput`/packet dumps behind an explicit `--verbose`/env flag; cap log size.

---

## Minor observations (not numbered findings)

- **Dead duplicate keymap entry:** `case K_SPECIAL(K_MOD_CTRL,'q'): return EVENT_QUIT;`
  (editor_input.c:701-702) is unreachable — `runInternalLogic` (:224) handles Ctrl+Q first. Harmless,
  but a trap for future editors.
- **`MAX_SIZE_FILE_LOGIC` (constants.h:39) is dead** — `loadFile` uses its own 256 MB cap
  (io_manager.c:17,112); the two constants disagree by 64×.
- **No warning flags:** CFLAGS contains no `-Wall/-Wextra` (Makefile:59) — several findings in this and
  prior reports (uninitialized reads, fallthrough at editor_input.c:744-746 without a
  `/* fallthrough */` comment) would have been caught.
- **viewport_history.c hardcodes `$HOME/.config`** (`FILE_HISTORY_PATH`, viewport_history.h:13) ignoring
  `XDG_CONFIG_HOME` — inconsistent with the rest of the XDG migration (075321d).
- **No directory fsync** after `rename` in `saveFile` (io_manager.c:352) — power-loss durability gap.
- **No overwrite mode** exists anywhere in the input pipeline (task asked to check) — insert-only by
  design; not a bug, but `H_KEY_DELETE` is aliased to backspace (key_management.h:103), so "delete
  forward" at end-of-line is a no-op.
- **`setupProgramEnvironnemnt` misspelling / `WISHWIM` header guards** — legacy naming (already noted
  in arch doc §9).
- **`editor_render.c:27-28` integrity asserts** are the only runtime guard for the byte caches; in
  release (`-DNDEBUG`) buffer-cache drift (DM-10 class) becomes silent corruption — worth remembering
  when triaging "impossible" render bugs in the field.

---

## Summary table

| ID | Severity | Class | One-line description | Proof |
|----|----------|-------|----------------------|-------|
| CO-01 | MEDIUM | Memory safety | Nav-history restore copies unbounded `nav_back/forward` JSON arrays into fixed `items[100]` on main's stack → stack overflow (+ NULL-deref on malloc failure) | STATIC-PROVEN (exploit SUSPECT) |
| CO-02 | MEDIUM | Data loss / logic | `--dump-state` greedily consumes the next arg → `al --dump-state notes.c` overwrites notes.c with JSON (O_TRUNC); no `--help`; unknown flags become filenames; dup file args open duplicate buffers | STATIC-PROVEN |
| CO-03 | MEDIUM | Crash | `assert(io_file->status == EXIST)` after a failed save aborts debug (default) builds; release persists undo state for unsaved files | STATIC-PROVEN |
| CO-04 | MEDIUM | Hang / crash | Clipboard paste busy-spins with no timeout while a stalled xclip/wl-paste child lives → full UI freeze; `exit(-1)` on poll/waitpid errors skips cleanup | STATIC-PROVEN |
| CO-05 | MEDIUM | Security | Debug builds auto-load CWD `./assets` on first run → untrusted repo's `languages-features.json` LSP exe/args get `execvp`'d (repo RCE); `ALWIDE_ASSETS_PATH` ignored after first run (README contradiction) | STATIC-PROVEN |
| CO-06 | LOW-MED | Input loss | Packed key stored into raw-byte `peek_c` slot (editor_input.c:382) → keystroke after a mouse drag is mis-decoded and silently dropped | STATIC-PROVEN |
| CO-07 | LOW-MED | Input integrity | Bracketed paste aborts on 100 ms idle → residual paste bytes executed as commands (pastejacking mitigation incomplete); >4 MB pastes silently truncated | STATIC-PROVEN (fragmentation SUSPECT) |
| CO-08 | LOW-MED | Build | `make install` on a fresh tree ships debug+ASAN binary; `MAKECMDGOALS` exact-match misses `release <goal>`; any non-install goal silently downgrades+rebuilds; TRACK_FILE records empty DATADIR (PREFIX changes never rebuild) | STATIC-PROVEN |
| CO-09 | LOW-MED | Test gap | E2E sanitizer assertions are dead (debug stderr → log file, never scanned); no LSP/CLI-error/workspace/nav/resize/mouse/popup coverage; CI never tests release | STATIC-PROVEN |
| CO-10 | LOW-MED | Security | `saveFile` read-only-dir fallback `open(O_TRUNC)` lacks `O_NOFOLLOW` → symlink-following truncation of victim files; EXIST saves replace symlinks with regular files | STATIC-PROVEN (exploit SUSPECT) |
| CO-11 | LOW | Data loss | Workspace settings saved non-atomically (truncate-then-`cJSON_Print` → empty file on failure); untitled buffers persist as phantom `./untitled` refs → Ctrl+S creates `untitled` in project dir | STATIC-PROVEN |
| CO-12 | LOW | DoS / config | `tabulation.size` unvalidated from `languages-features.json` → Tab/file-open/clipboard tab-expansion loops hang or OOM | STATIC-PROVEN |
| CO-13 | LOW | Race | `last_clip` O_TRUNC on second copy races the still-reading detached clipboard child → corrupted clipboard content | SUSPECT (timing) |
| CO-14 | LOW | Build breakage | `test_file.c`/`test_line.c` include pre-rename `io_management/` → `make test_file`/`test_line` cannot compile; 598 LOC dead harness; `lsp_test.c` orphaned | STATIC-PROVEN |
| CO-15 | LOW | CI / release | Assets zip built only on x86_64; arm64-only release lacks `alwide-assets.zip` → `install.sh` fails for everyone; `fail_on_unmatched_files:false` hides it; no artifact checksums | STATIC-PROVEN |
| CO-16 | LOW | Build (nix) | `nix build` runs 21 sandboxed `cargo build`s with no network/cargoDeps → fails; version hardcoded 0.1.0; no checkPhase (nixpkgs `26.05` ref itself verified valid) | SUSPECT (mechanism certain) |
| CO-17 | LOW | UB / logic | `isDir()` reads uninitialized `stat` buffer on failure (UB; NULL path reachable when PWD unset); explorer root uses spoofable `$PWD` instead of `getcwd` | STATIC-PROVEN |
| CO-18 | LOW | Logic | `handleNavigationHistoryEvent` runs for popup-consumed keys → typing in search/rename popups pollutes the back stack with phantom navigation points | STATIC-PROVEN |
| CO-19 | LOW | Robustness | Clipboard reader: signed `char c == EOF` truncates paste on 0xFF bytes; no size cap (OOM on huge clipboard); signed `iscntrl` UB | STATIC-PROVEN |
| CO-20 | LOW | Security / logging | Debug builds log every keystroke + LSP packets to `alwide.log` (secrets at rest, unbounded per session); `logInput` unconditional in main loop | STATIC-PROVEN |

*20 findings: 5 MEDIUM, 5 LOW-MEDIUM, 10 LOW. No CRITICAL/HIGH: the memory-safety items are gated behind
local config files or specific CLI mistakes, and the security items behind debug-build/first-run or
attacker-with-HOME-access preconditions. C-00 fully characterized (CO-02); C-01/TM-02 skipped per
instructions; arch-pass test-harness lead confirmed (CO-14).*
