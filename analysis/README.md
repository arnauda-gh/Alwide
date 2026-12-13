# Alwide Analysis — Index (post-CEF, 2026-12-13)

Module d'analyse du repo Alwide (TUI IDE en C, binaire `al`). La passe de
révision CEF (catalogue 94 défauts → lots A–F → merge `deep-bug-analysis`) est
**terminée et archivée**. Ce module ne contient plus que le **vivant** ; les
records figés vivent dans `archive/`.

## Documents vivants (lire dans cet ordre)

| Fichier | Rôle |
|---|---|
| `PIPELINE-METHOD.md` | **Governance** : méthodologie pipeline LLM v2 (rôles, phases, gates, politique tests, hygiène code, learnings). À lire en premier pour toute prochaine passe. |
| `STATUS.md` | Statut campagne : journal de phases, ledger des bugs, rulings. |
| `TODO-REAL-ENV.md` | TODO ouverts : API paths unique (§A), flake co13 (§B), items pendulaires extraits des REVIEW — dm06 NDEBUG, TS-13, SIGHUP/SIGQUIT, logInput CO-20, cache highlight (§C). |
| `INPUT_PIPELINE.md` | Référence architecture de la couche input (graphe de couches, matrice souris, guide de changement). |
| `archive/README.md` | Conventions d'archivage pour les passes futures (nommage ID-en-tête, cycle de vie, gel). |

## Archive (`archive/`)

- `bugs-catalog-rev7-final.md` — **registre des IDs** (94 défauts, révisions
  1→7 gelées « FINAL — DONE »). Toute référence `TM-/CO-/DM-/SC-/TS-/LSP-`
  dans le code ou l'historique pointe ici.
- Fixlogs par correction (`DM-01.md`, `LSP-01..19.md`, `TM-02.md`, `TM-05.md`,
  `CO-11b-untitled-persistence.md`…), `FIXLOG.md` (rulings de périmètre),
  `SUMMARY-*.md` (résumés de passe), `ANALYSIS-batchD-reverification.md`,
  4 `REVIEW-*.md` trackés.

## Supprimé (superseded, 2026-12-13)

`01_architecture.md`, `03_upgrades.md`, `04_re_review.md`, `PIPELINE_PLAN.md`,
`reports/` (7), `repro/` (5.4 Mo — supplanté par `tests/e2e/` + `tests/c/`),
25 `REVIEW-*.md` untracked (items pendulaires extraits vers
`TODO-REAL-ENV.md` §C), docs racine `context.md` / `audit_performance.md` /
`propositions_optimisation.md` (essence digestée dans `PIPELINE-METHOD.md` §8).

## Results headline (rappel)

94 défauts catalogués ; 13 prouvés dynamiquement ; tous les items REAL fixés
ou verdictés par la passe CEF (merge `deep-bug-analysis` @ `1739886`, CI
verte : build matrix + release-tests + test-c).
