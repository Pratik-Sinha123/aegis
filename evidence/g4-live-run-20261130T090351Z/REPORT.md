# G4 live run evidence — 2026-11-30T09:03:51Z (BTCUSDT)

First live run with the full T6/T7 toolchain and the §6 post-anchor
completion window. Host: Databricks serverless (project sandbox).

## Run facts (manifest.json)

* Symbol BTCUSDT, scales 8/8, capture 45 s + anchor window
  (completed: L2=103967247470, boundary_u=L2, 3 frames after boundary,
  8 post-anchor frames total)
* Sequencer: 439 diffs applied, 2 snapshots (start + trailing anchor),
  5 stale drops, 0 malformed, 0 rejected frames; state Syncing at
  finalize (expected — finalize re-bases on the anchor)
* WS: 1 connection, 451 text frames, 0 watchdogs; REST: 2 snapshots
  captured verbatim (rest/001,002)

## Verification results

1. **Independent ledger (dual derivation #1):**
   `independent_l2_ledger.py` RECONCILED — every event, counter,
   checksum and final level agrees between the C++ engine replay and
   the Python reference over all 451 frames.
2. **Anchor validator (dual derivation #2, T7):** verdict
   **FAIL / LEVEL_MISMATCH** — see analysis; this is the protocol's
   designed surfacing of a systematic venue property, fully explained
   below, not a pipeline defect.
3. **Replay timing (T6):** 451/451 frames parsed (0 rejected); parse
   mean 81.4 µs vs sequencer/apply mean ~7 µs (92/8 split) in the
   Python re-implementation. Driver-side C++ duplicate-parse sample
   (driver_sidecar.tsv, 4 samples): 6–16 µs — the ~8x Python/C++
   ratio is expected and both distributions are labeled approximate.

## Anchor FAIL analysis (all numbers from anchor_report.json)

* u_head=103967247373, L2=103967247470, u_b=L2 (6-frame bridge,
  0 duplicates, continuity asserted from u_head+1; raw/D boundary
  assertion passed)
* Derivation A (diff chain + bridge): 1089 bids / 1019 asks.
  Derivation B (anchor snapshot S_a): exactly 1000 bids / 1000 asks.
* 108 discrepancies, ALL `missing_in_B`, every one at a price deeper
  than the anchor's per-side domain boundary. **Zero qty mismatches,
  zero extra_in_B** — on every level the venue actually reports, the
  two independent derivations agree exactly.

**Root cause:** Binance's REST depth endpoint returns the top-1000
levels per side (limit=1000 is the documented maximum); the WS diff
stream reports changes across the full book, so the diff-derived
book is strictly deeper. Protocol assumption A1 (“a depth response
reports V(L) exactly”) therefore holds only on the top-1000 domain —
the exact-equality gate is structurally unattainable on live data at
this endpoint, independent of implementation correctness.

**Recorded follow-up (CR candidate, protocol v1.2):** domain-bounded
anchor comparison — exact equality required on
`domain(S_a) ∩ domain(A)` with the boundary discrepancy inventory
(counts + price bounds) reported as a documented venue-truncation
anomaly rather than a failure. Not applied here: the v1.1 contract is
frozen; the failure is reported, never tolerated or reinterpreted
post hoc.

### Correction addendum (2026-11-30, CR-5 investigation)

The statement above that "limit=1000 is the documented maximum" is
**wrong for this endpoint**: live probes against the same
`data-api.binance.vision/api/v3/depth` host on 2026-11-30 returned
exactly the requested level count for limits 1…5000 (5000/5000
levels at limit=5000). The top-1000 truncation observed in this run
is a property of the pipeline configuration (the routine REST fetch
requests limit=1000, and the frozen connector's finalize/anchor path
goes through that same routine fetch — the T3 shell's unwired
`anchor_limit=5000` notwithstanding), NOT a hard venue ceiling. See
docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md for the full analysis and the
proposed (unimplemented) remediation. The v1.1 FAIL verdict recorded
above stands unchanged.

## Artifacts

* feed.log / feed.trace / final.state / raw.jsonl — canonical run
  artifacts (frozen formats, incl. trailing anchor S and 8
  post-anchor raw lines after the D-count continuation point)
* sidecar.tsv — connector latency lines (frozen `fopen "w"` owner)
* driver_sidecar.tsv — rest/ws/anchor/post_anchor/dup_parse lines
* anchor_report.json — full taxonomy + discrepancy inventory
* timing_replay.json — T6 split report
* rest/001-002-snapshot.json — verbatim REST captures
