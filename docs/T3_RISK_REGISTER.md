# T3 Risk Register (at closure)

**Date:** 2026-12-03 · **Status:** T3 closed; risks below are the honest residual set, each with disposition.

| # | Risk | Severity | Evidence / disposition |
| --- | --- | --- | --- |
| R1 | Latency parameters are synthetic, not calibrated — any simulation built on them is a reproducibility baseline, not a market estimate | High (interpretive) | Frozen rule in T3_LATENCY_MODEL.md header: provenance labels only, no parameter may be described as calibrated; validator and docs carry the same wording. No calibration pipeline exists. |
| R2 | Cross-stream (depth vs aggTrade) venue-side order is NOT established by T3 — same-ms ambiguity is carried, not resolved | Medium | T3_EVENT_ORDERING §5 limitation (carried from T1); T3 consumes whatever sim_ns a future replay layer assigns. No T3 code derives cross-stream order. |
| R3 | Same-timestamp rank policy is outcome-sensitive (market data before decisions/orders at equal ns) | Medium (by design) | Frozen in T3_EVENT_ORDERING §3 with explicit rationale; ties are recorded in trace/counters, never hidden; changing rank is a Change Request. |
| R4 | `N\tZ` op letter for handler-invoked `emit_final()` rejection is outside the frozen op set {S,A,C,U,R} (audit finding F1) | Low | Behavior is correct and fail-closed; no golden fixture contains such a line; Python validator accepts it. Owner decision required: CR to amend §6 or reassign letter. T3_VALIDATION §9.3. |
| R5 | Lazy cancellation deletion keeps cancelled entries in the physical heap until their key pops | Low | Bounded by `max_pending` on the physical heap (conservative, documented T3_DESIGN §3.3); worst case measured in `CancelStormThenDrain` (50k) and stress (100k+); slot reclaim at pop. No compaction — documented deferral. |
| R6 | Perf sanity floors are uninstrumented-build criteria — the perf case fails its floors under ASan/UBSan by construction | Low | Recorded in T3_VALIDATION §5; test intentionally NOT weakened; Release build passes floors at 29× the insert floor and 23× the extract floor. |
| R7 | Single-threaded scheduler — no concurrency support | Low (frozen) | T3_DESIGN §7: offline batch replay; future concurrent producers need an explicit serialization seam, by CR. |
| R8 | Benchmark is a single unwarmed run on a shared containerized CPU | Low | T3_VALIDATION §6: deviations vs earlier report ≤ ±4%; directional evidence only; no optimization decisions rest on it. |
| R9 | General correlation between latency legs beyond independent/comonotonic is out of scope | Medium (research) | Frozen deferral with extension point (T3_LATENCY_MODEL §5); adding a copula requires a mathematical requirement first. |
| R10 | Handler is `std::function` — one indirect call per executed event; std::function allocation cannot be excluded from hot path cost | Low | Accepted measured cost (T3_DESIGN §3.1); perf evidence: 1.16M extractions/s including dispatch. |
| R11 | `seq`/slot generation exhaustion at uint64/uint32 scales fails closed (scheduling stops) rather than wrapping | Informational | Verified behavior (`seq_overflow`, gen-wrap guard); unreachable in any realistic run (2^64 events). |

## Risk acceptance statement

No open risk invalidates T3's contracts or evidence. R1/R2/R9 are frozen scope boundaries (research-layer concerns), R3 is deliberate policy, R4 awaits an owner Change Request (cosmetic contract gap, no behavioral impact), R5–R8/R10/R11 are documented, measured limitations.

— End of T3_RISK_REGISTER.md
