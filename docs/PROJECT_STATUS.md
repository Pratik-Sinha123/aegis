# AEGIS — Complete Project Work Summary

Consolidated engineering report · Project state as of 28 November 2026

> Reviewed against the actual verification evidence on 28 Nov 2026. All
test counts, event volumes, and reconciliation figures below match the
> recorded run outputs. Corrections applied vs the initial draft: (a)
exhausted resync recovery drops the event and stays `Syncing` — `Invalid`
> is reserved for failed snapshot fetch/apply; (b) the V-trace bug was a
line-numbering error, not a counter error; (c) the latent M1 snapshot
> reserve overflow survived earlier runs via malloc overcommit and surfaced
> with M2's whole-book queries.

The most important achievement so far is that AEGIS has progressed beyond a
project proposal into a tested C++/Python trading-system foundation. We have
completed and verified the local order-book foundation (M1), the matching
engine (M2), and the deterministic core of the Binance Level 2 market-data
adapter (M3 core).

The next step is not to start those components again. It is to connect the
already-tested M3 core to Binance's actual REST and WebSocket interfaces,
then build the execution simulator and quantitative strategy stack on top.

## 1. Project objective and engineering philosophy

AEGIS is being developed as a high-frequency trading research and execution
platform, with two application languages:

* **C++**: the performance-sensitive trading infrastructure, market-data
  processing, order books, matching, execution, and risk components.
* **Python**: independent verification, quantitative research, statistical
  modelling, mathematical analysis, backtesting, and reporting.

The engineering philosophy is unusually strict for a portfolio project. We
are not treating a successful compilation or a plausible backtest as proof
that a component works. Each milestone follows this sequence:

1. Freeze the specification and invariants.
2. Review the design for contradictions and missing controls.
3. Implement the component.
4. Run unit tests.
5. Run seeded property-based and stress tests.
6. Verify deterministic replay.
7. Independently reproduce the results in Python.
8. Run negative controls to prove the checker can detect errors.
9. Run sanitizers.
10. Record the evidence and update the project documentation.

This approach has already paid off: the independent Python implementations
caught discrepancies that ordinary C++ tests did not.

## 2. Specification review — SPEC_v1.2

Before building the matching engine, the project specification was reviewed
against the frozen safeguards and the existing implementation.

### 2.1 Binance synchronization rule

The correct first-update condition is `U <= L+1 <= u`, where `L` is the
snapshot's `lastUpdateId`, `U` is the first update ID in a depth event, and
`u` is the final update ID in that event. The first processed event must
cover the first update needed after the snapshot. The previous draft's
condition was incorrect.

### 2.2 Exact book consistency

We rejected the proposed tolerance-based acceptance rule. A reconstructed
order book must match exactly. A small percentage discrepancy is still a
discrepancy; the system must not silently accept a potentially corrupted
book.

### 2.3 Correct separation of fill models and order instructions

* **Fill models A/B/C**: Optimistic touch, Conservative one-level
  trade-through, and Pessimistic N-level trade-through. They estimate whether
  an order *would have executed* against aggregated market data.
* **Time-in-force**: GTC, IOC, FOK. They describe how *our* order behaves.

These describe different things and must not be conflated.

### 2.4 Integer financial representation

Prices and quantities use integer ticks and lots rather than floating-point
representations. This prevents floating-point rounding from silently
affecting price comparisons, order quantities, matching, fees, and lifecycle
accounting.

### 2.5 Lifecycle accounting

The matching engine maintains the four-term identity:

`Q_submitted = Q_filled + Q_stp_cancelled + Q_cancelled + Q_remaining`

The STP-cancelled bucket is important. A three-term identity would omit a
real order-lifecycle outcome.

### 2.6 Other safeguards restored

The review also restored or added: independent P&L reconciliation,
pre-registered experimental controls, monthly reporting, multi-seed
validation, and upfront adverse-selection metrics.

The research lessons also ruled out treating z-score mean reversion as a
live strategy, relying on Heston/SABR calibration as a project priority, or
using an LSTM as alpha merely because it produced an attractive historical
AUC.

The corrected specification was frozen as `docs/SPEC_v1.2.md`, with the
draft's errors documented.

## 3. Milestone 1 — Order-book foundation (complete, verified)

M1 established the core order-book data structure and its accounting
invariants: bid/ask price levels, price-ordered book structure, order
submission and cancellation, quantity tracking, order lifecycle accounting,
book snapshots, and invariant checks.

The M1 book is a **synthetic L3-style resting-order store**. It is important
to be precise here: M1 did not itself connect to Binance. That connection
belongs to the later M3 adapter. No latency claims exist for M1 — none were
measured.

The order book was kept as a clean storage and accounting component. The
matching engine does not maintain a second, competing representation of
order state; it operates through the book's submission, cancellation, fill,
and STP mutation paths. That makes the order book's accounting rules
enforceable rather than merely descriptive.

Targeted corrections made during later work (not an architecture change): a
latent `snapshot()` reserve overflow — huge reserve requests succeeded only
via malloc overcommit until M2's whole-book queries hit the vector
`max_size()` check — and market orders bypassing the minimum-price check
(price normalized to 0, never resting).

## 4. Milestone 2 — Matching engine (complete, verified)

### 4.1 Price-time priority

Better prices execute first; orders at the same price execute FIFO; bids
ordered highest-to-lowest, asks lowest-to-highest.

### 4.2 Execution at the resting price

An aggressive order matching a resting order executes at the resting order's
price.

### 4.3 Partial fills and residual behaviour

Market orders fill what is available (residual cancelled `NoLiquidity`);
IOC orders may partially fill and cancel the remainder (`Expired`); FOK
orders execute completely or not at all (`Expired`); eligible GTC limit
residuals rest on the book.

### 4.4 Self-trade prevention

| Policy | Behaviour |
| --- | --- |
| Allow | Self-trades execute normally |
| CancelAggressor | Cancel the aggressor's remaining quantity |
| CancelResting | Cancel the conflicting resting order and continue matching past it |
| CancelBoth | Cancel both sides of the self-cross |

STP is checked before executing the relevant match (check-before-match).

### 4.5 Fee engine

Integer arithmetic with maker and taker fees, basis-point calculations,
deterministic floor division, and overflow guards. No floating-point
rounding in financial accounting.

### 4.6 Four-term identity enforcement

The engine asserts the lifecycle identity on every execution path, so an
order's quantity cannot silently disappear from the accounting system.

### 4.7 Independent Python matching ledger

The Python reference implementation does not simply read the C++ output and
add up reported fills. It **independently re-derives matching decisions** and
compares the expected event stream against the C++ engine's event stream,
checking matching decisions, order lifecycles, fill quantities, resting
quantities, STP events, fee calculations, and final book levels. This is
much stronger than comparing only final P&L or final book state.

### 4.8 M2 verification results

* 28/28 matching unit tests.
* 8/8 CTest cases (M1 regression intact).
* 200k operations per STP policy; 1M-operation stress run.
* Same-seed runs produced byte-identical logs and final state.
* Python independently reconciled 795,000 operations and 549,681 orders
  across all four STP policies.
