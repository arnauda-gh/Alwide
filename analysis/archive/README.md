# `analysis/archive/` — archiving conventions (incl. future passes)

This folder holds the project's **frozen records**: the ID registry, per-fix
fixlogs, pass summaries. Nothing living here — the living documents
(`TODO-REAL-ENV.md`, `STATUS.md`, `INPUT_PIPELINE.md`, `PIPELINE-METHOD.md`,
`README.md`) stay at the `analysis/` root.

## Current contents

| File | Nature |
|---|---|
| `bugs-catalog-rev7-final.md` | **ID registry** (94 defects, revisions 1->7 frozen). Source of truth for every `TM-/CO-/DM-/SC-/TS-/LSP-` reference in code or history. |
| `FIXLOG.md` | Scope-ruling journal (notably batch-D). |
| `<ID>-<slug>.md` (DM-01, LSP-01..19, TM-02, TM-05, CO-11b…) | **Per-fix fixlog**: trigger, evidence, repro, verdict. |
| `SUMMARY-*.md` | Pass/pipeline summaries (lsp-stack, save-flow, pipeline-CEF). |
| `ANALYSIS-batchD-reverification.md` | Adversarial re-verification of one batch (TS-03/TS-05 refutations). |
| `REVIEW-*.md` (4 tracked) | Review notes per refactor/cluster. |

## Naming rules (mandatory for the next pass)

1. **The fix ID must appear in the file name**, at the front:
   `DM-01.md`, `CO-11b-untitled-persistence.md`, `LSP-09-REVERT.md`. An
   archive file without an ID in its name must justify why (pass summary,
   cross re-verification).
2. Lowercase slug, hyphens, descriptive of the defect or decision — not of
   the solution ("DM-01-ctrlw-buffer-loss.md" rather than
   "DM-01-fix-applique.md").
3. A **revert** keeps the original ID + `-REVERT` suffix (never a new ID).
4. Pass summary: `SUMMARY-<pass-name>.md`.

## Lifecycle of a fix (next pass)

1. The defect enters the catalog (next revision) with its ID.
2. The fix produces **one fixlog `<ID>-<slug>.md` here** at commit time
   (Trigger / Evidence / Repro / Verdict — same skeleton as the
   `fix(<area>): … (<ID>)` commit messages).
3. The final verdict (FIXED / INTENDED / DROPPED / REFUTED) is **recorded in
   the catalog** (row + revision) and in the fixlog. An ID without a verdict
   = incomplete pass.
4. End of pass: `SUMMARY-<pass>.md` + catalog revision freeze.

## What does NOT go here

- Repro scripts/transcripts (supplanted by `tests/e2e/` + `tests/c/` — a
  fix without a discriminator is not finished).
- Ephemeral working notes (the CEF pass's untracked `REVIEW-*.md` were
  deleted after extracting pending items into `../TODO-REAL-ENV.md` — same
  reflex: **extract, then delete**).
- Living state (TODOs, status, architecture): `analysis/` root.
