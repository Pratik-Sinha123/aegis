# G4 — Live Binance Integration and Acceptance Plan

**STATUS: SUPERSEDED (30 Nov 2026) — kept for the record only.** The
binding G4 documents are now `G4_DESIGN.md`, `G4_ANCHOR_PROTOCOL.md`,
`G4_ACCEPTANCE.md`, `G4_IMPLEMENTATION_PLAN.md`, `G4_RISK_REGISTER.md`
(all v1.1). Where this document disagrees with them, the v1.1 set
wins. Known superseded points: mainnet/testnet endpoints (replaced
by the approved CR-1 market-data mirrors), testnet-first shakeout
(replaced by the approved CR-2 mainnet-mirror smoke), and §2.3's
roll-forward-to-`L2` anchor compare (replaced by the v1.1
G4_ANCHOR_PROTOCOL: dual derivation at the first event boundary
`u_b ≥ L2`, never a compare at different update ids).

**(Reviewed and corrected · 28 Nov 2026 · owner document for the G4
hardware run.)** `docs/M3_LIVE_DESIGN.md` remains the FROZEN connector
design; this document records the live-run procedure (G4) and the M4
dependencies, with the review corrections applied inline. Nothing here
weakens a frozen contract: where the earlier draft disagreed with the
frozen design, the frozen design wins and the disagreement is recorded
in §0.

## 0. Corrections applied in this review (binding)

The draft claimed to follow the architecture and terminology "exactly";
these points did not, and are corrected throughout:

1. **No pre-snapshot event buffering** (draft §2.3 followed Binance's
   async-world buffered procedure). REJECTED per M3_LIVE_DESIGN §1.2:
   in this single-threaded connect → `start()` → frames architecture the
   frozen stale-drop rule (`u ≤ L`) already implements the buffered
   procedure with exact accounting; a buffer would add a state, an
   unbounded-memory failure mode, and a second drop rule. Drive order
   `on_ws_connected()` before any `on_ws_message()` is enforced by the
   connector.
2. **Reconnect does NOT re-initiate the sync** (draft §2.2 "reconnect …
   then re-initiate the full sync"). REJECTED per M3_LIVE_DESIGN §1.3:
   reconnect is inert; the first post-reconnect frame either continues
   at `U == L+1` (applies) or gaps (`U > L+1` → fail-closed resync
   through the frozen path, logged, replayable, ledger-visible). A
   proactive reconnect resync is unrepresentable in the frozen log
   format and would break byte-for-byte replay. If the bounded
   staleness window ever matters in live operation, the remedy is a
   formal change request adding an `R` record — not a silent extension.
3. **REST depth limit is 1–5000, not "N ≤ 7500"** (draft §2.1, §2.3).
   Spot `/api/v3/depth` accepts limits up to 5000. The frozen design
   uses `limit=1000` for routine fetches; the G4 comparison anchor may
   use `limit=5000` (M3_LIVE_DESIGN §2).
4. **There is no documented "serverShutdown" event** on Binance Spot
   WebSocket. The 24-hour close is treated as any other disconnect
   (design §2); reconnect is driven by the close itself plus a 30 s
   no-frame watchdog (transport shell, sidecar-observed). The client
   must not wait for a special event before reconnecting.
5. **Anchor-compare protocol corrected** (draft §2.3): the local book's
   update id at anchor time is typically `≥ L2`, not "equal if
   continuous" (events arrive during the snapshot fetch), so a naive
   level-for-level compare of the live book against the second
   snapshot fails spuriously. The frozen G4 gate (design §5) is exact:
   **second REST snapshot, rolled-forward diffs, exact level equality**
   — roll the recorded diff stream forward to `L2`, compare that
   reconstructed state (levels, or the book checksums) against the
   anchor's levels. `finalize()` also *applies* the anchor (book :=
   snapshot, state → Syncing) — it is not a read-only validation.
