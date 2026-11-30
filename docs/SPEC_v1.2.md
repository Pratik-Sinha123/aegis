# AEGIS Specification — v1.2 (Frozen)

Supersedes the v1.2 *draft* circulated Nov 27 2026. This document merges the
draft's infrastructure plan with the frozen v1.1 validation contract. Where
the draft and v1.1 conflict, **v1.1 wins** — the conflicts are recorded below
so the decisions stay auditable.

Scope: Binance spot BTCUSDT (testnet + paper trading only; no real money).
C++20 core + Python research. L2 only (Binance gives no L3 order IDs);
synthetic L3 is reserved for deterministic unit tests of matching invariants
and never used for empirical validation.

---

## 1. Corrections applied to the v1.2 draft

| # | Draft said | v1.2 (frozen) | Why |
| --- | --- | --- | --- |
| 1 | LOB sync: first event has `U <= lastUpdateId < u` | `U <= lastUpdateId+1 <= u` (spot rule) | Draft rule is over-strict: it discards valid events and forces spurious resyncs |
| 2 | Book acceptance "within <1% error" | **Exact** integer-tick equality against golden fixtures | A book 99% correct is 100% untradeable; determinism makes exactness cheap |
| 3 | Paper fill sim: "limit orders queue position" | 3-mode FillModel (Optimistic touch / Conservative trade-through, default / Pessimistic N-events); mandatory sensitivity table per strategy | Binance L2 has no queue positions; simulating them invents maker alpha |
| 4 | Float price structures (`tick_size=0.01` as double) | Integer ticks/lots everywhere; decimal strings parsed to integers without binary FP | FP drift breaks determinism and golden files |

## 2. Re-inserted safeguards (from v1.1; the draft omitted all of them)

1. **Dual PnL/lifecycle reconciliation.** Every backtest run is replayed
   through an independent Python reference model that shares no code with the
   C++ engine. A strategy report is invalid without a reconciliation appendix.
   (Directly motivated by the Phase-12 unwind bug that manufactured a fake
   +8.35 BTC edge.)
2. **Pre-registered control thresholds** in a versioned config file:
   positive control (AR(1) injected edge with pre-registered effect size and
   power), negative control (IID), label shuffling, lookahead/perturbation.
   Thresholds fixed by git history before results exist.
3. **Monthly sub-period reporting** in every Phase-3 report (regime-luck
   exposure; 6-month taker_ls lesson).
4. **Multi-seed validation** — every stochastic component (model init,
   resampling) run across >= 5 pre-registered seeds.
5. **Four-term lifecycle identity**
   `submitted = filled + cancelled + STP-cancelled + remaining`, asserted
   after *every* order mutation, plus reason subtotals summing to cancelled.
6. **Zero-market-impact assumption stated explicitly** (own orders invisible
   to replayed market) in every backtest report.
7. **Adverse selection metric defined upfront**: mid-price drift T ms after
   own fill, reported alongside fills/slippage; never invented post-hoc.

## 3. Conflicts resolved (v1.1 decisions kept)

* Z-score mean-reversion strategy: **killed** in prior research (-8.21 bps,
  0/10 walk-forward windows). Retained only as a documented negative control.
* Heston/SABR/local-vol: **excluded**. Options stretch is Black-Scholes only.
* LSTM/ML: prototyping only; Phase-3 acceptance = methodological correctness
  (controls pass, CIs reported), **never** positive market alpha.
* React dashboard: most cuttable item; Grafana-first.

## 4. Adopted from the v1.2 draft

* GitHub Actions CI + Dockerfile; sanitizers (ASan/UBSan) in CI.
* Latency percentiles (P50/P95/P99/P99.9) and throughput as CI regression gates.
* Binance SBE binary feed as a **post-profiling** optimization; JSON first.
* Thread pipeline + core pinning plan (§9 of draft) for the live engine.

## 5. Milestone plan and status

| Milestone | Deliverable | Status |
| --- | --- | --- |
| M1 | Order book store: locators, O(1) cancel, lifecycle accounting, property tests, Python ledger | **DONE** (Nov 19 2026) — 14/14 unit, 1M-event property suite, ASan/UBSan clean, deterministic logs |
| M2 | Matching engine: price-time crossing, partial fills, market orders, IOC/FOK, STP check-before-match, fees-at-fill, 4-term identity per mutation | **THIS MILESTONE** |
| M3 | L2 adapter: WS diff-depth + REST snapshot, sync rule `U<=L+1<=u`, fail-closed BOOK_INVALID, checkpoint/resync | next |
| M4 | Replay + FillModel (3 modes) + execution simulator | next |

### M2 frozen matching rules (inherited from the reviewed design)

1. Price-time priority; FIFO within a level.
2. Fills execute at the **resting** order's price, never the aggressor's limit.
3. Partial fills allowed; a resting order leaves the book only when remaining == 0.
4. Market-order residual is cancelled (`NoLiquidity`), never rests.
5. IOC residual expires (`Expired`); FOK is all-or-nothing (`Expired` if not
   fully executable, considering STP pre-sweep).
6. STP check-before-match, configurable policy:
   `Allow`, `CancelAggressor` (aggressor's remaining STP-cancelled, resting
   intact), `CancelResting` (self-crossing resting orders STP-cancelled,
   matching continues), `CancelBoth`.
7. Four-term identity after every mutation; fees computed at fill on
   integer tick-lot notional, floor division, maker fee to the resting side,
   taker fee to the aggressor.
8. Aggressors that do not cross rest (GTC limit) or are cancelled (everything
   else) — no order survives `place()` in a pending state.
