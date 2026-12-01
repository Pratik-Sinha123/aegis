# M4 — Data Requirements and Identifiability (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Establishes, before any
implementation, exactly what the current feed supports, what each
M4 model parameter requires, and what aggregated L2 can never
identify. This document is the gate for the implementation plan:
items marked NOT-IDENTIFIABLE today are scheduled only after the
aggTrade adapter lands.

## 1. What the recorded feed provides today (verified artifacts)

* **Depth diffs**: `<symbol>@depth@100ms` — `U/u` sequenced updates
  of (price, qty) per level, top-N window (anchor evidence: rate-
  limited snapshot comparison domain; CR-5 rev 2 pending defines the
  provably-exact comparison domain). 100 ms cadence, batched.
* **REST snapshots**: top-N level dump + `lastUpdateId` — the frozen
  `SnapshotSource` seam, CR-5b live-verified at `limit=5000`
  (310 KB, weight 250, window ≈ 7.5% span) — reduces, never
  eliminates, the beyond-window anomaly set.
* **Canonical log** (S/D/B/A/V/F), raw capture, timing sidecar,
  reconciliation Python — the G4 evidence discipline.
* **What is NOT ingested: any trade print.** No aggTrade, no
  trade stream, no taker/maker flag, no executed volume. The
  committed v1.1 evidence contains book-state anomalies only.

## 2. Consequences for each M4 model (do-now vs blocked)

| Model | Estimable today? | Why |
| --- | --- | --- |
| Book-state dynamics (net depth-change Poisson null) | YES | pure depth |
| Queue bounds A/C (foundation §3.3–3.5 triggers on trade prints) | NO — trigger data absent | needs aggTrade |
| FillModel B/C validation vs live evidence | NO | needs aggTrade |
| Fill-probability M0 (execution intensity λ_lot) | NO | needs aggTrade |
| Imbalance covariate | YES (approximate) | depth-derivable |
| Volatility, spread covariates | YES | depth-derivable (mid from best levels) |
| Treatment P calibration (E vs C split) | NO | needs aggTrade |
| Markout horizons | PARTIAL | mid path from depth suffices IF horizons stay inside captured window; trade-quote markout precision limited |
| Hawkes on trade arrivals | NO | needs aggTrade (ms timestamps) |
| Latency L_feed distribution | YES | timing sidecar (measured 0.5–1.2 s transit) |

**Interim rule:** until the aggTrade adapter exists, any M4 run is a
BOOK-ONLY run and every report is banner-labeled `BOOK-ONLY
— trade-side models uncalibrated` (no exceptions, mechanical).

## 3. Parameter identifiability table

| Parameter | Required data | Estimation method | Identifiable? | Limitation |
| --- | --- | --- | --- | --- |
| λ (net depth-change intensity, per level) | depth diffs | Poisson MLE (foundation §2.1) | YES | conflates A/E/C mechanisms |
| λ_lot (executed lots/s at price p) | aggTrade | MLE on printed volume at p | YES (with ms timestamps) | 100 ms batching of depth is irrelevant to this estimate |
| λ_cancel at p | aggTrade + depth join | C = δQ + E bounds (foundation §2.4) | BOUND-ONLY until event-level join | executions/arrivals inside one diff mask cancels |
| Hawkes μ, α, β (trade arrivals) | aggTrade | MLE + diagnostics (foundation §2.2–2.3) | YES at ms resolution | sub-100 ms structure invisible in depth; only aggTrade resolves |
| Q_ahead(t) own queue position | nothing available | — | NO (latent) | aggregated L2 gives no FIFO order — never claimed; A/B/C bracket it |
| A/E/C split per event | aggTrade + depth | timestamp-aligned join + bounds (foundation §2.4) | PARTIAL | NO shared sequence id between streams; same-ms trade/diff ordering structurally unresolvable — alignment-uncertainty class; exact attribution only for unambiguous batches (T1-review F6) |
| Iceberg hidden size | nothing available | — | NO | display understates interest; scenario C bounds |
| Fill prob covariates (spread, imbalance, vol) | depth | trailing windows (foundation §4.4) | YES | labels need aggTrade; covariates themselves depth-sufficient |
| Fill-probability calibration curves | aggTrade labels | reliability/Brier (stats §8) | YES once labels exist | walk-forward mandatory |
| Maker/taker fee parameters | venue schedule config | declared, not estimated | N/A (provenance = config) | bps values recorded with source |
| Latency L_feed | timing sidecar | empirical distribution | YES | single-host mirror; population inference bounded (G4 caveat) |
| L_outbound, L_exchange | venue measurements (none) | declared scenarios | DECLARED, not measured | provenance field mandatory; stress grid sweeps |
| σ (mid volatility) | depth mid path | RMS of mid moves, trailing W | YES | mid noise at 100 ms cadence only |
| γ risk aversion | declared / swept | frontier grid (metrics §5) | N/A (choice, disclosed) | never claimed calibrated without utility derivation |

