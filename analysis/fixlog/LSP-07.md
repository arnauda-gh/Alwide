# LSP-07 fixlog — Unbounded pending queue + full-text `didChange` per keystroke while initializing

- **Status:** DONE
- **Commit:** `ae94fbc` on `fix/lsp-stack` (on top of `858e90d` / LSP-06) — exactly one commit,
  3 files, +456/-2.
- **Catalog:** `analysis/02_bugs.md` §3 LSP-07 (MEDIUM, 📖STATIC-PROVEN → now ⚡DYNAMIC-PROVEN).
- **Expected-file note:** the change is confined to the LSP client module:
  `src/advanced/lsp/lsp_client.c` + its own header `src/advanced/lsp/lsp_client.h` (the
  `LSP_PendingPacket` struct — where the new `coalesce_key` field lives — is defined there).
  `src/advanced/lsp/lsp_emitter.c` was **not** touched (not required: the coalescing key is
  derived inside `LSP_notifyLspFileDidChange`, which already lives in lsp_client.c).

## What changed and why

Catalog line numbers were stale (relocated by symbol: the queueing branch is inside
`LSP_sendPacket`, now `lsp_sendPacketEx`; the flush loop is inside `LSP_initializeServer`).

Mechanism (pre-fix): while `!is_init_done`, every non-`initialize` packet was appended to
`server->pending_packets` with **no cap, no coalescing, and unchecked malloc/strdup**. The
emitter (`lsp_emitter.c:53`) embeds the **entire** buffer text in every `didChange` on the
`!is_init_done` branch, so typing a big file during a slow init grew the queue ~buffer-size
per keystroke (OOM), and the post-init flush loop then wrote every stale full-document
snapshot back-to-back (server CPU flood).

### `src/advanced/lsp/lsp_client.h` — `struct _LSP_PendingPacket`

- New field `char* coalesce_key` (NULL = never coalesced), documented. Only
  `textDocument/didChange` packets carry a key (the document URI).

### `src/advanced/lsp/lsp_client.c`

- New `#define LSP_MAX_PENDING_PACKETS 64` (next to the other protocol limits) with a comment
  documenting the bound and the overflow policy.
- `LSP_sendPacket` → internal `static int lsp_sendPacketEx(server, method, params, type,
  coalesce_key)`; public `LSP_sendPacket` is a thin wrapper passing `NULL`. The queueing
  branch now does, in order:
  1. **Coalesce (per method + key):** an incoming packet whose `method`+`coalesce_key` match
     an already-queued entry **supersedes it in place** — the old entry's `params` is freed
     and replaced by the new ones; the entry keeps its queue position (so a queued `didOpen`
     for the same URI still precedes its `didChange`). On `strdup` OOM the stale entry stays
     (still a valid older notification). Net effect: one entry — the latest full-text
     snapshot — per URI, regardless of keystroke count.
  2. **Cap (refuse-new):** if the queue already holds `LSP_MAX_PENDING_PACKETS` (64) packets,
     the **incoming** packet is dropped (queued ones kept). Policy rationale: preserves FIFO
     order (a dropped `didChange` can never slip ahead of a still-queued `didOpen` it
     depends on), and a refused request returns id `0`, so its caller (`LSP_request*`)
     registers **no response context** for a packet that was never sent. Every drop is logged
     to stderr with a greppable marker:
     `LSP-07: pending packet queue full (N packets); dropping new packet method=... uri=...`.
  3. **Checked allocation:** the node `malloc` (previously unchecked → NULL-deref on OOM) and
     all three `strdup`s are now checked; a failed allocation drops the packet instead of
     queueing a half-initialized node.
- New `static int lsp_sendPacketWithJSONKey(...)` (JSON-params send with an explicit key).
- `LSP_notifyLspFileDidChange`: computes the document URI via `getLocalURI(file_name, uri)`
  and sends through `lsp_sendPacketWithJSONKey` with that URI as coalescing key. (Same URI
  the packet's own `textDocument.uri` carries — `LSP_getJSONTextDocumentIdentifierVersionned`
  uses the same `getLocalURI`.)