* A deliberately corrupted one-lot fill was detected by the checker.
* ASan and UBSan runs were clean.

Real bugs found and fixed: a dangling-pointer risk in the matching loop
(reading a level's price after the fill could erase the list node), a Python
reference-model lifecycle bug (fully filled aggressors left in levels), the
snapshot reserve overflow, and incorrect test expectations.

## 5. Milestone 3 — Binance L2 adapter core (complete, verified)

There is an important distinction: the **deterministic M3 core** has been
built and tested; the **live Binance network connector is still pending**.

### 5.1 Why a separate L2 book was necessary

Binance provides aggregated Level 2 quantities at price levels; it does not
expose individual queue positions. The M1 book represents *our own* resting
orders; the exchange's aggregated market book is a different data structure.
We therefore implemented a separate `L2Book` rather than inserting Binance's
aggregated quantities into the M1 order book as if they were individual
orders. This distinction matters directly for realistic execution
simulation (M4).

### 5.2 L2Book implementation

Price-to-quantity maps for bids (descending) and asks (ascending), level
updates, zero-quantity deletion (idempotent), duplicate-price handling with
last update winning, and **atomic validate-then-apply**: a malformed level
cannot partially mutate the book. Cross-language uint64 checksums
(`sum(price * qty)` per side) can be reproduced independently in Python.

### 5.3 Synchronization state machine

Three states: `Syncing`, `Synced`, `Invalid`. The process: obtain a snapshot
and record `L`; discard events with `u <= L`; find the first event covering
`L+1` (`U <= L+1 <= u`); apply it; require continuity
`U_next = u_previous + 1` thereafter; resynchronize on gaps or malformed
events.

Fail-closed semantics, precisely:

* A gap or malformed event triggers **one resync** (fresh snapshot applied,
  state returns to `Syncing`), and the triggering event is re-evaluated
  against it.
* If the event still cannot be applied, it is **dropped and counted**
  (`resync_exhausted`); the state stays `Syncing`.
* A failed snapshot fetch/apply sets `Invalid` — the book is not exposed as
  a trusted market state until a good snapshot arrives.

Six counters are maintained for month-end reporting: snapshots, diff events,
stale-event drops, resynchronizations, malformed events, and exhausted
recovery attempts.

### 5.4 Decimal parsing without floating point

`parse_decimal_scaled` converts exchange decimal strings (e.g. "43250.15")
into integer ticks and lots at the instrument's configured scale, rejecting
invalid digits, malformed values, and overflow. No floating-point conversion
exists in this path.

### 5.5 Deterministic logs and replay

Canonical, timestamp-free formats: snapshot records (`S`), diff records
(`D`), bid levels (`B`), ask levels (`A`); a per-event verification trace
(`V`) with state, last update ID, all six counters, and both checksums; and
the final state (`F`). Wall-clock timing is kept out of the deterministic
log, so golden replay outputs stay byte-identical across hardware; latency
measurements belong in a separate sidecar.

### 5.6 Independent Python L2 ledger

A Python implementation independently reconstructs the L2 book and
synchronization state machine and compares **every** verification trace
line — sync state, last update ID, all six counters, both checksums — plus
exact final book levels. This is the M3 equivalent of the M2 matching
ledger.

### 5.7 M3 verification results

* 20/20 sync unit tests.
* 12/12 CTest cases (M1 and M2 regression intact).
* 200k noisy property operations: 15,020 resynchronizations, 4,103 malformed
  events, and 16,773 stale drops handled.
* Exact level-for-level reconstruction against generated ground truth after
  a final forced resync.
* Same-seed logs, traces, and final states byte-identical.
* Recorded replay (including the committed seed-777/20k-op fixture)
  reproduced outputs byte-for-byte, including under ASan/UBSan.
* Python reconciliation succeeded on five seeds, largest run 193,951 events
  and 15,021 snapshot fetches.
* A deliberately tampered one-lot update was detected.
* ASan and UBSan were clean.

One particularly instructive issue: a diff that triggered an interior
resync emitted its `V` trace line with the wrong event line number — the
number counted the interior snapshot record that followed the diff, so
simulation and replay disagreed by one. Every C++ test passed it; the replay
byte-compare and the independent ledger caught it. This is precisely why
multiple independent verification layers exist.

## 6. What the Binance integration actually looks like

The M3 design separates the deterministic core from the external network
layer:

1. **Binance Spot** — REST depth snapshot (initial state) + WebSocket
   `depth@100ms` live updates.
2. **C++ Binance I/O adapter** — `SnapshotSource` implementation, feed
   handler, event buffer, JSON parsing (Boost.Beast / libcurl / RapidJSON).
3. **M3 deterministic sync core** — update sequencing, `L2Book`, fail-closed
   recovery.
4. **Event log · replay · Python reconciliation** — exact reproducibility
   and independent verification.

The network connector is deliberately thin, so the hard correctness logic
was testable without live exchange connectivity.

What has **not** yet been demonstrated: a successful live Binance connection,
real-time market-data capture, or a measured live network-to-book latency.
Those require running the I/O layer in an environment with Binance network
egress. Live acceptance: second-REST-snapshot-anchored exact book compare on
at least two symbol-days.

## 7. Project architecture and code organisation

| Area | Main responsibility |
| --- | --- |
| `include/aegis/types.hpp` | Core types and integer representations |
| `include/aegis/result.hpp` | Result and error handling |
| `include/aegis/orderbook.hpp` | Our resting-order book |
| `include/aegis/matching.hpp` | Matching and execution rules |
| `include/aegis/l2book.hpp` | Exchange aggregated L2 book |
| `include/aegis/sync.hpp` | Snapshot and update synchronization |
| `src/` | C++ implementations |
| `tests/` | Unit and property tests |
| `tests/fixtures/` | Committed regression fixtures |
| `python/` | Independent reconciliation ledgers |
| `docs/` | Frozen specifications and design records |
| `CMakeLists.txt` | Build and test configuration (12 ctest entries) |

## 8. Verification engineering — arguably the strongest part of the project

| Verification layer | What it establishes |
| --- | --- |
| Unit tests | Individual rules behave as specified |
| Property tests | Invariants survive many generated operations |
| Multi-seed tests | Results are not dependent on one lucky seed |
| Deterministic replay | Identical inputs reproduce identical outputs |
| Independent Python ledger | A second implementation agrees with C++ |
| Negative control | The checker can detect deliberate corruption |
| ASan / UBSan | Memory and undefined-behaviour issues are checked |

The Python implementations are independent reference systems, not reporting
tools. The negative controls are especially important: a validator that
always says "PASS" is worthless — we deliberately corrupted event data and
confirmed the checkers failed with a specific discrepancy. The M2 and M3
evidence shows this architecture has caught real implementation and model
bugs.

## 9. What remains to be built

| Milestone | Status |
| --- | --- |
| M1 — Order-book foundation | Complete |
| M2 — Matching engine | Complete |
| M3 core — L2 book and sync | Complete |
| M3 live — Binance REST/WebSocket | Next |
| M4 — Execution simulator and fill models | Planned |
| M5 — Strategy and exchange simulation | Planned |
| M6 — Risk and portfolio engine | Planned |
| M7 — Quantitative research | Planned |
| M8 — Deployment and monitoring | Planned |

**M3 live** must: establish a real WebSocket connection; fetch REST depth
snapshots; subscribe to depth updates; feed messages into the existing sync
core; handle reconnects and network failures; capture raw messages for
replay; and verify that live data never exposes an invalid book.

**M4** applies the our-orders-vs-venue-book distinction: the simulator
estimates whether hypothetical orders would have executed under the three
frozen fill models. Binance aggTrade data is additionally needed for
trade-through logic and adverse-selection analysis — L2 data alone cannot
tell us the queue position of a hypothetical order.

**M5** builds a realistic environment for strategies against historical and
replayed conditions: order submission/cancellation, simulated fills, latency
assumptions, fees, slippage, market-impact assumptions, adversarial
scenarios, and reproducible experiments.

**M6** adds financial controls: position and inventory tracking, real-time
P&L, exposure and drawdown limits, VaR and Expected Shortfall, stress
scenarios, adverse-selection measurement, and risk-aware execution
constraints.

**M7** is where Python becomes extensive: probability and statistical
inference, volatility estimation, point-process and order-flow analysis,
market microstructure, alpha research, time-series validation, execution-cost
analysis, statistical vs economic significance, and out-of-sample /
walk-forward testing. Models must demonstrate value after transaction
costs, slippage, and realistic execution assumptions — a strong prediction
metric by itself is not proof of a profitable strategy.

**M8** connects everything into an operational platform: CI, configuration
and secrets management, monitoring, dashboards, month-end reporting,
reproducible experiment records, and deployment/recovery procedures.

These are future milestones, not work that should be described as completed
today.

## 10. What this project demonstrates technically

**C++ and systems engineering**: structured data modelling, order-book design,
matching algorithms, integer financial arithmetic, deterministic event
processing, state-machine design, error handling and recovery, memory-safety
verification.

**Python and independent modelling**: reference implementations, event-log
parsing, independent state reconstruction, reconciliation, property and
stress testing, negative-control testing.

**Financial and market-structure understanding**: price-time priority,
resting vs aggressive orders, maker/taker fees, partial fills, IOC and FOK,
self-trade prevention, aggregated Level 2 market data, snapshot
synchronization, queue-position limitations.

**Research discipline**: frozen specifications, reproducibility, independent
verification, exact acceptance criteria, evidence-based milestone completion.

The project has not yet demonstrated profitable live trading, production
exchange execution, or institutional-grade colocated HFT latency. Those would
require additional work, hardware, connectivity, and live-market evidence.
The accurate description today is a rigorously tested HFT-style trading
infrastructure foundation with a deterministic L2 data core.

## 11. The most important takeaway

The biggest accomplishment is not the order book, the matching engine, or
the Binance synchronization algorithm. It is a **repeatable engineering
methodology** for building financial infrastructure: C++ implements the
system; Python independently checks the system; tests challenge the
invariants; replay establishes reproducibility; negative controls prove that
verification can fail; sanitizers check implementation safety; frozen
specifications prevent silent weakening of requirements.

M1, M2, and the M3 deterministic core have all passed through this process.

## 12. Milestone addendum — M3 live connector core (complete, verified
Nov 28 2026)

