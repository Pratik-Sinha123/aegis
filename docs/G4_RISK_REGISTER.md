# G4 — Risk Register (v1.1)

**Status: DESIGN, awaiting approval. v1.1: R11 revised for the CR-4
withdrawal (no frozen-source timing hooks); R15 (interior-resync bridge
hole) and R16 (raw/D lockstep misalignment) added per the anchor
protocol v1.1 review.** Failure modes, consequences,
mitigations, and detection for the G4 phase. IDs referenced from the
other G4 docs.

| ID | Risk | Consequence | Mitigation | Detection |
| --- | --- | --- | --- | --- |
| R1 | Mirror serves stale/cached depth (`L2 < u_head`) | Wrong anchor base; masks real divergence if tolerated | `ANCHOR_STALE` anomaly is reported and fed back into the risk register; snapshot freshness cross-checked via two consecutive fetches at smoke | Anchor validator anomaly code; repeat rate per symbol-day reported |
| R2 | Mirror/endpoint availability changes (451 spreads to mirrors, DNS/host changes) | Captures stop mid-day | Fail-closed shells + honest `FAILED_FETCH`; endpoints recorded in `meta.json`; CR-2 smoke re-run before every acceptance batch per host | Run status; zero-frame watchdog; smoke gate |
| R3 | Hand-rolled WS/HTTP client defects (CR-3) | Wrong bytes to `on_ws_message`; false rejected frames or corrupt raw | Codec unit tests (U1–U3); loopback integration (I1); sentinel path catches parse-level issues; raw capture allows offline re-derivation of every frame | Elevated `frames_rejected`; anchor/ledger failures |
| R4 | 24 h runtime environment instability (notebook timeouts, host maintenance) | Interrupted run, no anchor | Acceptance runs only on a job/standalone host (never a notebook REPL); graceful signals; `INCOMPLETE` classification; runs resume as NEW runs with own anchors | Missing manifest / status.json |
| R5 | Anchor-window delivery gap (events lost between finalize and `u ≥ L2` frame) | Anchor inconclusive/failed for the run | 120 s window + watchdog reconnects; reported as `BRIDGE_GAP`/`BRIDGE_TIMEOUT`; a symbol-day needs anchor PASSes from OTHER runs — gaps never silently skipped | Anchor report failure codes |
| R6 | Rate limiting / IP weight exhaustion (REST bursts from resync storms) | Failed fetches → `Invalid` | One fetch per connect/resync/anchor (trivial weight); retries with backoff + `Retry-After`; weight headers logged | `x-mbx-used-weight-1m` in sidecar; fetch failure counts |
| R7 | Clock skew distorts transit latency stats | Misleading latency claims | NTP-synced host assumption stated; `arrival − E` reported with explicit caveat; percentiles labeled transit+skew | Sidecar vs venue `E` offset drift over the run |
| R8 | Disk growth (raw + logs across 24 h × 2 symbols; rough est. 3–6 GB/day symbol) | Run failure mid-capture | Pre-flight free-space check (driver refuses to start under 2× estimate); per-run quotas; artifacts compressible after validation | Pre-flight check; manifest sizes |
| R9 | Anchor `L2` lands mid-event with market pause (no `u ≥ L2` frame for >120 s) | `FAILED_ANCHOR_WINDOW` | Window timeout chosen ≥ 4× the watchdog; symbol-day requires multiple anchor PASSes across runs (other runs cover) | Timeout status |
| R10 | Sanitizers interact with OpenSSL/system TLS (interposition noise) | False positives / slowdowns in sanitizer builds | Sanitizer builds link the SAME system OpenSSL; sanitizer runs are for OUR code paths (codec, driver, connector) — production runs use the normal build | Sanitizer CI result vs normal build agreement on fixtures |
| R11 | Timing instrumentation contaminates the deterministic path (originally the proposed CR-4 overload) | Contaminated artifacts (unacceptable) | **CR-4 withdrawn** — no timing hooks exist in frozen code; all timing is driver-side wrapping of `on_ws_message`, sidecar-only, or offline replay over `raw.ws`; acceptance includes byte-identity with timing enabled and disabled | Byte-identity checks (R2 regression gate); canonical/sidecar separation review |
| R12 | Epistemic conflation (synthetic results presented as live, smoke presented as acceptance) | False verification claims — the cardinal sin of this project | Gate definitions in G4_ACCEPTANCE bind labels; every report carries its data class; rules section makes mislabeling a process violation | Review discipline (this document set) |
| R13 | Mirror latency (~0.5–1.2 s observed) is mistaken for venue latency or system capability | Overclaimed performance | Latency reports explicitly scope to public-internet mirror, no colocation claims; metrics separated (transit vs local processing) | Report format enforces caveats |
| R14 | `L2Book` scale misconfiguration (wrong scale for a symbol) | All levels misparsed → immediate anchor/ledger failure, or worse, silent systematic error if two runs share a wrong config | Config file per symbol validated at startup; scale from observed venue formatting + `exchangeInfo` precision recorded in `meta.json`; smoke gates per symbol | G4-S per symbol; anchor/ledger disagreement |
| R15 | Interior resync gap falls inside `(L2, u_b]` (chain containing `u_b` rooted above `L2`) | Exact anchor reconstruction impossible; attempting it anyway would fabricate a comparison | Chain containment test in the validator (anchor protocol §4); `unrecoverable_gap_in_anchor_bridge` FAIL — never guessed, never tolerated; anchor older than every snapshot (`L1 > L2`) fails the same way (EC-8/EC-12) | Anchor report failure code; F13/F14 synthetic tests |
| R16 | Raw/D lockstep misalignment (raw capture and canonical D records disagree at the continuation boundary) | Bridge anchored at the wrong raw line → false `LEVEL_MISMATCH` or, worse, a false PASS | D-count continuation rule + boundary consistency assertion (last applied D's `U`/`u` and levels matched against its raw line; sentinel ↔ unparseable-frame correspondence); artifact-corruption report halts validation | Validator consistency assertion; U8 unit tests |

## Standing review rules

Every new anomaly observed during smoke or symbol-days gets appended to
this register with the five columns above and a decision: accepted risk,
mitigation, or blocker. The register is part of the G4 evidence set.
