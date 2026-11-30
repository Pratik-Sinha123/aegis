# CR-5 — Domain-bounded anchor comparison (protocol v1.2)

**Status: PROPOSED (revision 2) — pending owner approval. NOT
implemented.** G4_ANCHOR_PROTOCOL v1.1 remains the sole authority
for live runs; its exact-equality gate stays in force and its FAIL
verdicts are reported, never tolerated or reinterpreted (see the
BTCUSDT and ETHUSDT live evidence). This document is a change
request, nothing more.

**Revision note (2026-11-30, technical-validation session).** The
first CR-5 draft defined the comparison domain as the intersection of
the two books' **occupied** level sets and patched its edge cases
with an ad-hoc in-window presence rule. Technical validation found
that definition **mathematically inadequate: an occupied-set
intersection can conceal missing levels** (a price with qty > 0 in
the anchor snapshot but absent from derivation A falls out of the
intersection and is never compared, so a genuinely lost level could
pass). Revision 2 replaces the domain definition itself with a
knowledge-state formalism (§3) in which concealment is impossible by
construction (Theorem NC, §3.6). The flaw and its fix are recorded
here deliberately — the first draft is superseded, not silently
edited.

* Author: G4 sessions, 2026-11-30 (rev 2: technical-validation
  session)
* Frozen baseline affected: G4_ANCHOR_PROTOCOL v1.1 §5 (dual
  derivation), §7–§8 (validator compare step + verdict taxonomy),
  assumption A1 (§11); G4_ACCEPTANCE T9/G4-F criteria.
* CR-5b additionally amends one frozen interface (§7) — called out
  separately.
* Approval needed from: protocol owner before any implementation,
  and before the 24 h symbol-day acceptance is scheduled.

## 1. Problem

Assumption A1 states: *a depth snapshot response with
lastUpdateId = L reports V(L) exactly* — the complete book at L.
Live evidence shows the venue reports only the **top-N domain** per
side (N = the requested `limit`; the pipeline requests 1000), while
the WebSocket diff stream reports changes across the full book. The
diff-derived derivation therefore determines levels deeper than the
snapshot's observable window, and the v1.1 exact-equality gate fails
on live data **at the domain margin only**, with zero value
disagreements inside the reported domain.

The comparison must therefore become domain-bounded — but the bound
must be defined by **what each derivation can determine**, not by
which levels happen to be occupied. §3 does this.

## 2. Live evidence (all artifacts under aegis/evidence/; counts
re-verified directly from anchor_report.json)

**BTCUSDT, 2026-11-30T09:03:51Z** (run g4-live-run-20261130T090351Z):
derivation A (diff chain + bridge) 1089 bids / 1019 asks vs
derivation B (anchor snapshot S_a) exactly 1000/1000. 108
discrepancies, ALL `missing_in_B`, every one deeper than the anchor's
per-side window boundary. **Zero qty mismatches, zero extra_in_B**
— on every level the venue reported, both derivations agreed
exactly.

**ETHUSDT, 2026-11-30T10:04:23Z** (run g4-live-run-20261130T100423Z):
A 1046/1029 vs B 1000/1000; 113 discrepancies, **zero qty
mismatches**: 94 `missing_in_B` (bids 1150.10–1627.85, asks
1678.86–2357.14 — deeper than the top-1000 window) and 19
`extra_in_B` (bids 1630.80–1631.33 — inside the anchor's top-1000
window but never reported by any diff, so derivation A cannot know
them: the capture-start window and the anchor window drifted apart
as price moved).

**Boundary behavior:** the two 1000-level windows are sampled at
different times, so their boundaries move with the market;
`extra_in_B` is the observable signature of that drift, bounded
between the two window boundaries.

## 3. Formal definitions (REVISED — knowledge-state formalism)

Per derivation X ∈ {A, B}, side s ∈ {bid, ask}, and tick price p,
define a three-valued knowledge state:

* **determined** (written Q_X(p) ∈ Lots, including 0) — X holds an
  exact integer quantity for p at the comparison boundary u_b;
* **unknown** (⊥) — X holds no information about p.

### 3.1 Knowledge construction

* **Q_A** is determined for p iff (a) p lies in the **root-window
  interval** I(S_root) of the snapshot rooting derivation A's chain
  (§3.2), or (b) some applied chain event touched p. Value: the root
  snapshot's listing, 0 if unlisted-but-inside the window, else the
  last absolute diff value (0 = erased). Else ⊥.
* **Q_B** is determined for p iff p ∈ I(S_a) or some bridge event
  (ids > L2) touched p. Same value rule from S_a.