6. **Fill-model definitions restored to SPEC_v1.2** (draft §2.6): A
   Optimistic = touch-fill (NOT "already done implicitly" — all three
   are M4 work); B Conservative = **trade-through required** (price must
   trade strictly through the order level — not "one level beyond
   touch then stop"); C Pessimistic = **N trade-through events
   required** (not a market order sweeping N levels). These are
   aggressor-fill simulation modes; M2's synthetic-L3 matching engine is
   a different, already-verified subsystem.
7. **Adverse selection ≠ slippage** (draft §2.6): per the upfront metric
   definition, adverse selection = **mid-price drift T ms after own
   fill**; executed-price-vs-pre-order-mid is *slippage*, a separate
   reported quantity. Both are reported; they are not synonyms.
8. **Precision on the first-event rule** (draft §1): the frozen verdicts
   distinguish `u ≤ L` → stale drop (no resync) from `U > L+1` → gap →
   resync → re-evaluate (drop-and-count if still unresolvable). The
   draft collapsed these into "discards and re-syncs".
9. **Minor**: the 5 messages/second limit applies to messages *incoming
   to the venue* (our outbound control frames); exceeding it causes
   disconnection, with IP bans only for repeated abuse. Event counters
   live in the `V` trace lines, not the event log. Latency measured as
   `t_receive − E` includes local-clock offset unless the host is
   NTP-synced — the sidecar must record this caveat with its stats.

## 1. Verified milestones (M1–M3) — status quo, not re-tested

M1 (order book), M2 (matching engine), M3 core (`L2Book` +
`DiffSequencer` + canonical formats) and the M3 live connector core
are fully implemented and verified in-workspace: ctest 15/15 (M1+M2+
M3 core+M3 live), connector unit 60/60, 50k-op noisy property sessions
× 5 seeds with exact final compare, byte-identical determinism,
cross-binary fixture replay, independent Python ledger reconciliation
(every event, counter, checksum, final levels), ±1-lot negative
control caught, ASan/UBSan clean. All SPEC_v1.2 invariants are
enforced. No live-market evidence exists yet; that is what G4 adds.

## 2. G4: Live Binance integration and acceptance

**Objective:** run the frozen sync engine on actual Binance Spot data
(live REST/WebSocket) and validate by re-anchoring against REST
snapshots, on hardware with Binance egress. Two modes: live-feed mode
(real transport shells behind the frozen interfaces) and deterministic
replay mode over the captured canonical logs (identical engine).

### 2.1 Binance Spot API (REST & WebSocket)

* **WebSocket:** base `wss://stream.binance.com:9443/ws`. The connector
  uses a **dedicated connection** for the single depth stream
  (`/ws/btcusdt@depth@100ms`, symbol lowercased) — no stream
  multiplexing on this socket (M3_LIVE_DESIGN §1.7); aggTrade gets its
  own connection in M4. Combined streams exist on the venue but are
  not used for this deployment.
* **REST snapshot:** `GET /api/v3/depth?symbol=BTCUSDT&limit=N`. Valid
  limits 1–5000; routine fetches use `limit=1000` (bounded responses,
  matches Binance's own sync-procedure example); the G4 comparison
  anchor may use `limit=5000`. Response: `{"lastUpdateId":…,
  "bids":[[px,qty]…],"asks":…}`. No authentication for market data.
* **Testnet first:** `wss://stream.testnet.binance.vision` has identical
  stream formats; connectivity shakeout happens there, final acceptance
  on mainnet.
* **M4 later:** aggTrade (`<symbol>@aggTrade` stream, REST
  `/api/v3/aggTrades`) for fills; user-data streams for execution tests
  are out of scope here.

### 2.2 Transport integration & failure modes

* **Connection lifecycle:** ≤ 24 h per connection. Any close — network
  failure, venue 24 h teardown, watchdog trip — is handled identically:
  `on_ws_disconnected()` (sidecar only; sequencer untouched), reconnect
  with backoff, then **no proactive resync** (§0.2). The 30 s no-frame
  watchdog forces a reconnect if the stream stalls (transport shell,
  sidecar-observed).
* **Ping/pong keepalive:** venue pings every ~20 s; a missing pong
  within 60 s gets us disconnected. The transport shell echoes pings
  promptly (deterministic layer never sees them) and logs missed pings
  to the sidecar.
* **Rate limits:** 5 messages/second incoming to the venue (our
  outbound: SUBSCRIBE/UNSUBSCRIBE etc.). With a dedicated stream and no
  polling we stay far below it; exceeding it risks disconnection (IP
  bans only for repeated abuse).
* **Data continuity:** a stalled stream or malformed JSON takes the
  frozen paths — unparseable frames produce the sentinel `D(1,0)` →
  malformed + resync (M3_LIVE_DESIGN §1.4); a detected gap (`U > L+1`)
  triggers the frozen fail-closed resync (one resync per event, then
  re-evaluate; still unresolvable → counted `resync_exhausted` drop).
  The book is never "discarded" arbitrarily — the resync fetch+apply
  replaces it, logged as an interior `S`, replayable, ledger-visible.
* **Snapshot failures:** transport retries with backoff; on failure the
  sequencer fail-closes to `Invalid` (never serve a stale or partial
  book). A fetched snapshot is trusted via `parse_snapshot_body`'s
  strict validation; there is no buffered-event `U` to compare against
  (§0.1).

### 2.3 Snapshot-reconciliation protocol (the G4 acceptance)

* **Initial sync:** connect → `on_ws_connected()` → `start()`: one REST
  snapshot fetch (logged as the opening `S`), book := snapshot,
  `L = lastUpdateId`, state Syncing. Subsequent frames are judged by
  the frozen rules — stale (`u ≤ L`, dropped, counted), cover
  (`U ≤ L+1 ≤ u`, applies), gap (`U > L+1`, fail-closed resync then
  re-evaluate). **No event buffering** (§0.1).
* **Anchor check (end of each symbol-day):** call `finalize()` — one
  second REST snapshot (may use `limit=5000`), logged as the trailing
  anchor `S` and applied (book := anchor, state → Syncing). Acceptance
  is **exact level equality** between the anchor's levels and the
  book reconstructed by **rolling the captured diff stream forward to
  `L2`** (the local stream head is typically past `L2` at fetch time —
  §0.5). Operationally: take the last pre-anchor `V` line's checksums
  as the diff-built state's fingerprint, roll the recorded diffs to the
  first event boundary covering `L2`, and compare levels (or book
  checksums) against the anchor `S` record — offline this is done by
  the core replay harness / Python ledger over the canonical log, so
  the acceptance check reuses the existing reconciliation machinery.
* **Repeat for ≥ 2 symbol-days** (or symbols, e.g. BTCUSDT + ETHUSDT):
  every anchor must reconcile exactly; resync / rejected-frame /
  Invalid rates are reported alongside (design §5 G4). Zero tolerance:
  any level mismatch is a missed update or a logic error, debugged via
  the raw capture + canonical log replay.

### 2.4 Capture, logging & deterministic replay

Three artifacts, strictly separated (M3_LIVE_DESIGN §1.5):

* **Raw capture** (optional): venue frames verbatim, one per line —
  may contain `E` event times; diagnostics and offline re-derivation
  only; never feeds replay; never compared byte-for-byte.
* **Canonical log / trace / final** (S/D/B/A, V, F): timestamp-free,
  byte-identical across hardware — the only replay and reconciliation
  substrate. Per-event counters (state, `L`, 6 counters, both
  checksums) live in the `V` trace lines.
* **Latency sidecar** (optional): `T\t<arrival_ns>\t<E>\t<status>` per
  frame — live diagnostics only; never feeds replay; never in the
  canonical artifacts (no timing data in golden artifacts).

Replay: every captured canonical log must replay byte-identically
  through the core harness and reconcile line-by-line through the
  Python ledger — the same offline verification, now on real data. The
  live run is accepted only if **both** G2-style reconciliation and the
  §2.3 anchor equality hold.

Observability: event rate, sync state, snapshot age, resync/
  rejected/Invalid/stale counters, reconnection count — any anomaly
  (e.g. high stale count, frequent resyncs) triggers investigation,
  with the raw capture as the diagnostic substrate.

### 2.5 Latency benchmarking

* Per frame: sidecar arrival time (monotonic ns) and venue `E` (ms
  UTC). `t_receive − E` measures network transit **plus local-vs-
  venue clock offset** — the host must be NTP-synced and the residual
  offset reported with the stats, or the numbers are transit+skew and
  must be labeled as such.
* Report percentiles (p50/p90/p99/p99.9) of transit, plus processing
  time (parse → apply) measured separately within the connector, and
  throughput (events/sec) and CPU during sustained runs.
* Methodology: subscribe live on the chosen symbols during normal
  market activity; no synthetic pacing distortions. Baseline: the
  offline engine sustains >200k events/sec on replay (measured: the
  200k-op ctest property run incl. internal byte-compare replay
  completes in ~1 s). Live bottlenecks are expected at network I/O and
  JSON parsing; binary market-data encodings exist on the venue but
  JSON is the deliberate choice for now (simple stack; the connector's
  strict parser is already verified).

### 2.6 M4 dependencies (aggTrade, fill models, adverse selection)

Planned features — no completed-work claims; recorded so the
architecture stays compatible (frozen definitions restored per §0.6,
§0.7):

* **aggTrade:** `<symbol>@aggTrade` stream (own connection per §1.7) or
  REST `/api/v3/aggTrades`; each payload is an aggregated taker order
  (price, qty, time). Cross-referenced with hypothetical orders to
  determine execution.
* **Fill models (SPEC_v1.2, all three built in M4):** A **Optimistic**
  touch-fill; B **Conservative** trade-through required (default
  baseline); C **Pessimistic** N trade-through events required. All
  take the current L2 book + aggTrade stream as input. Every strategy
  report carries the mandatory table (gross/net PnL, fill rate,
  slippage, adverse selection, max DD) across all three modes.
* **Adverse selection** (upfront definition): mid-price drift T ms
  after own fill. **Slippage** (separate): executed price vs mid just
  before the order. Both reported per fill and aggregated.

## 3. Summary of plan adjustments

* M1/M2/M3 algorithms are frozen and not altered or re-tested; the
  frozen verdicts sequence every live frame.
* All SPEC_v1.2 invariants remain enforced during live operation.
* Verified evidence so far is offline/simulated only (§1); G4 adds the
  live-network evidence per §2.3.
* Next concrete step: deploy the feed-handler on a machine with
  internet access — thin transport shells (M3_LIVE_DESIGN §4) behind
  the frozen interfaces — run the full sync and anchor checks.
  Successful anchors on ≥ 2 symbol-days, with reconciliation and
  latency stats documented, complete G4. Then M4.
