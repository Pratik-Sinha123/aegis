# M4 — Execution Accounting (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Defines the own-order
lifecycle, the quantity-conservation identity, fees, and P&L
arithmetic. All financial quantities are integer ticks/lots;
no floating point enters any ledger line. The discipline inherits
SPEC_v1.2 safeguards §2.5 (four-term identity after every mutation)
and §2.1 (independent Python reconciliation — an M4 report is
invalid without a reconciliation appendix).

## 1. Own-order lifecycle state machine

States (one `SimulatedOrder` per own order id):

    Created → Submitted → PendingAck → Live ⇄ PartiallyFilled
                       ↘ Rejected                    ↘ PendingCancel
                       ↘ Expired                     ↘ Cancelled
                                                    ↘ Filled

Valid transitions (exhaustive; anything else is a ledger error):

| From | To | Trigger |
| --- | --- | --- |
| Created | Submitted | strategy emit |
| Submitted | PendingAck | scheduler send (§M4_EVENT_MODEL t4) |
| PendingAck | Rejected | venue/venue-sim rejection (bad price tick, min qty, self-cross guard, risk limit) |
| PendingAck | Live | ack (t6), zero fills so far |
| PendingAck | PartiallyFilled | ack carries an immediate fill (e.g. crossing order) |
| PendingAck | Expired | IOC/FOK ARRIVAL expiry: zero fills (FOK not fully executable after STP pre-sweep; IOC finds no crossable liquidity) — residual expires during arrival processing (T1-review F5: these TIFs never rest, so Live→Expired cannot fire for them) |
| Live | PartiallyFilled | first partial fill notification |
| PartiallyFilled | PartiallyFilled | further partial fill |
| PartiallyFilled | Filled | final lot filled |
| Live | Filled | full fill in one notification (B/C sweep semantics) |
| Live | PendingCancel | cancel sent while zero fills |
| PartiallyFilled | PendingCancel | cancel sent with partial fills on record |
| PendingCancel | Cancelled | venue confirms cancel, remaining > 0 cancelled |
| PendingCancel | Filled | fill races the cancel (fill notification wins — §M4_EVENT_MODEL §7 case 3) |
| Live | Expired | TIF deadline (time-bound TIFs only; IOC/FOK never rest — they expire at arrival via the PendingAck rows; T1-review F5) |
| PartiallyFilled | Expired | TIF deadline after partial fills; IOC partial-at-arrival takes PendingAck → PartiallyFilled → Expired (T1-review F5) |
| PendingCancel | Cancelled(0 remaining) | degenerate: everything filled before cancel lands — recorded as Filled instead (table forbids the duplicate) |

Terminal states: Rejected, Cancelled, Filled, Expired. No order
leaves a terminal state; duplicate terminal notifications are
counted and rejected (M4_EVENT_MODEL §9 negative control).

**Cancel-before-ack rule (T1-review F5):** cancel requests for
orders in Created/Submitted/PendingAck are rejected at the
gateway with a typed reason (`CancelTooEarly`) — a rejection
record, not a lifecycle transition; the first cancellable state
is Live. A cancel racing an in-flight fill resolves at the venue
(EVENT_MODEL §7): if the fill occurred first, the cancel is
recorded Rejected and the order is Filled.

**TIF semantics are inherited from the frozen SPEC §5 rules, not
reinvented:** market residual → cancelled (`NoLiquidity`); IOC
residual → `Expired`; FOK → all-or-nothing `Expired` after STP
pre-sweep; GTC residual rests. STP (self-trade) outcomes for
simulated own orders: STP against own resting orders is
policy-configurable with the four frozen policies; STP-cancelled
quantity is its own conservation bucket (below).

## 2. The quantity-conservation identity

For every own order, asserted after EVERY mutation (the M1/M2 frozen
discipline, restated for simulated venue-side orders):

    Q_submitted = Q_filled + Q_stp_cancelled + Q_cancelled + Q_remaining

with sub-identities:

