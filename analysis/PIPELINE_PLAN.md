# Fix Pipeline Plan — batch branches with incremental commits (v3 — batch model)

> Design for turning `analysis/02_bugs.md` (94 defects) into independently reviewable
> git branches via a pipeline of **sequential** subagents.
> **v3 change (user, 2026-12-08):** the review unit is a **batch branch**, not a
> per-bug branch. Colliding fixes (e.g. the LSP stack) share one incremental branch;
> each bug is normally one commit on that branch, and agents build on their siblings'
> commits. Six batch groups are defined from the catalog's file-overlap data (§4).
> **Status: RUNNING — Batch A (`fix/lsp-stack`, 19 bugs) launched 2026-12-08 (user go-ahead;
> CO-03 excluded — Rev. 4 INTENDED). Live state: `analysis/fixlog/FIXLOG.md`.** Companion to `STATUS.md`.

## 0. Goal & invariants

- **One branch per batch group**; bugs within a batch get **incremental commits on that
  same branch** (default: 1 commit per bug; a shared commit only when the fix is
  literally the same code change). All batch branches are cut from the **same BASE
  commit** → each batch is reviewable in isolation (`git diff BASE..fix/<batch>`),
  and each commit stays traceable to its bug ID.
- **Sequential subagents, never parallel** (hard user rule). Orchestrator = main session.
- The pipeline **never merges, never pushes**, never touches `lib/` (pre-existing dirty
  entries `lib/tree-sitter-cpp` / `lib/tree-sitter-latex` are ignored, never staged),
  never touches **DM-02** (intended feature).
- **Rev. 4 ruling (user, 2026-12-08):** debug-build asserts are **intentional fail-fast** —
  never re-file them as bugs (CO-03 excluded from all batches). Where a real defect coexists
  with an assert (LSP-01, LSP-12), the fix scope is release-path safety / parsing correctness;
  agents must never frame a commit as "remove the assert".
- Tracker-driven and **resumable across compaction** (same pattern as the report campaign).

## 1. Why batches (the collision problem)

Per-bug branches from a common base break down where fixes touch the same code:
e.g. **LSP-02 and LSP-05 both rewrite `lsp_client.c:308-444` (`LSP_readPacket`)**;
**LSP-01/03/04 share the dispatcher + formatting path**. Separate branches would each
re-derive the same modification and conflict at merge. Batching puts colliding fixes on
**one branch, sequentially** — each agent sees and builds on the previous fixes, so
intra-batch conflicts are impossible by construction.

Cross-batch overlaps remain possible (different batches still touch shared files).
These are **not eliminated, only mapped**: §4.3 lists the collision zones and the
recommended merge order. Merging stays a human decision; the pipeline only produces branches.

## 2. Workspace — main tree (user decision)

The pipeline runs **directly in `/home/arno/dev/test/Alwide`**. Safety discipline:

- **Phase 0.0 — docs commit:** verify `analysis/` has no junk/large binaries, then
  `git add analysis && git commit` ("docs: deep-analysis report campaign + repro assets")
  → **BASE = new dev SHA** (recorded in `FIXLOG.md`). Only `analysis/` is staged.
- **Per BATCH** (orchestrator, at batch start):
  ```
  git reset --hard BASE && git clean -fd -e analysis/fixlog
  git checkout -B fix/<batch-slug> BASE
  ```
  - `git clean -fd` never touches ignored `build/` / `target/` → incremental builds persist.
  - `-e analysis/fixlog` protects untracked fixlog reports.
- **Per bug WITHIN a batch: NO reset.** The branch simply advances. Before each agent,
  the orchestrator verifies `HEAD == recorded tip` (a crashed/dirty agent is reset to the
  **recorded batch tip**, never to BASE — that would destroy sibling fixes).
- **Between batches and at pipeline end/interruption:** `git checkout dev`.

## 3. Repro wiring (verified against actual harness)

- In the main tree, repro scripts' hardcoded `REPO=/home/arno/dev/test/Alwide` and the
  harness default binary (`<repo>/al`) are correct as-is. (`ALWIDE_BIN` override exists.)
- Repro runs rewrite `analysis/repro/transcripts/` (tracked after phase 0.0) — expected
  noise, never staged.
- Within a batch, a bug's repro runs against the **cumulative** branch state (earlier
  sibling fixes already applied) — it must still pass; that's a feature, not a problem.