- `freePendingPackets` and the flush loop in `LSP_initializeServer` now free
  `coalesce_key` (LSAN-clean; verified below).
- Not touched (deliberately): the flush loop's write-everything behavior (with coalescing the
  queue holds ≤ 1 entry per URI, so the flood is bounded by construction), `initialize`
  bypass, request-id accounting, and response-context lifecycle (**LSP-08**).

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g -D_SHOW_ERROR
-fsanitize=address`).

1. **Build:** `make` after the change — clean; `grep -c "warning\|error"` over the build
   transcript = **0** (also 0 for the temporary BASE swap build below).
2. **BASE-vs-fix discrimination (gate 5a)** — C harness
   `analysis/repro/work/lsp07/repro_lsp07.c` (gitignored scratch; build commands in its
   header). It drives the real queueing path (`LSP_notifyLspFileDidChange` → queue branch)
   against a manually initialized `LSP_Server` (no fork/pipes needed — nothing is written
   before `is_init_done`) and inspects the queue through the public struct. The BASE object
   was snapshot-rebuilt from the parent commit via `git archive 858e90d` into
   `/tmp/opencode/lsp07/base_src` (branch tree never disturbed; `lib/cjson` is a submodule,
   so the BASE link used the working tree's untouched `lib/cjson/cJSON.c`). Both objects
   built with ASAN; runs wrapped in `timeout 60`; both exit 0 with **no sanitizer output**
   (LSAN at exit proves coalesced-out/dropped entries leave no leaks — the remaining queue is
   freed by `LSP_closeLSPServer`). Results:

   | scenario | enqueued | BASE queue | FIXED queue | notes |
   |---|---|---|---|---|
   | `coalesce` (200 didChange, 1 URI) | 200 | **200** nodes | **1** node, latest text kept | `HAS_LATEST=1` both |
   | `multi` (5 URIs × 10) | 50 | **50** nodes | **5** nodes | `ALL_URIS_LATEST=1` both |
   | `cap` (400 distinct URIs) | 400 | **400** nodes, `HAS_LAST=1` | **64** nodes, `HAS_FIRST=1 HAS_LAST=0` | 336 greppable `LSP-07: pending packet queue full ...` drops on stderr; none on BASE |

   Verbatim key lines — BASE: `MODE=coalesce ENQUEUED=200 QUEUE_LEN=200 DIDCHANGE_NODES=200
   HAS_LATEST=1`, `MODE=cap ENQUEUED=400 QUEUE_LEN=400 HAS_FIRST=1 HAS_LAST=1`;
   FIXED: `MODE=coalesce ENQUEUED=200 QUEUE_LEN=1 DIDCHANGE_NODES=1 HAS_LATEST=1`,
   `MODE=multi ENQUEUED=50 QUEUE_LEN=5 ALL_URIS_LATEST=1`,
   `MODE=cap ENQUEUED=400 QUEUE_LEN=64 HAS_FIRST=1 HAS_LAST=0`.
3. **New e2e test** `tests/e2e/test_lsp_did_change_coalesce.py`: PTY e2e, embedded fake
   `clangd` (harness mock bin dir) that delays its `initialize` response by 3.5 s while
   sending `window/logMessage` keepalives every 0.4 s. The keepalives are required: with a
   silent pipe the client marks the server dead after its 1 s per-read poll timeout (LSP-02
   deadline behavior) and later edits are never queued — the first test iteration proved
   exactly that (0 didChange observed; server dead mid-init). The test waits for the server's
   `INIT_WAIT_START` marker, types 25 characters inside the window, then asserts the server
   received ≥ 1 and ≤ 4 `didChange` notifications (post-fix: exactly 1 coalesced snapshot),
   the typed text is in the dumped buffer, clean quit (exit 0), and no sanitizer output in
   the PTY stream or `alwide.log`.
   - **On the fix:** `Ran 1 test in 5.634s / OK`; two further consecutive runs: OK / OK.
   - **On BASE** (temporary swap of `lsp_client.c`+`lsp_client.h` from `858e90d`, incremental
     rebuild, sources restored byte-identical from `/tmp/opencode/lsp07/` backups afterwards —
     `git diff --stat` confirmed only the intended changes): `AssertionError: 25 not less
     than or equal to 4 : ... 25 arrived for 25 keystrokes typed during initialization` —
     deterministic fail with the full uncoalesced flush visible in the server log. The fix
     was rebuilt afterwards and the suite re-run green.
   - The queue **cap** is not reachable from e2e (needs 64+ distinct queued packets; one file
     + 25 keystrokes queues ≤ 27); the C harness `cap` scenario above is the cap proof, and
     the drop marker is asserted there (greppable `LSP-07:` lines).
4. **`make test`:** **25/25 OK** (24 previous — including the nine existing `test_lsp_*` —
   plus the new `test_lsp_did_change_coalesce`), `Ran 25 tests in 36.434s / OK`.
5. **ASAN gate:** harness runs (all 3 modes × 2 builds) and the e2e test (PTY stream +
   `alwide.log` sanitizer-marker scans, harness `quit` scan) produced no sanitizer reports;
   LSAN-clean exits prove the coalesced-out `params`/`coalesce_key` and refused packets are
   freed / never allocated.
6. **Tree hygiene:** the commit contains exactly `src/advanced/lsp/lsp_client.c`,
   `src/advanced/lsp/lsp_client.h`, `tests/e2e/test_lsp_did_change_coalesce.py`; the
   pre-existing dirty submodules (`lib/tree-sitter-cpp`, `lib/tree-sitter-latex`), the
   `analysis/` noise (`PIPELINE_PLAN.md`, `lsp03_*` transcripts), this untracked fixlog, and
   the gitignored harness scratch were never staged.

## Caveats / notes for sibling agents

- **LSP-08 (queued-request response contexts):** untouched, as scoped. Two interactions to
  know: (a) requests queued before `is_init_done` still register their response context at
  send time and keep it until answered/orphan-dropped — unchanged behavior; (b) with the new
  cap, a **refused** request returns id `0`, so its caller correctly registers no context —
  LSP-08 should not try to "clean up" such ids. If LSP-08 adds context eviction for queued
  packets, keep the refuse-new contract (`LSP_sendPacketEx` returning 0 == never sent).
- **Coalescing is in-place and FIFO-preserving:** the superseded entry keeps its queue slot,
  so `didOpen` → `didChange` ordering per URI holds. Do not "optimize" by moving the entry to
  the tail.
- **The cap counts every queued packet** (didChange, didOpen, requests, ...), not just
  didChanges. 64 was chosen to bound worst-case queued memory while covering any realistic
  set of documents edited before a slow init completes; changing it only requires touching
  `LSP_MAX_PENDING_PACKETS` (harness `cap` scenario enqueues 400 distinct URIs and asserts
  `QUEUE_LEN=64`/`HAS_LAST=0` — update it in lockstep if the bound changes).
- **Interaction with LSP-02:** a server silent past the 1 s per-read poll timeout during
  init is marked dead and the queue is freed (`markServerDead`), so the OOM window is now
  bounded even for a fully silent slow server; the queueing path matters for servers that
  stay alive (trickling logs/keepalives, as real rust-analyzer/jdtls do while indexing) or
  for fast keystroke bursts inside the deadline window on huge buffers.
- **Drop marker:** `grep "LSP-07:" alwide.log` (debug builds redirect stderr there) is the
  canonical way to observe cap drops. Coalescing itself is intentionally silent (logging per
  keystroke would be its own flood).
