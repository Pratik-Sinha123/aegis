# M4 — Risk Register (v1.0 DRAFT, awaiting review)

**Status: DESIGN. Nothing implemented.** Risks for the M4 design
and its future implementation, in the G4 risk-register format
(ID, statement, impact, likelihood, mitigation, detection).
Likelihood/impact are qualitative design-time estimates — flagged
as such (no fabricated quantification).

| ID | Risk statement | Impact | Likelihood | Mitigation | Detection |
| --- | --- | --- | --- | --- | --- |
| R1 | Fill-model semantics drift from the frozen SPEC texts during implementation (the exact failure mode the v1.2 corrections were written to stop) | High | Medium | fixtures derived from frozen text only (M-1); no fixture from prose memory | fixture diff fails; M-1 gate |
| R2 | Queue-position claim smuggles in (directly or via P) — "inventing maker alpha" (SPEC correction #3) | High | Medium | A/B/C brackets + P disclosed as assumption with θ-sweep; P-between-bounds assertion (C-3) | review + C-3 mechanical check |
| R3 | Look-ahead leakage through a covariate window or fold boundary | High | Medium | INV-1 scheduler proof + NC-L control + purge/embargo property tests (P-gates) | NC-L must trip; P-gate fails |
| R4 | Latency params treated as measured when they are declared (provenance laundering) | Medium | High | provenance field mandatory in config + manifest; report renders it | manifest linter; reviewer checklist |
| R5 | aggTrade adapter violates a frozen contract in the name of convenience | High | Low | separate connector, separate namespace, no depth-connector edits; CR audit if ever needed | frozen-interface CI check (grep gate) |
| R6 | Out-of-order/duplicated notifications corrupt accounting | High | Medium | terminal-state immutability; ledger counts duplicates; R6-style reconciliation under disorder (EVENT_MODEL §9) | identity break; U/N tests |
| R7 | Integer overflow in price·lots products or cumulative P&L | Medium | Low | checked/saturating arithmetic with typed abort (ACCOUNTING §5) | U10 typed-error test; runtime abort |
| R8 | Statistical framework erodes into flexibility theater (tests chosen post hoc, SEs naive, FDR unmanaged) | High | Medium | pre-registered `m4_controls.json` + SE-lane linter + family enumeration (STATISTICAL_FRAMEWORK §4–5) | report refuses to render missing pieces |
| R9 | BOOK-ONLY runs are mistaken for calibrated execution research (trade-side models uncalibrated) | Medium | High | mechanical banner + missing-model columns on every artifact | report renderer enforces banner |
| R10 | Anchor limitation propagates silently into M4 statistics (levels beyond the provably-exact domain) | Medium | Medium | anomaly-inventory linkage mandatory in every report (D-1); CR-5 rev 2 domain definition once approved | D-1 gate |
| R11 | Hawkes adopted on batched 100 ms data, reporting sub-cadence structure it cannot see | Medium | Medium | decision rule (foundation §2.3) + ms-resolution requirement for β interpretation | residual diagnostics; held-out LLR |
| R12 | Treatment P output mistaken for a frozen model or merged into the A/B/C table | Medium | Medium | separate column, assumption ledger, never merged (METRICS §6) | report schema validation |
| R13 | Independent Python ledger drifts into sharing code with C++ (reconciliation theater) | High | Low | separate entry points, audited imports, no shared library (D-2) | CI audit of imports |
| R14 | Optimal-execution research starts before baselines/controls exist (foundation §6.4 ordering violated) | Medium | Medium | task gate T11 ordering in the implementation plan | plan review gate |
| R15 | Data capture campaign under-scoped (walk-forward needs ≥ 6 months; only days exist) — statistical gates deferred indefinitely | Medium | High | explicit prerequisite in plan §2; PASS WITH LIMITATIONS verdict vocabulary anticipates it | T12 gate cannot be claimed |
| R16 | Iceberg/hidden liquidity violates displayed-quantity reasoning at exactly the levels we study | Low | High | scenario C bounds; A8 assumption ledger; documented unobservability | cross-check anomaly inventory (T2) |
| R17 | Tie-breaking at identical sim_ns flips outcomes silently | Low | High | class_rank+seq total order + tie-sensitivity statistic reported per run (EVENT_MODEL §6) | tie-sensitivity report field |
| R18 | CR-5 is approved mid-M4 and its rev-2 domain changes book-replay guarantees | Low | Medium | M4 consumes whatever domain is frozen at adoption time; docs reference CR-5 as pending, not assumed | owner gate at adoption |
| R19 | Cross-stream alignment uncertainty (trade ids and depth U/u are disjoint sequence spaces; same-ms trade/diff ordering structurally unresolvable) silently treated as exact attribution | Medium | High | alignment-uncertainty class on every cross-stream statistic; exact E/C only for unambiguous batches (T1-review F6; DATA_REQ §5, FOUNDATION §2.4) | T2 cross-check anomaly inventory; report schema requires the uncertainty-class field |
| R20 | FillModel C interpretation drift ("N trade-through events" per frozen text vs "N price levels" in informal restatements — T1-review F9) | High | Low | frozen-text reading recorded in FOUNDATION §5; owner-confirmation gate at T5; U-FM-C dual-reading fixture | U-FM-C fails loudly on a silent re-reading |

## Standing risk discipline

* Every risk above is revisited at each M4 task gate (T1…T13);
  new risks enter the register by commit, never by conversation
  memory.
* Any risk whose detection mechanism requires a test that does not
  yet exist is marked UNDETECTED — and that is a build-blocking
  finding at the next gate, not an accepted condition.

— End of M4_RISK_REGISTER.md (v1.0 DRAFT).