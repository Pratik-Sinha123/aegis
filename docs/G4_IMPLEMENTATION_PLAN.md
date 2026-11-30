# G4 — Implementation Plan (v1.1)

**Status: DESIGN, awaiting approval. No source has been modified.
v1.1: T6 replaced — CR-4 withdrawn, timing is driver-side + offline
replay; T7 synced to the anchor protocol v1.1; no frozen-source task
remains.**
Ordered tasks; each lists exact files, dependencies, acceptance tests,
expected artifacts, and rollback. Rules: no existing test deleted or
weakened; M1/M2/M3 frozen contracts completely untouched; every task
ends with full ctest + sanitizers green.

## T1 — WS frame codec (pure, no network)
* Create `include/aegis/ws_codec.hpp`, `src/ws_codec.cpp`,
  `tests/ws_codec_tests.cpp` (+ CMake target `aegis_ws_codec_tests`,
  ctest `ws_codec`).
* RFC 6455 client-side codec: frame encode (masked), decode (all
  opcodes, 7/16/64-bit lengths, control-frame rules), handshake
  key/accept computation (SHA-1 + base64, self-contained).
* Acceptance: U1, U2. Artifacts: none (library). Rollback: remove files
  + CMake block; nothing else depends on them.

## T2 — Minimal TLS/HTTP client (pure OpenSSL)
* Create `include/aegis/http_client.hpp`, `src/http_client.cpp`,
  `tests/http_client_tests.cpp` (+ targets).
* `HttpClient::get(host, path, timeouts)` over TLS with SNI + CA
  verification; HTTP/1.1; status/header/body parsing with size caps;
  no redirects, no keep-alive.
* Acceptance: U3 (against scripted strings; a live mirror `ping` is
  run only in smoke, not in ctest). Rollback: as T1.

## T3 — RestSnapshotShell (implements frozen `SnapshotSource`)
* Create `include/aegis/rest_shell.hpp`, `src/rest_shell.cpp`,
  `tests/rest_shell_tests.cpp` (+ targets).
* Retry/backoff policy (U4, U5), verbatim response capture hook,
  fail-closed throw after exhausted retries; wraps the existing
  `parse_snapshot_body` — no parsing logic of its own.
* Acceptance: U3–U5, I2 (scripted HTTP responses injected via a
  transport seam so ctest stays offline). Rollback: as T1.

## T4 — WsTransportShell
* Create `include/aegis/ws_shell.hpp`, `src/ws_shell.cpp`,
  `tests/ws_shell_tests.cpp` (+ targets; test includes a loopback WS
  *server* built from the T1 codec).
* Connect/handshake, ping/pong, watchdog (30 s), reconnect backoff,
  clean close; errors surfaced to the driver; **no sequencing, no
  canonical writes** (asserted by test).
* Acceptance: U1/U2/U5 against the loopback server; F5 reconnect
  scenarios. Rollback: as T1.

## T5 — Live driver + artifacts
* Create `src/g4_live.cpp`, `include/aegis/g4_run.hpp`, `src/g4_run.cpp`
  (run-context: artifact set, config, manifest, status),
  `config/g4/BTCUSDT.json`, `config/g4/ETHUSDT.json`,
  `tests/g4_driver_tests.cpp` (+ target `aegis_g4_live`, ctest
  `g4_driver_integration` using synthetic transports).
* Phases per G4_DESIGN §5; post-anchor routing (U7); driver-side
  timing wrap around `on_ws_message` (sidecar only — no frozen
  change); flush cadence; signals; exit taxonomy; manifest hashing.
* Acceptance: U6, U7, I1, F1–F5 on synthetic data. Rollback: remove
  driver files/target; core and connector unchanged.

## T6 — Offline replay-timing tool (CR-4 withdrawn — no frozen change)
* Create `python/replay_timing.py` + `tests/replay_timing_tests.py`:
  re-runs the frozen `parse_depth_message` and sequencer/apply over a
  captured `raw.ws` (committed fixture + real smoke artifacts) and
  reports the parse vs sequencer/apply split in `timing_replay.json`,
  labeled approximate for live conditions.
* Live e2e/arrival timing comes from the T5 driver-side wrap only — no
  C++ timing code touches the connector or the canonical path.
* Acceptance: canonical artifacts byte-identical (nothing frozen is
  rebuilt); split output present for the fixture with plausible
  distributions; cross-check against a driver-side duplicate-parse
  sample on one smoke run.
* Rollback: remove files; no other component depends on it.

## T7 — Anchor validator (independent Python)
* Create `python/anchor_validator.py` + `tests/anchor_validator_tests.py`
  (pure-Python tests with synthetic logs/RAW captures; no C++ calls).
* Implements G4_ANCHOR_PROTOCOL v1.1 exactly — chains (§3), corrected
  Derivation A (§4), proof (§5), offline procedure (§7), edge matrix
  (§9) — including its own strict JSON + decimal parsing, own
  sequencing rules, chain derivation with `S_k` selection, the D-count
  continuation point + boundary consistency assertion, failure
  taxonomy codes, and `anchor_report.json` output.
* Acceptance: F6–F16 as scripted synthetic scenarios covering the full
  EC-1 … EC-14 matrix + ledger-semantics equivalence check
  against existing `independent_l2_ledger.py` on the committed
  fixture (both must agree PASS on fixture logs).
* Rollback: remove files; no other component depends on it.

## T8 — Smoke (CR-2) on the acceptance host
* Run `aegis_g4_live --duration-minutes 10` per symbol; execute
  anchor_validator + ledger on the smoke artifacts; write smoke report
  (weights observed, latency samples, watchdog behavior).
* Acceptance: G4-S gate. Rollback: n/a (no code); a failed smoke blocks
  T9 and feeds the risk register.

## T9 — Symbol-day captures and reports
* Run ≥ 24 h captures for BTCUSDT and ETHUSDT (job/standalone host,
  not a notebook REPL); validate every run (G4-R); aggregate to
  symbol-days (G4-D); produce all reports (G4_ACCEPTANCE §4).
* Acceptance: G4-D × 2 → G4-F final acceptance matrix.
* Rollback: n/a; failed/inconclusive runs are reported, not retried
  silently.

## T10 — Documentation
* Update README (G4 section: design links, evidence, results) and
  PROJECT_STATUS (§13 continuation: implementation + acceptance
  records). No claims beyond produced evidence.

## Dependency graph
T1 → T4 → T5; T2 → T3 → T5; T5 → T8 → T9 → T10; T6 (replay timing)
needs only captured artifacts (parallel; needed before T9 reports);
T7 needs only existing artifacts (parallel with T1–T6). Critical path:
T1/T2 → T3/T4 → T5 → T8 → T9 → T10. **No frozen-source task remains
(CR-4 withdrawn).**
