# LSP-05 fixlog — Packet-stream desynchronization: header parse consumes bytes then abandons the stream

- **Status:** DONE
- **Commit:** `088f2b0` on `fix/lsp-stack` (base `dfd4d2d`)
- **Catalog:** `analysis/02_bugs.md` §3 LSP-05 (MEDIUM, ⚡DYNAMIC-PROVEN)

## What changed and why

### `src/advanced/lsp/lsp_client.c` (only file touched)

The old `LSP_readPacket` hard-assumed the packet stream always starts with the
exact 15 bytes `Content-Length:`, read them with a single `read()`, and returned
NULL on *every* failure path **after** consuming ≥1 stream byte — losing the
stream position (short reads from multi-write servers cascaded into total
packet loss; JDT-style header order / UTF-8 BOM failed the `strcmp`; a rejected
`Content-Length` left the body unconsumed, permanently breaking the connection).

Rewrote the header path of `LSP_readPacket` per the catalog suggestion:

- **`readServerLine` (new static helper)** — reads one LF-terminated line from
  the pipe **one byte at a time** (so bytes belonging to the next packet are
  never over-consumed — a bulk read would slurp following packets into the line
  buffer and drop them), retries short reads (`EINTR`/`EAGAIN`/`EWOULDBLOCK`)
  instead of abandoning them, polls with the same 1000 ms header timeout as
  before, marks the server dead only on hard errors/EOF, and on a line longer
  than `LSP_HEADER_LINE_MAX` (512) keeps consuming through the `\n` while
  discarding, so the stream stays aligned.
- **`LSP_readPacket` (rewritten header section)** — buffers header lines until
  the empty CRLF terminator (`\r\n\r\n`), tolerating **header order and extra
  headers** (`Content-Type` etc. ignored), a leading **UTF-8 BOM** on the first
  line, colon-less junk lines (ignored, keep scanning), and case-insensitive
  `Content-Length` name matching (`isContentLengthHeaderName`, new static
  helper). The whole header section is always consumed up to the terminator,
  so a rejected packet leaves the stream positioned exactly at the next packet —
  no desync. Duplicate `Content-Length` headers: first one wins.
- **Rejected `Content-Length`** — `0`: no body exists, stream already aligned,
  reject. `> 64 MiB`: **`drainServerBody` (new static helper)** consumes and
  discards exactly `content_length` body bytes (1000 ms poll per chunk, hard
  errors mark the server dead) so the next packet still parses; if the body is
  not fully available the read gives up (stream untrusted, but nothing is
  consumed beyond what was read). Syntactically invalid values: nothing to
  drain, reject.
- **Body path** — kept the existing tolerant `{`-scan (servers that emit extra
  separators) and the exact-size bulk body read (safe: `read()` is limited to
  the remaining body bytes, so the next packet is never over-consumed), now
  retrying `EINTR`/`EAGAIN` instead of breaking out. Body timeouts/short bodies
  behave as before (free + NULL).
- Removed now-unused `BUFF_SIZE` / `HEADER_FIRST_FIELD` defines (only used in
  this function). No header file or other source changed.

### `tests/e2e/test_lsp_resync.py` (new committed regression test)

PTY e2e test with an embedded fake `clangd` (written into the harness mock bin
dir, which is prepended to PATH; the C language maps to `clangd` in
`assets/languages-features.json`). The fake server:

1. answers `initialize` **JDT-style** (`Content-Type` before `Content-Length`)
   with header/body **split across multiple `write()` calls** — the old parser
   failed the first-15-bytes `strcmp` here and the handshake never completed;
2. after receiving `initialized`, injects a **garbage header block**
   (`GARBAGE\r\n\r\n`, split across two writes) followed by a valid
   `window/logMessage` notification carrying a unique marker.

The test pumps the dispatcher with harmless cursor keys and asserts the marker
appears in the editor's stderr log (`$XDG_STATE_HOME/alwide/alwide.log`, where
debug builds redirect stderr), that the file is untouched on quit, and that no
sanitizer output landed in that log (ASAN writes to stderr → alwide.log in
debug builds; note the harness's PTY-based sanitizer check cannot see it
because stderr is redirected).

