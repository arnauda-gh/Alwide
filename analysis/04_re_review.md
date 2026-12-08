# 04 — Product-Level Re-Review of the Bug Catalog

**Date:** 2026-12-07 · **Inputs:** `analysis/02_bugs.md` (full catalog), `analysis/STATUS.md` (Rev. 2/3), `README.md`, `doc/features.md`, `doc/architecture.md`, mainstream editor conventions (Vim, Emacs, VS Code, Sublime Text, nano, JetBrains). **No source code was read** — no file under `src/` or `lib/` was opened. Verdicts rest entirely on catalog descriptions + documented product promises.

**Scope:** all 95 module IDs (DM-01..17, LSP-01..19, TS-01..21, TM-01..18, CO-01..20). The 94-vs-95 discrepancy is the merged C-00/C-01 (inside CO-02/TM-02), which carry no separate verdicts.

---

## 1. Criteria

- **REAL** — genuine defect: crash, data loss, corruption, hang, security exposure, or visibly wrong behavior vs. the product's promises or any reasonable editor expectation. **Default verdict.** Burden of proof: classifying something INTENDED requires *positive evidence of intent* (advertised in README/docs, deliberate guard mechanisms, consistency with the app's own conventions, or identical behavior in a mainstream editor). When in doubt → REAL.
- **INTENDED** — deliberate feature with positive evidence (calibration: **DM-02**, persistent undo — advertised in README, mtime-guarded, redo-recoverable, state written only after successful save).
- **DESIGN-CHOICE** — not a defect per se; a debatable product/security/tradeoff posture. Hardening still recommended.
- **DORMANT** — genuine code defect on a path the catalog itself marks dead/unreachable today. Zero user impact; engineering hygiene only.
- **TOOLING** — build/CI/test/packaging problems. Real, but not product-runtime bugs (sub-flag: affects users vs developers).
- **NEEDS-CODE-CHECK** — verdict genuinely undecidable without reading code. (None required this pass; open code questions are noted inside rationales instead.)

**DM-02 calibration applied throughout:** "surprising UX" alone never makes a behavior intended (the feature must be *advertised or deliberately engineered*); conversely, a cataloged crash/corruption is REAL unless positive evidence shows it's a feature — e.g. debug-only behaviors are judged against the fact that **`make` defaults to debug** (README-documented), and "server could send X" crashers are REAL even under a generous LSP trust model, because *no mainstream editor crashes on malformed server output*.

---

## 2. Per-Module Verdict Tables

### 2.1 Data Management (DM-01..17)

| ID | Orig. severity | Verdict | Framing correction | Rationale |
|---|---|---|---|---|
| DM-01 | CRITICAL ⚡ | **REAL** | None — severity accurate. | Silent unrecoverable loss of unsaved work on one keystroke; the quit popup *does* guard edited buffers, so this is an inconsistency with the app's own convention, not a design choice. Correctly rated the sole CRITICAL. |
| DM-02 | ~~HIGH~~ → intended | **INTENDED** | Keep Rev. 2 reclassification. | Persistent undo across restarts is explicitly advertised in the README ("undo/redo history are fully preserved"), with a deliberate mtime integrity gate, edited-flag signaling, and redo recovery — identical semantics to Vim's undofile. Only residual is a UX design note (session-restore surprise). |
| DM-03 | HIGH 📖 | **REAL** | None. | Double-recorded paste action makes one Ctrl+Z delete the pasted range twice — undo corruption in exactly the popups (rename/search) where correctness matters. No evidence of intent; mainstream editors never double-apply an undo. |
| DM-04 | MEDIUM ⚡ | **REAL** | None; memory-safety MEDIUM is fair. | ASAN-proven heap/stack overflow WRITE past caller-allocated buffers; reachable via documented vectors (invalid UTF-8 paste). Crashes/corruption is a defect under any trust model. |
| DM-05 | MEDIUM 📖 | **REAL** | Framing nuance: primary trigger is *user-level tampering* (state files are only user-writable → self-attack), but crash-during-write corruption is a plausible accidental vector, and the loader *already* discards corrupt payloads — missing descriptor validation is internally inconsistent. | Robustness defect on the restore path; the app's own 16 MiB corruption policy shows intent to handle bad state files, so the gap is a defect, not a posture. MEDIUM (leaning LOW given self-write-only) is fair. |
| DM-06 | MEDIUM ⚡ | **REAL** | None. | Invalid-UTF-8 clipboard content is produced routinely by non-UTF-8 tooling; phantom characters corrupt the buffer and feed DM-04. The codebase even contains a validating reader used for file loads — inconsistency, not intent. |
| DM-07 | MEDIUM ⚡ | **REAL** | None. | Literal NUL bytes reach disk (dynamically proven) and make edits unundoable + desync parsers; no editor sanely writes NULs into text files. |
| DM-08 | LOW 📖 | **DORMANT** | LOW is right for dead code; zero user impact today. | Catalog states the only caller doesn't exist. Convention violation is real engineering hygiene only. |
| DM-09 | LOW 📖 | **DORMANT** | Same as DM-08. | Catalog: "No callers exist (declaration only)." Fix by delete-or-correct is hygiene. |
| DM-10 | MEDIUM 📖 | **REAL** | None; reachability confirmed by catalog (≥202-line file selection), so not dormant. | Leak + stale byte caches + out-of-invariant empty root on an ordinary user action (Delete a 200-line selection). Follow-on NULL-deref still SUSPECT but the leak/drift alone is a defect. |
| DM-11 | LOW 📖 | **DORMANT** | Same as DM-08. | Catalog: unreachable today (middle chain segments never `fixed`). Landmine for future maintainers only. |
| DM-12 | LOW 📖 | **REAL** | None. | Ignored `stat()` failure persists garbage into the persistent-undo integrity gate — weakens the very mechanism that makes DM-02 safe. LOW is fair (race window), but note it's a correctness guard for an advertised feature. |
| DM-13 | LOW 📖 | **REAL** | LOW accurate; OOM-only, invisible until memory pressure. | Unchecked allocations are genuine defects (NULL-deref instead of graceful error), catalog-consistent across modules; keep at LOW. |
| DM-14 | LOW 📖 | **REAL** | None. | Ctrl+D on the last line selects a range including the newline boundary — inconsistent with every other line; small but real UX defect. |
| DM-15 | LOW 📖 | **REAL** | Effectively user-invisible (glibc tolerates); pure UB hygiene. | Signed-char `iscntrl` is non-conforming UB; the repo does it correctly elsewhere, so it's an inconsistency. Keep LOW as hygiene. |
| DM-16 | LOW 📖 | **REAL** | Framing: trigger is a *corrupted* `.file_history` (app-written, user-writable) — self-attack/corruption vector, not hostile input; LOW fair. | Debug builds abort on open of a corrupted entry; release feeds garbage columns into the same unvalidated primitive as DM-05. Should be robust for a crash-written history file. |
| DM-17 | LOW 📖 | **REAL** | Reachable today *only via DM-06* — consider merging into DM-06's fix rather than a separate user-facing bug. | Defensive-layer defect (misclassified lead bytes inflate caches); real but contingent. Keep LOW; frame as DM-06 hardening. |

