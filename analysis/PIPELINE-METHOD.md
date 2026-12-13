# PIPELINE-METHOD.md — Méthodologie pipeline LLM (v2)

> **Statut : vivant.** Governance des passes d'analyse/correction sur Alwide avec
> un LLM. v2 = systématisation de la passe CEF (décembre 2026), la première :
> catalogue → lots A–F → reverts de rulings → speedups tests → CI. Ce document
> absorbe l'essentiel de `context.md`, `audit_performance.md` et
> `propositions_optimisation.md` (supprimés — voir §8 pour le digest perf).
> Lecteurs : l'orchestrateur LLM de la prochaine passe + l'utilisateur.

---

## 1. Principes non négociables

1. **L'ID est le contrat.** Tout défaut porte un ID ; tout commit de correction
   le cite (`fix(<area>): <summary> (<ID>)`) ; tout ID reçoit un verdict final
   (FIXED / INTENDED / DROPPED / REFUTED) consigné au catalogue gelé.
2. **Preuve avant opinion.** Une correction sans discriminateur
   (pre-FAIL → post-PASS) n'est pas finie. Le refus argumenté d'un item est
   valide ; ne jamais cadrer un correctif comme « retirer l'assert » (ruling
   CO-03/Rev. 4 : les asserts debug sont des tripwires volontaires).
3. **L'utilisateur tranche.** Intentions (TM-15 gutter-click, TM-03 key-drop,
   DM-02 undo persistant, LSP-09 confiance aux serveurs), périmètres, merges.
   Le LLM propose, vérifie, committe ; l'utilisateur decide et push.
4. **Incrément propre.** Un commit par item, staging explicite par chemins
   (jamais `git add -A`), gates par item (§4), jamais de mélange de rulings
   dans un même commit.

## 2. Rôles et orchestration (contrainte : serveur local, KV-cache unique)

- **Master = orchestrateur uniquement** : dispatch, vérification, commit.
  Exception : « fais-le toi-même » explicite de l'utilisateur.
- **Subagents** : dispatch **strictement séquentiel et synchrone** (un seul KV
  cache — le parallélisme les tuerait). Prompt auto-porteur : faits condensés
  préchargés (fichiers, architecture, rulings), jamais de « va lire le repo ».
- **Clone** (`clone_subagent`) quand plusieurs travaux partagent le même
  contexte lourd — fork à la coupe propre, préfixe KV chaud.
- Toute sortie de subagent est **candidat** : le master re-vérifie
  (build + tests + relecture du diff) avant de commiter.

## 3. Phases d'une passe

| Phase | Produit | Leçon passe 1 |
|---|---|---|
| 0 — Snapshot contexte | doc **mince** : layout, état git, build, pointeurs architecture | `context.md` (1 328 l.) a vieilli : ancrer `file:function`, **jamais** n° de ligne |
| 1 — Catalogue | IDs + evidence (statique/dynamique) + sévérité + re-review produit | la re-review produit a réfuté/refusé ~10 items — la faire **avant** le fix |
| 2 — Planification | lots par domaine + dépendances + bornes de périmètre (do-not-touch) | les bornes (harness.py, lib/, bench) ont évité des dégâts de périmètre |
| 3 — Exécution | fix + discriminateur + fixlog au commit | gates §4 par item ; rulings utilisateur exécutés en commits dédiés |
| 4 — Vérification | suites debug+release, CI, review utilisateur avant merge | release-mode a ses pièges (§5) ; CI = source de vérité finale |
| 5 — Archivage | verdicts→catalogue, fixlogs→`archive/`, SUMMARY, gel de révision | conventions : `archive/README.md` |

## 4. Gates par item (liants)

- `make` propre **zéro warning** (debug + ASAN).
- Discriminateur : **pre-FAIL → post-PASS** (sans lui, l'item n'existe pas).
- ASAN-clean sur le chemin exercé.
- **Timeout sur toute commande binaire/harness** ; discipline PTY :
  O_NONBLOCK + liveness + deadlines bornées.
- Commit : `fix(<area>): <summary> (<ID>)`, corps Trigger/Evidence/Repro/Catalog.
- Staging **explicite par chemins** ; jamais `git add -A` ; jamais de code
  `analysis/` stagié par accident.
- **Critical-review gate** : refus argumenté valide ; relecture du diff avant
  commit (le master, pas le subagent).

## 5. Politique tests

- **Runner parallèle** (`tests/e2e/run_parallel.py`) : contrat d'isolation =
  chaque session a son tmpdir/HOME/XDG/PTY/dump-state ; oversubscription 5×
  cœurs ; **retry des workers échoués** (absorbe les flakes de contention —
  signature : intermittent sous parallèle, toujours vert seul).
