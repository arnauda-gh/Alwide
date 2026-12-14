# Alwide Analysis — Index (post-CEF, 2026-12-13)

Analysis module for the Alwide repo (TUI IDE in C, binary `al`). The CEF
revision pass (94-defect catalog -> batches A-F -> merge `deep-bug-analysis`)
is **finished and archived**. This module now holds only **living**
documents; frozen records live in `archive/`.

## Living documents (read in this order)

| File | Role |
|---|---|
| `PIPELINE-METHOD.md` | **Governance**: LLM pipeline methodology v2 (roles, phases, gates, test policy, code hygiene, learnings). Read first for any next pass. |
| `STATUS.md` | Campaign status: phase log, bug ledger, rulings. |
| `TODO-REAL-ENV.md` | Open TODOs: single paths API (§A), co13 flake (§B), items extracted from the REVIEWs — dm06 NDEBUG, TS-13, SIGHUP/SIGQUIT, logInput CO-20, highlight dead cache fields (§C). |
| `INPUT_PIPELINE.md` | Input-layer architecture reference (layer graph, mouse matrix, change guide). |
| `archive/README.md` | Archiving conventions for future passes (ID-first naming, lifecycle, freeze). |

## Archive (`archive/`)

- `bugs-catalog-rev7-final.md` — **ID registry** (94 defects, revisions 1->7
  frozen "FINAL — DONE"). Every `TM-/CO-/DM-/SC-/TS-/LSP-` reference in code
  or history points here.
- Per-fix fixlogs (`DM-01.md`, `LSP-01..19.md`, `TM-02.md`, `TM-05.md`,
  `CO-11b-untitled-persistence.md`…), `FIXLOG.md` (scope rulings),
  `SUMMARY-*.md` (pass summaries), `ANALYSIS-batchD-reverification.md`,
  4 tracked `REVIEW-*.md`.

## Deleted (superseded, 2026-12-13)

`01_architecture.md`, `03_upgrades.md`, `04_re_review.md`, `PIPELINE_PLAN.md`,
`reports/` (7), `repro/` (5.4 MB — supplanted by `tests/e2e/` + `tests/c/`),
25 untracked `REVIEW-*.md` (pending items extracted into
`TODO-REAL-ENV.md` §C), root docs `context.md` / `audit_performance.md` /
`propositions_optimisation.md` (essence digested into
`PIPELINE-METHOD.md` §8).

## Headline results (recap)

94 defects cataloged; 13 dynamically proven; every REAL item fixed or
verdicted by the CEF pass (merge `deep-bug-analysis` @ `1739886`, CI green:
build matrix + release-tests + test-c).