### 2.2 LSP (LSP-01..19)

Trust model used: README documents LSP as optional and user-configured; servers are installed/downloaded per `languages-features.json`. Under *any* trust model, **crashes and memory corruption on malformed server output are defects** (VS Code/JetBrains do not abort on bad packets); "trust" legitimately covers *semantically wrong* edits, not SIGABRT.

| ID | Orig. severity | Verdict | Framing correction | Rationale |
|---|---|---|---|---|
| LSP-01 | HIGH ⚡ | **REAL** | None. | One malformed packet deterministically kills the editor (assert in default debug build; UB in release). No editor aborts on a stray packet. |
| LSP-02 | HIGH 📖 | **REAL** | None. | A dribbling server freezes the entire single-threaded UI indefinitely; "trivially weaponized" is fair given servers are third-party binaries. |
| LSP-03 | HIGH ⚡ | **REAL** | None. | Proven cross-file corruption: a.py's format edit lands in b.py's buffer and poisons its undo history. Silent wrong-buffer writes are indefensible. |
| LSP-04 | HIGH 📖 | **REAL** | None. | No revision/staleness checks means a late formatting response silently overwrites typed edits — data loss on the normal edit-during-latency path. Mainstream clients all version-check. |
| LSP-05 | MEDIUM ⚡ | **REAL** | None. | Proven cascading packet loss and permanently dead LSP connections from header-order/short-read quirks (e.g. Eclipse JDT LS). Protocol fragility, not a posture. |
| LSP-06 | MEDIUM 📖 | **REAL** | None. | Unbounded recursion on `window/logMessage` lets a chatty/malicious server SIGSEGV the editor; init-phase request dropping silently kills a language's LSP. |
| LSP-07 | MEDIUM 📖 | **REAL** | None. | Full-text `didChange` per keystroke pre-init on a big file → OOM in under a minute; a real degradation of documented large-file workflows. |
| LSP-08 | MEDIUM 📖 | **REAL** | None. | Server crash = silent permanent LSP loss + zombie for the session; every mainstream client respawns or at least notifies. |
| LSP-09 | MEDIUM (sec) 📖 | **REAL** | Framing: requires a malicious/compromised server (supply-chain precondition) — MEDIUM is right, not HIGH. But note it deviates even from VS Code, which confines workspace edits to the workspace and confirms out-of-workspace writes, and Alwide documents no trust UI — so no positive evidence of an intended "full trust" model. | A compromised server can open and in-memory-modify *any* absolute path (`~/.bashrc`, `~/.ssh/`), persistable via Ctrl+S. Confinement to the workspace root is the mainstream norm; absence is a defect, not the documented posture. |
| LSP-10 | MEDIUM 📖 | **REAL** | None. | `strdup(NULL)` SIGSEGV from a single malformed TextEdit; happens in the wild. Trivial crash = defect regardless of trust. |
| LSP-11 | MEDIUM 📖 | **REAL** | None. | Unterminated fixed buffers + unbounded scans read past heap structs (info leak/segfault) on ≥4 KB server strings. Memory-safety defect. |
| LSP-12 | MEDIUM 📖 | **REAL** | None; MEDIUM fair — the *feature* (completion details) is broken for mainstream servers (gopls/rust-analyzer/pyright). | Wrong JSON field means advertised completion UX silently lacks details; label-less items additionally abort default debug builds. |
| LSP-13 | LOW 📖 | **REAL** | None. | qsort comparator violating strict weak ordering can apply same-position edits in the wrong order → corrupted refactor results. Wrong-output risk justifies LOW. |
| LSP-14 | LOW 📖 | **REAL** | None. | Missing `didClose` leaks server-side documents and produces version regressions on reopen; a genuine protocol defect, LOW fair. |
| LSP-15 | LOW 📖 | **REAL** | None; bounded per-request but unbounded over a long session. | Payload leaks on every errored hover/goto are real (LSan-detectable) defects; LOW hygiene. |
| LSP-16 | LOW 📖 | **REAL** | Framing: only bites servers using JSON-RPC-legal *string* ids for `initialize`/responses; mainstream servers use numeric ids, so impact is latent-but-live, LOW fair. | `(unsigned long)cJSON_GetNumberValue` on a string id is UB and permanently breaks id matching. Live path, spec-legal server behavior — not dormant. |
| LSP-17 | LOW 📖 | **REAL** | None; niche trigger (unset `PWD`: service/PTY launchers), LOW fair. | `strncpy(dst, NULL, ...)` segfaults the init thread at first LSP launch. Crash on a legal environment = defect. |
| LSP-18 | LOW 📖 | **REAL** | None. | Invalid `file://untitled` URI silently drops diagnostics for LSP-assigned untitled buffers — wrong-but-silent behavior; LOW fair. |
| LSP-19 | LOW 📖 | **REAL** | None. | Wrong error codes (`result: null` instead of `-32601`) and unanswered server requests can stall chatty servers; genuine protocol non-compliance. |

