# AEGIS — Verified L2 Market-Data Engine

AEGIS is a from-scratch, **verification-first** market-data and
execution-research engine for Binance-style feeds. It is built in four
strict layers:

* a **deterministic integer-domain core** — order book, matching
  engine, the WebSocket diff-sequencing state machine, the aggTrade
  adapter, and a discrete event scheduler + latency model (no floating
  point, no clocks, no I/O in the decision path);
* a **live transport layer** — a hand-rolled WebSocket codec/shell and
  REST snapshot shells (reconnect, backoff, rate awareness) that feed
  the frozen core through narrow seams and record every byte;
* an **independent offline audit layer** — Python reference ledgers
  that re-derive every decision, and a second-snapshot **anchor
  protocol** that mathematically proves the day's diff-derived book
  against a freshly fetched REST snapshot;
* an **event simulation layer** — a deterministic single-threaded
  EventScheduler (total order `(sim_ns, class_rank, seq)`, generation-
  stamped handles, cancellation-before-execution) with a seeded
  splitmix64 + Lemire latency model, canonical trace + FNV-1a digest.

Every claim below is backed by executed, recorded evidence: 28/28
CTest tests, zero-warning builds, ASan/UBSan-clean runs, byte-identical
replays, cross-language reconciliation, negative controls, and
committed live-run artifacts under `evidence/`.

**Status (2026-12-03)**

| Layer | State |
| --- | --- |
| M1 — order book | COMPLETE, verified (2026-11-19) |
| M2 — matching engine | COMPLETE, verified (2026-11-27) |
| M3 — diff-sequencing core + Binance connector | COMPLETE, verified (2026-11-28) |
| G4 — live transport shells, driver, anchor protocol, offline validator | IMPLEMENTED + LIVE SMOKE-VERIFIED (BTCUSDT, ETHUSDT, 2026-11-30) |
| T1 — independent mathematical review of the M4 design | EXECUTED — APPROVED WITH DOCUMENTED LIMITATIONS (2026-12-01) |
| T2 — aggTrade adapter (separate T-namespace trade pipeline + backfill recovery) | COMPLETE, verified + live smoke (2026-12-01) |
| T3 — deterministic EventScheduler + LatencyModel | COMPLETE, verified, CLOSED (2026-12-02) |
| 24 h symbol-day acceptance | PENDING — blocked on the CR-5 decision (`docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md`) |
| T4+ (fills, ledger, execution, statistics) | DESIGNED, NOT IMPLEMENTED — see `docs/AEGIS_PROJECT_CLOSURE_PLAN.md` |

AEGIS is a research and verification platform. It is **not** a
production trading system: it places no orders, connects to no
order-placement API, and makes no colocation/latency or profitability
claims.

## The problem

Public L2 feeds are adversarial to correctness: the venue batches
update ids, publishes diffs across the **full** book but snapshots
only the **top-N** levels, and the public mirror can drop, duplicate,
delay or corrupt frames. AEGIS asks one engineering question and
answers it with evidence: *can a locally maintained book be proven
correct, end to end, from recorded artifacts alone?*

## Architecture

```text
                 ┌──────────────── live transport (G4) ────────────────┐
 Binance public  │  ws_shell (watchdog reconnect)   rest_shell (retry) │
   WS / REST ───▶│  ws_codec (RFC 6455 subset)      http_client (TLS)   │
                 └───────┬───────────────────────────────┬─────────────┘
                         │ on_ws_message seam            │ snapshot/gap source
                 ┌───────▼─────────────┐       ┌──────────▼───────────┐
                 │  M3 diff sequencer   │       │  T2 aggTrade adapter │
                 │  (frozen sync rules, │       │  (strict parser, gap │
                 │   fail-closed resync)│       │   backfill, T-log)   │
                 └───────┬──────────────┘       └──────────┬───────────┘
                 ┌───────▼──────────────────────────────────▼─────────┐
                 │ integer-domain core: L2 book · order book (M1) ·   │
                 │ matching engine (M2) — no floats, no clocks, no I/O │
                 └───────────────────────────┬────────────────────────┘
                 ┌───────────────────────────▼────────────────────────┐
                 │ T3 EventScheduler (total order, cancellation) +     │
                 │ LatencyModel (splitmix64 + Lemire, canonical trace   │
                 │ + FNV-1a digest) — deterministic replay substrate     │
                 └────────────────────────────────────────────────────┘

  Offline: Python stdlib-only ledgers re-derive every decision from the
  recorded artifacts; the anchor protocol proves the book against a
  freshly fetched REST snapshot.
```