### 3.2 Observable windows — the top-N totality lemma

**Lemma W (window totality).** A depth response listing the N best
levels of a side determines the quantity of **every** tick price in
the closed interval I between the best and the Nth listed price:
listed → its quantity; **unlisted-but-inside I → 0**. Outside I:
unknown. *Proof.* Top-N-by-count: any tick price inside I with
quantity > 0 would rank among the top N of that side and therefore
be listed. ∎

Consequence: inside the window, *absence from the listing means
zero, not unknown*. This is exactly the fact the occupied-set
formulation of the first draft lost — and the reason it could
conceal missing levels.

### 3.3 Determined domains

D_A := I(S_root) ∪ T_A (T_A = prices touched by A's chain events
through u_b); D_B := I(S_a) ∪ T_B (T_B = prices touched by bridge
events). By G4_ANCHOR_PROTOCOL §5 (Theorems A/B + the cover-bridging
lemma, part (ii)), Q_A = V(u_b) on D_A and Q_B = V(u_b) on D_B.

### 3.4 Certain comparison domain

**D := D_A ∩ D_B.** On D both knowledge maps are total; the
comparison requires **exact integer equality on every price of D**
— a presence disagreement (qty > 0 vs determined 0) is a value
mismatch and FAILs, exactly like a quantity disagreement.

### 3.5 Anomaly sets (reported, never failed, never silent)

* `deeper_than_anchor` := D_A \ D_B — A determined, B beyond the
  venue window (venue truncation).
* `drift_band` := (I(S_a) \ D_A) ∪ (I(S_root) \ D_B) — window
  movement between the two snapshot fetches.

**Classification assertion (machine-checked):** every anomaly price
is verified ∉ D; a violation is a validator defect, not a verdict.

### 3.6 No-concealment theorem

**Theorem NC.** For every price at which both derivations hold a
determined value, the price lies in D and its equality check is
enforced. In particular, any missing level (qty > 0 in one
derivation, determined 0 in the other) inside both observable
windows FAILs. *Proof.* D is the intersection of the **determined**
domains, and determined includes window-interior zero (Lemma W);
both-windows-covered ∧ both-determined ⇒ p ∈ D. ∎ This is
precisely the property the occupied-set formulation lacked.

## 4. Boundary movement

Windows are top-N **by count**, so each window's boundary is the Nth
listed price and moves with the market. **A fixed anchor-price
interval is not valid in general** — it holds only under the
assumption that fewer than N non-zero levels exist between the
fixed bound and the best price at both sampling times. The proposal
relies on no such assumption: each snapshot contributes its own
observed interval, and D is recomputed per run.

Cases: best bid/ask moves — windows re-anchor, drift band records
the moved region. Levels enter/leave the top-N — same mechanism. A
level outside the original snapshot becomes relevant — only a diff
can make it determined (for the derivation whose stream touched
it); untouched it stays ⊥. A later snapshot has a different
boundary — that IS the drift band. The dangerous sub-case: p ∈
I(S_root) ∩ I(S_a), S_root lists p (qty > 0), S_a does not (⇒ claims
0), and no chain event touched p. If L_root < L2, the zeroing of p
happened in (L_root, L2] — ids the chain delivered — so a touch
**must** exist; its absence means a lost update, and p ∈ D ⇒ FAIL
(negative control NC-10: a mismatch that can never be classified as
a domain anomaly).

## 5. Proposed algorithm (CR-5a) — validator-side, protocol v1.2

Replaces only the compare step of the v1.1 validator procedure
(§7 step 6 / §8 pseudocode); ledger, chain, bridge and boundary
assertions are unchanged.

```
# after derivations A and B are constructed at u_b (v1.1 §7 steps 1-5)
for side in (bids, asks):
    I_A = [best, Nth] interval of A's root snapshot
    I_B = [best, Nth] interval of S_a
    T_A = prices touched by A's chain events through u_b
    T_B = prices touched by bridge events (ids > L2)
    D_A = I_A ∪ T_A ;  D_B = I_B ∪ T_B
    QA  = knowledge map of A on D_A   # unlisted-inside-window -> 0
    QB  = knowledge map of B on D_B   # unlisted-inside-window -> 0
    for p in D = D_A ∩ D_B:                 # certain domain: exact
        if QA(p) != QB(p): FAIL LEVEL_MISMATCH(in-domain, side, p, QA, QB)
    for p in D_A \ D_B:        report anomaly deeper_than_anchor(side, p, QA(p))
    for p in (I_B \ D_A) ∪ (I_A \ D_B):
                                report anomaly drift_band(side, p)
    assert every reported anomaly price ∉ D          # classification
verdict = FAIL            if any in-domain mismatch
        = PASS/ANOMALY(venue-domain) if the anomaly inventory is non-empty
        = PASS            otherwise
report: u_head, L2, u_b, per-side windows (bounds, N), |D|,
        anomaly counts + price bounds per class, checksums
```

