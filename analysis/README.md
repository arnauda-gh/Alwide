# Alwide Deep Analysis — Index

Full audit of the Alwide TUI IDE repo (`/home/arno/dev/test/Alwide`), performed 2026-12-06/07.
All work products live under `analysis/`. Start here.

## Deliverables (read in this order)

| File | What it is |
|---|---|
| `STATUS.md` | Campaign tracker: phase log, full bug ledger, methodology rules |
| `01_architecture.md` | **What the project is**: module map, core data structures, control flow, threading, data flows, Mermaid dependency graph, build system, doc-vs-reality divergences |
| `02_bugs.md` | **The definitive bug catalog**: 94 findings (2 CRITICAL, 9 HIGH, 33 MEDIUM, 50 LOW), each with location, trigger, evidence, impact, fix. Includes refuted-leads list (21 rows, incl. DM-02 reclassified as intended behavior) and a prioritized fix roadmap. Rev. 3: inline verdict tags (6 DORMANT, 5 TOOLING, 1 DESIGN-CHOICE) + **5 severity upgrades applied** (TM-02→CRIT, CO-05→HIGH, CO-07/TM-11/TS-09→MED) per `04_re_review.md` §5. Rev. 4: CO-03 reclassified as intended (debug-build asserts = intentional fail-fast, user ruling 2026-12-08) |
| `03_upgrades.md` | **Upgrade proposal**: systemic engineering upgrades, feature proposals, quick wins, 90-day roadmap |
| `04_re_review.md` | **Rev. 3 product-level re-review**: per-bug verdicts (REAL / INTENDED / DESIGN-CHOICE / DORMANT / TOOLING) for all 95 catalog IDs, judged from README/doc promises + editor conventions without re-auditing code. Result: 82 REAL, 1 INTENDED, 1 DESIGN-CHOICE, 6 DORMANT, 5 TOOLING + severity-upgrade candidates |
| `reports/02..06_*.md` | Raw per-module audit reports (data-management, LSP, tree-sitter/intelligence, terminal/UI, core/io/config/utils/build/tests) |
| `reports/07_bug_verification.md` | Dynamic verification results |
| `repro/` | Reproducible proof artifacts: 2 ASAN C harnesses, 9 PTY repro scripts, a fake LSP server, 17 transcripts |

## Headline results

- **94 bugs cataloged**; **13 dynamically PROVEN** (ASAN crashes / reproduced data loss via PTY), 78 statically proven with exact call paths, 3 remaining suspects.
- Worst findings (all reproduced):
  1. **DM-01** CRITICAL — Ctrl+W silently destroys edited buffers (no save prompt).
  2. **TM-02** CRITICAL (Rev. 3 upgrade) — Ctrl+S on an untitled buffer quits the editor, discarding all work.
  3. **TS-02** HIGH — ASAN heap-use-after-free in the highlighter (3-line Lua file with `cdef` crashes the editor).
  4. **LSP-03** HIGH — an LSP response for file A is applied to the *active* file B (proven with a fake LSP server).
  5. **LSP-01** HIGH — one malformed LSP packet aborts the editor (`assert(false)` SIGABRT); orphan responses dispatch an uninitialized context.
  6. **CO-05** HIGH (Rev. 3 upgrade) — debug builds auto-load `./assets` from the CWD → opening a file in an untrusted repo executes its configured "LSP server" (repo RCE).
- *Rev. 2 reclassification:* **DM-02** (undo history surviving restarts) was originally listed as HIGH data loss; on user review it is an **advertised feature** (persistent undo, mtime-guarded, edited-flag-aware, redo-recoverable — cf. Vim undofile). See `02_bugs.md` §5 row 21.
- The existing e2e suite passes **15/15** while all of the above are live → its coverage gaps are themselves a finding (CO-09).

## Method (for reproducibility)

1. Background ASAN build of the project (`make`, debug mode).
2. Sequential subagent audits (never parallel): architecture → 5 module bug hunts → dynamic verification → consolidation → upgrades. Each subagent wrote its own report file; `STATUS.md` tracked progress across context compactions.
3. Dynamic proofs: C harnesses linked against `build/*.o` under ASAN, and Python PTY scripts (extending `tests/e2e/harness.py`) driving the real binary with synthetic keystrokes/pastes and a fake LSP server. Scratch state isolated under `repro/home`.

## Reproducing a proof

```bash
cd /home/arno/dev/test/Alwide
# ASAN heap overflow (DM-04):
./analysis/repro/c/repro_dm04
# ASAN use-after-free (TS-02) via the real editor:
python3 analysis/repro/scripts/repro_ts02_lua_uaf.py
# Wrong-buffer LSP edit (LSP-03):
python3 analysis/repro/scripts/repro_lsp03_wrong_file.py
```