| Component | Files | Role |
| --- | --- | --- |
| Order book (M1) | `include/aegis/orderbook.hpp`, `src/orderbook.cpp` | resting-order store; integer ticks/lots; O(1) expected cancel; four-term lifecycle identity |
| Matching engine (M2) | `matching.hpp/cpp` | price-time priority, partial fills, GTC/IOC/FOK, four STP policies, integer fee floor |
| L2 book + sequencer (M3 core) | `l2book.hpp/cpp`, `sync.hpp/cpp` | venue price→qty levels; frozen sync state machine (cover rule, continuity, fail-closed resync) |
| Binance connector (M3 live) | `binance.hpp/cpp`, `feedlog.hpp/cpp` | strict integer-only JSON parsing; canonical log/trace writers; sentinel records for rejected frames |
| Trade adapter (T2) | `trade.hpp/cpp`, `src/t2_driver.cpp` | aggTrade parsing (WS + REST), duplicate/gap detection, bounded backfill recovery, canonical T-log / W-trace / Z-state |
| Scheduler + latency (T3) | `sched.hpp/cpp`, `latency.hpp/cpp` | discrete event scheduler: total order, generation-token handles, cancellation-before-execution; seeded splitmix64 + Lemire latency draws; canonical trace + FNV-1a digest |
| Transport (G4) | `ws_codec.hpp/cpp`, `ws_shell.hpp/cpp`, `http_client.hpp/cpp`, `rest_shell.hpp/cpp`, `backoff.hpp` | hand-rolled WS frame codec, WS shell with watchdog reconnect, HTTPS/1.1 client, REST snapshot shell with retry ladder |
| Driver (G4) | `src/g4_driver.cpp` | capture lifecycle, post-anchor raw routing, manifests/status; single-threaded; no connector buffering |
| Offline audit | `python/independent_ledger.py`, `independent_matching_ledger.py`, `independent_l2_ledger.py`, `anchor_validator.py`, `replay_timing.py`; `tests/scheduler_validator.py`, `tests/trade_ledger_validator.py` | independent re-derivations, anchor dual-derivation, offline latency analysis; T3/T2 fixture validation with negative controls |

The core has no dependency on the transport layer: `BinanceConnector`
sees only `on_ws_message` and `SnapshotSource` seams, so the exact
same core code paths run offline against fixtures and live against
Binance.

## Synchronization model (frozen)

Given the last applied update id `L`: events with `u ≤ L` are stale
and dropped; the first applied event must cover `L+1` (`U ≤ L+1 ≤ u`);
subsequent events must continue (`U == prev_u + 1`). Gaps and
malformed events trigger a **fail-closed resync**: re-fetch a
snapshot, re-evaluate the event, drop-and-count if still
unresolvable. The book is never exposed in an unverified state.
Canonical formats are timestamp-free (arrival-order `S`/`D` + level
lines, per-event `V` traces, `F` final state) so a recorded log
replays **byte-identically**.

## Verification discipline

1. **Unit tests** with full O(N) invariant scans after every mutation.
2. **Seeded property tests** with injected noise (duplicates, gaps,
   corrupt-but-parsable ranges, unparseable frames, disconnects) and
   exact final-level compare against ground truth.
3. **Deterministic replay**: recorded logs reproduce traces and final
   states byte-identically — including **cross-binary** replay (core
   harness replays connector-produced fixtures with no shared code).
