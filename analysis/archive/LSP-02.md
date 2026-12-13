# LSP-02 fixlog — No overall deadline in `LSP_readPacket`: a dribbling server freezes the whole UI

- **Status:** DONE
- **Commit:** `70454cb` on `fix/lsp-stack` (on top of `088f2b0` / LSP-05)
- **Catalog:** `analysis/02_bugs.md` §3 LSP-02 (HIGH, 📖STATIC-PROVEN)

## What changed and why

### `src/advanced/lsp/lsp_client.c` (only source file touched)

The per-read poll timeouts (1 s headers / 2 s body) reset on every successful
read, so a server trickling ≥1 byte inside each per-read window kept the
caller — the main/UI thread — inside `LSP_readPacket` for hours (event loop
never reaches `getch`/repaint). Added the catalog's absolute deadline across
**all** phases of the read path:

- **`LSP_PACKET_READ_DEADLINE_MS` (10 s) + helpers** — `lspMonotonicMs()`
  (`CLOCK_MONOTONIC`, so clock jumps can neither extend nor fire the deadline
  early) and `lspDeadlineRemainingMs()` (clamped `[0, INT_MAX]`, 0 = expired).
  New `<time.h>` include; no new link deps.
- **`LSP_readPacket`** — one `deadline_ms = now + 10 s` at entry, shared by
  every phase; passed into `readServerLine` / `drainServerBody` and used by
  the inline brace-scan and body-read loops.
- **All four poll sites** (`readServerLine` byte-at-a-time loop — the LSP-05
  helper explicitly covered by the scope notes, `drainServerBody`, brace scan,
  body read): each `poll` timeout is now `min(per-read timeout, remaining
  deadline)`, and each loop top aborts when the deadline expired.
- **On expiry: `markServerDead(server)`** (the existing machinery, ~:194-203,
  untouched) + give up the read (`NULL` / `false` / `-4` from
  `readServerLine`). The deadline-abort paths print
  `"LSP packet read deadline exceeded while <phase>.\n"` to stderr (→
  `alwide.log` in debug builds) so the event is observable in logs/tests.
- **Deadline-capped per-read timeouts also mark dead**: if a `poll` was capped
  by the remaining deadline and then timed out (`pr == 0` with
  `remaining == 0`), the server is marked dead before the existing give-up
  return/break — otherwise a retry loop could re-enter a fresh 10 s read
  indefinitely. A *plain* per-read timeout with deadline left (>10 s of budget
  remaining) keeps the exact pre-existing behavior: give up the packet, server
  NOT marked dead (benign stall handling unchanged).
- **First read / init thread**: the catalog's "first read at :313 has no poll
  at all" no longer exists after LSP-05 — `readServerLine` polls (now
  deadline-capped) before its first `read()`, so the init thread's first
  `LSP_readPacketAsJSON(lsp, true)` is guarded both per-read (1 s) and
  cumulatively (10 s). No extra pre-poll code was added (it would be 100%
  redundant); proven by the `silent_first_read` harness scenario below
  (returns at 1.00 s, server not dead).
- **`LSP_MAX_PACKET_SIZE` left at 64 MiB** (catalog's "cap sanely" item): the
  deadline bounds the worst case regardless of advertised size (the
  `drain_dribble` scenario proves an oversized-length trickled body aborts at
  10 s), and lowering the cap risks rejecting legitimate large diagnostics
  packets. Left to a later agent if a size cap is still wanted.

No header, no other source, no build-system change. LSP-05 behavior untouched
(resync test green, see below).

### `tests/e2e/test_lsp_deadline.py` (new committed regression test)

PTY e2e test, same pattern as `test_lsp_resync.py` (embedded fake `clangd` in
the harness mock bin dir). The fake server completes the `initialize`
handshake normally, then on `initialized` sends a **partial**
`textDocument/publishDiagnostics` packet: valid `Content-Length` header +
first 24 body bytes, then trickles the remaining ~200 body bytes **1 byte
every 1.5 s** (inside the 2 s per-read body poll window) until the pipe dies.

Test assertions:
1. server log shows `TRIGGERED` (handshake survived, partial packet injected);
2. `"LSP packet read deadline exceeded"` appears in `alwide.log` (the read
   aborted at the ~10 s deadline instead of blocking);
3. **liveness proof**: `s.quit()` — the quit keypress is processed and the
   editor exits 0 with the file untouched (pre-fix the frozen loop never
   reaches `getch`, so this would time out);
4. ASAN gate: no sanitizer markers in `alwide.log` (debug builds redirect
   stderr there).

**Test discrimination proven:** with the pre-fix HEAD `lsp_client.o` rebuilt
into `al`, the test FAILS (`Ran 1 test in 25.190s / FAILED` — marker never
appears; the editor log goes silent after `didOpen`, i.e. the dispatch read is
stuck). With the fix it PASSES in ~10.2 s.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang
`-g -D_SHOW_ERROR -fsanitize=address`).