- Regression tests promoted into `tests/e2e/test_*.py` are part of each bug's commit.

## 4. Batch groups (from the catalog's Location/overlap data)

### 4.1 The six batches

| Batch | Branch | Members (non-LOW) | Why they must share a branch |
|-------|--------|-------------------|------------------------------|
| **B** | `fix/save-flow` | **DM-01 (CRIT)**, **TM-02 (CRIT)**, TM-05 | User save/close/quit decisions concentrated in `editor_input.c:691-729` (Ctrl+W :703, Ctrl+S :708), `file_management.c` save fns, `quit_popup.c`. The two CRITICALs live here. *(CO-03 removed — Rev. 4 INTENDED: debug asserts are intentional fail-fast.)* |
| **A** | `fix/lsp-stack` | LSP-01..04 (HIGH), LSP-05..12 (MED) + LSP LOW | The user's example: 9/12 live in `lsp_client.c`; **LSP-02 & LSP-05 rewrite the same function `:308-444`**; LSP-01/03/04 share `lsp_response_dispatcher.c` + `lsp_formatting.c` + `editor_lsp.c`. |
| **C** | `fix/buffer-dm` | DM-03 (HIGH), DM-04..07, DM-10 (MED) + DM LOW | `file_structure.c` (DM-04/05/10), `state_control.c` (DM-03/05), `file_management.c:815-829` (DM-03), utf8 pair (DM-06/07). |
| **D** | `fix/tree-sitter` | TS-01, TS-02 (HIGH), TS-03, TS-05..09, TS-21 (MED) + TS LOW | `tree_sitter_highlighter.c` (TS-01/02/03), `tree_manager.c` (TS-01/02/05/06), `tree_query.c` (TS-06/21), `theme.c`+`highlight.c` (TS-03/07/08/09). Parser/query foundations first, theme cluster last. |
| **E** | `fix/terminal-ui` | TM-01 (HIGH), TM-03, TM-04, TM-06..09, TM-11 (MED) + TM LOW | `graphics_tools.c` (TM-01/09 — catalog notes TM-09 feeds TM-01), `click_handler.c` (TM-06/07), `edw.c` (TM-07/11), popups (TM-04). |
| **F** | `fix/core-cli` | CO-05 (HIGH), CO-01, CO-02, CO-04, CO-07 (MED) + CO LOW | `editor_input.c` paste region (CO-04 trigger, CO-07), `clipboard_manager.c` (CO-04), `config.c` (CO-05), `editor_init.c`/`editor_destroy.c` (CO-02). |

Counts: B=3 (2 CRIT) · A=12 · C=6 · D=9 · E=8 · F=5 → **43 non-LOW** (2+9+32 ✓, after
Rev. 4 CO-03→INTENDED);
the 50 LOW items join their module's batch. CO-20 (design-choice hardening) and the
DORMANT/TOOLING items are scoped only if the user includes them (W4-style, later).

### 4.2 Intra-batch order (sequential commits on the branch)

- **B:** DM-01 → TM-02 → CO-03 → TM-05 (closeFile → Ctrl+S quit → save-fail assert → quit popup).
- **A:** LSP-05 → LSP-02 → LSP-01 (readPacket foundation, same function, in parse order)
  → LSP-10 → LSP-11 (buffer hardening) → LSP-03 → LSP-04 → LSP-12 (routing/staleness
  consumers) → LSP-06 → LSP-07 → LSP-08 → LSP-09 (lifecycle, confinement).
- **C:** DM-04 → DM-10 → DM-05 (file_structure cluster) → DM-03 → DM-06 → DM-07 (encoding).
- **D:** TS-06 → TS-02 → TS-01 → TS-05 → TS-21 (parser/query) → TS-03 → TS-07 → TS-08 → TS-09 (theme).
- **E:** TM-09 → TM-01 (graphics_tools pair) → TM-11 → TM-07 → TM-06 → TM-04 → TM-08 → TM-03.
- **F:** CO-02 → CO-05 → CO-01 → CO-04 → CO-07.

### 4.3 Cross-batch collision map (merge-time flags, not pipeline blockers)

