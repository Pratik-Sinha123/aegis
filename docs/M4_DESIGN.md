# M4 — Software Architecture (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** The mathematics is
fixed (M4_MATHEMATICAL_FOUNDATION et al.); this document derives the
component architecture from it: what M4 REUSES, what is NEW, the
interfaces, data contracts, ownership boundaries, and the
determinism/seed regime. No M1/M2/G4 contract is modified.

## 1. Dependency map (from the Phase 0 audit)

### 1.1 Reused as-is (frozen, consumed read-only)

| Component | Milestone | M4 consumption |
| --- | --- | --- |
| `L2Book` | M3 | replayed market state for every decision and trigger (`best_bid/ask`, `quantity_at`) |
| `DiffSequencer` + sync rules | M3 | replay of canonical logs: `on_diff`/`force_resync` offline; sync counters reported per run |
| `SnapshotSource` seam | M3 | replay snapshot entry; future REST source unchanged |
| `CanonicalLogWriter` / log formats | M3 | unchanged; M4 read path + NEW namespaces beside them |
| transport shells (`ws_shell`, `http_client`, `rest_shell`, `backoff`) | G4 | reused for the aggTrade adapter (§M4_DATA_REQUIREMENTS §5) |
| `InstrumentMeta`, `PriceTicks`, `QuantityLots` | M1 | all M4 integer financial arithmetic |
| M2 `FeeSchedule` + `fee_units` formula | M2 | exact fee arithmetic (floor) — reimplemented in the M4 FeeModel ONLY via the frozen formula, validated against M2 unit fixtures |
| M2 TIF/STP semantics | M2 | lifecycle transition semantics (M4_EXECUTION_ACCOUNTING §1) — same rules, new state machine (venue-side) |
| timing-sidecar discipline | G4 | L_feed calibration input (stats §2) |
| reconciliation pattern (independent Python) | G4/M1 | the M4 independent execution ledger (§5) |

### 1.2 Deliberately NOT reused (and why)

* `OrderBook`/`MatchingEngine` (M1/M2): they operate on the synthetic
  L3 store — SPEC reserves that for deterministic unit tests of
  matching invariants, never empirical validation. M4 simulates
  fills AGAINST THE REPLAYED VENUE (FillModel triggers), not
  against a local matcher. No second book, no second matcher — the
  anti-duplication rule of this milestone.
* `BinanceConnector` (M3 depth): frozen; aggTrade gets its own
  adapter (new `AggTradeConnector`), no modification.

### 1.3 New (required by the math)

| Component | Language | Derivation source |
| --- | --- | --- |
| `EventScheduler` | C++ | EVENT_MODEL §4–6 (total order key) |
| `SimulatedOrder` + `ExecutionLedger` | C++ | ACCOUNTING §1–3, §8 |
| `FillModel` (A/B/C frozen semantics + P) | C++ | FOUNDATION §3, §5 |
| `QueueEstimator` (P-MC, seeded) | C++ | FOUNDATION §3.6 |
| `LatencyModel` (fixed/empirical/joint) | C++ | EVENT_MODEL §5 |
| `FeeModel` | C++ | ACCOUNTING §4 (frozen formula) |
| `InventoryTracker` | C++ | ACCOUNTING §6; METRICS §5 |
| `ExecutionSimulator` (composition root + driver) | C++ | all of the above |
| aggTrade adapter (`AggTradeConnector`, `T`-log namespace) | C++ | DATA_REQUIREMENTS §5 |
| `m4_stats/*` (estimation, resampling, HAC, walk-forward, calibration, controls) | Python | STATISTICAL_FRAMEWORK §11 |
| independent execution ledger | Python | ACCOUNTING §8; mission Phase 9 |
| markout/execution-quality reports | Python | METRICS §2–7 |

## 2. C++ layer — interfaces (signatures final at review)

All classes live in `include/aegis/m4/*.hpp`, `src/m4/*.cpp`
(no existing header touched). Key contracts:

* `EventScheduler` — `schedule(Event{sim_ns, class_rank, seq, payload})`;
  `run(callback)`; `serialize_schedule(path)`. Rejects any event whose
  `sim_ns` precedes its cause (INV-1, EVENT_MODEL §9).
* `ExecutionSimulator` — owns scheduler, replayed `L2Book`, fill
  models, ledger, latency, inventory; exposes `run(config)` →
  artifacts (`exec_ledger.txt`, `run_manifest.json`, metrics
  tables). Single-threaded, deterministic: same inputs + config +
  seed ⇒ byte-identical artifacts.
* `SimulatedOrder` — value type with lifecycle state, cumulative
  conservation buckets (filled/stp/cancelled/remaining), per-fill
  fee accounting; asserts the four-term identity after every
  mutation (ACCOUNTING §2).