* all four terms ≥ 0; `Q_remaining` = 0 exactly iff terminal in
  {Filled, Cancelled, Expired, Rejected-with-zero-fill};
* rejection before any fill ⇒ `Q_filled = Q_stp = 0`,
  `Q_cancelled = Q_submitted` (accounted as rejected — see §3
  rejection bucket), `Q_remaining = 0`;
* partial-fill + cancel ⇒ `Q_remaining = 0`, cancel bucket =
  residual; identity still closes exactly;
* sum over ALL orders of the run ⇒ the run-level identity asserted
  once at close and after every event (property test P1).

## 3. Rejection and STP buckets

* **Rejection**: an order that never became live is accounted
  `Q_filled = 0`, terminal `Rejected`, with a typed reason enum
  (BadTick, MinQty, RiskLimit, SelfCrossGuard, VenueThrottle). It
  contributes `Q_cancelled = Q_submitted` to the identity (reason
  subtotal `rejected`), mirroring the M1 non-STP reason subtotals
  discipline (six non-STP reasons there; M4's typed set extends
  venue-side reasons — reason subtotals must sum to the cancel
  bucket; test U7).
* **STP cancellation**: quantity removed by a self-trade-prevention
  event; its own bucket, never mixed into plain cancels (frozen M2
  semantics); creates no fill and no fee.

## 4. Fees

Frozen arithmetic (SPEC §5 rule 7 / M2 `fee_units`): computed at
fill on integer tick-lot notional with **floor division**:

    fee_units = floor(price_ticks · lots · bps / 10 000)

* Maker fee: applies to own orders filled passively (resting when
  the aggressor arrived — in M4 terms: fills under any FillModel
  where the market came to us; classification is by the simulated
  event type: a fill triggered by a market/aggressor print = maker
  fill for our resting order).
* Taker fee: applies to own orders that crossed (our order as the
  aggressor against the replayed book: marketable limit or market
  order).
* **Fee rounding is floor, exactly as frozen.** Edge cases worked:
  `price=1 tick, lots=1, bps=10` → floor(1·1·10/10000) = 0 fee
  units (recorded as zero-fee fill — deterministic, exact); the
  same fill at `bps=100 000` → floor(100 000/10 000) = 10 units.
* **Rebates**: not modeled in v1.0 (Binance spot has no standard
  maker rebate tiers on public data); if enabled later it is an
  explicitly signed schedule field, never a negative-fee hack.
* Fee totals: per-order and run-level maker/taker fee totals in the
  same integer units; assert `Σ order fees = run total` (test U8).

## 5. Integer arithmetic and overflow

All price·lots products and cumulative P&L live in int64 (with
runtime checked arithmetic — add/mul that would overflow abort the
run with a typed error, never wrap). Bounds analysis: tick·lot
notional ≤ 2^31 · 2^31 = 2^62 < 2^63 OK for any single fill;
run-cumulative sums are checked against a configurable cap with a
documented headroom audit (saturating add + explicit failure), same
policy as the M4_EVENT_MODEL §8 timeline arithmetic.

## 6. P&L definitions (all integer tick·lot units; sign convention fixed)

For own order fills at prices `P_i` (ticks), quantities `q_i` (lots),
side `+1` buy / `−1` sell, and a reference/decision price `P_ref`
(ticks, e.g. mid at decision time):

* **Gross execution P&L (per order, cash-flow convention)**:
  Σ over fills of `side · (P_ref − P_i) · q_i` (positive = favorable
  vs benchmark; symmetric and benchmark-explicit). Inventory
  valuation below converts to total P&L.
* **Net execution P&L**: gross − maker fees − taker fees (fees
  always subtracted; they are a cost).
* **Inventory valuation**: at time t, `V(t) = Σ_positions side ·
  q_pos · M(t)` with `M(t)` a marked price (default: mid2(t)/2,
  integer-halved; the mark source is a config field, disclosed in
  every report).
* **Realized P&L**: on position reduction, `side · (P_exit −
  P_entry) · q_closed` with FIFO lot-matching (both prices exact
  integers; no average-price FP).
