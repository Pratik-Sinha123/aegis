# G4 Final Verification Report — 30 November 2026

Final-verification session for G4 (live Binance acceptance). This
report consolidates the acceptance matrix (evidence + command +
result + limitation per criterion) and the closing scorecard.
Contracts remain frozen at G4 v1.1 (DESIGN / ANCHOR_PROTOCOL /
ACCEPTANCE / IMPLEMENTATION_PLAN / RISK_REGISTER).

## 1. Final regression state

* Clean from-scratch Release build (g++ 13.3.0, C++20): **zero
  warnings**.
* Full ctest: **22/22 PASS** (~15.6 s) — 15 frozen M1–M3 + T1–T4 tests,
  anchor_validator_ec_matrix, replay_timing, ws_shell_loopback
  (47 checks), g4_reconnect_integration (30 checks, NEW this session).
* ASan+UBSan: full-suite sweep this project (Phase 1, 21/21, 902 s,
  0 reports, 0 leaks, leak positive control detected); changed
  binaries re-swept after every Phase-3 addition (0 reports, 0 leaks).
* Sanitizers, live runs and regression all offline-independent: the
  ctest suite has no public-Internet dependency.

## 2. Acceptance matrix

| # | Criterion (G4_ACCEPTANCE v1.1) | Evidence | Command (reproducible) | Result | Limitation |
| --- | --- | --- | --- | --- | --- |
| 1 | WS codec RFC 6455 client scope, malformed + truncation-every-offset | ctest ws_codec (131,650 checks) | `ctest -R ws_codec` | PASS | Client scope: no fragmentation/extensions/compression, text frames ≤ 64 KB (frozen design decision) |
| 2 | HTTP/TLS client, error taxonomy, verification-fail=fail | ctest http_client (33 checks) + live mirror fetch | `ctest -R http` | PASS | Content-Length-only bodies (frozen scope); live latency is public-mirror only, no colocation |
| 3 | REST shell: 429/503/5xx retry ladder, Retry-After, verbatim capture, fail-closed non-retryable | ctest rest_shell (2,249 checks) | `ctest -R rest` | PASS | Scripted-transport offline; live path exercised in the smoke runs |
| 4 | WS shell: handshake, ping/pong, pipelined first frame, server close / abrupt FIN / protocol garbage / watchdog → reconnect + bounded backoff; NEW read-failure (-2); NEW handshake failure (503 → backoff → retry); NEW ≥ 3 repeated disconnect cycles | ctest ws_shell_loopback (47 checks, 5× stable) | `ctest -R ws_shell` | PASS | Loopback plain-TCP server (TLS exercised live in runs); backoff bounds tested via unit01 determinism |
| 5 | Connector-level reconnect: u-gap → fresh-snapshot resync, no stale exposure, interior S ordering, final V state | ctest g4_reconnect_integration (30 checks, 5× stable) — tests/g4_reconnect_tests.cpp | `ctest -R g4_reconnect` | PASS | Single scripted scenario (one gap shape, one boundary pair); live counterpart = 1 natural resync in the ETH run |
| 6 | Sanitizers over full suite, no suppressions | Phase-1 sweep + per-change re-sweeps | ASan/UBSan build + ctest | PASS | 902 s wall for the full debug sweep; re-sweeps targeted to changed binaries |
| 7 | Deterministic replay of committed fixture | ctest binance_replay_fixture (byte-identical) | `ctest -R binance` | PASS | Fixture is one committed session shape |
| 8 | Live BTCUSDT capture + dual derivation + ledger reconcile + anchor validation | evidence/g4-live-run-20261130T090351Z (hashed) | commands in REPORT.md | PASS on reconcile; anchor FAIL/LEVEL_MISMATCH (venue domain truncation; 0 qty mismatches in common domain) | See A1 limitation below |
| 9 | Live ETHUSDT capture + same | evidence/g4-live-run-20261130T100423Z (hashed) | commands in REPORT.md | PASS on reconcile incl. 1 live resync; anchor FAIL/LEVEL_MISMATCH (same signature) | See A1 limitation below |
| 10 | T9/G4-F: ≥ 2 symbol-day long-duration acceptance | — | — | **BLOCKED** | Requires CR-5 approval + implementation and 24 h wall-clock per symbol-day; no acceptance claims made |