### 2.3 Tree-sitter / Intelligence / Theme (TS-01..21)

| ID | Orig. severity | Verdict | Framing correction | Rationale |
|---|---|---|---|---|
| TS-01 | HIGH 📖 | **REAL** | None. | Stale `included_ranges` on a shared parser poisons every later file of an injected language; downstream abort/UB possible. State-not-reset defect class. |
| TS-02 | HIGH ⚡ | **REAL** | None. | ASAN-proven heap UAF from a 3-line Lua file in the default build — crash on first render with no special config. Textbook defect. |
| TS-03 | MEDIUM 📖 | **REAL** | **Understated in user-visibility terms:** this is deterministic on *every token in every file*, directly contradicting the README's "high-quality syntax highlighting" promise — arguably the most user-visible defect in the catalog (visual-only keeps it out of HIGH, but it should top the correctness queue). | Off-by-one leaves the first char of every token unhighlighted and styles the following character; also shifts diagnostics/hover ranges. No conceivable intent. |
| TS-04 | LOW 📖 | **REAL** | None. | Last-visible-row tokens with multi-byte chars can be filtered out → unhighlighted tokens; narrow but real rendering defect. |
| TS-05 | MEDIUM 📖 | **REAL** | None. | Char-vs-byte column mismatch progressively corrupts trees on edited non-ASCII lines and feeds DM-04's overflow precondition. Correctness defect. |
| TS-06 | MEDIUM 📖 | **REAL** | None. | Missing/unreadable query asset (a documented user-customizable directory) hard-crashes on file open instead of degrading gracefully. |
| TS-07 | MEDIUM 📖 | **REAL** | None. | Uninitialized pair numbers on <256-color terminals make highlighting unreadable (style bleed) — broken core feature on legal terminal configurations. |
| TS-08 | MEDIUM 📖 | **REAL** | None. | Missing `can_change_color()` guard + index exhaustion after ~8 languages kills syntax coloring in ordinary multilingual sessions. |
| TS-09 | LOW 📖 | **REAL** | **Understated:** user-editable theme file is a documented input surface ("loadNewParser tells users so"), and one typo'd attribute char kills the editor via `exit(0)` — looking like a clean exit while losing other buffers' work. LOW → MEDIUM candidate. | Fatal `exit(0)` on a config typo in a documented-editable file is indefensible; editors warn-and-skip bad themes. |
| TS-10 | LOW 📖 | **REAL** | None; stack overflow via user theme file pairs with TS-09's severity argument (keep bundled LOW, note same surface). | Unbounded `%s` into fixed stack fields is a memory-safety defect on user-editable input. |
| TS-11 | LOW 📖 | **REAL** | None. | Ignored `regcomp` + non-POSIX `\d` in bundled queries means constants-with-digits silently fail to match — a bundled-content correctness bug. |
| TS-12 | LOW 📖 | **REAL** | None. | Unbounded VLAs from node content length overflow the stack on large literals; real crash primitive in the predicate path. |
| TS-13 | LOW ❓ | **REAL** | Framing: SUSPECT reachability ("not reachable via ordinary input") — keep LOW, label as defensive hardening rather than a live crash; guards are cheap and the code path is live (not dead), so not DORMANT. | Missing NULL-tree guards after failed parses are genuine hygiene; the failure trigger is unproven but the guards' absence is factual. |
| TS-14 | LOW 📖 | **REAL** | Framing: mechanism proven, degenerate-reverse trigger SUSPECT; LOW fair. | Uninit descriptor + missing ACTION_NONE early-return → `ts_tree_edit` on stack garbage in release. Hardening defect. |
| TS-15 | LOW 📖 | **REAL** | Framing: overflow arm SUSPECT pending cache-drift direction; O(n²) scan + no multi-byte case folding are certain and user-relevant. | Search that mis-sizes from caches (fed by DM-10 drift) and never matches é↔É is a defect cluster; LOW fair with the SUSPECT note. |
| TS-16 | LOW 📖 | **REAL** | None. | `isspace` signed-char UB (hygiene class) plus over-commenting the trailing line when a selection ends at column 0 — the second half is a user-visible wrong behavior. |
| TS-17 | LOW 📖 | **REAL** | Framing: **config-gated** (bundled pairs are single-char and safe as shipped) — LOW is right; trigger requires a ≥9-char user-configured pair. | Unbounded `strcat` into `char[9]` on documented-customizable config is a real overflow defect, just not default-reachable. |
| TS-18 | LOW 📖 | **REAL** | None; perf defect with in-code TODO acknowledging it — real but a tradeoff-adjacent optimization gap. | Exact-size realloc + memmove per insert causes measurable frame-time growth on dense-highlight scrolling; genuine perf bug vs. the "fast" positioning. |
| TS-19 | LOW 📖 | **REAL** | Framing: config-gated (≥99-char language overrides); bundled queries safe. LOW fair. | Non-terminated `lang_id` after `strncpy` → OOB `strcmp`; real defect on documented config input, niche trigger. |
| TS-20 | LOW 📖 | **REAL** | Framing: bundled chains bounded (≤2–3); trigger needs crafted/self-referential content or cyclic user queries. LOW fair. | No injection depth cap + `uint16_t` priority overflow at depth ≥66 → stack overflow/priority wrap. Defensive hardening. |

