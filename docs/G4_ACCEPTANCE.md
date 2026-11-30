# G4 — Acceptance Criteria and Test Matrix (v1.1)

**Status: DESIGN, awaiting approval. v1.1: anchor edge-case scenarios
expanded to the full G4_ANCHOR_PROTOCOL v1.1 matrix (chain-based
Derivation A, mid-event `L2`, interior resyncs, unrecoverable bridge
gaps); timing acceptance updated for the CR-4 withdrawal (sidecar +
offline replay only).** Measurable gates for G4. A gate
is passed only by evidence; a failed run is reported as failed; a smoke
run is never counted as acceptance evidence.

## 1. Gate definitions

### G4-S (smoke, per symbol, per host) — NOT acceptance
≤ 10 min, read-only, on the market-data mirrors. Pass requires ALL:
REST snapshot retrieved (200, parseable, `lastUpdateId > 0`); WS
subscribed (101 + ≥ 5 frames received); frames parse as depthUpdate
(connector `frames_rejected` stays 0 during the window); initial sync
reached (`live() == true`, ≥ 1 covering event applied); ≥ 2 consecutive
applied events with `U == prev_u + 1`; clean shutdown (flush, manifest,
`status.json` written). Output: smoke report with counters, latency
samples, request weights observed. Purpose: prove transport, config,
and artifacts on this host before committing to symbol-days.

### G4-R (per run) — a capture run is *valid evidence* only if ALL hold
1. Canonical log/trace/final replay **byte-identically** through the
core replay harness (existing cross-binary machinery).
2. `independent_l2_ledger.py` reconciles every V line and the final
state (independent reconstruction; negative-control discipline).
3. Anchor comparison per `G4_ANCHOR_PROTOCOL.md` → `PASS` (dual
   derivation identical at `u_b`), or the run is explicitly FAILED
   with its failure taxonomy code.
4. `MANIFEST.sha256` present and matching (clean shutdown).
5. Operational record complete: every connect/disconnect/reconnect/
   watchdog event on `conn.tsv`; every stale/resync/malformed/exhausted
   counter from the trace accounted for in the run report; zero
   unexplained counters.
6. The driver never exposed an invalid book: no strategy layer exists;
   any `FAILED_FETCH` abort is recorded.

### G4-D (symbol-day) — one valid symbol-day requires
1. ≥ 24 hours of wall-clock market capture for the symbol, possibly
   across consecutive runs (the venue's 24 h connection cap forces
   at least one reconnect; run boundaries are reconciled by their own
   anchors).
2. Every constituent run is G4-R valid, with **at least 2 anchor
   PASSes** across the day (minimum; more are expected naturally).
3. Zero unexplained level discrepancies anywhere; every gap → resync
   path accounted (each resync's interior S appears in a run's log and
   its ledger pass).

### G4-F (final acceptance) — the G4 milestone is complete when
1. One G4-D for BTCUSDT **and** one for ETHUSDT.
2. The full regression suite passes: 15/15 existing ctest untouched,
   both fixtures byte-identical, 5-seed determinism, both prior Python
   ledgers still reconcile their fixtures, negative control still
   caught, ASan + UBSan clean on all binaries including new G4 code.
3. Deliverables exist: G4 implementation; unit + integration tests;
   real capture artifacts; deterministic replay evidence; Python
   reconciliation report; anchor comparison report; latency and
   throughput report; updated README + PROJECT_STATUS.
4. Every edge-case scenario in the G4_ANCHOR_PROTOCOL v1.1 matrix
   (§9: EC-1 … EC-14) has a passing synthetic test whose observed result
   matches the matrix's expected result exactly, including every
   failure/inconclusive rendering.

## 2. Failure reporting rules (binding)

* A failed anchor, ledger mismatch, replay divergence, or invalid-book
  event FAILS the run/symbol-day; no tolerance, no averaging, no retry
  masking (a re-run is a new run, reported alongside).
* INCONCLUSIVE (`BRIDGE_TIMEOUT`) is reported as INCONCLUSIVE, never as
  PASS, and does not count toward anchor PASSes.
* Counters (stale/resync/malformed/exhausted/rejected) are reported
  per run and aggregated per symbol-day with rates; anomalies (e.g.
  `ANCHOR_STALE`, elevated resync rate) are called out, not smoothed.
* No live-verification claim of any kind is made from synthetic data;
  synthetic tests are labeled synthetic in every report.
* Canonical artifacts are byte-identical regardless of instrumentation:
  all timing measurement is driver-side/sidecar or offline replay
  (CR-4 withdrawn — no timing hooks exist in frozen code); a run's
  canonical outputs must be identical with timing enabled or disabled.

## 3. Test matrix (design-first; no test written before its scenario is specified)