The transport-free live-connector core was designed against the frozen
`docs/M3_LIVE_DESIGN.md` and implemented without touching the frozen
M3 core: `include/aegis/{feedlog,binance}.hpp` + `src/{feedlog,binance}.cpp`.
Everything except the socket/HTTP layer itself is real code — strict JSON
subset parser (integers only; floats, negatives, exponents, lone
surrogates, deep nesting and trailing garbage all rejected), exact-scale
decimal→integer conversion, canonical S/D/B/A + V + F writers shared by
connector and harness, and a `BinanceConnector` that routes every frame
through the frozen `DiffSequencer` verdicts with zero reimplementation.

Key frozen-decision implementations: rejected (unparseable) frames emit
a sentinel `D` record (u<U, no levels) that drives the frozen
malformed+resync path — making even corrupt input replayable and
ledger-visible; reconnect is inert (sidecar-only, per the replay-
compatibility correction); finalize performs the second-snapshot anchor.

Verification (g++ 13.3 C++20, all Nov 28 2026): 60/60 unit cases
including one fully hand-computed session with exact counters and log/
trace bytes; 50k-op synthetic live sessions × 5 seeds with injected
duplicates/drops/corrupted/unparseable frames and disconnects — exact
final level compare, per-op invariants, byte-identical determinism; the
core harness (independent replay code) replays the committed connector-
produced fixture `tests/fixtures/live_fixture.*` byte-identically
(ctest `binance_replay_fixture`); the independent Python ledger
reconciles every event, counter, checksum and final level, and the
±1-lot negative control is caught with an exact expected-vs-got diff;
ASan/UBSan clean; ctest 15/15 with zero warnings.

What remains for live: the socket/HTTP transport behind the existing
`SnapshotSource` / `on_ws_message` seams, run on hardware with Binance
egress, with the G4 acceptance gate (second-snapshot-anchored exact
compare over ≥ 2 symbol-days).

The next concrete milestone is the live network run: put a real
WebSocket + REST transport behind the already-implemented connector
seams and pass gate G4 on hardware with Binance egress.

## 13. Milestone G4 — Live Binance acceptance: connectivity audit and
design (Nov 30 2026)

**Phase 1 audit (verified, no code changed).** The repo is not a git
repository (review discipline rests on the frozen docs — recorded as a
standing gap). Doc-vs-implementation re-audit: every frozen contract
(no buffering, inert reconnect, sentinel-D, timestamp-free logs,
four-term identity untouched, fail-closed Invalid) verified in the
actual source. Integration points: `SnapshotSource::fetch_snapshot()`
for REST, `BinanceConnector::on_ws_*` for WS, `finalize()` for the
anchor.

**Connectivity (measured).** Main endpoints and testnet are geo-
blocked (HTTP 451) from this environment. Binance's official
market-data mirrors are reachable: `data-api.binance.vision` (REST
depth, exchangeInfo; limit=1000/5000 both work; weight headers
observed) and `data-stream.binance.vision:9443` (WebSocket 101
accepted; live BTCUSDT `depth@100ms` frames received with exact frozen
shape and continuity). Venue facts confirmed: 8-decimal zero-padded
strings (scale 8/8 config), tickSize 0.01, stepSize 0.00001 (BTCUSDT)
/ 0.0001 (ETHUSDT), diff events batch ~10–30 update ids.

**Change requests.** CR-1 (endpoint substitution to the mirrors) and
CR-2 (mainnet-mirror smoke replaces the unavailable testnet shakeout)
APPROVED by the owner. CR-3 (OpenSSL-based shells — libcurl/Boost dev
absent on the verified-egress host) PROPOSED in `G4_DESIGN.md` v1.1,
now with the exact RFC 6455 scope, full dependency enumeration, and
shell test requirements. CR-4 (timing overload on `on_ws_message`)
WITHDRAWN after owner review: timing is measured driver-side (wrap
around the call) and offline (replay-timing tool over `raw.ws`); no
frozen component is modified anywhere in G4.