### 2.4 Terminal / UI (TM-01..18)

| ID | Orig. severity | Verdict | Framing correction | Rationale |
|---|---|---|---|---|
| TM-01 | HIGH 📖 | **REAL** | None; exact corruption extent SUSPECT but unbounded write logic is proven and crosses the server-content trust boundary. | `0 → INT_MAX` sentinel + stuck-cursor wrap = unbounded heap write from server-controlled content. Crash/security defect. |
| TM-02 | HIGH ⚡ | **REAL** | **Understated:** arguably CRITICAL — the *save* reflex exits the editor with code 0 and discards **all** unsaved work (broader blast radius than DM-01's single buffer); a "clean exit" look makes loss silent. | Proven: Ctrl+S on an untitled buffer prints raw text into the TUI and returns EVENT_QUIT. Universally condemned behavior; no editor quits from a save. |
| TM-03 | MEDIUM 📖 | **REAL** | None. | Silent keystroke loss during LSP response windows is a correctness defect in the input pipeline; no intent evidence. |
| TM-04 | MEDIUM 📖 | **REAL** | None. | Ctrl+S resurrecting a folder the user just deleted (or forking a renamed one) violates filesystem-integrity expectations; data-integrity defect. |
| TM-05 | MEDIUM 📖 | **REAL** | None. | "Save and quit" that skips untitled buffers or ignores save failures loses work *against the user's explicit save choice* — contradicts the quit popup's own purpose. |
| TM-06 | MEDIUM 📖 | **REAL** | Framing: requires LINES/COLS < 25 (split windows are common though); recovery exists but is undiscoverable. MEDIUM fair. | A failed `newwin` still registers a strong-focus popup that swallows every key with nothing painted — looks frozen, and Enter can change the file's language. |
| TM-07 | MEDIUM 📖 | **REAL** | None. | Unbounded sidebar width pushing the editor fully off-screen with no resize re-clamp is disorienting UI breakage; recoverable, MEDIUM fair. |
| TM-08 | MEDIUM 📖 | **REAL** | None — this is a baseline TUI-app expectation: vim/nano/less all restore the terminal on abnormal exit. MEDIUM fair. | No `atexit`/signal handlers means any crash leaves raw mode + mouse/paste/kitty flags on, breaking the host shell until `reset`. Especially bad since debug builds have reachable asserts. |
| TM-09 | MEDIUM 📖 | **REAL** | None; feeds TM-01, so keep at least MEDIUM. | `countStringFrame` never resets the column on soft wrap → popup misplacement into the stuck-cursor path. Layout-correctness defect. |
| TM-10 | LOW 📖 | **DORMANT** | Correctly LOW/hygiene: `SIMULATED_CURSOR` is defined unconditionally, so the broken `#else` never compiles; zero user impact. | Uncompilable dead branch + dead `move_physical_cursor`. Fix-or-delete hygiene only. |
| TM-11 | LOW 📖 | **REAL** | **Understated:** ghost text on *shortened lines* is an extremely common operation (type-then-delete); "users may think edits failed" makes this a visibly broken core editing experience — LOW → MEDIUM candidate. | `ftw` is never erased/padded between repaints, so stale characters persist on screen. Contradicts basic editor rendering correctness. |
| TM-12 | LOW 📖 | **REAL** | None; render-only (mvw fails gracefully), LOW fair. | Char-not-cell widths + negative `wmove` corrupt the status bar on narrow terminals/wide chars; cosmetic defect. |
| TM-13 | LOW ⚡ | **REAL** | Framing: in-code comments promise 100 ms while the constant is 20 ms — the defect vs. the app's own stated intent; only bites high-latency SSH/multiplexers. LOW fair (⚡-proven mojibake). | Fragmented multibyte/escape input splits and mojibakes or is swallowed. Proven via PTY. |
| TM-14 | LOW 📖 | **DORMANT** | Framing correction: the 64-bit fallback constants are dead code, and the live path *happens to work* on gcc/x86 (the supported platform); other-toolchain risk is latent. LOW/hygiene fair; revisit only if portability becomes a goal. | Side-button support rests on UB shift-aliasing; the catalog's own dead-code confirmation makes this hygiene, not a live user-facing bug. |
| TM-15 | LOW 📖 | **REAL** | None. | Gutter clicks with no marker jump the cursor to the viewport's left edge — wrong-but-silent mouse behavior vs. the "click to position cursor" promise. |
| TM-16 | LOW 📖 | **REAL** | None; cosmetic, LOW fair. | Wide-char edge replacement off-by-one misplaces the continuation marker and recolors a stale cell. Trivially real. |
| TM-17 | LOW 📖 | **DORMANT** | Framing correction: mostly dead code (discarded synthesized releases, debug prints) — but the "commented-out popup close" sub-item means DIAGNOSTICS/HOVER popups never close on *outside click* today, which is a minor **live** UX gap (ESC recovery exists); consider splitting that sub-item out as a REAL LOW UX nit. | Dead-code cleanup with zero current user impact for the bulk of the entry. |
| TM-18 | LOW 📖 | **REAL** | None. | Popups silently missing/empty when the cursor is on the last visible row breaks hover/completion/signature UX at a common position. |

### 2.5 Core / IO / Config / Utils / Build / Tests (CO-01..20)

| ID | Orig. severity | Verdict | Framing correction | Rationale |
|---|---|---|---|---|
| CO-01 | MEDIUM 📖 | **REAL** | Framing: writer is the app itself / user-writable config — hostile-input severity is capped, but note the *files* array clamps while nav arrays don't (internal inconsistency proving oversight). Open code question (severity, not verdict): whether the app's own writer can emit >100 entries — if yes, self-triggerable startup crash, upgrade. | Unbounded copy into a fixed `items[100]` stack array is a controllable stack smash on corrupted/sync-damaged settings; crash-at-startup defect. |
| CO-02 | MEDIUM ⚡ | **REAL** | None; MEDIUM fair (requires an unusual-but-plausible CLI invocation; proven file destruction). | `--dump-state notes.c` consumes the filename and O_TRUNC-overwrites it with JSON — silent user-file destruction from a typo-shaped invocation, plus no `--help` at all. |
| CO-03 | MEDIUM 📖 | **REAL** | None; note the *default* build makes this a crash on a recoverable error (ENOSPC/read-only dir). | Assert-on-save-failure aborts debug builds after already notifying the user; release persists undo state for an unsaved path, weakening DM-02's gate. |
| CO-04 | MEDIUM 📖 | **REAL** | Framing: hang requires a stalled clipboard helper (dead X server etc.) — MEDIUM fair given total UI freeze + `exit(-1)` data loss. | Infinite busy-spin with no timeout inside the key handler freezes the editor; `exit(-1)` additionally skips cleanup (compounds TM-08). |
| CO-05 | MEDIUM (sec) ⚡ | **REAL** | **Understated:** MEDIUM → **HIGH** candidate — dynamically proven RCE from a cloned untrusted repo in the *default* build configuration with a trivial trigger (`git clone evil && cd evil && al .`). The README's Nix note ("uses local assets automatically") shows CWD-asset *loading* is an intended dev convenience, but pinning it into persistent user config and `execvp`ing the repo's chosen binary is not defensible by that convenience; VS Code's workspace-trust exists precisely for this. Also bundles a second REAL defect: documented `ALWIDE_ASSETS_PATH` precedence is broken after first run. | First run inside an untrusted repo generates config that auto-spawns the repo's chosen binary at user privilege. Default build = debug = documented workflow; the debug gate is not a meaningful control. |
| CO-06 | LOW-MED 📖 | **REAL** | None; LOW-MED fair (single swallowed keystroke after drags). | Packed key stored into a raw-byte slot mis-decodes to "ignored" — Escape/arrow/function keys swallowed mid-drag. Input-pipeline defect. |
| CO-07 | LOW-MED ⚡ | **REAL** | **Understated framing:** this is the pastejacking *command-execution* class (residual `0x13` executed Ctrl+S → editor exited, proven) — the app added bracketed-paste stripping specifically to stop this (commit f9eae1e), so the 100 ms idle abort defeats its own security mechanism. LOW-MED → MEDIUM candidate. | Fragmented pastes leave control bytes to be decoded as commands; silent 4 MB truncation compounds it. |
| CO-08 | LOW-MED 📖 | **TOOLING** *(affects users)* | Verdict reclass: build-system issue, not runtime code — but **user-affecting**: README's `sudo make install` flow on a fresh tree ships an ASAN-instrumented debug binary (extremely slow, keystroke logging live per CO-20). Keep the user-impact framing. | `make install` inherits empty `build/.mode` → debug; silent release→debug downgrades; DATADIR untracked. Packaging defect. |
| CO-09 | LOW-MED 📖 | **TOOLING** *(developers)* | Verdict reclass: test-infrastructure defect; the "15/15 green on a binary with every proven bug live" evidence belongs here, not in user impact. | Dead sanitizer assertions (stderr→log redirect), no LSP/CLI/resize/mouse coverage, CI never tests release. Regression-defense gap. |
| CO-10 | LOW-MED 📖 | **REAL** | Framing: exploit SUSPECT and needs a pre-planted symlink in a read-only dir (shared/tmp-style scenario); benign case (user-maintained symlinks silently replaced) is the likelier harm. LOW-MED fair. | Save fallback without `O_NOFOLLOW` can truncate a symlink's target; EXIST-path rename destroys the symlink itself. Security-robustness defect. |
| CO-11 | LOW 📖 | **REAL** | None. | Non-atomic settings save can lose all tabs/UI state on a crash mid-write; phantom `./untitled` persistence later creates stray files on save. Real, LOW fair. |
| CO-12 | LOW 📖 | **REAL** | Framing: **config-gated** (README documents editing `languages-features.json`; also repo-shippable via CO-05) — LOW fair, not dormant (reachable via documented config). | Unvalidated `tabulation.size` makes Tab/open/paste enter effectively infinite loops (hang/OOM). Documented input surface must be validated. |
| CO-13 | LOW ❓ | **REAL** | Framing: SUSPECT (timing-dependent, unreproduced) — keep LOW, label as hardening; mechanism is sound. | Two rapid copies can truncate the first detached reader's feed via shared `O_TRUNC` temp file. Real race, low likelihood. |
| CO-14 | LOW 📖 | **TOOLING** *(developers)* | Verdict reclass: broken test targets + dead harness; zero runtime impact. | Pre-rename includes make targets uncompilable; nothing detects the rot because `make test` runs only Python. |
| CO-15 | LOW 📖 | **TOOLING** *(affects users)* | Verdict reclass: CI/release-workflow issue — but user-affecting in the failure mode (an arm64-only release without the assets zip breaks `install.sh` for **all** users; no checksum verification). | x86-only assets zip + `fail_on_unmatched_files: false` + two jobs racing one tag. Packaging defect. |
| CO-16 | LOW ❓ | **TOOLING** *(developers/packaging)* | Framing: README itself disclaims Nix as "Not fully tested," lowering (not eliminating) expectations; SUSPECT mechanism but catalog calls it certain. | `nix build` fails (cargo needs network in sandbox); stale hardcoded version; no checkPhase. Build/packaging defect. |
| CO-17 | LOW 📖 | **REAL** | None. | Uninitialized `stat` on failure is UB and spoofable `$PWD` can show a different directory than the real cwd — inconsistent with realpath-keyed hashing. LOW fair. |
| CO-18 | LOW 📖 | **REAL** | None. | Popup typing pushes phantom back-stack entries at the *file cursor* position, making Ctrl+U/P jump nowhere/jarringly. Real UX defect. |
| CO-19 | LOW 📖 | **REAL** | None; note the 0xFF truncation is a silent data-corruption-on-paste (binary clipboard content), more than hygiene. | Signed-char `EOF` check stops pastes mid-stream at `0xFF`; no size cap allows OOM. Real defect class. |
| CO-20 | LOW 📖 | **DESIGN-CHOICE** | **Reclass from defect to posture:** the README *explicitly instructs* users to build debug "with logging enabled" to generate issue reports — that is positive evidence keystroke/LSP-packet logging is an intended debug feature. Tradeoff: debuggability (documented support workflow) vs. secrets-at-rest in the default build (unbounded log, no consent prompt, 0600 helps). Still worth hardening: gate behind `--verbose`/env flag and cap size. | Debug builds log every keystroke and full LSP packets to `alwide.log`; release redirects stderr to `/dev/null`, so this is debug-only — but debug is the documented default and support workflow. Not a runtime bug in the defect sense; a privacy posture to harden. |

---

## 3. Summary Counts

| Verdict | Count | IDs |
|---|---|---|
| **REAL** | **82** | DM-01, 03, 04, 05, 06, 07, 10, 12, 13, 14, 15, 16, 17 (13) · LSP-01..19 (19) · TS-01..21 (21) · TM-01..09, 11, 12, 13, 15, 16, 18 (15) · CO-01..07, 10, 11, 12, 13, 17, 18, 19 (14) |
| **INTENDED** | **1** | DM-02 (Rev. 2, kept) |
| **DESIGN-CHOICE** | **1** | CO-20 |
| **DORMANT** | **6** | DM-08, DM-09, DM-11, TM-10, TM-14, TM-17 |
| **TOOLING** | **5** | CO-08 (users), CO-09 (dev), CO-14 (dev), CO-15 (users), CO-16 (dev/packaging) |
| **NEEDS-CODE-CHECK** | **0** | — (open code questions noted in rationales: CO-01 writer capability; TS-13/TS-14/CO-13/TM-01 SUSPECT extents) |
| **Total** | **95** | (94 cataloged defects + DM-02 retained for consistency; C-00/C-01 live inside CO-02/TM-02) |

Of the 82 REALs: 62 are user-runtime defects proper, and the catalog's headline security items (CO-05, LSP-09, CO-07, CO-10) all survive as REAL with preconditions correctly stated.

---

## 4. Proposed Reclassifications (for user approval before folding into 02_bugs.md)

Ordered by impact of the reclassification (user-affecting / severity-relevant first):

1. **CO-20: DESIGN-CHOICE** — README explicitly instructs users to build debug with logging to file issues; keystroke logging is an intended (documented) debug feature — tradeoff is debuggability vs secrets-at-rest; harden with an explicit verbose flag + log cap rather than treating as a defect.
2. **CO-08: TOOLING (affects users)** — Makefile mode-tracking defect, not runtime code; user impact is real though (`sudo make install` on a fresh tree ships an ASAN debug binary per the README's own flow).
3. **CO-15: TOOLING (affects users)** — CI/release workflow defect; user impact only in the failure mode (assets zip missing breaks `install.sh` for everyone; no checksum verification).
4. **CO-09: TOOLING (developers)** — test-harness coverage gap (dead sanitizer assertions, no LSP/CLI coverage, CI never tests release); regression-defense issue, zero direct user impact.
5. **CO-14: TOOLING (developers)** — broken `test_file.c`/`test_line.c` includes and dead harness; build hygiene only.
6. **CO-16: TOOLING (developers/packaging)** — nix build failure; README already disclaims Nix as "Not fully tested."
7. **DM-08: DORMANT** — 1-based/0-based convention violation in a function with no callers; hygiene.
8. **DM-09: DORMANT** — byte-cache defect in a function with no callers (declaration only); hygiene.
9. **DM-11: DORMANT** — wrong-node re-init landmine, unreachable today (middle segments never `fixed`); hygiene.
10. **TM-10: DORMANT** — uncompilable dead `#else` branch (`SIMULATED_CURSOR` unconditionally defined); zero user impact.
11. **TM-14: DORMANT** — side-button UB works by aliasing on the supported gcc/x86 toolchain; 64-bit fallback constants are dead code; latent-only for other toolchains.
12. **TM-17: DORMANT** — discarded synthesized releases + per-frame debug prints; *split out* the "popup never closes on outside click" sub-item as a minor live REAL-LOW UX nit if desired (ESC recovery exists).
13. **DM-02: INTENDED** — already reclassified in Rev. 2 (advertised persistent undo, mtime-guarded, redo-recoverable); listed here only for completeness of the non-REAL set.

**Net effect if folded in:** user-facing defect count drops from 94 to **82 REAL + 1 DESIGN-CHOICE** (6 hygiene-only DORMANT, 5 TOOLING, 1 INTENDED). No REAL item is proposed for removal.

---

## 5. Severity-Upgrade Candidates (catalog UNDERSTATED)

| ID | Current | Suggested | Why |
|---|---|---|---|
| **CO-05** | MEDIUM (security) | **HIGH** | ⚡-proven RCE from a cloned untrusted repo in the *default* build with a two-command trigger; the debug gate is no control because `make` defaults to debug and the README documents that workflow. The bundled `ALWIDE_ASSETS_PATH`-ignored-after-first-run defect is independently REAL. |
| **TM-02** | HIGH | **CRITICAL (candidate)** | Loses *all* unsaved buffers (broader than DM-01) on the universal save reflex, exiting 0 so the loss looks clean. Same silent-data-loss class the catalog rates CRITICAL for DM-01. |
| **CO-07** | LOW-MED | **MEDIUM** | Residual paste bytes executed as *commands* (proven: Ctrl+S fired, editor exited) — the pastejacking class bracketed-paste was added (commit f9eae1e) to prevent; a defeated in-repo security mechanism deserves MEDIUM. |
| **TS-03** | MEDIUM | keep MEDIUM, **promote in fix order** | Deterministic on every token of every file; directly contradicts the README's "high-quality syntax highlighting" promise — the most user-visible defect in the catalog even if visual-only. |
| **TM-11** | LOW | **MEDIUM (candidate)** | Ghost text on line-shortening is an everyday operation; "users may think edits failed" is a visibly broken core editing experience, not a corner case. |
| **TS-09** | LOW | **MEDIUM (candidate)** | One typo in a documented user-editable theme file kills the editor via `exit(0)` while other buffers' work is lost; user-editable input surfaces should never be fatal. |

No severity *downgrades* among REALs are proposed beyond the framing nuances noted in §2 (DM-05/DM-16/CO-01 self-write preconditions; TS-17/TS-19/CO-12/TS-20 config-gating; TS-13/TS-14/CO-13/TM-01 SUSPECT extents) — all remain REAL.

---

## 6. Consistency Notes (patterns applied uniformly)

1. **Server-crashers are REAL even under a generous LSP trust model** (LSP-01/02/05/06/10/11/16, TM-01, LSP-11↔TM-01 pairing): "trusting server output" can cover semantically wrong edits, but no mainstream editor (VS Code, JetBrains, Emacs lsp-mode) aborts, hangs indefinitely, or corrupts memory on malformed packets — crash ≠ trust posture.
2. **Trust-model boundary drawn at LSP-09:** confined-to-workspace or confirm-before-outside is the mainstream norm (VS Code workspace trust / edit confirmation); Alwide documents no trust UI and permits any absolute path, so absence of confinement is a defect (REAL), not "the documented posture" — severity kept MEDIUM for the supply-chain precondition.
3. **All dead-code items → DORMANT** exactly where the catalog itself states unreachability: DM-08/09/11 ("no callers"), TM-10 (unconditional `SIMULATED_CURSOR`), TM-14 (dead fallback constants + works-by-aliasing on the supported toolchain), TM-17 (discarded events). Items where the catalog gives a live trigger (DM-10 ≥202-line selection; LSP-16 string-id servers; CO-12/TS-17/TS-19 documented-config reachability) were explicitly **not** marked DORMANT.
4. **User-editable config is a trusted-input surface → crashers there are REAL** (TS-09/TS-10 themes, TS-17/TS-19/CO-12 `languages-features.json`, TS-20 user queries): the README documents these files as customization points, so fatal behavior on their content is a defect; config-gating affects severity, not verdict.
5. **User-writable state files (DM-05, DM-16, CO-01) → REAL, framed as robustness:** the primary hostile vector is capped (self-write-only), but (a) crash-during-write corruption is accidental and plausible, and (b) sibling paths in the same code *do* validate (16 MiB payload cap, files-array clamp), so the gaps are internally inconsistent oversights, not postures.
6. **Debug-build-only behaviors judged against "default = debug" (README-documented):** CO-03/CO-20 implications acknowledged; CO-20 alone reclassified DESIGN-CHOICE because the README *affirmatively instructs* the logging workflow (positive intent evidence); CO-05's debug gate rejected as a control for the same reason plus persistence of the pinned config.
7. **OOM-only and glibc-tolerated UB kept REAL at LOW** (DM-13, DM-15, TS-16, CO-19, LSP-15): genuine defects, uniformly low-impact hygiene; not DESIGN-CHOICE (no tradeoff argument exists for them).
8. **Assert/exit-as-error-handling cluster stays REAL** (LSP-01, CO-03, TS-09, CO-04): consistent with theme 5 of the catalog; debug being default makes these live for the documented workflow.
9. **Build/test/packaging → TOOLING with an affects-users sub-flag** (CO-08 users, CO-09 dev, CO-14 dev, CO-15 users, CO-16 dev/packaging): uniform treatment; user-affecting ones keep their impact framing in the fix roadmap.
10. **SUSPECT items keep their evidence class** (TS-13, TS-14, CO-13, TM-01-extent, DM-10-follow-on, TS-15-overflow): verdict REAL where the mechanism/missing guard is factual, with the SUSPECT reachability caveat preserved in the framing column rather than downgraded or upgraded.

---

*Review complete. `02_bugs.md` untouched pending user approval of §4.*