* `FillModel` — `enum class Kind { A, B, CN }` + P as a separate
  `QueueEstimator` consumer; `on_trade(print) → optional<FillEvent>`
  for resting orders; `on_cross(replay_book, order) → FillEvent` for
  aggressive orders (taker fills consume replayed displayed
  quantity at resting prices — price-priority walk, exactly the M2
  rule set restated against venue data).
* `LatencyModel` — `draw(context, rng) → Leg delays` (fixed | empirical | joint-scenario); integer ns; provenance field per parameter.
* `FeeModel` — `fee_units(price, lots, schedule)` = frozen floor
  formula; maker/taker classification from the fill event type.
* `InventoryTracker` — FIFO lot ledger, realized/unrealized split,
  integer P&L, penalty hooks (METRICS §5 forms, config-selected).
* `QueueEstimator` — seeded MC of `Q_ahead` under allocation
  probability θ (sweepable); emits bands, never a point.
* Strategy plugin boundary: `IStrategy { on_event(const MarketView&, t) → vector<Action> }` — `MarketView` built ONLY from delivered events (INV-1 testable; no scheduler access, no future accessor exists).

## 3. Determinism and seeds

* One run = one `seed` in `run_manifest.json`; every stochastic
  component (latency draws, P-allocation MC, randomized controls)
  derives an independent child seed via a documented split (like
  `seed >> k` per component class) — component seeds are
  independently reproducible.
* Multi-seed: SPEC §2.4 ≥ 5 pre-registered seeds per reported
  result; seed spread reported as bands.
* No wall-clock, no thread timing, no unordered iteration in any
  artifact path: iteration order = insertion order (the M3 lesson,
  now a rule).
* All artifacts end with a hash line (sha256 of the file body) —
  tamper-evident, reconciliation-verifiable (G4 evidence pattern).

## 4. Data contracts

* Inputs: canonical S/D/B/A/V/F replay (+ `T` trade lines once the
  adapter lands) + `m4_config.json` (fill models, latency, fees,
  horizons, control thresholds, seeds; every parameter carries
  `provenance`).
* Outputs: `exec_ledger.txt` (ACCOUNTING §8),
  `run_manifest.json` (config hash, seed, schedule hash, sync
  counters, tie-sensitivity stats), `metrics.csv` (the A/B/C + P
  table rows), `anchor_anomaly_inventory.json` (the CR-5-dependent
  beyond-window disclosure, never omitted).
* Replay gap policy: if the replayed stream fails sync validation at
  any point, the run FAILS CLOSED (no partial-results reporting) —
  the M3 discipline applied to research artifacts.

## 5. Python layer

* `tools/m4_ledger/` — independent execution ledger: re-derives
  lifecycle, quantities, fees, inventory, P&L, and every metric from
  the replay stream + config; shares NO code with C++ (mission
  rule; SPEC §2.1). Emits reconciliation appendix: per-order,
  per-identity, per-fee, per-metric diffs; exact match required.
* `tools/m4_stats/` (§STATISTICAL_FRAMEWORK §11) — estimation,
  block bootstrap, HAC, walk-forward + purge/embargo, calibration,
  controls executor; every tool seeded and fixture-tested.
* `tools/m4_report/` — the mandatory A/B/C sensitivity table + P
  band + sub-period tables + control verdicts; refuses to render
  when reconciliation or controls are missing (fail-closed).
* Research notebooks: read-only over artifacts; never a source of
  truth (artifacts are).

## 6. Ownership boundaries

* C++ owns: event processing, fill determination, accounting,
  determinism. C++ NEVER estimates a statistical model.
* Python owns: estimation, testing, calibration, validation,
  reports. Python NEVER computes an order's accounting state except
  as the independent re-derivation for reconciliation (dual roles:
  researcher vs auditor — same codebase, separate entry points,
  separate artifacts).
* The frozen line: no M4 code links `OrderBook`/`MatchingEngine`
  into any empirical-validation path; a lint/CI check asserts this
  mechanically (grep the link layer).

## 7. Build & test integration

* New `src/m4/` translation units behind the existing CMakeLists
  `add_library` (appended — file itself edited only by adding the
  new sources/tests, no existing entries touched); tests:
  `tests/m4_*_tests.cpp` following the existing 22-test harness
  (AssertContext, deterministic).
* Every unit fixture from the worked examples (E1–E6, U-M1–M4,
  scheduler ties, identity storms × seeds).
* CI gates: existing 22 + new suites green; ASan/UBSan on M4 paths
  (the G4 verification discipline, extended).

## 8. Complexity & performance contract

* Per-event O(log n) scheduler pop + O(book ops) replay; target
  sustained replay+simulation > 20 k events/s per core (well under
  the measured offline engine's >200 k/s parse headroom) —
  acceptance gate re-measured at M4 time, not assumed.
* Memory: O(open orders + book) — bounded, no growth with run
  length except ledger files.

— End of M4_DESIGN.md (v1.0 DRAFT).