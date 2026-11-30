# G4 — Live Binance Integration: Design (v1.1)

**Status: DESIGN, awaiting approval. No source has been modified.
v1.1: CR-3 expanded with the exact RFC 6455 scope, dependency
enumeration, and test requirements; CR-4 withdrawn (timing moved
outside the frozen path); cross-references updated to
G4_ANCHOR_PROTOCOL.md v1.1.**
Owner document for the G4 implementation, together with
`G4_ANCHOR_PROTOCOL.md`, `G4_ACCEPTANCE.md`, `G4_IMPLEMENTATION_PLAN.md`,
`G4_RISK_REGISTER.md`. The frozen contracts remain `SPEC_v1.2.md`,
`M3_DESIGN.md`, `M3_LIVE_DESIGN.md`; wherever this document speaks of
endpoints, transports or tooling it does so *additively* — every frozen
contract of the M3 core, connector, and log formats is preserved exactly.

Epistemic labels used throughout: **[OBSERVED]** = measured from this
environment on 28–30 Nov 2026; **[DOC]** = official Binance behavior as
recorded in the frozen design docs (re-verified empirically at smoke
time); **[ASSUMPTION]** = design assumption, listed with its risk entry.

## 1. Formal change addendum (CR-1/CR-2 approved; CR-3 proposed; CR-4 withdrawn)

### CR-1 (APPROVED) — Endpoint substitution

**Observed [OBSERVED]:** `api.binance.com`, `api1.binance.com`,
`stream.binance.com:9443/443`, and `testnet.binance.vision` all return
HTTP 451 (restricted location) from this environment. Binance's official
market-data-only mirror endpoints respond:

| Role | Endpoint | Evidence |
| --- | --- | --- |
| REST snapshots | `https://data-api.binance.vision` | ping 200 (~0.55 s); `depth?limit=1000` 200 (1000×1000 levels, 64 KB, ~0.8 s); `depth?limit=5000` 200 (5000×5000, 320 KB, ~1.2 s); `exchangeInfo` 200 |
| WebSocket | `wss://data-stream.binance.vision:9443/ws/<stream>` | WS upgrade accepted (HTTP 101); live `btcusdt@depth@100ms` frames received with exact frozen shape (`e/s/U/u/E/b/a`), continuity `U_next = u_prev+1` observed |

Paths and stream names are identical to the main endpoints; the mirrors
are official Binance services for public market data. **Substitution
must not alter:** diff sequencing, snapshot semantics, L2Book behavior,
canonical event-log format, replay behavior, or matching-engine lifecycle
accounting — it is a host-name change only, recorded here. All G4 runs
record the endpoints actually used in `meta.json`.

### CR-2 (APPROVED) — Smoke test replaces testnet shakeout

The testnet is 451-blocked here, so the planned testnet shakeout is
replaced by a short (≤ 10 min), read-only mainnet-mirror smoke session
per symbol that must demonstrate: REST snapshot retrieval; WS
subscription; message parsing; initial synchronization (≥ 1 covering
event applied); continuous sequence handling (≥ 2 consecutive applied
events with `U == prev_u+1`); clean shutdown and artifact flushing. **A
smoke test is not G4 acceptance and is never reported as one.** No order
placement, no private endpoints, no keys, no trading.

### CR-3 (PROPOSED, pending owner acceptance) — Transport shells over OpenSSL

`M3_LIVE_DESIGN.md` §4 names libcurl / Boost.Beast as example shell
technologies. [OBSERVED] This environment has neither development
package (no `curl/curl.h`, no Boost) but does have OpenSSL headers
(`/usr/include/openssl/ssl.h`), g++ 13.3, CMake 3.28. The frozen contract
in §4 is the *interface* ("both shells are stateless translators"), not
the library. Proposal: implement both shells in C++ directly over
OpenSSL sockets (TLS). Recorded as a technology substitution, not an
interface change.

**Exact RFC 6455 client scope (nothing more is implemented):**

