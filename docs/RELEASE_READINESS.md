# AEGIS — Release Readiness Report

**Date: 2026-11-30 (technical-validation & release-preparation session)**

## Verdict

**READY WITH LIMITATIONS.** The repository is technically
publication-ready: verified clean-checkout reproducibility (22/22
tests, zero warnings, offline), no secrets or personal data, coherent
local history, professional README, committed live evidence. Two
decisions must be made **before** pushing to any public remote:

1. **License** (owner decision — §9; until chosen, no redistribution).
2. **CR-5 disposition** (approve/deny/modify CR-5a and CR-5b —
   `docs/CR-5_DOMAIN_BOUNDED_ANCHOR.md` rev 2). This does not block
   *publication* (the README states the pending status honestly), but
   it blocks the 24 h symbol-day acceptance claim.

No remote repository exists; nothing has been pushed (§5).

## 1. What was audited (Phase 0 — actual artifacts, not narrative)

* **Tree**: 13 headers, 11 sources (incl. `g4_driver.cpp`), 20 test
  sources + committed fixtures + `test_harness.hpp`, 5 Python audit
  tools, 12 docs, 3 evidence captures, `CMakeLists.txt`, README,
  .gitignore. 100 tracked files total.
* **Tests**: exactly 22 `add_test` registrations in `CMakeLists.txt`;
  fresh Release build = **zero warnings**, **ctest 22/22** (16.05 s
  main tree; 15.80 s clean clone).
* **Reports vs artifacts**: anchor_report.json counts re-derived
  directly — BTCUSDT 108 discrepancies (all `missing_in_B`, zero
  qty mismatches), ETHUSDT 113 (94 `missing_in_B` + 19 `extra_in_B`,
  zero qty mismatches) — exactly as the evidence reports and
  PROJECT_STATUS claim.
* **Stale-documentation findings, fixed this session**:
  * README undersold the project (presented G4 as "next", omitted 5
    newer headers, 5 newer sources, 6 newer tests, the Python tools,
    4 docs and the entire evidence tree; no top-level project intro,
    no license section) → **fully rewritten** (status table,
    architecture, verification discipline, capability matrix, live
    evidence, layout, docs index, limitations, license TBD).
  * `docs/G4_LIVE_PLAN.md` carries a SUPERSEDED banner (verified) —
    correct, kept for the record.
  * Venue-limit correction already documented in the evidence addenda:
  the earlier "limit=1000 is the venue maximum" claim was wrong;
  live probes honor limits through 5000.

## 2. CR-5 technical validation (Phase 1 — the core finding)

**The first CR-5 draft was mathematically flawed.** Its comparison
domain — `dom(S_a) ∩ dom(A)` over **occupied** level sets — can
conceal missing levels: a price with qty > 0 in the anchor snapshot
but absent from derivation A falls out of the intersection and is
never compared, so a genuinely lost level could pass. The draft's
rule 3 patched this ad hoc; the patch is not a fix.

**Revision 2** (written this session, still PROPOSED — nothing
implemented) replaces the domain definition itself:

* Three-valued **knowledge states** per (derivation, side, price):
  determined (including 0) vs unknown.
* **Lemma W (window totality)**: a top-N listing determines EVERY
  tick price inside the window interval — unlisted means 0, not
  unknown. This is the fact the occupied-set definition lost.
* Determined domains D_A = I(S_root) ∪ T_A, D_B = I(S_a) ∪ T_B;
  **certain domain D = D_A ∩ D_B** with exact integer equality on
  every price (presence-vs-zero counts as a mismatch → FAIL).
* Anomaly sets (`deeper_than_anchor`, `drift_band`) reported with
  counts and per-side price bounds; machine-checked classification
  assertion (every anomaly price ∉ D).
* **Theorem NC (no-concealment)**: wherever both derivations hold a
determined value, the equality check is enforced — concealment is
  impossible by construction.
* Boundary movement: fixed anchor-price intervals are invalid in
general; windows are recomputed per run. The lost-update sub-case
  (listed at root, unlisted in anchor, never touched by a diff) is
  provably in-domain → FAIL (control NC-10).
* Proof obligations P1–P5 and ten executable negative controls
  NC-1…NC-10 defined in the CR.

**CR-5b (limit=5000 anchor)** — live-verified this session:
5000/5000 levels, ~310 KB body, observed request weight 250 (vs 50 at
limit=1000, via used-weight header), window price span 7.49% vs
1.60%. `anchor_limit=5000` already exists in the T3 REST shell but is
unwired through the frozen `SnapshotSource` (interface change →
separate approval). **It reduces, never solves, the structural
uncertainty**: the ETH diff chain touched prices (bids to 1150.10,
asks to 2357.14) far beyond even the current 5000 window
(~1539.5–1784.7). Precise effect: diff-touched prices inside the
5000 window upgrade from anomaly to exactly verified; untouched
prices between the root and anchor windows stay drift-band
anomalies regardless of anchor depth.

## 3. Frozen-contract audit (Phase 2)

| Contract | CR-5a touches? | CR-5b touches? |
| --- | --- | --- |
| M1 order-book semantics (SPEC v1.2) | no | no |
| M2 matching semantics, four-term identity, STP | no | no |
| M3 sync state machine, snapshot atomicity | no | no |
| Canonical S/D/B/A/V/F log format | no | no (format supports N levels; size only) |
| Deterministic replay / ledger semantics | no | no |
| Existing negative controls (tamper detection) | no | no |
| G4_ANCHOR_PROTOCOL v1.1 §5/§7/§8 (compare step, verdict taxonomy) | **yes — the amendment** | indirectly (verdicts over a larger window) |
| G4_ACCEPTANCE T9/G4-F wording | **yes** | no |
| anchor_report.json schema (non-canonical evidence artifact) | **yes** | no |
| `SnapshotSource` / finalize path (frozen interface) | no | **yes — the single frozen-interface change, flagged for separate approval** |

