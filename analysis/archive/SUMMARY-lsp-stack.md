# SUMMARY — Batch A `fix/lsp-stack` (19 LSP bugs)

- **Branch:** `fix/lsp-stack` · **BASE:** `dfd4d2d` (dev) · **Final tip:** `4a35d28`
- **⚠️ Rev. 5 update (2026-12-09, user review):** **LSP-09 reclassified WORKS-AS-INTENDED**
  ("we mainly trust the lsp-servers") — its fix `a2caca2` was **reverted** by `c501c18`
  (clean revert, zero conflicts, LSP-13 + all siblings preserved byte-exact, confinement
  e2e removed). Branch tip is now **`c501c18`** (20 commits), suite **38/38**. Effective
  record: **18 fixes + 1 reclassified**.
- **Result: 19/19 DONE** · 0 BLOCKED · suite **15/15 → 39/39** (24 new committed regression
  tests; every fix ships one) · cumulative diff: **36 files, +8,672 / −184** (19 commits,
  one per bug) · all commits debug+ASAN-clean, all with BASE discrimination evidence.
- **Rev. 4 honored:** CO-03 excluded (WORKS-AS-INTENDED); LSP-01 + LSP-12 fixed release-path
  safety/parsing only — verified mechanically (0 assert lines in either diff).
- **Review notes:** branch is local-only (never merged, never pushed). Merge order B→A→C→D→F→E
  means batch B merges FIRST; the only cross-batch collision is LSP-14 ↔ DM-01 in the
  Ctrl+W/`closeFile` zone — `closeFile` itself has a **0-line diff** on this branch (the
  didClose send lives at the call sites), and `analysis/fixlog/LSP-14.md` carries the DM-01
  handoff notes.

## Per-bug table

| # | Bug | Sev | Commit | Fix (one line) | Gate |
|---|-----|-----|--------|----------------|------|
| 1 | LSP-05 | HIGH ⚡ | `088f2b0` | stream header resync on parse error | 16/16 |
| 2 | LSP-02 | HIGH ⚡ | `70454cb` | 10 s absolute read deadline → markServerDead | 17/17 |
| 3 | LSP-01 | HIGH ⚡ | `8627bef` | orphan-response drop + zero-init (assert untouched, Rev. 4) | 18/18 |
| 4 | LSP-10 | HIGH ⚡ | `9d268b6` | malformed TextEdits skipped at apply chokepoint | 19/19 |
| 5 | LSP-11 | MED 📖 | `9ca6ab8` | NUL-terminate 9 fixed-size string conversions | 20/20 |
| 6 | LSP-03 | HIGH ⚡ | `b7a9503` | refuse formatting responses targeting non-active file | 21/21 |
| 7 | LSP-04 | HIGH 📖 | `3fa4503` | staleness guard (edit counter) + de-dup + timeout unregister; `editor_input.c` 0-line diff | 22/22 |
| 8 | LSP-12 | MED 📖 | `2cf0315` | completion `detail` from item root; description `sizeof` bound (assert untouched, Rev. 4) | 23/23 |
| 9 | LSP-06 | MED 📖 | `858e90d` | logMessage recursion → loop; minimal init-time request answers | 24/24 |
| 10 | LSP-07 | MED 📖 | `ae94fbc` | didChange coalesced per URI; queue cap 64 refuse-new; checked allocs | 25/25 |
| 11 | LSP-08 | MED 📖 | `34d7215` | death recovery: reap + free contexts + notify + respawn cap 3/lang | 27/27 |
| 12 | LSP-09 | MED 📖(sec) | ~~`a2caca2`~~ **REVERTED (Rev. 5)** | workspace confinement — **WORKS-AS-INTENDED** per user ruling (the editor trusts its LSP servers); reverted by `c501c18`, test removed | (38/38 after revert) |
| 13 | LSP-13 | LOW 📖 | `ae4f070` | strict-weak-ordering comparator + stable end-position key | 29/29 |
| 14 | LSP-15 | LOW 📖 | `484ed9c` | free payloads on error/orphan/unknown dispatcher paths | 30/30 |
| 15 | LSP-16 | LOW 📖 | `42c6a95` | canonical id-string matching (JSON-RPC string ids); `(unsigned long)NaN` UB killed | 31/31 |
| 16 | LSP-17 | LOW 📖 | `dafffc8` | NULL-PWD guard: skip-LSP policy (preserves LSP-09 confinement) | 32/32 |
| 17 | LSP-18 | LOW 📖 | `522e2c3` | untitled buffers: LSP disabled at engagement chokepoint (honest no-op) | 34/34 |
| 18 | LSP-19 | LOW 📖 | `114c260` | `-32601` + `result:null` acks for server requests, both windows | 35/35 |
| 19 | LSP-14 | LOW 📖 | `4a35d28` | didClose on close (call-site helper; `closeFile` untouched); session-monotonic versions | 39/39 |

## Incidents

- **LSP-05 harness deadlock** (2026-12-08): agent's scratch PTY writer deadlocked; killed via
  SIGTERM. Lesson codified: timeout discipline + O_NONBLOCK master pattern in every prompt.
- **LSP-03 server restart** (2026-12-09): agent session died AFTER committing `b7a9503` but
  BEFORE writing its fixlog. Orchestrator verified the commit independently (scope, repro
  flip, BASE discrimination via pre-fix binary rebuild) and reconstructed the fixlog.

## Sibling-branch state for later batches

- `lsp_client.c` line numbers in the catalog are stale for everything below the read-packet
  region (shift maps in `analysis/fixlog/LSP-10.md`, `LSP-12.md`, `LSP-08.md`, `LSP-16.md`).
- Composition contracts future agents must not break: orphan-drop (LSP-01), refuse-new id-0
  (LSP-07), response-context `pending_lock` (LSP-08), workspace confinement chokepoint
  (LSP-09), canonical id matching (LSP-16), getLocalURI NULL contract (LSP-17),
  `-32601` answers (LSP-19).
- Suite on this branch: 39/39. On BASE/other branches: 15/15 (the 24 new tests live here).
