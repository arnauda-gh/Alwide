# REVIEW — workspace settings location move

Status: DONE · commit `ae29e83` (branch `dev`, on top of `16103ed`) · user directive 2026-12-10.

## What changed

Workspace settings (per-project tab/UI/nav state) moved from
`$HOME/.config/alwide/.workspace_settings/<hash>` to the alwide state dir,
alongside `state_control`:

- New path: `getAlwideStateDir(dir, sizeof(dir), "workspace_settings")` →
  `$XDG_STATE_HOME/alwide/workspace_settings/<FNV-1a-64-hash-of-realpath(project)>`
  (fallback `$HOME/.local/state/alwide/workspace_settings/`, same as `state_control`).
- Per-project keying preserved: same `hashFileName(realpath(dir))` filename scheme,
  same JSON schema, same settings semantics. Only the directory moved.

Files touched:

- `src/io-management/workspace_settings.h` — `FOLDER_DIR_SETTINGS_NAME` value renamed
  `".workspace_settings"` → `"workspace_settings"` (no leading dot, per directive). It is
  now used solely as the `getAlwideStateDir` subdir argument. Audit: the macro had exactly
  one consumer file (`workspace_settings.c`, 3 sites); the stray debug files
  (`src/test_file.c`, `src/test_line.c`, `src/lsp_test.c`) include the header but never
  reference the macro, and are not part of the default build (`executable=al`), so the
  build stays green.
- `src/io-management/workspace_settings.c`:
  - `touchDirSettingsFolder()` — repointed to `getAlwideStateDir(..., "workspace_settings")`.
    Privacy is preserved: `getAlwideStateDir` → `resolvePrivateSubdir` → `ensurePrivateDir`
    does `mkdir_p(0700)` + owner check + `chmod 0700`, so the new folder is created 0700
    (verified in-test via `stat`). No `tools.c` change was needed.
  - `saveWorkspaceSettings()` — writes only to the new location; dropped the `HOME`-required
    early return (the state-dir resolver has its own fallback chain, same as state_control).
  - `loadWorkspaceSettings()` — reads the new location first; see migration below.
  - Added file-local `LEGACY_FOLDER_DIR_SETTINGS_NAME ".workspace_settings"` for the
    read-only fallback (kept out of the header; nothing else should reference it).

## Migration / fallback design (documented decision)

Minimal one-way carry-forward, no deletion of user data:

- WRITE: new location only. The legacy folder is never written and never deleted.
- READ: if the new location has no entry for the project, fall back to the legacy
  `$HOME/.config/alwide/.workspace_settings/<hash>` once. The next quit-save writes the
  new location, so the legacy file becomes orphaned (harmless; user can delete it).
- A corrupt/unparseable file at the NEW location does NOT trigger the fallback (returns
  false as before) — a broken new entry must not resurrect stale legacy state.
- Legacy fallback only applies when `HOME` is set (the legacy path was HOME-based).

Homeless edge: with neither `XDG_STATE_HOME` nor `HOME`, `getAlwideStateDir` falls back to
`/tmp/alwide-<uid>/workspace_settings/` — settings are then ephemeral (cleared with /tmp).
This matches `state_control`'s existing behavior; no special handling added (per directive).

## Verification tails

- Build: `make` clean, zero `warning:`/`error:` diagnostics (debug build, ASAN on).
- `make test`: **19/19 OK** — baseline dev was 15/15 before the change; the 4 new tests are
  `tests/e2e/test_workspace_settings_location.py`:
  1. `test_fresh_session_writes_settings_to_state_dir` — quit writes exactly one entry under
     `$XDG_STATE_HOME/alwide/workspace_settings/`, named by the FNV-1a hash of the realpath'd
     project dir, dir mode 0700, legacy `$HOME/.config/alwide/.workspace_settings` NOT created.
  2. `test_session_restored_from_state_dir_and_rewritten_on_quit` — planted new-location entry
     → relaunch restores both tabs (dump-state `file_count == 2`, correct paths) → quit rewrites
     the entry with the same files; legacy still absent.
  3. `test_legacy_settings_fallback_then_rewritten_to_state_dir` — plant ONLY the legacy entry →
     relaunch restores the tabs from the legacy file → after quit-save the new location holds the
     entry and the legacy file still exists (never deleted).
  4. `test_home_local_state_used_when_xdg_state_home_unset` — HOME-based variant: settings land in
     `$HOME/.local/state/alwide/workspace_settings/` (0700), nothing under `XDG_STATE_HOME`.
- Behavioral proof: all four tests drive the real `al` binary under PTY (harness `AlwideSession`,
  redirected HOME/XDG_STATE_HOME/XDG_RUNTIME_DIR, `timeout`-bounded, sanitizer markers checked).
- ASAN: binary is built `-fsanitize=address`; harness asserts non-zero exit codes and scans output
  for `AddressSanitizer`/`LeakSanitizer` markers. Additionally re-ran the new tests with
  `ASAN_OPTIONS="detect_leaks=1:halt_on_error=1"` → 4/4 OK (LSAN-verified clean exits).
- BASE discrimination: **none** — this is a user-directed relocation (new feature), not a bug fix;
  noted per directive.

## Notes for the batch-F CO-11 agent

- The non-atomic write half of CO-11 (mkstemp+rename, `O_NOFOLLOW`, fsync) now targets the NEW
  path: `saveWorkspaceSettings()` in `src/io-management/workspace_settings.c` opens
  `<getAlwideStateDir(..., "workspace_settings")>/<hash>` with plain `fopen("w")` — same
  truncation/corruption window as before, just at the new location. The state dir itself is
  already 0700 and owner-checked (`ensurePrivateDir`), so the attack surface is unchanged
  relative to the old `~/.config` location.
- The load path (`loadWorkspaceSettings`) still does `fopen("r")` + `fstat` size cap (16 MiB) +
  `cJSON_Parse` — untouched by this change.
- The legacy fallback reads `$HOME/.config/alwide/.workspace_settings/<hash>` with plain
  `fopen("r")` (no `O_NOFOLLOW`); if CO-11 wants hardening there too, it is a read-only
  migration path — low priority, and it must keep working after any future cleanup of legacy data.
- Untitled-buffer persistence note: `analysis/fixlog/CO-11b-untitled-persistence.md` describes the
  phantom-`./untitled` issue on a fix branch; on `dev` the fresh-session test observes the
  `"untitled"` sentinel being persisted as-is (pre-existing behavior, out of scope here).