### The A1 limitation (recorded, unresolved)

The venue depth endpoint reports a top-N window per side (N = requested
`limit`); the pipeline requests 1000 (routine fetch, reused by the
anchor path — the endpoint itself honors up to 5000 per live probe).
The diff-derived book accumulates deeper levels, so v1.1's
exact-equality anchor gate fails at the domain margin on live data
with **zero quantity disagreements inside the observable domain**.
Formal remediation proposed, NOT implemented: CR-5a domain-bounded
comparison + CR-5b anchor at limit=5000 — see
`docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md`, awaiting owner approval. Under
the frozen contract both live verdicts stand as FAIL and are not
reinterpreted. Correction addenda recorded in both live REPORTs.

## 3. Scorecard

| Claim category | Status | Basis |
| --- | --- | --- |
| Implemented (code exists, builds clean) | ✅ T1–T7, driver, tests, all frozen M1–M3 | 22/22 ctest, 0 warnings |
| Offline-tested (unit/property/edge/stress) | ✅ full matrix incl. malformed, truncation-every-offset, 429/503, reconnect scenarios | 137k+ codec checks, 2.2k REST, 47+30 transport/connector checks, 1M-op stress, 50k-op sessions × 5 seeds |
| Sanitizer-verified | ✅ ASan+UBSan full suite + targeted re-sweeps | 0 reports, 0 leaks; leak positive control detected |
| Reconciliation-verified (independent Python) | ✅ BTC + ETH live runs + committed fixtures + EC matrix | every event, counter, checksum, final level agree |
| Live-tested (public mirror) | ✅ BTCUSDT + ETHUSDT ≥ 45–60 s + anchor windows, 1 natural resync observed | hashed evidence, reproducible commands |
| Long-duration-verified (symbol-day) | ❌ BLOCKED | needs CR-5 decision + 24 h wall-clock |
| Anchor exact-equality (G4-F final gate) | ❌ fails by venue domain truncation — structural, analyzed, remediation proposed | CR-5 pending |

## 4. Defect log (final-verification session)

* Implementation defects found in the frozen code: **none** (the
  reconnect/recovery machinery behaved exactly per the frozen
  protocol on first live and simulated exercise).
* Test-code defects found and fixed in this session's new tests:
  over-strict exact-count assertions against an async stop;
  a unique_ptr deleter conversion idiom; string-literal typos.
* Documentation corrections: the "limit=1000 is the documented
  maximum" claim (BTC report) corrected via dated addenda after
  live probing; PROJECT_STATUS extended §13.5–§13.6.

## 5. Standing limitations

* No git repository (no commit hashes; SHA256 evidence hashes +
  on-disk verification stand in).
* No testnet: geo-blocked; public market-data mirrors substitute
  (CR-2, owner-approved).
* Hand-rolled RFC 6455 client scope (no fragmentation, extensions,
  compression; unfragmented text ≤ 64 KB — verified at smoke).
* Latency: public-mirror only; no colocation claims. T6 split labeled
  approximate (Python ~8× C++).
* Phase 5 (symbol-day) blocked as recorded above.

## 6. Files added/modified in the final-verification session

Added: tests/g4_reconnect_tests.cpp;
docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md; docs/G4_FINAL_REPORT.md (this
file). Modified (tests/registration/docs only, no frozen source):
tests/ws_shell_tests.cpp (+3 scenarios); CMakeLists.txt (register
the new test); docs/PROJECT_STATUS.md (§13.6);
evidence REPORTs (dated correction addenda only).

**Bottom line:** every task achievable without the CR decision and
the 24 h wall-clock is complete and evidenced. The two blocked
items (symbol-day acceptance, exact-equality anchor gate) are
externally gated: CR-5 owner approval and capture time.