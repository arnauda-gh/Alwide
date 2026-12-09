# LSP-03 — fixlog

> **Note:** the fix agent's session was interrupted by a server restart AFTER it created the
> commit but BEFORE writing this fixlog. The orchestrator reconstructed this record and
> verified the commit independently (2026-12-09).

- **Commit:** `b7a9503` — "fix(lsp): never apply text edits through the wrong file's context (LSP-03)" (on top of `9ca6ab8`, exactly one commit).
- **Change:** `src/advanced/lsp/lsp_response_dispatcher.c` (+15 lines): in the
  `textDocument/formatting` / `onTypeFormatting` branch, refuse the response when the
  request's target file index != the active file index
  (`*data->files_state.current_file_index`) — LOG_DEBUG drop marker, return before
  `receiveFormattingData`. Design = the catalog's minimal **refuse** option (no
  ModuleContext rebuild). Composes with LSP-01's orphan-drop and LSP-10's skip-chokepoint.
  `editor_lsp.c` / `lsp_formatting.c` intentionally untouched (the refuse makes the
  mis-bound payload unreachable on this path).
- **Verification (orchestrator, 2026-12-09):**
  - Scope: 1 commit; `git diff --stat 9ca6ab8..HEAD` = dispatcher +15, new
    `tests/e2e/test_lsp_wrong_file_format.py` (+449). Commit message format OK.
  - Repro proof (post-fix `transcripts/lsp03_results.json`): `b_py_content: "BBB_LINE\n"`
    — **EVIL_FORMAT_MARKER absent**; a.py untouched (response dropped while b.py active);
    disk contents intact. BASE evidence (catalog ⚡): `b_py_content: "EVIL_FORMAT_MARKER\n"`.
  - Discrimination: new e2e test vs pre-fix binary (dispatcher rebuilt from `9ca6ab8`) →
    **FAILED (1 failure, 13.5 s)**; fix restored → full suite **21/21 OK**.
  - Tree after verification: only transcript noise (`lsp03_*` rewritten by the repro rerun,
    uncommitted — never staged) + untracked `analysis/fixlog/`.
- **Caveats / follow-ups for siblings:** completion anchoring and goto-choice popups share
  the same root cause (payload/cursor bound to the ACTIVE file) — not addressed here
  (scope discipline). LSP-04: keep this refuse guard intact; staleness drops compose with it.
- **Rev. 4:** N/A (no asserts involved).