4. **Independent Python ledgers**: full reference re-implementations
   that re-derive every decision and compare every event, counter and
   checksum, plus exact final levels — on C++-emitted artifacts only.
5. **Negative controls**: a single tampered lot, fill, or V-line must
   fail reconciliation with an exact expected-vs-got diff.
6. **ASan + UBSan** on every suite (units, property runs, replays,
   fixtures).
7. **Live smoke with committed artifacts**: logs, traces, raw frames,
   timing sidecars, manifests and reports are committed under
   `evidence/`, and every verification layer re-runs on them offline.

## Verified capabilities matrix

| Capability | Unit/property | Sanitizers | Independent ledger | Live evidence |
| --- | --- | --- | --- | --- |
| Order book (M1) | ✅ | ✅ | ✅ reconciled | n/a (offline) |
| Matching engine (M2) | ✅ | ✅ | ✅ reconciled | n/a (offline) |
| L2 diff synchronization (M3 core) | ✅ | ✅ | ✅ reconciled | n/a (offline) |
| Binance connector (M3 live) | ✅ | ✅ | ✅ reconciled | n/a (offline) |
| WS/REST transport + reconnect/backoff (G4) | ✅ incl. reconnect integration tests | ✅ | n/a (sidecars) | ✅ smoke BTCUSDT + ETHUSDT |
| Canonical capture + ledger reconciliation | ✅ fixtures | ✅ | ✅ | ✅ both live runs RECONCILED |
| Anchor protocol (dual derivation, EC-1…14) | ✅ synthetic matrix | ✅ | validator is itself the independent check | ✅ executed live; verdicts below |
| aggTrade pipeline (T2) | ✅ incl. recovery integration tests | ✅ | ✅ reconciled (`tests/trade_ledger_validator.py`) | ✅ smoke live run (2026-12-01) |
| EventScheduler + LatencyModel (T3) | ✅ 14/14 integration, 7/7 stress | ✅ (perf floors uninstrumented-only, documented) | ✅ golden fixture + 10/10 negative controls | n/a (offline, deterministic) |
| 24 h symbol-day acceptance | — | — | — | ❌ pending (CR-5 decision) |

## Live evidence (2026-11-30)

* **BTCUSDT 09:03:51Z** — ledger reconciliation **RECONCILED** (every
  `V` line + final state re-derived independently). Anchor comparison
  at the common boundary `u_b`: 108 discrepancies, **all**
  `missing_in_B` at prices deeper than the venue's top-1000 snapshot
  window; **zero quantity mismatches** inside the reported domain.
* **ETHUSDT 10:04:23Z** — ledger **RECONCILED**. Anchor: 113
  discrepancies — 94 `missing_in_B` (deeper than the top-1000 window)
  and 19 `extra_in_B` (inside the anchor window but outside derivation
  A's knowledge, the signature of window drift between the two
  snapshot fetches); **zero quantity mismatches**.
* Under the frozen v1.1 exact-equality gate both runs are reported
  **FAIL/LEVEL_MISMATCH** — never reinterpreted. The root cause is the
  structural top-N-snapshot vs full-book-diff domain mismatch; the
  proposed fix (knowledge-state domain formalism + optional deeper
  anchor) is `docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md` (revision 2),
  **pending owner approval**.
* `evidence/` contains all three same-day G4 captures — including an
  earlier attempt that failed honestly and is kept unchanged for the
  record — plus the T2 aggTrade live capture
  (`t2-live-run-20261201T112747Z`).