**Owner design review (Nov 30 2026) incorporated — anchor protocol
v1.1.** Derivation A corrected to a chain-based reconstruction rooted
at the latest snapshot `S_k` with `L_k ≤ L2` (never assuming `S1`
survives an interior resync); a formal proof of the dual-derivation
algorithm (cover-bridging lemma + theorems A/B/C, including the
mid-event `L2` special case); the applied-history chain model; the
raw/D continuation-point rule (D-record count + boundary consistency
assertion); a 14-case edge matrix (exact boundary, mid-event, anchor
ahead/behind, interior resyncs before/after, unrecoverable bridge gaps,
missing cover event, malformed bridge frames, anchor older than every
snapshot, duplicates, ledger mismatch); and a dedicated assumptions /
failure-conditions section. Acceptance matrix extended (F10–F16, U8);
risk register extended (R15 bridge hole, R16 raw/D misalignment;
R11 revised for the CR-4 withdrawal). No source code was modified in
this phase.

**Design frozen-pending-approval** in five documents (all v1.1):
`G4_DESIGN.md` (architecture, shells, driver, artifacts, observability),
`G4_ANCHOR_PROTOCOL.md` (exact dual-derivation anchor algorithm — naive
snapshot-vs-book comparison is invalid because `lastUpdateId` is
generally mid-event; comparison happens at the first event boundary
`u_b ≥ L2`, derivable exactly from both the diff chain and the anchor
chain), `G4_ACCEPTANCE.md` (gates G4-S/R/D/F, test matrix, failure
reporting rules), `G4_IMPLEMENTATION_PLAN.md` (tasks T1–T10 with files,
tests, rollback), `G4_RISK_REGISTER.md` (R1–R16). No source code was
modified in this phase.

**G4 DESIGN-REVIEW GATE: COMPLETE — DESIGN FROZEN (30 Nov 2026).**
Final verification (all against the actual repository, not summaries):
(1) repository audit — all five G4 docs at v1.1 with the corrections
above; M3 sources (`binance.cpp`, `sync.cpp`, `l2book.cpp`,
`feedlog.cpp`) byte-verified unchanged against the frozen design
(sentinel-D path, inert reconnect, coverage `U ≤ L+1 ≤ u`, continuity
`U == prev+1`, qty-0 erase, dup-price last-wins, strict integer JSON);
CMake registers exactly the 15 ctest entries, no G4 targets yet; no
source or test file modified during the review. (2) CR-4 withdrawal
verified consistent in every document; timing is driver-side wrap +
sidecar + offline replay only. (3) CR-3 dependency audit EXECUTED on
the acceptance host: g++ 13.3.0, CMake 3.28.3, OpenSSL 3.0.13 (headers
`ssl.h`/`evp.h`/`x509.h`, `libssl`/`libcrypto` present, ≥ 1.1 required),
`sys/socket.h` resolves via the aarch64 multiarch include path
(compile+link verified), system CA bundle present, NO curl/Boost
development headers (as documented); a REAL TLS connection with full
certificate-chain verification to `data-api.binance.vision:443`
returned HTTP 200. (4) `G4_LIVE_PLAN.md` (28 Nov precursor) marked
SUPERSEDED; README G4 pointer corrected to the v1.1 set. Frozen
versions: G4_DESIGN v1.1, G4_ANCHOR_PROTOCOL v1.1, G4_ACCEPTANCE v1.1,
G4_IMPLEMENTATION_PLAN v1.1, G4_RISK_REGISTER v1.1. Accepted
limitations (recorded): hand-rolled RFC 6455 client scope — no
fragmentation, no extensions/compression, single unfragmented text
frames ≤ 64 KB (verified at smoke); public-internet mirror latency
only, no colocation claims. Any further specification change requires
a formal change request. Implementation proceeds per
G4_IMPLEMENTATION_PLAN T1–T10.

### §13.3 G4 implementation progress (30 Nov 2026)

T1–T5 implemented, tested and registered (no frozen file touched):

* **T1 ws_codec** (U1/U2): 131,650 checks PASS — RFC 6455
  client-scope encode/decode, strict protocol errors, handshake
  accept-key computation, truncation at every offset → NeedMoreData.
* **T2 http_client** (U3): 33 checks PASS, offline; live mirror
  fetch verified (HTTP 200, real depth JSON, weight header).
  Content-Length-only, cap, complete-read, error taxonomy; TLS 1.2+,
  SNI, system CA, verification failure = failure (no override path).
* **T3 rest_shell** (U4/U5/I2): 2,249 checks PASS, offline via
  scripted transport — retry ladder 0.25/1/4 s + jitter, 429
  Retry-After honored (≥ 30 s default), network retry vs fail-closed
  non-retryable (malformed body/parse verdict never retried),
  verbatim capture before parsing. Backoff calculator bounds +
  determinism tested (U5).
* **T4 ws_shell** (I1/F5): 31 checks PASS on an in-process scripted
  loopback server (plain TCP, same codec) — handshake + accept-key,
  ping auto-pong, pipelined first frame, server close / abrupt FIN /
  protocol garbage / watchdog → reconnect with bounded backoff
  (0.5 s ×2 30 s cap full jitter), clean close on stop. Live WSS
  verified: real `depthUpdate` frames over TLS from
  data-stream.binance.vision (port 443 in this egress environment;
  9443 remains the documented default).
* **T5 g4_driver**: wires WsShell → BinanceConnector and
  RestSnapshotShell → SnapshotSource (both frozen), single-threaded
  connector access, signal + run clock, periodic same-thread flush,
  finalize anchor, manifest writer.

**Full regression: ctest 19/19 PASS** (15 frozen M-tests + 4 new G4
tests), zero warnings, all G4 tests offline (no public-Internet
dependency in ctest).

**Live smoke evidence** (evidence/g4-live-run-20261130T081955Z):
20-second BTCUSDT run — 1 WS connection, 195 raw frames, 2 snapshots
(initial + finalize anchor), 190 diffs applied, 5 stale drops, 0
rejected, 0 malformed, artifacts_ok. **Dual derivation reconciled:
the core replay harness REPRODUCED the run, and
python/independent_l2_ledger.py RECONCILED — every event, counter,
checksum and final level agrees across C++ engine, independent
Python reference and the F final-state artifact, derived from real
Binance market data.**

Remaining per plan: T6 replay_timing, T7 anchor validator (EC
cases), extended live smoke (multiple symbols, longer duration),
sanitizer sweep and the final evidence report.

### §13.4 G4 T6/T7 complete — anchor validator, replay timing,
post-anchor window (30 Nov 2026)

**T7 anchor validator** (`python/anchor_validator.py`, +
`tests/anchor_validator_tests.py`): an independent second-derivation
validator implementing G4_ANCHOR_PROTOCOL v1.1 §3–§10 with its own
strict frame parsing, own sequencing rules and zero shared code with
the C++ core. Full EC-1…EC-14 edge-case matrix scripted as synthetic
runs: **18/18 PASS** (exact boundary, mid-event, anchor-ahead, window
timeout, stale anchor, pre-L2 resync rooting, post-u_b resync,
unrecoverable gaps, missing cover, malformed bridge frame, level
mismatch with discrepancy list, L1>L2, duplicate frames, ledger/trace
tamper, §10 raw/D boundary corruption, plus tampered negative
controls), plus ledger-semantics equivalence against
independent_l2_ledger.py on the committed fixture (both PASS).