1. **Build:** `make` — clean; `grep -cE "warning|error"` on the forced
   recompile of `lsp_client.o` → **0**.
2. **`make test`:** **17/17 OK** (16 previous + new `test_lsp_deadline`),
   `Ran 17 tests in 16.800s / OK`. Both LSP tests re-run together:
   `Ran 2 tests in 10.632s / OK` (`test_lsp_resync` stays green on the LSP-05
   code path).
3. **Behavioral proof — C harness** (scratch, gitignored):
   `analysis/repro/work/lsp02/repro_lsp02.c` — real `LSP_readPacket` against a
   pipe fed by a dribbling writer thread; measures wall-clock + `is_dead`.
   Fixed build (`timeout 20` per scenario):
   - `silent_first_read` → **1.00 s**, not dead, NULL → PASS (init first read guarded)
   - `header_dribble` (1 byte/500 ms, never-terminating headers) → **10.00 s**, dead → PASS
   - `brace_dribble` (non-`{` bytes 1 byte/500 ms) → **10.00 s**, dead → PASS
   - `body_dribble` (body 1 byte/1500 ms — catalog headline trigger) → **10.00 s**, dead → PASS
   - `drain_dribble` (`Content-Length: 100000000` oversized, dribbled body) → **10.00 s**, dead → PASS
   - `benign` (complete packet) → **0.00 s**, parsed, not dead → PASS (no regression on normal reads)
   - all exit 0, **ASAN+LSAN clean** (writer threads joined before exit).
   Baseline against the pre-fix HEAD object
   (`analysis/repro/work/lsp02/lsp_client_head.o`, from `git show HEAD:...`
   at the time, linked into `repro_lsp02_old`): `silent_first_read` and
   `benign` unchanged; the **four dribble scenarios HANG** — killed by
   `timeout 25`, exit **124** (the freeze: >25 s and counting inside one
   `LSP_readPacket` call). Transcripts: `/tmp/opencode/lsp02_{fixed,old}_*.txt`
   (scratch).
4. **ASAN gate:** harness exit 0 on all fixed scenarios with full leak
   detection; new e2e test asserts no sanitizer markers in `alwide.log`;
   harness `quit()` also scans PTY output; full suite green.

## Caveats / notes for sibling agents

- **LSP-08 untouched (as instructed):** `LSP_initializeServer` still kills the
  server on the first NULL packet read during the handshake ("LSP server
  closed connection during initialization"). Note the interaction: a deadline
  abort during init now marks the server dead via `markServerDead` *and*
  returns NULL, so the init loop's existing dead-on-NULL policy fires on top
  of it — same end state as before, just bounded. The restart/recovery policy
  belongs to LSP-08. `markServerDead`'s own leaks/cleanup also untouched.
- **Per-read timeout semantics preserved:** a 1 s/2 s poll timeout *without*
  deadline expiry still gives up the packet without marking the server dead
  (benign slow servers are not killed). Only cumulative deadline expiry marks
  dead. If a later agent wants "N consecutive silent reads ⇒ dead", that is a
  policy change beyond this catalog entry.
- **Deadline is per `LSP_readPacket` call.** `LSP_readPacketAsJSON`'s
  `window/logMessage` recursion starts a fresh deadline per packet (each read
  is now bounded, but the recursion itself is unbounded in depth for a server
  streaming endless logMessages — pre-existing, not changed here; noted in
  case a later agent picks up stack-depth hardening).
- **`LSP_MAX_PACKET_SIZE` still 64 MiB** (see above); the malloc of
  `content_length + 1` happens after the header phase, so a 10 s deadline does
  not bound allocation size — unchanged from before.
- **LSP-01 untouched:** `LSP_getPacketType`'s `assert(false)` unchanged; the
  deadline abort happens before any JSON parse, so deadline-killed servers can
  never cascade into that assert via the read path.
- Scratch (gitignored, not committed): `analysis/repro/work/lsp02/` —
  `repro_lsp02.c`, `repro_lsp02`, `repro_lsp02_old`, `lsp_client_head.o`.
  The discrimination run temporarily overwrote
  `build/src/advanced/lsp/lsp_client.o` with the HEAD object and relinked
  `al`; it was rebuilt from the fixed source afterwards (verified: `make
  test` 17/17 green on the final binary, commit contents unaffected).
