# PIPELINE-METHOD.md — LLM pipeline methodology (v2)

> **Status: living.** Governance for analysis/fix passes on Alwide with an LLM.
> v2 systematizes the CEF pass (December 2026), the first one: catalog ->
> batches A-F -> ruling reverts -> test speedups -> CI. This document absorbs
> the essence of `context.md`, `audit_performance.md` and
> `propositions_optimisation.md` (deleted — see §8 for the perf digest).
> Readers: the orchestrating LLM of the next pass + the user.

---

## 1. Non-negotiable principles

1. **The ID is the contract.** Every defect carries an ID; every fix commit
   cites it (`fix(<area>): <summary> (<ID>)`); every ID receives a final
   verdict (FIXED / INTENDED / DROPPED / REFUTED) recorded in the frozen
   catalog.
2. **Evidence before opinion.** A fix without a discriminator (pre-FAIL ->
   post-PASS) is not finished. A documented refusal of an item is valid;
   never frame a fix as "remove the assert" (CO-03/Rev. 4 ruling: debug
   asserts are intentional fail-fast tripwires).
3. **The user rules.** Intentions (TM-15 gutter-click, TM-03 key-drop,
   DM-02 persistent undo, LSP-09 server trust), scopes, merges. The LLM
   proposes, verifies, commits; the user decides and pushes.
4. **Clean increments.** One commit per item, explicit per-path staging
   (never `git add -A`), per-item gates (§4), never mix rulings in one
   commit.
5. **Repo language: English only** — code comments, docs, commit messages.
   No French anywhere in the repository.

## 2. Roles and orchestration (constraint: local server, single KV-cache)

- **Master = orchestrator only**: dispatch, verify, commit. Exception:
  explicit "do it yourself" from the user.
- **Subagents**: strictly sequential synchronous dispatch (single KV-cache —
  parallelism would kill it). Self-contained prompts: condensed facts
  pre-loaded (files, architecture, rulings), never "go read the repo".
- **Clone** (`clone_subagent`) when several tasks share the same heavy
  context — fork at a clean cut, warm KV-cache prefix.
- Every subagent output is a **candidate**: the master re-verifies
  (build + tests + diff review) before committing.

## 3. Pass phases

| Phase | Product | Lesson from pass 1 |
|---|---|---|
| 0 — Context snapshot | **thin** doc: layout, git state, build, architecture pointers | `context.md` (1,328 lines) went stale: anchor `file:function`, **never** line numbers |
| 1 — Catalog | IDs + evidence (static/dynamic) + severity + product re-review | the product re-review refuted/refused ~10 items — do it **before** fixing |
| 2 — Planning | batches per area + dependencies + scope boundaries (do-not-touch lists) | the boundaries (harness.py, lib/, bench) prevented scope damage |
| 3 — Execution | fix + discriminator + fixlog at commit time | gates §4 per item; user rulings executed as dedicated commits |
| 4 — Verification | debug+release suites, CI, user review before merge | release mode has its traps (§5); CI is the final source of truth |
| 5 — Archiving | verdicts->catalog, fixlogs->`archive/`, SUMMARY, revision freeze | conventions: `archive/README.md` |

## 4. Per-item gates (binding)

- `make` clean, **zero warnings** (debug + ASAN).
- Discriminator: **pre-FAIL -> post-PASS** (without it, the item does not
  exist).
- ASAN-clean on the exercised path.
- **Timeout on every binary/harness command**; PTY discipline: O_NONBLOCK +
  liveness + bounded deadlines.
- Commit: `fix(<area>): <summary> (<ID>)`, body Trigger/Evidence/Repro/Catalog.
- Explicit per-path staging; never `git add -A`; never accidentally stage
  `analysis/` code.
- **Critical-review gate**: documented refusal valid; diff review before
  commit (the master, not the subagent).

## 5. Test policy

- **Parallel runner** (`tests/e2e/run_parallel.py`): isolation contract =
  each session owns its tmpdir/HOME/XDG/PTY/dump-state; 5x-core
  oversubscription; **retry of failed workers** (absorbs contention flakes —
  signature: intermittent under parallel, always green standalone).
- The runner must accept `OK (skipped=N)` (false negatives fixed — CEF pass).
- **Debug/release**: log-assertion tests are **debug-only**
  (`s.debug_log_enabled` + skipTest) — release redirects stderr to
  /dev/null. Release = e2e contract + binary verification (no ASan linked).