**T6 replay timing** (`python/replay_timing.py`, +
`tests/replay_timing_tests.py`): offline parse vs sequencer/apply
split over committed fixture (10.4µs parse / 4.1µs apply mean) and
live evidence; read-only (canonical artifacts byte-identical);
cross-checked against the driver-side duplicate-parse sample (C++
6–16µs vs Python ~81µs, ~8x — labeled approximate). Driver wrap added
at the T5 surface only (sidecar `dup_parse` lines); no timing code
touches the frozen connector or canonical path.

**Driver §6 post-anchor completion window**: finalize() now runs on
the WS thread between the last pre-anchor and first post-anchor
frame; post-finalize frames are captured to raw.jsonl +
driver_sidecar.tsv (status `post_anchor`) only — never fed into the
frozen connector; window completes at first frame with u ≥ L2 plus 3
more frames, 120 s backstop → FAILED_ANCHOR_WINDOW. Fixed a driver
bug found live: the connector owns sidecar.tsv with fopen "w" —
driver diagnostics moved to driver_sidecar.tsv (interleaved handles
corrupted both streams).

**Live validation result** (run 20261130T090351Z, BTCUSDT 45 s + window,
evidence committed): ledger RECONCILED on all 451 frames; anchor
window completed (L2=…47470, 6-frame bridge, 3 after boundary).
Anchor dual derivation verdict: **FAIL / LEVEL_MISMATCH — fully
explained systematic venue truncation**: the REST depth snapshot
reports the top-1000 levels per side only (assumption A1 violated at
the domain margin), while the diff chain accumulates the deeper book
(1089/1019 levels). All 108 discrepancies are missing_in_B at prices
deeper than the snapshot domain; **zero qty mismatches in the common
domain, zero extra levels** — the two derivations agree exactly on
every level the venue actually reports. Per the frozen contract the
failure is reported, never tolerated; a protocol v1.2 CR
(domain-bounded comparison) is the honest follow-up and is recorded
in the evidence report. Full ctest regression: **21/21 PASS**
(19 prior + anchor_validator_ec_matrix + replay_timing), zero build
warnings.

Remaining per plan: extended live smoke (multiple symbols, longer
duration, reconnect observation), sanitizer sweep on the G4 transport
sources, symbol-day captures (T9), final acceptance matrix (G4-F).

### §13.5 G4 final verification — baseline, sanitizer sweep,
multi-symbol live smoke (30 Nov 2026, second session)

**Phase 0 baseline (verified, not narrated):** all T1–T7 sources and
G4 docs present on disk; g++ 13.3.0 / CMake Release builds with zero
warnings; full ctest **21/21** (~13.4 s); two evidence directories
(20261130T081955Z, 20261130T090351Z). Limitation recorded: the
project lives as workspace files with **no git repository** — there
is no commit hash to cite; evidence hashes + on-disk verification
stand in.

**Phase 1 sanitizer verdict: PASS.** ASan+UBSan build
(`-fsanitize=address,undefined`, Debug `-O1 -g`, no suppressions):
full ctest 21/21 (902 s), every C++ binary individually rc=0 with zero
sanitizer reports and zero leaks; LeakSanitizer verified functional
via a deliberate-leak positive control. Coverage includes malformed
HTTP responses, malformed/truncated WS frames (codec 131,650 checks
incl. truncation-every-offset), 429/503/5xx REST handling (2,249
checks), close/watchdog/protocol-error reconnects with backoff
(ws_shell 31 checks), M1–M3 regression included.

