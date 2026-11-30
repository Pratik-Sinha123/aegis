# AEGIS — Verified L2 Market-Data Engine

AEGIS is a from-scratch, **verification-first** engine for maintaining
and auditing a limit-order book from Binance-style L2 market data. It
is built in three strict layers:

* a **deterministic integer-domain core** — order book, matching
  engine, and the WebSocket diff-sequencing state machine (no floating
  point, no clocks, no I/O in the decision path);
* a **live transport layer** — a hand-rolled WebSocket codec/shell and
  REST snapshot shells (reconnect, backoff, rate awareness) that feed
  the frozen core through narrow seams and record every byte;
* an **independent offline audit layer** — Python reference ledgers
  that re-derive every decision, and a second-snapshot **anchor
  protocol** that mathematically proves the day's diff-derived book
  against a freshly fetched REST snapshot.

Every claim below is backed by executed, recorded evidence: 22/22
CTest tests, zero-warning builds, ASan/UBSan-clean runs, byte-identical
replays, cross-language reconciliation, negative controls, and
committed live-run artifacts under `evidence/`.

**Status (2026-11-30)**

| Layer | State |
| --- | --- |
| M1 — order book | COMPLETE, verified (2026-11-19) |
| M2 — matching engine | COMPLETE, verified (2026-11-27) |
| M3 — diff-sequencing core + Binance connector | COMPLETE, verified (2026-11-28) |
| G4 — live transport shells, driver, anchor protocol, offline validator | IMPLEMENTED + LIVE SMOKE-VERIFIED (BTCUSDT, ETHUSDT, 2026-11-30) |
| 24 h symbol-day acceptance | PENDING — blocked on the CR-5 decision (`docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md`) |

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

| Component | Files | Role |
| --- | --- | --- |
| Order book (M1) | `include/aegis/orderbook.hpp`, `src/orderbook.cpp` | resting-order store; integer ticks/lots; O(1) expected cancel; four-term lifecycle identity |
| Matching engine (M2) | `matching.hpp/cpp` | price-time priority, partial fills, GTC/IOC/FOK, four STP policies, integer fee floor |
| L2 book + sequencer (M3 core) | `l2book.hpp/cpp`, `sync.hpp/cpp` | venue price→qty levels; frozen sync state machine (cover rule, continuity, fail-closed resync) |
| Binance connector (M3 live) | `binance.hpp/cpp`, `feedlog.hpp/cpp` | strict integer-only JSON parsing; canonical log/trace writers; sentinel records for rejected frames |
| Transport (G4) | `ws_codec.hpp/cpp`, `ws_shell.hpp/cpp`, `http_client.hpp/cpp`, `rest_shell.hpp/cpp`, `backoff.hpp` | hand-rolled WS frame codec, WS shell with watchdog reconnect, HTTPS/1.1 client, REST snapshot shell with retry ladder |
| Driver (G4) | `src/g4_driver.cpp` | capture lifecycle, post-anchor raw routing, manifests/status; single-threaded; no connector buffering |
| Offline audit | `python/independent_ledger.py`, `independent_matching_ledger.py`, `independent_l2_ledger.py`, `anchor_validator.py`, `replay_timing.py` | independent re-derivations, anchor dual-derivation, offline latency analysis |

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
* `evidence/` contains all three same-day captures — including an
  earlier attempt that failed honestly and is kept unchanged for the
  record.

## Build and test

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure        # 22/22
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
│                    g4_driver.cpp
├─ tests/            unit + property tests per milestone,
│                    binance_{unit,property}_tests.cpp,
│                    {http_client,rest_shell,ws_codec,ws_shell}_tests.cpp,
│                    g4_reconnect_tests.cpp,
│                    anchor_validator_tests.py, replay_timing_tests.py,
│                    test_harness.hpp, fixtures/ (committed replay fixtures)
├─ python/          5 independent audit tools (table above)
├─ docs/            12 design/spec/report documents (index below)
├─ evidence/        3 committed live captures (logs, traces, raw,
│                    sidecars, manifests, reports, hashes)
├─ CMakeLists.txt   22 registered tests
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
| `docs/PROJECT_STATUS.md` | full project history and phase log |
| `docs/RELEASE_READINESS.md` | release audit, git/secret-scan evidence, publication checklist |

## Milestone history — verification records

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