- `test-c` (C probes): **debug-only** while probe dm06 carries a side effect
  inside `assert()` (fix ready: TODO-REAL-ENV §C) — then re-enable
  `make test-c MODE=release` in CI.
- **CI** (`.github/workflows/`): build job (22.04/24.04 matrix) +
  release-tests + test-c. Install steps must carry `MODE=release` (CO-08
  guard is per-invocation). Editing a workflow requires the gh token
  **`workflow` scope**. Monitoring: public API readable without auth (public
  repo); logs require auth.

## 6. Code & comment hygiene (v2 rule)

- **Comments <= 2 lines**, except a truly exceptional case (subtle
  algorithm) — and never report plumbing: no "Catalog: ... Rev. N", no
  "user ruling", no fixlog/REVIEW references in code.
- **No bug IDs anywhere in repo code** (comments AND strings): the catalog
  is local-only (`analysis/` untracked, gitignored since `1b34423`+1), so
  IDs in code are dangling references. Comments must self-carry their
  rationale. Applied to `src/` in `1b34423`; `tests/` file names/docstrings
  still carry IDs (pending sweep decision).
- **Renames**: CLion blind spot (`tests/` unresolved) -> manual grep of call
  sites (Makefile, `tests/c/`, `tests/e2e/`) at every symbol rename.
- New module APIs: **module prefix** (`cli_**` for editor_cli).
- **English only** everywhere (see §1.5).

## 7. Documentation architecture

```
analysis/
  README.md              living index
  STATUS.md              campaign status (refreshed at every merge)
  TODO-REAL-ENV.md       open TODOs (incl. items extracted from REVIEWs)
  INPUT_PIPELINE.md      input-layer architecture reference
  PIPELINE-METHOD.md     this document
  archive/               frozen records — conventions: archive/README.md
    bugs-catalog-rev7-final.md   ID registry (frozen)
    <ID>-<slug>.md               fixlogs (ID-first file names, mandatory)
    SUMMARY-*.md                 pass summaries
```

- **No repro/scripts archived**: discriminators live in `tests/` (e2e +
  tests/c); transcripts and repro scripts rot (harness API) — extract the
  essence, delete.
- Ephemeral notes (untracked REVIEW-*.md): **extract pending items into
  TODO-REAL-ENV, then delete**.

## 8. Perf workstream (digest of the deleted docs)

- **Known hotspots** (audit_performance): O(N) absolute index conversions
  (`getIndexForCursor`, `getCursorForIndex`, `tryToReachAbsPosition`);
  file loading character-by-character (`insertCharInLineC` — 518 ms for
  1.5 MB); tree-sitter `byteCursorToCursor` translations.
- **Open proposals** (propositions_optimisation, not implemented):
  `loadFileDirect` (block fread + direct node fill + O(N) metadata rebuild —
  expected ~x100); coordinate-translation cache.
- **Discipline**: `src/perf_bench.c`, `bench_results_*`, benchmarks = out of
  scope of fix passes; perf is its own pass with its own measurements.

## 9. Improvements for the next pass (learnings)

1. Thin context snapshot + `file:function` anchors (no line numbers).
2. Product re-review **before** fixing (cheap refutations vs useless fixes).
3. User rulings -> dedicated commits + immediate catalog/TODO recording.
4. Log assertions debug-only **from day one** (`debug_log_enabled` pattern).
5. Runner: retry + `OK (skipped=N)` built in (done — do not regress).
6. CI: `MODE=release` on install steps; `workflow` scope for workflow edits;
  auth-free API monitoring for state, auth for logs.
7. Comment hygiene from the first commit (<= 2 lines, zero plumbing).
8. Renames: manual call-site grep (CLion).
9. Sequential subagents + condensed facts (single KV-cache).
10. Archiving: ID-first names, verdicts to catalog, extract-then-delete.
11. English-only repo language.

## 10. Quickstart checklist (next pass)

- [ ] Thin context snapshot (layout/git/build/pointers).
- [ ] Catalog + product re-review + user rulings.
- [ ] Per-batch plan with scope boundaries.
- [ ] Execution: gates §4 per item, fixlog at commit, rulings as dedicated
  commits.
- [ ] Debug + release suites green; CI green (build matrix + release-tests +
  test-c).
- [ ] User review -> merge -> archiving (verdicts, fixlogs, SUMMARY, freeze).
- [ ] Refresh living STATUS/TODO/README.