* **Handshake (RFC 6455 §4):** HTTP/1.1 `GET` upgrade with `Upgrade:
  websocket`, `Connection: Upgrade`, `Sec-WebSocket-Key` (16 random
  bytes, base64), `Sec-WebSocket-Version: 13`; verify the server's
  `101`, `Upgrade: websocket`, and `Sec-WebSocket-Accept` (SHA-1 +
  base64 of key + GUID `258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
  before any frame is read. Handshake failure = connection failure.
* **Framing (RFC 6455 §5):** FIN/RSV/mask-bit/opcode parsing; 7-bit,
  16-bit, and 64-bit extended payload lengths; client→server frames
  **always masked** with a fresh random key (RFC requires it); server
  frames must be **unmasked** (a masked server frame is a protocol
  error). No RSV bits set (no extensions negotiated) — any set RSV bit
  is a protocol error → disconnect/reconnect.
* **Opcodes:** text (0x1, the only data class expected — depth frames
  are JSON text [DOC]); binary (0x2) surfaced as an error (the venue
  never sends it for depth); ping (0x9) → reply pong (0xA) immediately
  with the same payload; pong received → ignored (sidecar only);
  close (0x8) → reply close, surface disconnect. Continuation frames
  (0x0) are **not** supported: a fragmented message is a protocol
  error → disconnect/reconnect ([ASSUMPTION] single unfragmented text
  frames; verified at smoke; risk entry).
* **Limits:** single frame ≤ 64 KB; zero-length pings/pongs handled;
  no UTF-8 validation in the shell (the frozen strict JSON parser
  rejects invalid input — the shell is a translator, not a validator).
* **Deliberately out of scope:** compression extensions (RFC 7692),
  subprotocol negotiation, multiplexing, custom headers beyond the
  handshake, TLS renegotiation.

**HTTP/1.1 client scope (REST shell):** `GET` only; request headers
`Host`, `Accept: application/json`, `Connection: close`, no cookies,
no auth; response parsing: status line, `Content-Length` bodies only
(no chunked transfer — missing or chunked length = failure; Binance
REST returns Content-Length [OBSERVED]), header scan for `Retry-After`
and `x-mbx-used-weight-1m`, full-body read with short-read detection.

**Dependency enumeration (nothing is silently assumed):** libssl +
libcrypto (OpenSSL ≥ 1.1 for TLS 1.2+ with system CA verification —
[OBSERVED] present with headers), POSIX sockets (`socket`, `connect`,
`send`, `recv`, `getaddrinfo`), glibc, the system CA store, and
OpenSSL EVP SHA-1 + base64 for the handshake accept check. **Not
used, not required, not assumed:** libcurl, Boost (any part), zlib,
any WebSocket library, any third-party JSON library in C++ (the
frozen parser is hand-written), threads in the shells. Acceptance
check at build time: `ldd` on the built binary must show exactly
libssl, libcrypto, libc, libm — recorded in `meta.json`.

**Test requirements for the shells (detailed in G4_ACCEPTANCE.md):**

1. Frame-codec unit tests (no network): all opcodes; every length
   class (0–125, 126–65535, ≥ 65536 boundary at the 64 KB cap);
   masking round-trip correctness; masked-server-frame rejection;
   RSV-bit rejection; continuation/fragmentation rejection; close-code
   echo; ping→pong payload echo; truncation at every header offset.
2. Handshake unit tests: `Sec-WebSocket-Accept` verification with the
   RFC 6455 §4 test vectors plus negative cases (wrong accept, missing
   header, non-101 status).
3. Loopback integration: a test-only WS **server** built from the same
   codec drives the full shell↔connector path, including mid-stream
   disconnects, watchdog firing, and reconnect backoff.
4. Live smoke (CR-2): the loopback-verified client connecting to the
   real mirror for one full session.

### CR-4 (WITHDRAWN) — timing hook on `on_ws_message`

**Evaluation:** the hook is not genuinely necessary. (1) Arrival and
end-to-end local-processing durations are measured exactly by the
**driver wrapping the call** (`steady_clock` timestamps immediately
around `on_ws_message` — outside the frozen connector). (2) The
JSON-parse vs sequencer/apply split is measured **offline** by a
replay-timing tool (`python/replay_timing.py`) that re-runs the frozen
`parse_depth_message` and the frozen sequencer/apply over the captured
`raw.ws` frames on the same host class, producing
`timing_replay.json`; a driver-side duplicate-parse measurement serves
as a live cross-check (labeled approximate). Both routes leave every
frozen source file untouched and keep instrumentation entirely outside
the deterministic processing path.

**Decision: withdrawn — no modification to any frozen component in
G4.** If a later phase ever needs the in-band split, it must be a new
formal CR specifying: exactly why driver-side and replay measurement
are insufficient; default-disabled behavior (compilation flag off by
default, zero runtime cost when off); and the byte-identity proof
(full existing suite + both-fixture determinism + 5-seed replay must
pass unchanged with the hook compiled in, disabled, and enabled, with
artifact comparison).

## 2. Architecture

```
                 +---------------- g4_live (driver) ----------------+
                 |  config, run loop, flush, signals, reports        |
                 |                                                  |
   WsTransportShell   --text frames-->  BinanceConnector (frozen)  |
   (TLS, RFC6455,      on_open/close   | parse / sentinel / log    |
   watchdog, backoff)  notifications   v                          |
                 |                        DiffSequencer (frozen)    |
   RestSnapshotShell <-- fetch_snapshot() via LoggingSource         |
   (TLS, HTTP/1.1,     (start / resync / finalize anchor)          |
   retry, fail-closed)                                             |
                 |  canonical log / trace / final (S/D/B/A, V, F)    |
                 |  raw capture, timing sidecar, conn sidecar       |
                 +--------------------------------------------------+
   Offline (after the run): core replay harness (byte-identical),
   python/independent_l2_ledger.py (independent),
   python/anchor_validator.py (NEW, independent — G4_ANCHOR_PROTOCOL).
```

Key rules binding every component:

1. **Sequencing lives only in `DiffSequencer`.** The shells translate;
   they never buffer-for-sequencing, never decide stale/gap, never log
   to the canonical log. The only buffers that exist are the kernel
   socket buffers and the shell's receive path — transport mechanics,
   not connector state.
2. **Drive order frozen** (`on_ws_connected()` before any message —
   enforced by the connector's abort).
3. **Reconnect is inert** in the deterministic layer; backoff/watchdog
   live in the WS shell and are recorded on the conn sidecar only.
4. **A post-`finalize()` frame never reaches `on_ws_message`.** The
   driver routes post-anchor frames only to raw capture + sidecar
   (this preserves the frozen "one trailing anchor S" log shape — see
   G4_ANCHOR_PROTOCOL §10).
5. **Driver treats any exception escaping the connector as fatal.** A
   failed REST fetch throws out of `start()`/`on_diff()`/`finalize()`
   and leaves the sequencer's previous state intact; the driver must
   immediately flush, mark the run `FAILED_FETCH`, and stop exposing
   the book (frozen fail-closed). No retry-across-invalid continues a
   session: resync retries happen *inside* `RestSnapshotShell` before
   a throw is ever raised.

## 3. WsTransportShell (new: `include/aegis/ws_shell.hpp`, `src/ws_shell.cpp`)

* Connect `wss://data-stream.binance.vision:9443/ws/<symbol-lower>@depth@100ms`
  — one dedicated connection per stream (design §1.7; no multiplexing).
* TLS 1.2+ via OpenSSL `SSL_connect`; SNI = host; certificate verified
  against the system CA store; verification failure = connection
  failure (no insecure fallback).
* RFC 6455 client: handshake (Upgrade/Sec-WebSocket-Key, verify
  `Sec-WebSocket-Accept`), masked client→server frames (we only ever
  send small control frames), unmasked server→client
  text frames; handle **ping** (reply pong immediately), **pong** (ignore),
  **close** (reply close, surface disconnect). Text frames up to 64 KB;
  larger or fragmented frames are treated as protocol errors →
  disconnect/reconnect. [ASSUMPTION] Binance depth frames are small
  single text frames; verified at smoke.
* Watchdog: no text frame for 30 s → force-close + reconnect (frozen
  design §2; observed only on the sidecar).
* Reconnect: on any disconnect (network error, venue close, watchdog),
  reconnect with bounded exponential backoff — 0.5 s base, ×2, 30 s cap,
  full jitter — unbounded attempt count, each attempt on the conn
  sidecar. On success: `on_ws_connected()` (inert if already started) —
  the frozen continuity/gap rules handle everything from there.
* The 24-hour venue-side connection cap [DOC] is just a disconnect.
* Clean shutdown: on driver request, send close, drain, close socket.
* Surface errors to the driver via return codes/callbacks; never abort
  the process (the connector's abort contract is its own).

## 4. RestSnapshotShell (new: `include/aegis/rest_shell.hpp`, `src/rest_shell.cpp`)

Implements `SnapshotSource`:

* `GET /api/v3/depth?symbol=<S>&limit=1000` (routine fetches) on
  `https://data-api.binance.vision:443`; `limit=5000` allowed for the
  finalize anchor (both [OBSERVED] working). HTTP/1.1, `Connection:
  close`, TLS as above.
* Timeouts: 5 s connect, 20 s total. Retries: up to 3 attempts, backoff
  0.25 / 1 / 4 s + jitter. Retryable: network errors, HTTP 502/503/504,
  429 (honor `Retry-After` if present, else wait ≥ 30 s). Non-retryable:
  any other 4xx. [DOC] request weight is charged per `limit` (observed
  weight header `x-mbx-used-weight-1m` present on responses; exact
  per-limit weights re-verified at smoke and recorded in `meta.json`).
* Response validation: status 200, `Content-Type: application/json`,
  body ≤ 8 MB, complete read (Content-Length honored; short read =
  failure), then the **existing frozen** `parse_snapshot_body` (strict;
  all-or-nothing). The verbatim response body is captured to
  `rest/<seq>-snapshot.json` before parsing.
* **Fail-closed:** after exhausted retries or any non-retryable error,
  throw. The sequencer's caller (driver) handles the exception per §2
  rule 5. Never returns a stale, cached or partially parsed snapshot as
  valid; never invents a `lastUpdateId`.
* Rate-limit posture: G4 issues one snapshot per connect/resync plus one
  anchor per run — orders of magnitude below the weight budget; the
  used-weight header is logged to the sidecar each fetch.

## 5. Live driver (new: `src/g4_live.cpp` → target `aegis_g4_live`)

CLI: `aegis_g4_live --symbol BTCUSDT --duration-hours 24 --out-dir g4/
BTCUSDT --price-scale 8 --qty-scale 8 --min-price-ticks 1000000
[--anchor-limit 5000] [--flush-events 500] [--anchor-window-seconds 120]`.
Defaults per symbol config file (`config/g4/<symbol>.json`) generated
from `exchangeInfo` (§6). Phases:

1. **Startup:** write `meta.json` (config, endpoints, scales, filters,
   host info, start wall-clock + monotonic), create artifact set (§7),
   construct `L2Book(min_price_ticks)`, shells, `BinanceConnector`.
2. **Capture:** WS connect → `on_ws_connected()` (first → `start()`: the
   initial snapshot S) → frames to `on_ws_message(raw)`. The driver
   wraps each call with monotonic timestamps (shell-exit arrival,
   pre-call, post-call) written to the timing sidecar only — the
   connector itself is untouched (CR-4 withdrawn).
   Flush artifacts every N events or T seconds. Sample CPU/RSS every 30 s.
3. **Finalize (at duration or SIGINT/SIGTERM ≥ minimum duration):**
   call `finalize()` — the anchor REST fetch (logged as the trailing
   anchor S), closing V line, F file. `flush_artifacts()`.
4. **Anchor-completion window:** keep the WS reading; route frames to
   raw capture + timing sidecar **only** (never `on_ws_message`) until
   the completion criterion or timeout (G4_ANCHOR_PROTOCOL §6).
5. **Shutdown:** close WS cleanly, flush everything, compute sha256
   manifest, write `status.json` (exit code taxonomy: PASS_ANCHORED,
   FAILED_FETCH, FAILED_ANCHOR_WINDOW, ABORTED_EARLY, INCOMPLETE).

Signals: SIGINT/SIGTERM → graceful path if the minimum duration
(baseline 10 min) is met, else `ABORTED_EARLY` with flushed artifacts
and no anchor. `SIGKILL`/crash: no manifest → run marked INCOMPLETE at
validation time; artifacts still individually valid for replay.

Runtime environment: a standalone POSIX binary; it can run anywhere
with egress + glibc + CA store (the local machine, a Databricks job
cluster, or trading hardware). Egress from whichever host runs it is
re-verified with the CR-2 smoke before any acceptance capture. **No
notebook REPL is used for acceptance runs** (24 h sessions belong in a
job or a dedicated host). [OBSERVED] probes in this workspace ran on
serverless compute; the acceptance host must re-prove connectivity.

## 6. Numeric representation and symbol configuration

* [OBSERVED] Venue depth strings are zero-padded 8-decimal fixed point
  (`"60043.99000000"`, `"2.04760000"`), and `exchangeInfo` reports
  `baseAssetPrecision: 8` / quote 8 for BTCUSDT. Therefore the G4 live
  configuration for **both** BTCUSDT and ETHUSDT is `price_scale=8,
  qty_scale=8` — the *string* radix, uniform across symbols. The frozen
  design's `price_scale=2/qty_scale=3` was an illustration ("43250.15"
  style); scales are per-instrument construction config, so this is a
  configuration decision recorded here, not a code change.
* Scale ≠ tick: at scale 8, BTCUSDT `tickSize 0.01` [OBSERVED via
  exchangeInfo] = 10^6 integer units; `stepSize 0.00001` = 10^3 units;
  ETHUSDT `stepSize 0.0001` = 10^4 units. `min_price_ticks` for the
  `L2Book` constructor comes from `PRICE_FILTER.minPrice` (0.01 →
  1,000,000). Exchange filters are **recorded metadata** (in
  `meta.json`, reported with runs); the venue feed conforms by
  construction, and the engine does integer arithmetic only — the
  existing `parse_decimal_scaled` already rejects overflow, extra
  fractional digits, and malformed digits, with no floating point
  anywhere.
* Per-symbol config file, no hardcoded scales: the driver refuses to run
  without an explicit scale config, and `meta.json` records it.

## 7. Artifacts (per run: `g4/<SYMBOL>/<YYYYMMDD-HHMMSS>-<durationh>/`)

| File | Nature | Format |
| --- | --- | --- |
| `log.txt` | CANONICAL | S/D + B/A lines, timestamp-free (frozen) |
| `trace.txt` | CANONICAL | per-event V lines (frozen) |
| `final.txt` | CANONICAL | F final state (frozen) |
| `raw.ws` | diagnostic | venue text frames, verbatim, one per line (frozen §1.5; includes post-anchor window frames) |
| `rest/NNN-snapshot.json` | diagnostic | verbatim REST response bodies, in fetch order (initial, resyncs, anchor) |
| `timing.tsv` | diagnostic | sidecar T lines (`arrival_ns, E, status, e2e_ns`) + header; monotonic clock only |
| `timing_replay.json` | report | offline replay-timing output (`python/replay_timing.py` over `raw.ws`): parse vs sequencer/apply split; labeled approximate for live conditions |
| `conn.tsv` | diagnostic | connect/disconnect/reconnect/watchdog/backoff events with monotonic timestamps |
| `anchor_report.json` | report | G4_ANCHOR_PROTOCOL output (dual-derivation compare at u_b) |
| `ledger_report.txt` | report | independent_l2_ledger reconciliation output |
| `meta.json` / `status.json` / `MANIFEST.sha256` | metadata | config, endpoints, filters, run status, per-artifact sha256 |

Flush: canonical log/trace every ≤ 500 events or 10 s (`flush_artifacts`);
`final.txt` at finalize; raw/sidecars line-buffered; manifest + hashes
computed at clean shutdown only. Recovery: an unclean kill leaves no
manifest → validation classifies the run INCOMPLETE (still replayable;
never counted as a symbol-day; usable for regression replay only).

## 8. Observability (all non-canonical)

Metrics, all with `steady_clock`/`CLOCK_MONOTONIC` timestamps: WS
receive→parse-start, e2e local processing (driver-side wrap around
`on_ws_message` — outside the frozen connector), snapshot fetch latency
(per attempt and total),
reconnect duration, event throughput (events/s), CPU (process + system,
30 s samples), RSS. Venue `E` values are stored as-received in their own
columns and never mixed with local clocks; `arrival − E` transit
statistics are reported **with the clock-offset caveat** (host assumed
NTP-synced; residual offset not removable on public internet). Report
p50/p90/p99/p99.9/max/count per metric. **No colocation or HFT
performance claims** — public-internet mirror latency is what it is and
is reported as such.

**Parse/sequencer split (CR-4 withdrawal):** measured offline by
`python/replay_timing.py` over `raw.ws` — it re-runs the frozen
`parse_depth_message` and the frozen sequencer/apply over the exact
captured frames and reports the split in `timing_replay.json`. No
per-frame split is ever taken inside the frozen connector; the replay
split is labeled approximate for live conditions (allocator/cache
warm-up equivalence not claimed).

## 9. Testing strategy (details in G4_ACCEPTANCE.md)

* **Unit (new binaries, no network):** RFC 6455 frame codec (all opcodes,
  masking, edge lengths), handshake accept-verification, HTTP response
  parsing, retry/backoff policy, symbol/scale config, anchor-window
  state machine in the driver.
* **Integration (synthetic transports):** a loopback WS *server* built
  from the same codec (tests only) driving the full driver+connector
  path; a scripted REST source (200/429/5xx/timeout/truncated/malformed).
* **Failure injection:** every case in the approved list (drops, dups,
  reorder, malformed JSON, invalid decimals, REST timeout, 429, 5xx,
  disconnect under load, anchor-window gap, anchor older than local
  book, anchor-window timeout) as scripted scenarios with expected
  frozen verdicts.
* **Regression (untouched):** existing 15/15 ctest, both fixtures,
  5-seed determinism, Python ledgers, negative control, ASan+UBSan on
  everything (new code included). No existing test is deleted or
  weakened.

## 10. M4 dependency boundary (no M4 work in G4)

Preserved for M4: dedicated-connection rule (aggTrade will be its own
connection + adapter, so it never pollutes the depth stream or its
sentinel path); raw-capture + artifact-separation pattern (any stream
can be captured verbatim without touching canonical formats); the
strict parser (a new aggTrade message parser follows the same subset
rules); deterministic event ordering (single-threaded drive); venue-L2
vs own-order separation (frozen). Requires new design in M4: aggTrade
adapter + its own canonical log format decision (formal change request,
not an extension of the depth log), fill models A/B/C on top of the
book + aggTrade, trade-through logic, adverse-selection metric (mid
drift T ms after fill, slippage separately reported).

## 11. Assumptions (each with a risk entry in G4_RISK_REGISTER.md)

1. [ASSUMPTION] The market-data mirrors serve uncached, current depth
   (detected by the L2 < u_head anomaly check; see anchor protocol §7 and matrix EC-5).
2. [ASSUMPTION] Venue depth frames are single unfragmented text frames
   < 64 KB (verified at smoke).
3. [ASSUMPTION] Host running acceptance has the same egress profile as
   this workspace's probes (re-verified by CR-2 smoke on that host).
4. [DOC] 24 h connection cap, 20 s ping / 60 s pong policy, 5 msg/s
   outbound limit, per-limit request weights — recorded as documented
   behavior, empirically re-checked at smoke where observable.