**Test discrimination proven:** with the pre-fix `lsp_client.o` rebuilt into
`al`, the new test FAILS (`INJECTED GARBAGE` never appears — old parser can't
read the JDT-style init response); with the fix it PASSES in ~0.45 s.

## Verification

All commands from the repo root, debug+ASAN build (`make`, clang `-g
-D_SHOW_ERROR -fsanitize=address`).

1. **Build:** `make` — clean, zero warnings from the change (verified by
   forcing a recompile of `lsp_client.o`).
2. **`make test`:** **16/16 OK** (15 pre-existing + 1 new `test_lsp_resync`),
   `Ran 16 tests in 6.513s / OK`.
3. **Behavioral proof — C harness** (rebuilt read-only into
   `analysis/repro/work/lsp05/`, per the build command in the harness header):
   - `ASAN_OPTIONS=detect_leaks=0 ./analysis/repro/work/lsp05/repro_lsp01 desync`
     → read #1 `(nil)` (garbage rejected), read #2 **non-NULL** (valid packet
     parsed), read #3 `(nil)` → `[LSP-05] NOT CONFIRMED` (was `CONFIRMED`
     before; see `analysis/repro/transcripts/lsp01_lsp05_output.txt`).
   - Note: run *with* leak detection, the harness reports a 217-byte LSAN
     leak — that is the **harness's own** unfreed `p2` (`repro_lsp01.c` never
     calls `cJSON_Delete` on a successfully parsed packet; it only ever got
     NULLs before). Not a library leak; `repro_lsp01.c` is read-only evidence.
4. **Extended scenarios** (`analysis/repro/work/lsp05/repro_lsp05_extra.c`,
   scratch, not committed; frees all packets): `bom`, `jdt_order`
   (multi-write), `bytewise`, `conc_bytew` (concurrent short reads),
   `zero_len`, `oversized` (real 64 MiB+1 body drained by a writer thread),
   `two_packets` (one write, two packets — no over-consumption), `garbage_two`
   → **ALL PASS (0 failures)**, exit 0, **ASAN+LSAN clean**.
   Baseline against the old object (rebuilt from `git show HEAD~1:...`):
   `bom FAIL`, `jdt_order FAIL`, `conc_bytew FAIL` ("expected 'Content-Length:'
   but got 'C' (len 1)"), `zero_len FAIL`, `oversized` **hangs** (old code
   never drains the body; writer thread deadlocks; killed by `timeout`,
   exit 124).
5. **ASAN gate:** extra harness exit 0 with full leak detection; new e2e test
   asserts no sanitizer markers in `alwide.log`; `make test` suite green.

## Caveats / notes for sibling agents

- **Init-loop overlap (kept minimal, NOT changed):** `LSP_initializeServer`
  still treats the *first* NULL packet read during the handshake as fatal
  ("LSP server closed connection during initialization" → `is_dead`,
  lsp_client.c ~:906-913 pre-fix line numbers). So garbage emitted *before*
  the `initialize` response still kills the server even though the stream
  itself now resyncs. That recovery/restart policy is LSP-08's territory; the
  committed e2e test therefore injects garbage *after* the handshake. With
  this fix, a rejected read now leaves the stream exactly at the next packet
  boundary, which a future retry/restart path (LSP-08) can rely on.
- **LSP-01 untouched:** `LSP_getPacketType`'s `assert(false)` for packets
  without id/method is unchanged (later agent). The new header rejection happens
  before any JSON parse, so garbage can no longer cascade into that assert via
  the read path.
- **LSP-02 untouched:** poll timeouts per header line (1000 ms) / body (2000 ms)
  are unchanged; there is still no absolute deadline for a full packet.
- `readServerLine` returns -3 for lines > 512 bytes (consumed+discarded); such
  a line can never carry a usable `Content-Length`, so the packet is rejected
  with the stream still aligned.
- The old `skipUntilContent` empty stub was left as-is.
- Scratch (gitignored, not committed): `analysis/repro/work/lsp05/` —
  `repro_lsp01` (rebuilt), `repro_lsp05_extra.c`, `lsp_client_old.o` (baseline),
  `lsp_client_new.c` (backup used for the old/new swap test).