| Zone | Batches | Note |
|------|---------|------|
| `editor_input.c:691-729` | **B** (DM-01/TM-02) vs **A** (LSP-04) | Highest-risk zone: Ctrl+S handler. Merge A and B adjacently; expect a small conflict, resolve at merge. |
| `editor_input.c` other regions | C (DM-07 :307-458), F (CO-07 :95-221, CO-04 trigger :691), E (TM-07 :263-271) | Different regions, low conflict probability. |
| `file_management.c:815-829` | **C** (DM-03 fix) vs **F** (CO-04 trigger) | Popup Ctrl+V site — merge C and F adjacently. |
| `state_control.c` | C (DM-03/05) vs D (TS-05 :606-681) | Different regions. |
| `main.c` | B (TM-02 exit :102) vs E (TM-03 drop :87-93) vs F (CO-01 call :62) | Minor. |
| `lsp_client.c:53/:145` | F (CO-05 evidence only; fix lives in `config.c`) | Note only. |

**Recommended merge order** (re-validated against real diffs at merge time):
B → A → C → D → F → E.

### 4.4 Scope selection (user decision D5)

Scope can now be picked **per batch** ("run batch B", "A+B") or as a **custom ID list**.
Out-of-scope members are simply skipped; a batch with fewer members still gets one branch.
Order of batches = user's pick, else severity-driven recommendation: **B first** (both
CRITICALs, only 4 bugs — proves the pipeline cheaply), then A, D, C, E, F.

## 5. Per-bug cycle (orchestrator loop)

1. **Batch start only:** reset to BASE + `checkout -B fix/<batch-slug> BASE` (§2).
   Record the batch tip in `FIXLOG.md`.
2. Per bug: verify `HEAD == recorded tip`; launch **one** subagent (foreground) with the
   contract prompt (§7). **No reset within a batch.**
