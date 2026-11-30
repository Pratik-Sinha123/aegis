# G4 live run evidence — 2026-11-30T10:04:23Z (ETHUSDT, Phase 2 multi-symbol smoke)

Second live symbol captured with the complete T1–T7 stack (no source
changes vs the 2026-11-30T09:03:51Z BTCUSDT run — same binaries, frozen
contracts). Host: Databricks serverless (project sandbox).

## Run facts (manifest.json)

* Symbol ETHUSDT, scales 8/8, capture 60 s + §6 post-anchor completion
  window (completed: L2=84243373376, boundary_u=L2, 3 frames after
  boundary, 8 post-anchor frames, window 68.2 ms)
* Sequencer: 583 diffs applied, 2 snapshots (start + trailing anchor),
  **6 stale drops, 1 live resync**, 0 malformed, 0 rejected frames,
  0 resync exhaustions; state Syncing at finalize (expected — finalize
  re-bases on the anchor)
* WS: 1 connection, 597 text frames, 1 disconnect at end-of-run,
  0 watchdogs; REST: 2 snapshots captured verbatim (rest/001,002),
  HTTP 200 weight 50, attempts=2, artifacts_ok=true
* Notable: unlike the BTCUSDT run, this capture **exercised the stale
  drop and resync paths live** (u-gap crossed mid-run) — the frozen
  recovery machinery ran, recovered, and the run completed cleanly.

## Venue metadata verification (data-api.binance.vision, same host the driver uses)

* exchangeInfo: ETHUSDT status TRADING, base/quote ETH/USDT, tickSize
  0.01, LOT_SIZE stepSize 0.0001, price/base precision 8/8 — matches
  the driver's price_scale=8 / qty_scale=8 exactly
* rest/001-snapshot.json: lastUpdateId 84243337771, 1000 bids +
  1000 asks verbatim; 0 of 2000 levels fail exact 1e-8 integer
  scaling; 1000/1000 sampled prices tick-aligned and 1000/1000
  quantities step-aligned

## Verification results (all run from this directory)

1. **Independent ledger (dual derivation #1):**
   `independent_l2_ledger.py feed.log feed.trace final.state` —
   **RECONCILED**: 589 events replayed, 2 fetches, state=Syncing
   L=84243373376, snaps=2, diffs=583, stale=6, resyncs=1, malformed=0;
   every event, counter, checksum and final level agrees between the
   C++ engine and the Python reference.
2. **Replay timing (T6):** `replay_timing.py raw.jsonl --symbol ETHUSDT`
   — 597/597 frames parsed, 0 rejected; parse mean 61.5 µs (p95 201.8)
   vs apply mean 1.4 µs (p95 3.8): 97.7% / 2.3% split. Driver-side C++
   duplicate-parse sample: 14 µs (`dup_parse` line, driver_sidecar.tsv),
   consistent with the documented ~8× Python/C++ ratio.
3. **Anchor validator (dual derivation #2, T7):** verdict **FAIL /
   LEVEL_MISMATCH** — u_head=84243373002, L2=u_b=84243373376 (6-frame
   bridge, 0 duplicates, raw/D boundary assertion passed).

## Anchor FAIL analysis (anchor_report.json)

* Derivation A (diff chain + bridge): 1046 bids / 1029 asks.
  Derivation B (anchor snapshot S_a): exactly 1000 bids / 1000 asks.
* 113 discrepancies, **zero qty mismatches**: 94 `missing_in_B` +
  19 `extra_in_B`, all presence-only (domain) artifacts.
* `missing_in_B`: bids 1150.10–1627.85, asks 1678.86–2357.14 — every
  one deeper than the anchor snapshot's top-1000 per-side boundary
  (Binance REST depth is top-1000 truncated; the diff-derived book
  accumulates deeper levels, as established in the BTCUSDT run).
* `extra_in_B`: 19 bids at 1630.80–1631.33 — prices inside the anchor
  snapshot's top-1000 window but outside derivation A's knowledge
  domain (the initial S window plus diff-touched prices). As price
  moved during the 60 s capture, the two top-1000 windows shifted
  apart; levels in the gap were never reported by a diff, so A cannot
  know them. Not a value disagreement: on every price both
  derivations know, quantities agree exactly.

**Conclusion:** identical structural venue-truncation signature as
BTCUSDT — protocol assumption A1 holds only on the observable (top-1000)
domain; the exact-equality gate is unattainable at this endpoint.
Remains an explicit unresolved issue pending the CR-5 domain-bounded
comparison proposal (G4_ANCHOR_PROTOCOL §10 follow-up). The v1.1
contract stays frozen: the failure is reported, never reinterpreted.

### Correction addendum (2026-11-30, CR-5 investigation)

"Binance REST depth is top-1000 truncated" above should read: the
**pipeline requests limit=1000** (routine fetch, which the anchor
path also uses), so the REST observable domain is the top-1000
window. The venue endpoint itself honors limits up to 5000 (live
probe 2026-11-30, same host: 5000/5000 levels at limit=5000). The
truncation is therefore configurable, not a hard venue ceiling — but
the structural A1 issue stands at ANY fixed limit (the diff-derived
book accumulates deeper levels over time). See
docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md (proposed, not implemented).

## Artifacts (SHA256SUMS.json in this directory)

* feed.log / feed.trace / final.state / raw.jsonl — canonical run
  artifacts (frozen formats, incl. trailing anchor S and 8 post-anchor
  raw lines past the D-count continuation point)
* sidecar.tsv — connector latency lines; driver_sidecar.tsv —
  rest/ws/anchor/post_anchor/dup_parse diagnostic lines
* anchor_report.json — full taxonomy + discrepancy inventory
* timing_replay.json — T6 split report
* rest/001-002-snapshot.json — verbatim REST captures
* manifest.json — run facts; SHA256SUMS.json — sha256 of the 11 data
  artifacts above (REPORT.md excluded by construction)

Commands (exact, reproducible):

```
aegis_g4_driver --symbol ETHUSDT --seconds 60 --out <evidence>/
python3 python/independent_l2_ledger.py <run>/feed.log <run>/feed.trace <run>/final.state
python3 python/replay_timing.py <run>/raw.jsonl --symbol ETHUSDT --out <run>/timing_replay.json
python3 python/anchor_validator.py <run>/feed.log <run>/feed.trace <run>/final.state <run>/raw.jsonl --symbol ETHUSDT --out <run>/anchor_report.json
```