# M3 LIVE — Binance Spot Connector Design (FROZEN · 28 Nov 2026)

Owner document for the live I/O layer of the Binance L2 adapter. The
M3 deterministic core (`L2Book`, `DiffSequencer`, canonical log formats,
replay, dual reconciliation) is complete and verified per
`docs/M3_DESIGN.md` and `docs/PROJECT_STATUS.md`; this document freezes
the design of the layer that connects it to the venue. Everything here is
reviewed against the frozen contracts before implementation; corrections
found in that review are recorded in §1 and are binding.

## 0. Scope

**In scope:** ingestion of Binance Spot diff-depth WebSocket frames,
REST depth snapshots, JSON→integer translation, canonical logging, raw
capture, latency sidecar, disconnect/reconnect handling, and the
verification of all of it with synthetic transports.

**Out of scope:** aggTrade (M4 — recorded as a dependency there), order
entry, strategy, execution simulation, any claim of live-market
evidence from this workspace.

**Deployment split:** the connector logic (parsing, handoff, logging,
artifacts) is deterministic and is implemented and verified HERE, driven
through synthetic transports. The real network shells (libcurl or
Boost.Beast WebSocket, real HTTP, TLS) are thin implementations of the
frozen interfaces below and run on trading hardware with Binance egress
(§5 G4). Nothing in the shells may make sequencing decisions.

## 1. Corrections and binding decisions from the design review

**1.1 No sync logic in the connector — single source of truth.** Every
sequencing decision (u ≤ L stale drop, U ≤ L+1 ≤ u coverage,
U == prev_u+1 continuity, gap/malformed resync, exhausted drop, Invalid
fail-closed) lives only in `DiffSequencer` and is already verified by
20 unit cases, 200k-op property tests, the replay contract, and the
Python ledger. The connector translates frames and forwards them; it
never sequences. Any second implementation would create a competing
source of truth that the ledger does not reconcile.

**1.2 No pre-snapshot event buffer.** The async-world guidance "open the
stream, buffer events, fetch the snapshot, then drop buffered events
with u ≤ lastUpdateId" is already implemented — correctly and with
exact accounting — by the frozen stale-drop rule. In this single-
threaded, synchronous-callback architecture (connect → `start()` →
frames), frames cannot overtake the snapshot fetch: they arrive in
`Syncing` state and `u ≤ L` drops them, counted. A separate buffer would
add a state, an unbounded-memory failure mode, and a second drop rule.
This supersedes the "event buffer" bullet of the earlier I/O sketch
(PROJECT_STATUS §6). Drive order is part of the frozen contract:
`on_ws_connected()` before any `on_ws_message()` (enforced by the
connector).

**1.3 Reconnect does NOT proactively force a resync.** Earlier draft
plans called for "reconnect ⇒ fetch fresh snapshot immediately". This
is REJECTED — not because it is unsafe, but because it is
unrepresentable: the frozen canonical log supports exactly two shapes
of S record, an interior S consumed by an on_diff-triggered fetch, and
one trailing anchor S consumed by `finalize()`'s forced resync. A
standalone mid-stream S from a proactive reconnect resync would break
byte-for-byte replay (the core replay harness and the Python ledger
would both desync) — a frozen-format change requiring a formal change
request. Correctness is unchanged without it: after a reconnect the
next frame either continues at U == L+1 (applies — correct, nothing was
lost) or gaps (U > L+1 → fail-closed resync through the frozen path,
logged, replayable, ledger-visible). The staleness window is bounded by
the arrival of the first post-reconnect frame. If live operations
later show that window matters, the remedy is a change request adding
an `R` (reconnect) record to the frozen format — not a silent extension.

**1.4 Connector-rejected frames are encoded as the sentinel diff
D U=1 u=0 with no levels.** Frames that cannot be parsed at all (bad
JSON, wrong `e`/`s`, missing fields, bad decimal strings) produce no
usable event, but the resync they trigger must be replayable. Encoding:
write `D\t1\t0\t0\t0`, then call `on_diff(1, 0, {}, {})` — the frozen
`u < U` malformed path counts `malformed` and performs the resync
(interior S, replay-compatible), and the V line references the
sentinel's own header index. The sentinel cannot collide with a real
event: the venue invariant is U ≤ u, and a real U=1/u=0 frame would be
malformed anyway and take the identical path. Parse is all-or-nothing:
any defect in a frame rejects the whole frame. The parser is syntax
only; semantic validation (min price, level validity) remains the
L2Book's atomic job through the sequencer, so real frames with bad
levels are logged with their real data and take the frozen path.

**1.5 Three artifacts, strictly separated.**
* **Raw capture** (optional): venue frames verbatim, one per line. May
  contain anything the venue sends, including `E` event times. Used for
  diagnostics and offline re-derivation; never compared byte-for-byte;
  never feeds replay.
* **Canonical log / trace / final** (S/D/B/A, V, F): timestamp-free,
  byte-identical across hardware, the only replay and reconciliation
  substrate. The `E` field of an accepted frame is consumed only by the
  sidecar.
* **Latency sidecar** (optional): `T\t<arrival_monotonic_ns>\t<E>\t<status>`
  per frame — arrival time (nondeterministic), venue event time,
  classification. Live diagnostics only; never feeds replay; never in
  the canonical log (M3_DESIGN §7, no timing data in golden artifacts).