3. Subagent: fix (building on siblings' commits) → `make` → gate (§6) → regression test →
   exactly one commit on the batch branch → fixlog.
4. Orchestrator verifies: new commit exists (`HEAD~1..HEAD` = exactly this bug's scope);
   `git diff --stat HEAD~1..HEAD` matches expected files; re-run the repro for CRIT/HIGH;
   update `FIXLOG.md` (status, commit SHA, new tip).
5. BLOCKED/FAILED → record reason, branch keeps prior commits, retry on the same branch
   (max 2, then BLOCKED). Move on — **no cascade**.
6. **Batch end:** `analysis/fixlog/SUMMARY-<batch>.md` (per-bug table + gate results +
   cumulative diff stat); optionally commit fixlogs onto dev as a docs commit.
   Then next batch (§2 reset).

## 6. Verification gate (per commit)

- `make` (debug + ASAN default) compiles clean.
- Bug's repro flips **fail → pass** against the cumulative branch state (13 ⚡-proven bugs
  have runnable repros; 📖 items follow catalog evidence + new regression test).
- `make test` stays green (≥ 15/15) **plus a new regression test** where feasible
  (`tests/e2e/test_*.py` for PTY-shaped bugs, C harness otherwise), failing on BASE /
  passing on the fix.
- Memory-class bugs: repro ASAN-clean.
- Scope check: `git diff HEAD~1..HEAD` touches only this bug's files + its test.

## 7. Subagent contract (prompt template)

```
ROLE: fix exactly ONE cataloged bug in Alwide (C TUI IDE). You are one step of a
sequential pipeline; sibling bugs on this branch were fixed by earlier agents.
Never fix anything else, and never revert or rewrite their commits.

WORKSPACE (main repo tree; batch branch ALREADY checked out at its tip for you):
  /home/arno/dev/test/Alwide        (branch: fix/<batch> · base: BASE = <sha> · tip: <sha>)
BUG: <ID> — <title>    [severity · proof class]
CATALOG ENTRY (analysis/02_bugs.md §3, pasted in full):
  <Location / What & why / Trigger / Evidence / Impact / Fix>
REPRO ASSET: <absolute path or "none">
EXPECTED FILES: <file list from catalog Location>

WORKING STYLE (user directive 2026-12-09 — follow strictly):
- BATCH your reads: load the whole target file(s) + headers + sibling fixlogs in ONE
  tool round, not one snippet at a time. Know what you have already read; never re-read.
- Straight to the point: minimal deliberation, no redundant reasoning, no restating
  established facts. Trust your own knowledge and the context already loaded; re-check
  only when genuinely necessary. The sibling context above is authoritative — act on it.
- Decisive within the given scope; escalate (BLOCKED) only when the scope truly forbids
  a fix. Speed matters — the orchestrator is waiting.

HARD RULES:
1. Commit on the already-checked-out batch branch (on top of HEAD). Never switch or
   create branches, never reset/rebase (HEAD carries sibling fixes), never push,
   never run git submodule update, never touch lib/ (dirty lib/tree-sitter-* entries
   are pre-existing — ignore, never stage).
2. Fix ONLY this bug. If your fix overlaps a sibling's change, build on it — do not
   undo it. No drive-by refactors. Stage ONLY your changed source files + your new
   test, explicitly (never `git add -A`). Never stage anything under analysis/.
3. Build: `make` (debug+ASAN default). Must compile clean.
4. Gate before committing:
   - repro (if any) must PASS against the current cumulative state (it failed on BASE).
   - `make test` must stay green (currently 15/15).
   - memory-class: repro ASAN-clean.
5. Add a regression test where feasible: promote/adapt the repro into
   tests/e2e/test_*.py, or a C harness for non-PTY bugs. Test must fail on BASE,
   pass on the fix.
6. Exactly ONE commit:
     fix(<module>): <short title> (<ID>)

     Trigger: <one line>
     Evidence: <proof class + key fact>
     Repro: <path or new test path>
     Catalog: analysis/02_bugs.md §3 <ID>
7. Write your report to analysis/fixlog/<ID>.md (untracked — do NOT stage):
   changes + why, verification commands + result tails, test counts, caveats.
8. If the fix is ambiguous, needs a design change, or the gate can't pass: DO NOT
   COMMIT. Write the fixlog with status BLOCKED + reason + suggested approach and
   return BLOCKED. Never guess on data-loss-class bugs.

RETURN (final message): status DONE|BLOCKED|FAILED · commit SHA · files changed ·
gate results (build/test/repro) · fixlog path.
```

## 8. Failure handling & resumption

- `FIXLOG.md`: per bug — `ID | Batch | Status | Commit SHA | Notes`; per batch — branch +
  current tip. Statuses: `PENDING / RUNNING / DONE / FAILED / BLOCKED / SKIPPED`.
- Dirty tree after a crash → `git reset --hard <recorded batch tip> && git clean -fd -e
  analysis/fixlog` (NEVER to BASE mid-batch).
- Resume after compaction/interruption: read `STATUS.md` → RESUME STATE → `FIXLOG.md`;
  continue at the first non-terminal bug. **Always leave the tree on `dev` when idle.**

## 9. Risks & mitigations

| Risk | Mitigation |
|------|------------|
| Intra-batch conflicts | Impossible by construction — sequential commits on one branch |
| Cross-batch conflicts at merge | Collision map (§4.3) + recommended merge order; pipeline never merges |
| Sibling-fix regression mid-batch | Gate runs repro + full `make test` against cumulative state each commit |
| Subagent reverts sibling work | Contract rule 1/2 + orchestrator `diff HEAD~1..HEAD` review |
| Batch branch grows unreviewable | Per-commit traceability (`(<ID>)` in every message) + per-bug fixlogs + batch summary doc |
| User's tree in use during run | Pipeline pauses between bugs; tree returned to `dev` at end/interruption |
| `clean -fd` wiping reports | `-e analysis/fixlog` exclusion |
| Long runway | Batch-at-a-time scope picks; batches are natural stopping points |

## 10. Decisions — SETTLED

| # | Decision | Value |
|---|----------|-------|
| D1 | `analysis/` tracking | ✅ Commit to dev first (phase-0 docs commit = BASE) |
| D2 | Branch naming | `fix/<batch-slug>` (§4.1); commits carry bug IDs |
| D3 | Commit message format | `fix(<module>): <title> (<ID>)` + Trigger/Evidence/Repro/Catalog body |
| D4 | Per-commit gate | §6 (make + repro flip vs cumulative state + make test + regression test; ASAN for memory bugs) |
| D5 | Scope | ✅ **Batch A launched 2026-12-08** (`fix/lsp-stack`, 19 bugs incl. LSP LOW); further batches on user request |
| D6 | Push to origin | ✅ No — local branches only |
| D7 | Review unit | ✅ **Batch branch with incremental commits** (v3, user 2026-12-08) |

## 11. Runway

Per bug: roughly 15–45 min of subagent time; builds incremental in place. Batch sizes:
B=4 · A=12 · C=6 · D=9 · E=8 · F=5 (+ LOW items when included). Recommended start:
**batch B** — both CRITICALs in 4 commits, cheapest proof of the whole pipeline.
Nothing is merged or pushed without the user.