- Le runner doit accepter `OK (skipped=N)` (faux négatifs corrigés — passe CEF).
- **Debug/release** : les tests à assertions log sont **debug-only**
  (`s.debug_log_enabled` + skipTest) — release redirige stderr vers
  /dev/null. Release = contrat e2e + vérif binaire (pas d'ASan lié).
- `test-c` (probes C) : **debug-only** tant que le probe dm06 porte un effet
  de bord dans `assert()` (fix prêt : TODO-REAL-ENV §C) — ensuite réactiver
  `make test-c MODE=release` en CI.
- **CI** (`.github/workflows/`) : job build (matrice 22.04/24.04) + release-tests
  + test-c. Les steps install doivent porter `MODE=release` (garde CO-08 par
  invocation). Modifier un workflow exige le **scope `workflow`** du token gh.
  Monitoring : API publique lisible sans auth (public repo) ; logs = auth requis.

## 6. Hygiène code & commentaires (nouveau v2 — règle)

- **Commentaires ≤ 2 lignes**, sauf exception véritablement technique
  (algorithme subtil) — et jamais de plomberie de rapport : pas de
  « Catalog: … Rev. N », « user ruling », renvois fixlog/REVIEW dans le code.
- **IDs nus en commentaires** : tolérés comme ancres **seulement tant que le
  catalogue est archivé** (`archive/bugs-catalog-rev7-final.md`) — forme
  `// CO-01: clamp capacity…` (rationale ≤ 2 lignes). Si le catalogue est un
  jour supprimé : IDs retirés, commentaires auto-porteurs.
- **Renames** : aveugle CLion (`tests/` non résolu) → grep manuel des call
  sites (Makefile, `tests/c/`, `tests/e2e/`) à chaque rename de symbole.
- Nouvelles API de module : **préfixe du module** (`cli_**` pour editor_cli).

## 7. Architecture documentaire

```
analysis/
  README.md              index vivant
  STATUS.md              statut campagne (rafraîchi à chaque merge)
  TODO-REAL-ENV.md       TODO ouverts (items pendulaires extraits inclus)
  INPUT_PIPELINE.md      référence architecture couche input
  PIPELINE-METHOD.md     ce document
  archive/               records figés — conventions : archive/README.md
    bugs-catalog-rev7-final.md   registre des IDs (gelé)
    <ID>-<slug>.md               fixlogs (ID en tête de nom, obligatoire)
    SUMMARY-*.md                 résumés de passe
```

- **Rien de repro/script ne s'archive** : les discriminateurs vivent dans
  `tests/` (e2e + tests/c) ; les transcripts et scripts repro pourrissent
  (API harness) — extraire l'essentiel, supprimer.
- Notes éphémères (REVIEW-*.md untracked) : **extraire les items pendulaires
  vers TODO-REAL-ENV, puis supprimer**.

## 8. Workstream perf (digest des docs supprimées)

- **Hotspots connus** (audit_performance) : conversions d'index absolu en O(N)
  (`getIndexForCursor`, `getCursorForIndex`, `tryToReachAbsPosition`) ;
  chargement fichier caractère par caractère (`insertCharInLineC` — 518 ms pour
  1,5 Mo) ; traductions tree-sitter `byteCursorToCursor` au caractère.
- **Propositions ouvertes** (propositions_optimisation, non implémentées) :
  `loadFileDirect` (fread par blocs + remplissage direct des nœuds +
  reconstruction O(N) des métadonnées — gain attendu ~×100) ; cache de
  traductions de coordonnées.
- **Discipline** : `src/perf_bench.c`, `bench_results_*`, benchmarks = hors
  périmètre des passes de fix ; le perf = sa propre passe avec ses mesures.

## 9. Améliorations pour la prochaine passe (learnings)

1. Snapshot contexte mince + ancres `file:function` (pas de n° de ligne).
2. Re-review produit **avant** fix (réfutations bon marché vs correctifs inutiles).
3. Rulings utilisateur → commits dédiés + consignation catalogue/TODO immédiite.
4. Assertions log = debug-only **dès le premier jour** (pattern
   `debug_log_enabled`).
5. Runner : retry + `OK (skipped=N)` intégrés (fait — ne pas régresser).
6. CI : `MODE=release` sur les steps install ; scope `workflow` pour éditer
   les workflows ; monitoring API sans auth pour l'état, auth pour les logs.
7. Hygiène commentaires dès le premier commit (≤ 2 lignes, zéro plomberie).
8. Renames : grep call sites manuel (CLion).
9. Subagents séquentiels + faits condensés (KV-cache unique).
10. Archivage : ID en tête de nom, verdict au catalogue, extraire-puis-supprimer.

## 10. Checklist quickstart (prochaine passe)

- [ ] Snapshot contexte mince (layout/git/build/pointeurs).
- [ ] Catalogue + re-review produit + rulings utilisateur.
- [ ] Plan par lots avec bornes de périmètre.
- [ ] Exécution : gates §4 par item, fixlog au commit, rulings en commits dédiés.
- [ ] Suites debug + release vertes ; CI verte (build matrix + release-tests + test-c).
- [ ] Review utilisateur → merge → archivage (verdicts, fixlogs, SUMMARY, gel).
- [ ] Refresh STATUS/TODO/README vivants.