All comparisons are exact integers. No percentages, no tolerances,
no silent skips — anywhere.

## 6. Proof obligations (each gets an executable test before the
implementation is accepted)

* **P1 Soundness of D:** ∀p ∈ D: Q_A(p) = Q_B(p) = V(u_b)(p)
  (theorems A/B + lemma (ii)). A correct implementation never FAILs
  on D.
* **P2 Epistemic completeness:** ∀p ∉ D, at least one derivation is
  ⊥ — no comparison is definable without new information.
* **P3 Classification soundness:** every anomaly price ∉ D
  (machine assertion; violation = validator defect).
* **P4 No-concealment:** Theorem NC — verified by NC-1/2/3/10.
* **P5 Determinism:** the verdict is a pure function of the
  artifacts; replaying identical artifacts yields an identical
  report (same discipline as the ledger).

## 7. CR-5b — anchor snapshot at limit=5000 (separable)

Live verification (2026-11-30, data-api.binance.vision/api/v3/depth,
ETHUSDT — the same host the driver uses; consecutive calls, weight
observed via the used-weight response header):

| fact | limit=1000 | limit=5000 |
| --- | --- | --- |
| levels returned | 1000/1000 | 5000/5000 |
| response body | ~62 KB | ~310 KB |
| observed weight per call | 50 | 250 |
| window price span (same minute, per side) | 1.59–1.60% | 7.49% |

* **Rate-limit implications:** one anchor fetch per finalize → 250
  weight once per run (vs 50) — negligible against the per-IP
  budget; burst behavior already covered by risk R6 and the retry
  ladder.
* **Driver/shell support:** `RestSnapshotShell::Options.anchor_limit
  = 5000` already exists (T3) but is **unwired** through the frozen
  `SnapshotSource` (the interface has no limit concept). Wiring
  requires either a finalize-specific seam on the connector/driver
  surface or raising the routine fetch limit for the run — either
  way an explicit frozen-interface amendment, presented for separate
  approval here. Not implemented.
* **Material improvement (precise statement):** with a 5000 anchor,
every **diff-touched** price inside the 5000-window moves from the
  `deeper_than_anchor` anomaly class into the certain domain D and
  is verified exactly. Untouched prices between the root window and
  the anchor window remain `drift_band` anomalies (A cannot know
  them), and the certain domain for untouched prices remains capped
  by the **root** snapshot's window.
* **Solves or reduces? Reduces only.** The ETH diff chain touched
  levels at bids 1150.10 and asks up to 2357.14 — far beyond even
  today's 5000-window (~1539.5–1784.7) — and over a long capture
  the diff-derived book grows beyond ANY fixed N. CR-5a remains the
  load-bearing change.

## 8. Negative controls (executable; extend the validator EC matrix;
expected results are binding)

1. **NC-1 in-domain qty tamper:** alter one lot at a price both
   windows cover, both determined → FAIL `LEVEL_MISMATCH(in-domain)`.
2. **NC-2 missing level in-domain:** S_a lists p (qty > 0); A holds a
   determined 0 (e.g. via a diff); p inside both windows → FAIL.
3. **NC-3 unexpected level in-domain:** A has qty > 0 at p ∈ I(S_a);
   S_a unlisted (⇒ 0) → FAIL.
4. **NC-4 addition outside domain:** deep A price beyond the anchor
   window → anomaly `deeper_than_anchor`, verdict
   PASS/ANOMALY(venue-domain); in-domain sections still exact.
5. **NC-5 deletion outside domain:** anchor-window price in the
   drift band, untouched by any diff → anomaly `drift_band`,
   PASS/ANOMALY.
6. **NC-6 boundary movement:** shifted windows with consistent
   overlap → all in-domain exact, anomalies bounded between the two
   window boundaries, classification assertion holds.
7. **NC-7 exposure by movement:** a diff touches a drift-band price
   → it becomes determined → enters D → tamper it → FAIL (exposure
   upgrades an anomaly into an enforced equality).
8. **NC-8 snapshot corruption:** S_a quantities disagree with the
   derivation on an in-domain price → FAIL (corruption cannot hide
   as an anomaly).