* **Unrealized P&L**: open inventory marked at `M(t)`.
* **Total P&L = realized + unrealized − fees** (asserted against
  the cash+inventory identity each event — test P2: `ΔCash +
  ΔInventoryValue − Fees = ΔTotalPnL`, integer-exact).

## 7. Worked examples (all hand-computable; become unit fixtures)

Instrument: 1 lot = 0.001 BTC; prices in ticks (tick = $0.01);
fees bps: maker 0, taker 10 bps for legibility in examples.

**E1 — complete fill.** Buy 3 lots at 100.00 (10 000 ticks), maker
(resting), taker aggressor prints 5 lots at 100.00 → we fill 3.
Fees: maker 0. Identity: 3 = 3 + 0 + 0 + 0 ✓.

**E2 — multiple partial fills.** Buy 5 at 10 000, resting; prints
2, then 3, then 1 lots at our price → fills 2, 3 (order Filled at
the second). Ledger: two fill records, per-fill identity 5 = 2
(q1) + 3(q2) ✓.

**E3 — partial fill then cancellation.** Buy 5; print 2 fills 2;
cancel sent, arrives before the next print → Cancelled with
residual 3. Identity: 5 = 2 + 0 + 3 + 0 ✓.

**E4 — rejection.** Buy 2 at tick 1 (< min tick 10) → Rejected:
5-style identity: 2 = 0 + 0 + 2(rejected subtotal) + 0 ✓; no
fill, no fee, no market-state effect.

**E5 — STP cancellation.** We rest Buy 4 (owner A) at 10 000; we
also own resting Sell 2 at 9 998; strategy (owner A) sends market
Sell 2, policy CancelAggressor: the aggressor is STP-cancelled,
resting intact. Ledger: order S: 2 = 0 + 2 + 0 + 0 ✓, order B
untouched; no fill, no fee anywhere. Policy `CancelResting` mirrors.

**E6 — mixed maker/taker.** Buy 10 limit at 10 000: crosses the
ask (ask 9 999, 4 lots) → taker fill 4 at 9 999, fee = floor(9 999
· 4 · 10 / 10 000) = floor(39.996) = 39 units; residual 6 rests
at 10 000; later print 6 at 10 000 → maker fill 6, fee 0. Identity:
10 = 4 + 0 + 0 + 6-at-fill → 10 = 10 ✓; fees 39 (taker) + 0
(maker); run totals reconcile per §4.

## 8. The execution ledger artifact (non-canonical, new)

New run artifact `exec_ledger.txt` (own namespace, no change to the
frozen canonical S/D/B/A/V/F formats): one line per own-order
mutation with `order_id, event_class, sim_ns, from_state,
to_state, side, price, qty_event, qty_filled_cum,
qty_stp_cum, qty_cancelled_cum, qty_remaining, fee_units,
fee_class(maker|taker), reason_code`. Plus a closing identity line
per order and per run. The independent Python execution ledger
(M4_DESIGN §5) re-derives every line and every identity from the
event stream + config and compares exactly — it never calls the
C++ accounting code (mission Phase 9 rule).

## 9. Test specification

* U1 lifecycle table: every legal transition exercised; every
  illegal transition attempted and rejected.
* U2–U6 examples E1–E6 as byte-exact fixtures (expected ledger
  lines hand-computed in this document).
* U7 reason subtotals sum to cancel bucket; U8 fee totals reconcile;
  U9 zero-fee floor edge case; U10 overflow abort typed error.
* P1 identity after every mutation (random event storms × seeds);
  P2 cash/inventory P&L identity; P3 no negative remaining ever;
  P4 terminal-state immutability (duplicate notifications counted,
  not applied).
* N1 one-lot tamper in a ledger line → Python reconciliation fails
  with exact diff; N2 missing fill event → identity violation; N3
  fee omission in report → reconciliation flags totals mismatch.

— End of M4_EXECUTION_ACCOUNTING.md (v1.0 DRAFT).