No frozen contract was modified. CR-5a/b remain proposals awaiting
owner decision.

## 4. Secret & privacy scan (Phase 3)

* Credential patterns (api keys, tokens, passwords, private-key
  blocks, provider prefixes): **zero hits** (one benign English
  phrase "secrets management" in a roadmap sentence).
* Emails, usernames, absolute user/workspace paths: **zero hits**
  across all tracked file types (verified again in the clean clone
  via `git grep`).
* The only hostnames in the tree are Binance public endpoints
  (documented venue URLs in 3 design docs — intentional).
* Live captures contain public market data only; no account data,
  keys or cookies exist anywhere in the project (public endpoints
  require no authentication).

## 5. Git state (Phases 3–5)

* Local repository initialized on `main`; **no remote configured,
  nothing pushed** (verified `git remote -v` → empty).
* Six thematic commits (boundaries follow the actual milestone
  architecture; intermediate commits are review units — the final
  tree is the verified-buildable state):
  1. `b48d8f1` M1+M2 core (order book + matching, SPEC v1.2)
  2. `7861cae` M3 core + connector + committed fixtures
  3. `a9ac0eb` G4 transport shells, driver, frozen G4 doc set
  4. `e0eb3f1` Python independent audit layer
  5. `05395ae` Live-run evidence + G4 final report + CR-5 rev 2
  6. `ef20d4e` Infrastructure (CMakeLists, README, .gitignore)
* 100 tracked files; working tree clean after the final commit.

## 6. Evidence policy

All three same-day live captures (~3.3 MB total) are **committed**
under `evidence/` — they are the basis of every live claim and are
small. Future 24 h symbol-day captures (estimated 3–6 GB per
symbol-day, risk R8) must NOT be committed: keep them external,
commit only manifests, hashes and reports. `.gitignore` documents
this policy with ready-to-uncomment patterns.

## 7. Clean-checkout reproducibility (Phase 4)

Exact commands and results (fresh clone to `/tmp/aegis-clean`, no
network access needed):

```
git clone /Workspace/Users/mksinha0907@gmail.com/aegis /tmp/aegis-clean
cd /tmp/aegis-clean
python3 -m py_compile python/*.py tests/anchor_validator_tests.py tests/replay_timing_tests.py   # OK
cmake -B build -DCMAKE_BUILD_TYPE=Release        # OK
cmake --build build -j                            # 0 warnings, all targets
ctest --test-dir build --output-on-failure        # 100%: 22/22 in 15.80 s
```

* No hardcoded absolute paths, no required local files, fixtures
  resolve from the committed tree.
* All 22 ctest tests are offline; the only components needing the
  public internet are the manual driver/anchor invocations, which
  are not part of ctest by design.

## 8. README audit

The old README was stale (see §1). The rewrite is complete and
honest: verified status table, no production-trading / latency /
profitability claims, live-evidence section reports the v1.1 FAIL
verdicts as-is, limitations call out the pending CR-5 decision and
the missing 24 h acceptance, and the License section states TBD.

## 9. License decision (owner decision required — blocking publication)

| Option | Implication |
| --- | --- |
| MIT | simplest permissive; widest adoption incl. commercial; no patent grant |
| Apache-2.0 | permissive + explicit patent grant + NOTICE mechanism; standard for larger C++ infrastructure |
| GPL-3.0 | copyleft — derivatives must stay open; deters some commercial use |
| None (all rights reserved) | keeps all options open but makes a public repo legally ambiguous — effectively "look, don't use"; not recommended for a public release |

Facts informing the choice: no vendored third-party code; the only
external linkage is the system OpenSSL library (dynamic, standard);
evidence captures contain public venue market data (confirm the
venue's data-redistribution terms permit publishing captured public
depth snapshots — expected to be fine for public market data, but
flagged for the owner's confirmation).

Recommendation (non-binding): MIT or Apache-2.0 for a
verification-first research artifact. The owner decides.

## 10. GitHub publication checklist (after the two decisions)

1. Add the chosen `LICENSE` file at the repo root; update README's
   License section.
2. Create the remote, push `main` (first push = the six commits above
   plus the report commit).
3. Branch protection on `main`; tag `v0.1.0-g4-smoke` (or similar) to
   mark the verified state.
4. Confirm the venue-ToS point (§9) once, in writing, in this file.
5. Optional: CI (the exact cmake/ctest commands from §7) — the suite
   is fully offline and CI-safe.
6. Keep the standing rule: no M4, no features without an approved CR;
   symbol-day acceptance only after CR-5 disposition.

## 11. Open items (exact pending decisions)

1. CR-5a — approve/deny/modify (knowledge-state domain formalism).
2. CR-5b — approve/deny/modify (limit=5000 anchor + which frozen-
   interface amendment).
3. License — choose one (§9); blocking for public release.
4. After CR-5: implementation sequence per §14 of the CR (spec edit →
   design review → implementation → NC/EC matrix → sanitizers → live
   re-run both symbols → acceptance matrix update), then the 24 h
   symbol-day acceptance runs.

— End of report.