## Build and test

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure        # 28/28
```

Sanitizer verification build (as used for G4 verification):

```bash
cmake -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-san -j && ctest --test-dir build-san --output-on-failure
```

Offline audit tools (Python 3, stdlib only) — usage documented in the
corresponding design docs:

| Tool | Purpose |
| --- | --- |
| `python/independent_ledger.py` | M1 order-book op-log reconciliation |
| `python/independent_matching_ledger.py` | M2 matching event-stream re-derivation |
| `python/independent_l2_ledger.py` | M3/G4 L2 sync re-derivation; every `V` line, counters, checksums |
| `python/anchor_validator.py` | G4 anchor dual-derivation, EC-1…14 synthetic matrix |
| `python/replay_timing.py` | offline latency analysis over captured raw frames + sidecars |
| `tests/trade_ledger_validator.py` | T2 trade-pipeline reconciliation (T-log, W-trace, Z-state) |
| `tests/scheduler_validator.py` | T3 golden-fixture validation incl. 10 negative controls |

## AEGIS Playground (interactive web app)

`webapp/` ships a functional web application over the frozen engines —
**Upload → Inspect → Map → Configure → Execute → Explore → Export** on
user-provided CSV/JSON. Every result is computed by the real `aegis_play`
C++ binary via a thin JSON binding (`src/play_cli.cpp`); no engine logic
is re-implemented or modified, and the full `ctest` still passes 28/28.

```bash
# local
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target aegis_play -j
cd webapp/backend && pip install -r requirements.txt
AEGIS_PLAY_BIN=$PWD/../../build/aegis_play uvicorn app:app --port 8000
# or containerized
docker compose -f webapp/docker-compose.yml up --build -d
```

See `webapp/README.md` for the full guide (workflow, API, safety limits,
verification evidence, honest limitations, deployment steps).

## Repository layout

```
aegis/
├─ include/aegis/   types.hpp result.hpp orderbook.hpp matching.hpp
│                    l2book.hpp sync.hpp feedlog.hpp binance.hpp
│                    backoff.hpp http_client.hpp rest_shell.hpp
│                    ws_codec.hpp ws_shell.hpp
├─ src/              orderbook.cpp matching.cpp l2book.cpp sync.cpp
│                    feedlog.cpp binance.cpp http_client.cpp
│                    rest_shell.cpp ws_codec.cpp ws_shell.cpp
│                    g4_driver.cpp play_cli.cpp (playground binding)
├─ tests/            unit + property tests per milestone,
│                    binance_{unit,property}_tests.cpp,
│                    aggtrade_{unit,recovery}_tests.cpp,
│                    scheduler_{integration,stress}_tests.cpp,
│                    {http_client,rest_shell,ws_codec,ws_shell}_tests.cpp,
│                    g4_reconnect_tests.cpp,
│                    anchor_validator_tests.py, replay_timing_tests.py,
│                    scheduler_validator.py, trade_ledger_validator.py,
│                    test_harness.hpp, fixtures/ (committed replay fixtures)
├─ python/          5 independent audit tools (table above)
├─ docs/            34 design/spec/report documents (index below)
├─ evidence/        4 committed live captures (logs, traces, raw,
│                    sidecars, manifests, reports, hashes)
├─ webapp/           interactive playground: backend/ (FastAPI), frontend/
│                    (no-build SPA), Dockerfile.py, docker-compose.yml
├─ CMakeLists.txt   28 registered tests
└─ .gitignore       build/sanitizer artifacts; evidence-size policy
```

## Documentation index

| Document | Content |
| --- | --- |
| `docs/SPEC_v1.2.md` | frozen engine specification (M1/M2 semantics) |
| `docs/M3_DESIGN.md` | M3 core design + draft corrections record |
| `docs/M3_LIVE_DESIGN.md` | M3 connector design (frozen before implementation) |
| `docs/G4_DESIGN.md` | G4 live integration design (v1.1) |
| `docs/G4_ANCHOR_PROTOCOL.md` | anchor protocol v1.1: dual derivation, proofs, EC-1…14 |
| `docs/G4_ACCEPTANCE.md` | acceptance gates and criteria (T9/G4-F) |
| `docs/G4_IMPLEMENTATION_PLAN.md` | T1–T7 task plan |
| `docs/G4_RISK_REGISTER.md` | risks R1–R16 with mitigations/detection |
| `docs/G4_LIVE_PLAN.md` | superseded 28-Nov precursor (kept for record) |
| `docs/G4_FINAL_REPORT.md` | G4 acceptance matrix, scorecard, defect log |
| `docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md` | pending change request (rev 2): domain-bounded comparison |
| `docs/T2_PROTOCOL_NOTE.md`, `docs/T2_VALIDATION.md` | aggTrade protocol facts + T2 verification record |
| `docs/T3_DESIGN.md`, `T3_EVENT_ORDERING.md`, `T3_LATENCY_MODEL.md` | frozen T3 contracts |
| `docs/T3_VALIDATION.md`, `T3_FINALIZATION_AUDIT.md`, `T3_RISK_REGISTER.md` | T3 evidence, audit, residual risks |
| `docs/M4_T1_INDEPENDENT_REVIEW.md` | independent mathematical review verdict |
| `docs/AEGIS_PROJECT_CLOSURE_PLAN.md` | milestone assessment + bounded closure proposal |
| `docs/PROJECT_STATUS.md` | full project history and phase log |
| `docs/RELEASE_READINESS.md` | release audit, git/secret-scan evidence, publication checklist |
| `webapp/README.md` | AEGIS Playground web app: quickstart, API, limits, deployment, honest scope |

(M4 design-phase documents — mathematical foundation, event model,
execution accounting/metrics, statistical framework, data requirements,
acceptance criteria, implementation plan, risk register — describe the
**unimplemented** T4+ layer; see the closure plan.)

## Milestone history — verification records

### T3: EventScheduler + LatencyModel (COMPLETE, CLOSED Dec 2 2026)

Single-threaded discrete event scheduler over a frozen total order
`(sim_ns, class_rank, seq)`: same-timestamp events execute in a
deterministic class-then-arrival order, and a child event scheduled at
the same `sim_ns` as its generator can never precede its cause (the
parent is popped and marked terminal before its handler runs).
Cancellation is checked before execution (cancelled entries skip at
pop); handles carry generation tokens, so stale handles can never alias
a new event; sequence numbers are monotone and fail-closed on
overflow.

The latency model draws per-leg latencies from leg-specific weight
distributions via splitmix64 + Lemire flooring (`floor(u·W/2^64)`),
never rejection-sampling — one draw per leg, cross-language identical.
Every run emits a canonical `Q`/`X`/`C`/`N`/`Z` trace sealed by an
FNV-1a 64 digest over the canonical bytes.

Verification (all evidence in `docs/T3_VALIDATION.md`):

- Integration **14/14** (chain propagation, rank order, same-timestamp
  children, `run_until` interleaving, byte determinism, joint
  distribution, overflow/cancellation/budget/re-entrancy, digest
  recompute, handle semantics).
- Stress/adversarial **7/7** (zero-time loop under budget, 20k-op
  past/overflow churn, 10k stale-generation cycles, 50k cancel storm,
  **100k-event two-run digest equality** + different-seed inequality,
  2×1M latency draws identical).
- Golden fixture: 65 canonical lines (31 Q, 30 X, 1 C, 2 N, 1 Z), 30
  latency draws, digest `0DFF6881F8D91D2C` — reproduced byte-identically
  from fresh builds, including under sanitizers.
- Independent Python validator (stdlib only, zero shared code)
  re-derives every draw and the digest from the fixture; **10/10
  negative controls individually detected** (reordered/duplicated
  events, time mismatch, past execution, duplicate seq,
  executed-cancelled, removed/corrupted lines, corrupted digest).
- ASan + UBSan + LeakSanitizer: zero memory-safety findings; the
  throughput sanity floors are intentionally checked only in
  uninstrumented builds (documented limitation, not a defect).
- Measured on Release, aarch64, shared 4-core container — single
  unwarmed run, so treat as directional evidence, not a benchmark
  claim: **insert 2.9M events/s, extract 1.16M/s, step p50 815 ns,
  p95 1168 ns, p99 1324 ns, p99.9 1601 ns** at 200k peak pending
  (run-to-run variation observed ±4%).

### T2: aggTrade adapter (COMPLETE, verified + live smoke Dec 1 2026)

A separate T-namespace trade pipeline beside the L2 path: strict
aggTrade frame/REST-row parsing (integer-domain price/qty with
instrument bounds, no silent rounding), duplicate/gap detection by
aggregate-trade id `a`, and **bounded REST backfill recovery** — a gap
triggers paged `fromId` fetches that fill exactly the missing id range;
venue-side id skips, page-bounds exhaustion, or fetch failure all
declare `Invalid` (fail-closed, counters exposed). Canonical T-log,
per-event W-trace and final Z-state are reconciled by the independent
Python ledger; recovery paths are covered by dedicated integration
tests (gap→backfill→accept, venue skip, fetch failure, bounds
exhaustion, overshoot dedup). Live smoke run committed under
`evidence/`.

### M3: Binance L2 adapter — core + connector (COMPLETE, verified Nov 28 2026)

Per `docs/M3_DESIGN.md` and `docs/M3_LIVE_DESIGN.md` (both frozen
before implementation; M3_DESIGN records the 8 corrections applied to
the v1.2 draft). The core — `L2Book` (atomic validate-then-apply,
qty-0 erases idempotently, duplicate-price last-wins, cross-language
uint64 checksums) and `DiffSequencer` (the frozen sync state machine
described above) — is dependency-free and deterministic. The connector
(`binance.hpp/cpp` + `feedlog.hpp/cpp`) adds a strict recursive-descent
JSON subset parser (integers only, no floats/negatives/exponents,
bounded depth, lone-surrogate rejection), exact-scale decimal→
ticks/lots conversion, and rejected-frame **sentinel `D` records**
(`u < U`, no levels) that drive the frozen malformed+resync path.

Verification (g++ 13.3 C++20, aarch64 serverless, all run Nov 28
2026):

- Core unit **20/20** (sync edge cases: exact cover, span, stale, gap,
  duplicate, malformed range/levels, exhausted resync, fail-closed
  start; atomicity, level semantics, checksums, decimal parser incl.
  overflow/malformed).
- Core property 200k ops with injected noise (3% duplicate, 3% dropped
  → gaps, 2% corrupted ranges): 15,020 resyncs, 4,103 malformed,
  16,773 stale drops; per-op invariants; exact final level compare vs
  ground truth after a forced resync.
- Connector unit **60/60**, incl. a fully hand-computed synthetic
  session (cover/apply, stale, duplicate, drop→gap→resync,
  rejected-frame sentinel, reconnect inertness, finalize anchor).
- Connector property 50k-op live sessions × 5 seeds (42/7/99/1234/
  31337), noise per 1000 ops incl. 1% disconnect/reconnect; all
  reconciled.
- Determinism: same seed twice → byte-identical log/trace/final/raw.
- Replay: internal byte-compare on every run, plus **cross-binary**:
  the core harness replays the committed connector-produced fixture
  (`tests/fixtures/live_fixture.*`, seed 777, 20k ops) byte-identically.
- Independent Python ledger: every `V` line (state, L, counters,
  checksums) and exact final levels on 5 seeds (largest: 193,951
  events, 15,021 fetches) — **RECONCILED**; negative control (±1-lot
  tampered level) → MISMATCH with exact diff.
- ASan + UBSan clean.

### M2: Matching engine (COMPLETE, verified Nov 27 2026)

Aggressing-order matching on top of the M1 book, per SPEC v1.2 §5.
The OrderBook stays a pure resting-order store — every engine mutation
goes through submit / cancel / record_fill / record_stp, so the frozen
lifecycle accounting is enforced on the same paths as M1.

- **Price-time priority**, FIFO within a level; fills execute at the
  **resting** order's price.
- **Partial fills**; resting orders leave the book only at
  remaining == 0.
- **Market orders**: fill-what-is-available; residual cancelled
  (`NoLiquidity`), never rests.
- **TimeInForce**: GTC (limit residual rests), IOC (residual
  `Expired`), FOK (all-or-nothing `Expired`, after the STP pre-sweep).
- **STP check-before-match**, policy-configurable: `Allow`,
  `CancelAggressor`, `CancelResting`, `CancelBoth`.
- **Fees at fill**: `floor(price_ticks * lots * bps / 10000)`,
  integer-only, maker to the resting side, taker to the aggressor;
  overflow-guarded.
- **Four-term identity** asserted on every aggressor exit path.

Verification: unit **28/28** (frozen rules 1-8, all four STP policies,
fee floor arithmetic, modify-loses-priority, rejection paths);
property 200k ops × all four STP policies (seeds 42/99/123/7) plus a
1M-op run in 0.9 s; determinism byte-identical; independent Python
matching ledger re-derives every match decision (largest run: 795k
ops, 549,681 orders — reconciled); negative control (one corrupted
fill lot → exact expected-vs-got diff); ASan/UBSan clean.

### M1: Order book (COMPLETE, verified Nov 19 2026)

Synthetic-L3 resting-order book per the frozen engine rules v1.0 and
the STP conservation & complexity amendment v1.1:

- **Integer domain**: prices in ticks, quantities in lots — no
  floating point.
- **Structure**: `std::map<PriceTicks, PriceLevel>` per side (bids
  descending, asks ascending), per-level `std::list<OrderNode>` FIFO
  queues, and `std::unordered_map<OrderId, OrderLocator>` holding
  **both** the level-map iterator and the FIFO node iterator —
  cancellation is O(1) expected with no price-key search.
- **Lifecycle accounting** (frozen): four mutually exclusive buckets
  per order, `submitted == filled + cancelled + stp_cancelled +
  remaining`, asserted after **every committed transition**; six
  mutually exclusive non-STP cancellation reasons summing to
  `cancelled`.
- **Modify = cancel(Replaced) + resubmit** — replacement loses queue
  priority. **Order-ID uniqueness**: active duplicates rejected;
  terminal IDs not reusable while history is retained.
- **Exception-safe insertion**: index-insertion failure rolls back the
  list node and any newly created level.

Verification: unit suite with full invariant scans, seeded property
tests incl. the 1M-op run, determinism, independent ledger
reconciliation, negative control, ASan/UBSan clean.

## Complexity contract

N = active orders, L = non-empty levels on a side.

| Operation | Complexity |
| --- | --- |
| Add resting order | O(log L) |
| Cancel order | O(1) expected (hash + list erase; amortized O(1) level erase by iterator) |
| Find order by id | O(1) expected, O(N) worst case (hash) |
| Best bid / ask | O(1) (`begin()` of sorted map) |
| Top-D snapshot | O(D) |
| Total quantity by side | O(1) (maintained counters) |

Hash-table bounds are expected/amortized, not adversarial worst
case; rehash is occasionally O(N). Stated explicitly — no strict-O(1)
claims.

## Known limitations and non-goals

- **Top-N snapshot domain (structural)**: the venue snapshots only
  the top-N levels while diffs cover the full book, so at any fixed
  `limit` a long capture accumulates diff-touched levels beyond the
  anchor window. The exact-equality anchor gate therefore fails at
  the domain margin on live data (see Live evidence); the proposed
  domain-bounded rule is **CR-5, pending approval — not implemented**.
- **24 h symbol-day acceptance is pending** — deliberately not claimed
  until CR-5 is decided and the runs are executed.
- **No performance claims beyond the stated complexity contracts.**
  Live captures run against the public mirror (observed transit
  ~0.5–1.2 s); nothing here is colocation-grade, and no such claim is
  made.
- **Non-goals**: order placement, execution, strategy research on this
  codebase's outputs, and M4+ — the roadmap is frozen; no features
  beyond the accepted change-request process.
- `std::list` nodes are individually heap-allocated (no arena;
  deliberate). FOK crossable-quantity/STP sweeps copy a level snapshot
  (O(L)) — correctness first, no premature optimization.
- Toolchain: g++ 13.3, C++20, CMake ≥ 3.16; Python 3, stdlib only.
  Verified on aarch64 Linux (serverless).

## License

**To be determined — owner decision required.** No license has been
chosen yet; until one is, this code must not be redistributed. See
`docs/RELEASE_READINESS.md` for the options considered.