| # | Level | Scenario | Expected result |
| --- | --- | --- | --- |
| U1 | unit | RFC 6455 frame codec: text/ping/pong/close, masking, 7/16/64-bit lengths, truncation | exact encode/decode round trips; malformed → error |
| U2 | unit | WS handshake: Sec-WebSocket-Accept verification | valid accept passes; wrong accept rejected |
| U3 | unit | HTTP response parse: status line, headers (Content-Length, Retry-After, x-mbx-used-weight), body caps | exact parse; oversize/truncated rejected |
| U4 | unit | Retry policy: network error, 429+Retry-After, 503, non-retryable 4xx | correct retry counts, backoff sequence, final throw |
| U5 | unit | Backoff calculator: exp ×2 cap 30 s full jitter | bounds respected, deterministic seeded tests |
| U6 | unit | Symbol config: scales 8/8, min_price_ticks from exchangeInfo, missing config | config validated; missing scale → refuse to run |
| U7 | unit | Anchor-window state machine: completion criterion, timeout, post-anchor routing | frames after finalize never reach connector (asserted via artifact content) |
| U8 | unit | Anchor validator chain derivation: `S_k` selection (latest snapshot ≤ L2), chain containment, D-count continuation point + boundary consistency assertion | correct chain/bridge construction on synthetic logs covering every EC case; violations reported, never guessed |
| I1 | integration | Full driver + connector against loopback WS server (synthetic transport), scripted venue incl. reconnects | G4-R 1–6 hold on synthetic artifacts; byte-identical replay |
| I2 | integration | Scripted REST source: 200/429/5xx/timeout/truncated/malformed bodies | fail-closed ordering; retries; sequencer Invalid; no partial snapshot ever applied |
| F1 | injection | Dropped events (gap) | frozen resync path; counters; interior S; ledger reconciles |
| F2 | injection | Duplicate events | stale drop, counted, no double-apply |
| F3 | injection | Out-of-order (late) events | stale/gap verdicts per frozen rules |
| F4 | injection | Malformed JSON / invalid decimals | sentinel D(1,0); malformed counter; resync |
| F5 | injection | Reconnect under load, incl. venue 24 h close | reconnect inert; continuity or gap-resync; conn sidecar record |
| F6 | injection | Anchor bridge gap (missing post-anchor frames) | `BRIDGE_GAP`, anchor FAIL, honest report |
| F7 | injection | Anchor older than local book (`L2 < u_head`) | `ANCHOR_STALE` reported; comparison still runs or fails honestly |
| F8 | injection | Anchor window timeout | `BRIDGE_TIMEOUT` / `FAILED_ANCHOR_WINDOW` |
| F9 | injection | Anchor L2 lands exactly on `u_head` (boundary) | direct exact comparison path exercised (EC-1) |
| F10 | injection | Anchor `L2` falls inside a batched event (`U_i < L2 < u_i`) | `u_b = u_i`; dual derivation at `u_b`; PASS iff identical; no direct at-`L2` compare attempted (EC-2) |
| F11 | injection | Interior resync before `L2`; its chain spans `L2+1` and contains `u_b` | Derivation A rooted at the resync snapshot `S_k` (latest ≤ L2), NOT `S1`; PASS iff identical (EC-6) |
| F12 | injection | Interior resync after `u_b` (gap later than the first boundary ≥ L2) | unaffected: comparison needs only `S_k`'s chain through `u_b` (EC-7) |
| F13 | injection | Resync root `L_m > L2` while `S_k`'s chain died below `L2` (gap inside `(L2, u_b]`) | `unrecoverable_gap_in_anchor_bridge`; anchor FAIL, honest report (EC-8) |
| F14 | injection | Anchor older than every snapshot (`L1 > L2`) | `ANCHOR_STALE` + `unrecoverable_gap_in_anchor_bridge` (EC-12) |
| F15 | injection | Malformed raw frame before `u_b` in the bridge | `MALFORMED_BRIDGE_FRAME`; anchor FAIL (EC-10) |
| F16 | injection | Duplicate raw frame in the bridge | skipped by stale rule, counted; derivations unaffected (EC-13) |
| R1 | regression | Existing 15/15 ctest | unchanged, green |
| R2 | regression | Fixtures replay + 5-seed determinism | byte-identical |
| R3 | regression | Python ledgers + negative control | reconcile / tamper still caught |
| R4 | regression | ASan + UBSan, all binaries incl. new | clean |

## 4. Reports required per symbol-day

Run inventory (start/end, duration, status), counter aggregates with
rates, anchor reports (u_head, L2, u_b, verdicts, discrepancy lists on
failure), reconciliation summaries, latency/throughput percentiles
(p50/p90/p99/p99.9/max/count per metric, with the clock-offset caveat
and no colocation claims), CPU/RSS maxima, connect/reconnect timeline,
and the integrity manifest.