**Phase 2 multi-symbol live smoke: BTCUSDT + ETHUSDT both captured,
reconciled, timed, anchor-validated.** New ETHUSDT run
(evidence/g4-live-run-20261130T100423Z, 60 s + §6 window, zero source
changes vs the BTC run): 583 diffs, 2 snapshots, 6 stale drops, **1
live resync** (recovery machinery exercised live, run completed
cleanly), 0 malformed/rejected; ledger **RECONCILED** on all 597
frames; T6 split 97.7% parse / 2.3% apply (mean 61.5 µs / 1.4 µs);
anchor verdict **FAIL / LEVEL_MISMATCH** with the identical
venue-truncation signature — 113 presence-only discrepancies (94
missing_in_B deeper than the top-1000 boundary + 19 extra_in_B bids
at 1630.80–1631.33, inside the anchor window but outside derivation
A's knowledge domain as the two top-1000 windows drifted apart),
**zero qty mismatches in the common domain**. Venue metadata verified
via the same data-api.binance.vision host the driver uses: ETHUSDT
TRADING, tick 0.01, lot step 0.0001, precision 8/8 = driver scales;
snapshot 1000+1000 levels verbatim, 0/2000 exact-scaling failures,
1000/1000 tick- and step-aligned. All 11 run artifacts hashed
(SHA256SUMS.json) + full REPORT.md with exact reproducible commands.

The A1 domain-truncation issue remains **explicitly unresolved** —
CR-5 (domain-bounded anchor comparison) is the recorded follow-up, to
be formally drafted with live evidence for approval; it is not
implemented (v1.1 contract frozen).

### §13.6 G4 final verification — Phase 3 reconnect tests complete,
CR-5 formally proposed (30 Nov 2026, third session)

**Phase 3 — WS reconnect reliability (COMPLETE).** Transport layer
(aegis_ws_shell_tests, now 47 checks, 5× stable runs): network
read-failure (-2, distinct from clean FIN and from protocol garbage)
reconnects and continues; handshake failure (HTTP 503 on the first
attempt) backs off and retries to a good 101 with the invariant
opens == server-side good handshakes (no on_open for a failed
handshake); three-plus full connect→text→abrupt-FIN cycles with no
degradation or wedging. Connector layer (NEW
tests/g4_reconnect_tests.cpp, CMake test g4_reconnect_integration,
30 checks, 5× stable): a real WsShell over an in-process plain-TCP
loopback server drives the frozen BinanceConnector through a live
disconnect → reconnect → u-gap (20→35) → fresh-snapshot resync →
recovery. Verified per the frozen protocol: the new connection never
continues from the obsolete chain (the pre-disconnect 100.01 level is
absent from the final book — no stale level exposed as valid),
recovery is from the fresh snapshot boundary L=34 to u=40, sequencer
counters exact (2 snapshots, 3 diffs, 1 resync, 0 stale / malformed /
exhausted), the canonical log records the interior S after the gap D
in arrival order, and the final V trace line is Synced at u=40 with
full counters. Full ctest now **22/22** (zero warnings), and the
ASan+UBSan sweep was re-run over both changed binaries: 0 reports,
0 leaks (LeakSanitizer positive control still detected).

**Phase 3 defect log:** zero implementation defects found in the
shell / transport / connector / sequencer — every failure during
construction was in the new test code itself (over-strict exact-count
assertions against an async stop, a unique_ptr deleter conversion,
string-literal typos), all fixed in the test sources only.

**Phase 4 — CR-5 (COMPLETE as a proposal; NOT implemented).** Live
investigation of the venue limit semantics corrected an earlier
claim: data-api.binance.vision/api/v3/depth honors limits up to 5000
(5000/5000 levels probed live on 2026-11-30); the observed top-1000
truncation is pipeline configuration (routine fetch limit=1000; the
anchor path reuses the routine fetch; the T3 shell's anchor_limit=5000
is unwired through the frozen SnapshotSource interface). Correction
addenda were added to both live-run REPORTs. The formal change request
is **docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md** (PROPOSED, awaiting owner
approval): CR-5a domain-bounded comparison (exact quantity equality on
the dom(S_a) ∩ dom(A) comparison domain; in-window lost levels stay
FAIL; out-of-domain discrepancies become a reported anomaly inventory
with counts and price bounds; drift-band rule for extra_in_B) and
separable CR-5b (wire the anchor fetch to limit=5000, weight 250 once
per run). Mandatory negative controls specified (in-domain tamper →
FAIL, in-window lost level → FAIL, out-of-domain additions → anomaly
inventory). Nothing was implemented: the v1.1 contract stays frozen
and both live FAIL verdicts stand as recorded.

**Phase 5 — 24 h symbol-day acceptance: BLOCKED** on (1) CR-5 owner
approval + implementation (under v1.1 a long-duration anchor
comparison fails for the same structural domain reason) and (2)
24 h of wall-clock capture time. No acceptance claims are made.

**Phases 6–7** (final regression matrix + report) will follow the CR
decision. Regression state at this point: ctest 22/22, zero warnings,
sanitizers clean on all changed binaries, frozen contracts untouched
(canonical formats, sequencer semantics and the connector surface are
byte-identical to the v1.1 baseline; the only source additions are two
test files, their CMake registration, and documentation).

### 13.7 CR-5 technical validation + GitHub release preparation (30 Nov 2026, second session)

**CR-5a validated and rewritten (rev 2, still PROPOSED — nothing
implemented).** The first draft's comparison domain — the
intersection of the two books' OCCUPIED level sets — was found
**mathematically inadequate: it can conceal missing levels** (a
price qty>0 in S_a but absent from A drops out of the intersection
and is never compared; the draft's in-window rule was an ad-hoc
patch). Revision 2 replaces the definition itself with a
knowledge-state formalism: three-valued per-price knowledge
(determined incl. 0 / unknown), the top-N window totality lemma
(unlisted-inside-window means 0, not unknown), determined domains
D_A = I(S_root) ∪ T_A and D_B = I(S_a) ∪ T_B, certain domain
D = D_A ∩ D_B with exact integer equality, anomaly classes
(`deeper_than_anchor`, `drift_band`) with a machine classification
assertion, the no-concealment theorem, boundary-movement analysis
(fixed anchor-price intervals invalid; lost-update sub-case
provably in-domain → FAIL), proof obligations P1–P5 and ten
executable negative controls NC-1…NC-10. Full text:
docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md.

**CR-5b live-verified:** the depth endpoint honors limit=5000
(5000/5000 levels, ~310 KB, observed weight 250/call vs 50 at 1000,
window span 7.49% vs 1.60%). anchor_limit=5000 remains unwired
through the frozen SnapshotSource. Verdict: **reduces, never
solves** the structural uncertainty — the ETH diff chain touched
prices (1150.10–2357.14) beyond even the current 5000 window; the
precise effect is that diff-touched prices inside the 5000 window
upgrade from anomaly to exactly-verified.

**Frozen-contract audit:** CR-5a amends only the anchor-protocol
compare step/verdict taxonomy, the acceptance-criteria wording, the
non-canonical anchor_report.json and the validator; M1/M2/M3
semantics, the canonical formats, deterministic replay and the
existing negative controls are untouched. CR-5b is the single
frozen-interface amendment, presented separately.

**Repository prepared (LOCAL only — no remote, nothing pushed):** git
initialized on main; secret/privacy scan clean (no credentials, no
emails, no user paths in any tracked file); .gitignore with the
evidence-size policy (current ~3 MB evidence committed in full; future
24 h captures external, manifests/hashes only); README professionally
rewritten (was stale — presented G4 as 'next'); six thematic commits
(100 files, tree clean).

**Clean-checkout reproducibility verified:** fresh clone to /tmp →
py_compile OK, cmake Release build with 0 warnings, ctest **22/22 in
15.80 s**, fully offline, no absolute paths in tracked files.

**Release verdict: READY WITH LIMITATIONS** (docs/RELEASE_READINESS.md).
Blocking owner decisions: (1) license (MIT / Apache-2.0 / GPL-3.0 /
none, with recommendation), (2) CR-5a/b disposition (prerequisite for
the 24 h symbol-day acceptance, which remains unclaimed).

## 14. Milestone M4 — Quantitative execution simulator: DESIGN PHASE
(complete as documentation; nothing implemented)

**Session date: Dec 1 2026.** The full M4 design mission was
executed as a documentation phase per the mission's own rules: no
source code modified, no frozen contract touched, CR-5 remains
proposed with the v1.1 anchor FAIL verdicts unchanged, no push to
any remote, no 24 h validation claimed, no alpha strategy
introduced, no fabricated benchmark numbers.

**Phase 0 — repository and specification recovery.** SPEC_v1.2 read
in full (88 lines) plus the G4_LIVE_PLAN §2.6 and M3_DESIGN §1
corrections where the frozen FillModel definitions live:
**A = Optimistic touch-fill, B = Conservative trade-through
(default), C = Pessimistic N trade-throughs** — the mandatory
three-mode sensitivity table, zero-market-impact disclosure, and
the SPEC adverse-selection definition (mid drift T ms after own
fill) were all recovered verbatim from the frozen texts, not
reinvented. Interface scan of all 13 headers verified the reuse
map: M4 consumes `L2Book`, `DiffSequencer`, `SnapshotSource`, the
canonical log, the G4 transport shells, `InstrumentMeta` integer
types, and the M2 fee formula/TIF/STP semantics; M1 `OrderBook` and
M2 `MatchingEngine` are deliberately NOT reused for empirical
validation (SPEC reserves the synthetic L3 for unit tests) — no
second book or matcher is built. Key architecture decision
recorded: the frozen A/B/C ARE the queue-uncertainty treatments in
trade-event terms; a probabilistic allocation layer (treatment P)
is a disclosed, calibrated extension that reports bands between the
frozen bounds and is never merged into the mandatory table.

**Ten deliverable documents created** (all v1.0 DRAFT, awaiting
independent review; every one substantive with derivations,
assumptions, worked examples, and test specifications):

1. M4_MATHEMATICAL_FOUNDATION.md — probability framework
   (F_recv filtration, stopping times, counting processes, hazard),
   Poisson vs Hawkes with the do-not-assume-Hawkes decision rule and
   100 ms-resolution identifiability limits, queue mathematics
   (treatments A/B/C frozen + P probabilistic with update equations,
   bias analysis, and hypergeometric worked examples), fill
   probability derivations (Poisson tails, hazard signature, partial
   fills), the frozen A/B/C as mathematical trigger statements with
   the three-outcome worked example, and the Almgren–Chriss
   derivation with the mean-variance objective, γ-provenance rule,
   and the mandatory TWAP/VWAP/AC-baseline-first ordering;
   assumptions ledger A1–A8.
2. M4_EVENT_MODEL.md — the seven timestamps, latency chain
   (no independence assumption without evidence; joint/scenario
   model), class_rank+seq total tie-breaking order, the INV-1
   no-future-information proof by construction with its property
   tests, an int64 overflow policy, and a worked full round trip
   where one latency parameter flips fill vs cancel.
3. M4_EXECUTION_ACCOUNTING.md — 10-state own-order lifecycle with
   exhaustive transition table, four-term identity including STP
   and rejection buckets, frozen floor fee arithmetic with the
   zero-fee edge case, integer P&L definitions, six worked examples
   E1–E6, and the `exec_ledger.txt` artifact contract.
4. M4_EXECUTION_METRICS.md — fill/spread metrics with exact sign
   conventions (integral mid2 arithmetic), markout with the explicit
   side convention and pre-registered horizons, the adverse-selection
   ≠ market-impact discipline (zero-impact assumption stated),
   implementation shortfall with residual opportunity cost, the
   inventory-risk quadratic derivation with γ provenance and
   alternative forms, and the mandatory A/B/C sensitivity table
   schema. Contains a deliberately preserved sign-slip audit trail
   as the U-M1 sign-convention fixture.
5. M4_STATISTICAL_FRAMEWORK.md — the four distinctions (statistical
   vs economic significance vs execution-model accuracy vs
   profitability), LR-vs-Wald intervals, block bootstrap as default
   for serial dependence, HAC SEs, pre-registered testing with FDR
   family control, walk-forward, purged CV + embargo with
   no-intersection property, calibration (reliability/Brier,
   discrimination never the headline), PSI distribution-shift flags,
   and the executable negative-control suite NC-R/S/L/F/Z/E.
6. M4_DATA_REQUIREMENTS.md — what the current feed supports (book
   state only; NO trade prints ingested), the per-parameter
   identifiability table (identifiable / bound-identified /
   declared / never identifiable: FIFO position and iceberg size),
   the observable-vs-latent ledger, and the aggTrade adapter plan
   (separate connector, new `T` log namespace, no frozen contract
   touched ⇒ no CR required; CR-6 audit path if canonical formats
   ever change). Interim BOOK-ONLY banner rule for all runs.
7. M4_DESIGN.md — the dependency map (reused as-is / deliberately
   not reused / new), C++ and Python component contracts, seed
   management and determinism regime, data contracts, ownership
   boundaries (C++ never estimates; Python never accounts except
   as independent auditor), CI frozen-separation grep gate, and
   the performance contract.
8. M4_IMPLEMENTATION_PLAN.md — task sequence T1–T13 with gates and
   dependencies (design review first; aggTrade adapter parallel;
   independent ledger before any research tooling; baselines and
   controls before any optimizer), the required technical review:
   five unresolved mathematical questions (queue attribution inside
   100 ms diffs, P allocation identifiability, latency-leg
   independence, markout-under-zero-impact, AC discrete-vs-continuous
   tolerance), identifiability summary, data requirements (aggTrade
   + a multi-month capture campaign for walk-forward), the
   recommended sequence, and falsifiability hooks.
9. M4_ACCEPTANCE.md — gates separated into mathematical / software
   / calibration / statistical-validation / performance /
   deliverable completeness, with profitability explicitly not a
   criterion; PASS / PASS WITH LIMITATIONS / FAIL vocabulary
   anticipating the capture-campaign deferral.
10. M4_RISK_REGISTER.md — 18 risks in the G4 format (semantic drift
    from frozen texts, queue-position smuggle-in, leakage, latency
    provenance laundering, adapter contract violation, statistical
    erosion, BOOK-ONLY misinterpretation, anchor-limitation
    propagation, iceberg liquidity, tie-sensitivity, mid-M4 CR-5
    adoption, and others), each with mitigation AND detection, plus
    the UNDETECTED-is-blocking rule.

**Standing state:** the design is ready for independent review
(implementation plan task T1 is exactly that review gate);
implementation does not begin until the review is complete, per the
mission's final instruction. All prior verdicts, evidence, and
limitations stand unchanged.

### §14.1 M4 T1 independent mathematical review — EXECUTED (Dec 1 2026, later session)

**Verdict: APPROVED WITH DOCUMENTED LIMITATIONS.** Full report:
docs/M4_T1_INDEPENDENT_REVIEW.md (new, this session). The review
re-verified the repository baseline (commit `cbba673`, clean tree,
all ten docs line-counted), re-derived every worked example
independently (exact arithmetic + seeded Monte-Carlo), and
constructed six adversarial event-time timelines.

**Findings: 0 BLOCKER, 9 MAJOR, 7 MINOR, 7 OBSERVATIONS** — every
MAJOR was a defect in the NEW-model math documentation, none in the
frozen layer; all were corrected in the doc set in the same commit
with recurrence tests specified. The substantive corrections:

* **F1 — queue-P single-channel conflation** (exchangeable removal
  wrongly applied to executions, which are deterministic FIFO
  front-removals): FOUNDATION §3.6 rewritten as a two-channel
  update; verified two-channel example E[Q_ahead⁺] = 32.55 vs the
  conflated 36.0.
* **F2 — compound-Poisson fill probability missing**: derived and
  added (M0a/M0b); verified that at equal executed-lot rate the
  trade-size distribution is non-monotone in fill probability
  (v=1/2/4 → 0.542/0.560/0.456), so the unit-lot model is NOT a
  bound for the compound model.
* **F3/F4/F13 — metrics normalization and identities**: effective
  spread normalized to the conventional ES = dir·(2P_f − mid2)/2
  (v1.0 formula and examples disagreed), the false "ES − RS =
  Markout" identity replaced by the verified set (Markout = −RS;
  ES − RS = signed mid drift), IS residual term sign corrected
  (formula-literal −4 vs the example's correct +4), U-M1 fixture
  numbers hand-verified (maker ES = −5 ticks at s = 10 ticks).
* **F5 — lifecycle gaps**: PendingAck → Expired and IOC
  partial-at-arrival expiry paths added (IOC/FOK expire at arrival,
  never rest); cancel-before-ack rule stated.
* **F6 — cross-stream alignment over-claim**: trade ids and depth
  U/u are disjoint sequence spaces — no shared event identifier
  exists; alignment is timestamp-only with an explicit same-ms
  uncertainty class; DATA_REQ §5 now specifies duplicate/out-of-
  order/gap/reconnect handling and FOUNDATION §2.4's bounds were
  re-derived cleanly.
* **F7 — Almgren–Chriss E[C] garble** cleaned with a units/
  dimensions table and a defined discretization-error protocol.
* **F8 — trigger/allocation factorization** made explicit (A/B/C
  pin specific (trigger × allocation) pairs; P varies allocation
  only; mandatory A/B/C table unchanged).
* **F9 — FillModel C interpretation**: frozen texts read "N
  trade-through EVENTS" (not "N price levels"); events reading
  retained, owner-confirmation gate added at T5, U-FM-C dual-reading
  fixture, risk R20.
* Minor: hypergeometric SD corrected 2.8 → 1.48 (F10); percent
  error 0.005% → 0.5% and hazard asymptote h → λ (F11); θ
  reframed as a SCENARIO tilt grid, never an estimated probability
  (F12); HAC n ≥ 50 guard, reliability min-bin ≥ 30, concrete
  purge/embargo example (F14); performance-gate measurement
  methodology defined (F15); T8 now strictly after T7 for output
  use (F16); risk register extended with R19 (alignment
  uncertainty) and R20 (C-interpretation drift).

**EVENT_MODEL passed all six adversarial timelines unmodified**
(fill-before-cancel race both directions, out-of-order handling via
frozen fail-closed sync, shared-tie class_rank+seq ordering,
future-info impossibility, ack-gap cancel race, same-ns own-order
STP case) — INV-1's measurability argument verified mathematically.

**Gate state: T1 is CLOSED; T2 (aggTrade adapter) and T3
(EventScheduler + LatencyModel) may start**, both per the corrected
IMPL_PLAN. T5 additionally requires the owner's confirmation of
the C reading. Limitations carried forward: P parameters
scenario-only; same-ms cross-stream alignment class; AC impact
params synthetic; performance measurement deferred to T13;
BOOK-ONLY until T2. No source code was modified in this session;
no frozen contract touched; nothing pushed to any remote.

## 15. Milestone M4 T2 — Binance aggTrade adapter (complete, verified)

Implemented and verified 1 December 2026 (baseline commit `d3f3691`).
Full evidence: `docs/T2_VALIDATION.md`; protocol facts:
`docs/T2_PROTOCOL_NOTE.md`.

**What was built** — a separately-namespaced aggregate-trade pipeline:
* `include/aegis/trade.hpp` + `src/trade.cpp`: strict WS/REST aggTrade
  parsers (all-or-nothing, integer tick/lot domain, live-verified
  instrument constraints), a `TradeSequencer` (any-id anchor, id-level
  dedup, synchronous bounded REST backfill with fail-closed
  discontinuity handling), the canonical `T` log (`T a p q f l T E m`),
  the `W`/`Z` trace, and the `TradeAdapter`.
* `aegis_t2_driver`: the live driver reusing the G4 transport stack
  (WsShell, http::Client, REST backoff ladder) — no second
  HTTP/TLS/WS implementation.
* Three-clock timestamp discipline: venue `E` and trade `T` preserved
  per record (`E = 0` is the documented REST-row sentinel); local
  receive time goes to the non-canonical sidecar only, so identical
  exchange-event input replays to identical canonical bytes.

**Frozen contracts untouched** — the `S/D/B/A/V/F` namespace, M1–M3
contracts, fee arithmetic, quantity identity, FillModels, TIF/STP and
replay guarantees are unchanged; trade events live in their own `T`
stream with their own schema, sequencing, validation and replay tests.

**Verification (all PASS)** — ctest 25/25 (Release, 0 warnings);
ASan+UBSan clean with leak detection; a cross-language golden fixture
(byte-identical artifacts); 25 unit + recovery scenarios including a
100k-event stress run whose counters match independently hand-derived
expectations exactly; an independent Python ledger validator (own
parser, L1–L9 invariants, negative controls) validating both the golden
fixture and live-run artifacts; and a live BTCUSDT smoke run (200 real
trades, contiguous ids, zero gaps/rejects/fail-closed events).

**Bugs found by the verification itself**: a T-log reader that never
stripped the trailing newline (rejected every well-formed log), a
non-all-or-nothing REST body parser, two golden-fixture authoring
errors, and three hand-written expectation slips — each caught by an
independent check, not by trusting the implementation.

**Gate state: T2 is CLOSED.** BOOK-ONLY is lifted for the T stream; T3
(EventScheduler + LatencyModel) may start per the corrected IMPL_PLAN.
Carried forward: no live gap/backfill occurred in the smoke run
(recovery verified by tests only); rate-limit weights and the >1000
REST limit boundary remain unverified; instrument profiles verified
for BTCUSDT/ETHUSDT only.

## 16. Milestone M4 T3 — Deterministic EventScheduler + LatencyModel (CLOSED)

**Artifacts** — `include/aegis/{sched,latency}.hpp`, `src/{sched,latency}.cpp`
(aegis_sim), `tests/scheduler_integration_tests.cpp` (14 cases +
emit-fixture), `tests/scheduler_stress_tests.cpp` (7 cases),
`tests/scheduler_validator.py` (independent), frozen fixtures
`tests/fixtures/sched/golden.{trace,latency,digest}` (seed 20260101,
digest 0DFF6881F8D91D2C), contracts `docs/T3_{DESIGN,EVENT_ORDERING,
LATENCY_MODEL}.md` (frozen BEFORE code), finalization set
`docs/T3_{FINALIZATION_AUDIT,VALIDATION,RISK_REGISTER}.md`.

**What it is** — the deterministic discrete-event core of the future
simulator: total order (sim_ns, class_rank, seq) with six frozen event
classes; generation-token handles and fail-closed cancellation;
checked integer-ns arithmetic (never wraps); splitmix64 + Lemire
latency sampling over four legs (feed/decision/outbound/exchange,
fixed or discrete, independent/comonotonic joint); canonical
Q/C/X/N/Z trace with FNV-1a 64 digest. Single-threaded, no clocks, no
calibration claims anywhere.

**Verification (all PASS, 2026-12-02/03)** — fresh Release build, 32
TUs, zero warnings under -Wall -Wextra -Wpedantic; full ctest 28/28
including all M1/M2/M3/G4/T2 historical suites; integration 14/14;
adversarial/stress/perf 7/7; 100k-event two-run digest equality plus
different-seed digest inequality; 2×1M latency draws byte-identical
across two models and all values on the declared support; emit-fixture
run twice byte-identical AND byte-identical to the frozen golden
(also under sanitizers); ASan+UBSan+LeakSanitizer clean on both T3
binaries (only the perf floors fail under instrumentation, ~100×
slowdown, expected and documented); independent Python validator from
a clean environment: golden fixture valid on all 10 positive checks
and 10/10 negative controls individually detected; benchmark
reproduced within ±4% (insert 2.92M/s, extract 1.16M/s, step
p50=815ns / p99.9=1601ns, peak 200k pending).

**Gate state: T3 is CLOSED.** No source change was required by the
critical audit (ordering/causality, sequence/handle safety, integer
arithmetic, PRNG/sampling, digest all verified correct against the
frozen contracts). Carried forward: op-letter gap `N\tZ` for
handler-invoked emit_final rejection (audit F1 — Change Request
recommended, no behavioral impact); synthetic (uncalibrated) latency
parameters; cross-stream venue-order mapping deferred to T6.