## 4. Observable behaviour vs latent assumption — the ledger

**Observable** (recorded, replayable, auditable): displayed prices
and quantities; sequence ids; receive times; snapshot domains;
(once ingested) trade prints with price, qty, ms time, taker side.

**Latent / assumed** (never reported as fact): FIFO position of any
lot; cancel vs execution attribution within a batched diff (until
the join proves otherwise); iceberg existence and size; true venue
latency distribution of OUR orders (we are not yet sending any);
post-fill causal market response (zero-impact assumption A1).

## 5. aggTrade ingestion — the adapter plan
* **New adapter, parallel to the frozen depth connector** — the
  frozen `BinanceConnector` contract (M3) is NOT modified; aggTrade
  runs on its own connection (G4_LIVE_PLAN §1.7 pattern: separate
  connection per stream class), its own codec + sequencing, its own
canonical log extension in a **new namespace** (trade events `T`
lines in a separate file; the frozen S/D/B/A/V/F formats untouched).
* Wire format: `<symbol>@aggTrade` JSON (aggregated trade: price,
qty, first/last trade id, T ms timestamp, m maker-is-buyer flag).
  Sequencing: trade aggregate ids strictly increasing within the
  stream; **duplicate handling (T1-review F6):** WS redeliveries on
  reconnect are deduped by aggregate trade id, idempotent on
  replay; **out-of-order handling:** id regressions are counted and
  resequenced (they indicate reconnect boundaries); **gap
  detection:** id discontinuity ⇒ resync via REST
  `/api/v3/aggTrades` backfill — the M3 gap discipline transposed,
  with its own counters and fail-closed semantics; **reconnection:**
  resume from the last committed id + backfill the gap before any
  consumer sees the stream live again.
* **Cross-stream alignment (T1-review F6 — a structural limit, not
  a solvable join):** trade ids and depth `U/u` ids are DISJOINT
  sequence spaces; there is no shared event identifier. Alignment
  between a trade print and a depth diff is observable only via
  venue ms timestamps, and same-millisecond ordering is
  structurally unresolvable. Every cross-stream statistic
  therefore carries an explicit alignment-uncertainty class
  (± 1 ms + same-ms events), and exact execution-vs-cancellation
  attribution is claimed only for batches whose trades and net
  changes are unambiguous within that window.
* Validation: unit fixtures from venue docs; property tests (id
  monotone, qty > 0, price on grid); live smoke = anchor-style
  cross-check (trade prints vs depth depletion at traded prices:
  executions must ≤ displayed-quantity changes consistent with the
  book; anomaly inventory reported, G4 discipline).
* **Change request needed?** The frozen-interface audit says: new
  stream, new files, new tools — NO frozen contract touched ⇒ no CR
  required for the adapter itself. Anything that would alter the
  depth connector, the sync rules, or the canonical formats DOES
  require a CR (CR-6 candidate, explicitly out of scope here).

## 6. What M4 explicitly does NOT assume

* No claim that printed volume at p exhausted the displayed queue
(excesses exist: hidden iceberg replenishment, cancel-then-print
  races) — FillModel B's through-print trigger is used precisely
  because it requires no such claim beyond price priority.
* No claim of exact FIFO queue reconstruction (SPEC correction #3
  stands: it would invent maker alpha).
* No claim that 24-hour symbol-day validation occurred (blocked
  before M4 and still blocked; CR-5 decision pending).
* No fabricated benchmark numbers: every number in the M4 docs is
either hand-computable (worked examples), synthetic-labeled, or
  absent.

— End of M4_DATA_REQUIREMENTS.md (v1.0 DRAFT).