**1.6 Strict-integer JSON subset.** `U`, `u`, `E`, `lastUpdateId` are
JSON numbers on the wire; the parser accepts ONLY non-negative decimal
integers for numbers (fractions, exponents, signs are parse errors —
these fields are always integers). Prices and quantities are strings
and are parsed by the frozen `parse_decimal_scaled` with the
instrument's scales. Type strictness is deliberate: any deviation is a
rejected frame (§1.4), never a best-effort interpretation.

**1.7 Dedicated connection.** The hardware shell opens a dedicated
WebSocket connection for the single depth stream
(`/ws/<symbol-lowercase>@depth@100ms`), no stream multiplexing on this
socket. Any other event type on this connection is a rejected frame
(§1.4). aggTrade gets its own connection in M4.

## 2. Frozen venue wire facts (Binance Spot)

* WebSocket stream: `wss://stream.binance.com:9443/ws/btcusdt@depth@100ms`
  (symbol lowercased; connection lives ≤ 24h and is then closed by the
  venue — treated as any other disconnect; ping/pong handled by the
  transport shell; a no-frame watchdog (30 s) forces a reconnect — live
  layer only, sidecar-observed).
* Diff frame:
  `{"e":"depthUpdate","E":1672515802134,"s":"BTCUSDT","U":157,"u":160,
  "b":[["43250.15","0.010"]…],"a":[…]}`
  — `b`/`a` levels are `[priceString, qtyString]` pairs; absolute
  quantities; `"0"` quantity deletes the level (already the frozen
  L2Book qty-0 erase); duplicate price in one event: last wins (frozen).
* REST snapshot: `GET /api/v3/depth?symbol=BTCUSDT&limit=1000` →
  `{"lastUpdateId":160,"bids":[["43250.15","0.010"]…],"asks":[…]}`.
  `limit=1000` keeps responses bounded; the G4 acceptance anchor may
  use `limit=5000` on its comparison fetch. The REST client implements
  the frozen `SnapshotSource`; its fetches are logged as interior S
  records in arrival order (the connector wraps it in a logging source,
  exactly as the core property harness does).
* The 24-hour and reconnect paths change nothing in the deterministic
  layer (§1.3).

## 3. Connector contract (the only new logic)

```
BinanceConfig  { symbol, price_scale=2, qty_scale=3 }        // frozen at construction
BinanceConnector(cfg, L2Book&, SnapshotSource* rest, Options)
  Options { log_path, trace_path, final_path,                 // canonical artifacts
            raw_path = "", sidecar_path = "" }                // optional diagnostics

on_ws_connected()    first call → seq.start() (fetch logged as S, V line 1)
                     later calls → no sequencer action (§1.3); sidecar records it
on_ws_disconnected() sidecar only; sequencer untouched
on_ws_message(raw)   sidecar; raw capture; then:
                       parse ok   → log D; seq.on_diff(U,u,levels); V(D line)
                       parse fail → frames_rejected++; sentinel D(1,0) (§1.4);
                                     seq.on_diff(1,0); V(sentinel line)
finalize()           seq.force_resync() — the anchor snapshot (a real second
                     REST fetch in live mode) — then V and the F final-state file
sequencer()          const access for state/counters/book; frames_rejected()
```

All writes go through the shared canonical writers (`feedlog.hpp`),
whose byte formats are the frozen ones already matched by the core
replay harness and `python/independent_l2_ledger.py`. The connector is
single-threaded by drive order; the core remains lock-free.

## 4. Interfaces for the hardware shells (implemented there, not here)

```
class WsTransportShell {      // libcurl / Boost.Beast, TLS, ping/pong, watchdog
  connect(); on_open → connector.on_ws_connected();
  on_text(raw) → connector.on_ws_message(raw);
  on_close → connector.on_ws_disconnected(); reconnect with backoff;
}
class RestSnapshotShell : SnapshotSource {   // GET /api/v3/depth?limit=1000
  fetch_snapshot() → HTTP GET; parse_snapshot_body(body, cfg); on any
  failure throw/return so the sequencer fail-closes (Invalid) — never
  serve a stale or partial book.
}
```

Both shells are stateless translators; the connector remains the entire
deterministic surface between them and the core.

## 5. Acceptance gates

* **G1 (this workspace) — unit:** JSON parser (valid/invalid frames,
  strict-integers, escape handling, depth limits), message and snapshot
  body parsing, connector sessions on synthetic transport: stale drops,
  cover/apply, qty-0 delete, duplicates, gaps → resync → re-evaluate,
  rejected-frame sentinel, disconnect/reconnect, exact counters.
* **G2 (this workspace) — replay + reconciliation:** every canonical
  log the connector produces must replay byte-for-byte through the
  CORE replay harness (cross-binary), and reconcile line-by-line
  through `python/independent_l2_ledger.py`; negative control: one
  tampered level must fail the ledger.
* **G3 (this workspace) — property:** seeded synthetic live sessions
  (≥ 50k ops) with injected duplicate deliveries, dropped events,
  corrupted frames in both flavors (parsable u<U and unparseable →
  sentinel), and disconnect/reconnect cycles; per-op invariants; exact
  final level compare after `finalize()`; committed fixture replayed
  in CI by the core harness.
* **G4 (trading hardware — NOT claimable in this workspace):** ≥ 2
  symbol-days of live BTCUSDT; `finalize()`-style anchor compares
  (second REST snapshot, rolled-forward diffs, exact level equality);
  resync / rejected-frame / Invalid rates reported; latency sidecar
  stats. No latency, connectivity, or execution claims exist until G4
  runs on hardware with Binance egress.