9. **NC-9 genuine sequence gap:** unrecoverable bridge gap → FAIL
   `unrecoverable_gap_in_anchor_bridge` (v1.1 EC-8, unchanged).
10. **NC-10 never-anomaly:** a mixed run — a genuine in-domain
    mismatch adjacent to legitimate anomalies → the mismatch FAILs
    and the anomalies stay classified; no misclassification can hide
    a real defect.

## 9. Compatibility with SPEC_v1.2 and frozen contracts

**CR-5a** amends only: G4_ANCHOR_PROTOCOL v1.1 §5/§7/§8 (the
compare step and verdict taxonomy) and G4_ACCEPTANCE (T9/G4-F
wording). It does **not** touch: M1 order-book semantics, M2
matching semantics, the four-term lifecycle identity, STP policies,
M3 sequence synchronization, snapshot atomicity, the canonical
S/D/B/A/V/F log format, deterministic replay, independent-ledger
semantics, or any existing negative control (ledger tamper, ±1-lot
level tamper). `anchor_report.json` — a non-canonical evidence
artifact — gains the domain/anomaly sections.

**CR-5b** is the one proposal that amends a frozen interface
(`SnapshotSource`/finalize path, §7) — deliberately scoped and
presented separately.

## 10. Changes to the anchor validator (on approval only)

`python/anchor_validator.py`: implement §3–§5 (knowledge maps,
window intervals, determined domains, certain-domain compare,
anomaly inventory, classification assertion); extend the report
schema; extend `tests/anchor_validator_tests.py` with NC-1…NC-10;
re-run committed fixtures. The recorded v1.1 reports of the two live
runs stay untouched; a re-derivation under the new rule would be a
new report generation (expected: PASS/ANOMALY(venue-domain) for
both, from the same artifacts).

## 11. Changes to acceptance criteria

G4_ACCEPTANCE G4-F: replace "level-for-level identical" with "exact
equality on the certain comparison domain D + complete anomaly
inventory (counts, per-side price bounds) + classification
assertion". T9 symbol-day: the same, with per-run anomaly rates
reported.

## 12. Alternatives considered

* **Fetch-5000 only (no CR-5a):** fails at long duration (§7);
  rejected as a sole fix.
* **Fixed anchor-price intervals:** invalid under market movement
  (§4); rejected.
* **Tolerance-based comparison:** violates SPEC_v1.2 exactness;
  rejected.
* **Occupied-set intersection (first draft):** conceals missing
  levels — the failure this revision exists to fix; superseded.
* **Deepening the ROOT snapshot as well (start + anchor at 5000):**
  would also extend the certain domain for untouched prices; noted
  as a possible follow-up CR, NOT proposed here (doubles per-run
  start weight and needs its own analysis).

## 13. Risks and limitations

* D is capped by the shallower observable window for untouched
  prices; deep drift-band anomalies remain structural at any limit.
* The anomaly inventory must not become a dumping ground: the
  classification assertion, per-class bounds and NC-10 bound its
  scope.
* Validator complexity grows (knowledge maps); mitigated by the NC
  matrix and the P5 determinism test.
* Recorded v1.1 FAIL verdicts remain FAIL; no retroactive
  reinterpretation of evidence.

## 14. Decision requested

Approve / deny / modify, separately:

1. **CR-5a** as revised in this document (knowledge-state domain
   formalism, replacing the superseded v1 draft).
2. **CR-5b** anchor fetch at limit=5000, including the choice of
   frozen-interface amendment.

On approval, implementation follows the project's frozen sequence:
spec edit → design review → implementation → NC/EC matrix →
sanitizers → live re-run on both symbols → acceptance matrix update.

---

*Probe and evidence commands (reproducible):*

```
# venue limit probes (same host the driver uses)
for L in 1 5 10 20 50 100 500 1000 1500 2000 5000; do
  curl -s "https://data-api.binance.vision/api/v3/depth?symbol=ETHUSDT&limit=$L" | jq '.bids|length'
done
# weight/size probes: consecutive calls with -D - to observe the
# used-weight header (observed increments: 50 per limit=1000 call,
# 250 per limit=5000 call)
curl -sD - "https://data-api.binance.vision/api/v3/depth?symbol=ETHUSDT&limit=1000" -o /dev/null
curl -sD - "https://data-api.binance.vision/api/v3/depth?symbol=ETHUSDT&limit=5000" -o /dev/null
# live anchor evidence: aegis/evidence/g4-live-run-20261130T090351Z/.../anchor_report.json
#                          g4-live-run-20261130T100423Z/.../anchor_report.json
```