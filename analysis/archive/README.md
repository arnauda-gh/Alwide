# `analysis/archive/` — conventions d'archivage (prochaines passes incluses)

Ce dossier contient les **records figés** du projet : registre des IDs, fixlogs par
correction, summaries de passe. Rien de vivant ici — les documents vivants
(`TODO-REAL-ENV.md`, `STATUS.md`, `INPUT_PIPELINE.md`, `PIPELINE-METHOD.md`,
`README.md`) restent à la racine de `analysis/`.

## Contenu actuel

| Fichier | Nature |
|---|---|
| `bugs-catalog-rev7-final.md` | **Registre des IDs** (94 défauts, révisions 1→7 gelées). Source de vérité pour toute référence `TM-/CO-/DM-/SC-/TS-/LSP-` dans le code ou l'historique. |
| `FIXLOG.md` | Journal de bord des rulings de périmètre (batch-D notamment). |
| `<ID>-<slug>.md` (DM-01, LSP-01..19, TM-02, TM-05, CO-11b…) | Fixlog **par correction** : trigger, evidence, repro, verdict. |
| `SUMMARY-*.md` | Résumés de passe/pipeline (lsp-stack, save-flow, pipeline-CEF). |
| `ANALYSIS-batchD-reverification.md` | Re-vérification adversariale d'un lot (réfutations TS-03/TS-05). |
| `REVIEW-*.md` (4 trackés) | Notes de revue par refactor/cluster. |

## Règles de nommage (obligatoires pour la prochaine passe)

1. **L'ID de la correction doit apparaître dans le nom du fichier**, en tête :
   `DM-01.md`, `CO-11b-untitled-persistence.md`, `LSP-09-REVERT.md`. Un fichier
   d'archive sans ID dans son nom doit justifier pourquoi (summary de passe,
   re-vérification croisée).
2. Slug minuscule, tirets, descriptif du défaut ou de la décision — pas de la
   solution (« DM-01-ctrlw-buffer-loss.md » plutôt que « DM-01-fix-applique.md »).
3. Un **revert** garde l'ID d'origine + suffixe `-REVERT` (jamais un nouvel ID).
4. Summary de passe : `SUMMARY-<nom-de-la-passe>.md`.

## Cycle de vie d'une correction (prochaine passe)

1. Le défaut entre au catalogue (révision suivante) avec son ID.
2. La correction produit **un fixlog `<ID>-<slug>.md` ici même** au moment du
   commit (Trigger / Evidence / Repro / Verdict — même squelette que les
   messages de commit `fix(<area>): … (<ID>)`).
3. Le verdict final (FIXED / INTENDED / DROPPED / REFUTED) est **consigné au
   catalogue** (ligne + révision) et dans le fixlog. Un ID jamais verdicté =
   passe incomplète.
4. Fin de passe : `SUMMARY-<passe>.md` + gel de la révision du catalogue.

## Ce qui n'entre PAS ici

- Scripts/transcripts de repro (supplantés par `tests/e2e/` + `tests/c/` —
  un correctif sans discriminateur n'est pas fini).
- Notes de travail éphémères (les `REVIEW-*.md` untracked de la passe CEF ont
  été supprimées après extraction des items pendulaires vers
  `../TODO-REAL-ENV.md` — même réflexe : **extraire, puis supprimer**).
- État vivant (TODO, statut, architecture) : racine `analysis/`.
