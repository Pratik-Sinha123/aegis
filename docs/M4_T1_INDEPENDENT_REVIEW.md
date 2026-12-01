# M4 — T1 Independent Mathematical Design Review (v1.0)

**Reviewer:** independent review pass over the M4 design set, Dec 1
2026. Baseline verified directly from the repository (commit
`cbba673`, clean tree); no reliance on prior summaries. Every
numerical claim below was recomputed independently (exact rational
arithmetic or seeded Monte-Carlo; scripts noted per section).

**Verdict (detailed at §10): APPROVED WITH DOCUMENTED LIMITATIONS**
— after the corrections recorded in §8, applied in the same commit
as this review. No BLOCKER findings. 9 MAJOR findings, all
mathematical-documentation defects in the NEW model layers — none
touch the frozen M1/M2/M3/G4 contracts or the frozen fill-model
definitions.

## 1. Review scope

Adversarial audit of the ten M4 documents: do the mathematical
models hold up under independent re-derivation; are the frozen
semantics preserved; is the implementation plan actually gated on
correctness; is the design ready for T2+.

## 2. Documents inspected

All ten M4 docs (commit `cbba673` line counts verified: FOUNDATION
589, EVENT_MODEL 202, ACCOUNTING 209, METRICS 199, STATS 178,
DATA_REQ 113, DESIGN 166, IMPL_PLAN 169, ACCEPTANCE 103, RISK 39)
plus the governing frozen texts read in full: SPEC_v1.2.md, the
M3_DESIGN.md corrections table (where FillModel A/B/C are frozen),
G4_LIVE_PLAN.md §2.6, G4_ANCHOR_PROTOCOL.md, CR-5 rev 2, README,
PROJECT_STATUS §13–§14; and interface scans of all 13 headers plus
the Python tool entry points. Working tree confirmed clean against
`cbba673` before review.

## 3. Mathematical derivation checks

### 3.1 Fill models and queue semantics (Phase-1 audit)

* **Frozen definitions located and honored.** SPEC_v1.2 correction
#3: "3-mode FillModel (Optimistic touch / Conservative
trade-through, default / Pessimistic N-events)". M3_DESIGN
correction #4: "A Optimistic (fill at touch), B Conservative
(trade-through 1 level), C Pessimistic (N trade-throughs)".
G4_LIVE_PLAN §2.6: "N trade-through events required". The M4
foundation doc's A/B/C trigger statements match.
* **FINDING F9 (MAJOR) — FillModel C interpretation ambiguity.**
The frozen texts consistently read "N trade-through EVENTS"
(SPEC: "N-events"), while this review's own commissioning text
restated C as "N-level trade-through" — a different reading
(N distinct price levels swept vs N repeat sweeps). The events
reading is what the frozen documents say, so it is retained, but
the divergence between authoritative-sounding restatements is
exactly how semantics drift. Correction: interpretation decision
recorded in FOUNDATION §5 and IMPL_PLAN T5 now carries an explicit
owner-confirmation gate before FillModel C is coded. Recurrence
test: U-FM-C asserts C(N=2) fixtures under BOTH readings differ
and that the implemented one matches the frozen text — a fixture
that fails loudly if anyone re-reads C silently.
* **FINDING F8 (MAJOR) — factorization not formalized.** The
mission's dimension separation (trigger evidence / queue-ahead
estimation / depletion attribution / partial-fill allocation /
TIF) was only implicit in the v1.0 docs. Correction: FOUNDATION
§3.7 now states the factorization explicitly: fill determination
= (trigger evidence) × (queue-allocation assumption); A = (at-p,
front, per-trade min(n,V)), B = (through-p, full-sweep, atomic),
C = (N-through, full-sweep, atomic), P = (at-p, probabilistic
allocation, per-lot). Trigger and allocation are separable
experimental factors; the frozen models pin specific pairs and
the mandatory A/B/C table is unchanged — the factorization lets
sensitivity analysis vary P's allocation WITHOUT touching the
frozen definitions. Test: the report schema validates that A/B/C
cells are never produced by a P-configured run (R2 detection).
* **No conflation with TIF found**: TIF/STP semantics cited from
SPEC §5 and M2 rules throughout; A/B/C trigger statements never
reference GTC/IOC/FOK. Verified in FOUNDATION §5, ACCOUNTING §1.

### 3.2 Probabilistic queue model (Phase-2 audit)

* **FINDING F1 (MAJOR) — single-channel conflation.** FOUNDATION
§3.6 v1.0 applied exchangeable (uniform-position) removal to ALL
depletion `d`. Wrong: under venue price-time priority, executions
consume the FRONT of the queue deterministically; only
cancellations remove from unobservable positions. Applying
proportional removal to an execution understates how fast our
order approaches the front. Example (recomputed): Q_p=100,
Q_ahead=40, event with E=6 executed lots (aggTrade) and C=4
cancelled lots: correct two-channel result E[Q_ahead⁺] = 34·(1−
4/94) ≈ 32.55, SD ≈ 0.95; the v1.0 single-channel equation gives
36.0 — a 3.45-lot error in the expected queue position, i.e. the
model's central object. Correction: §3.6 rewritten as the
two-channel update (execution channel deterministic front-removal,
cancellation channel exchangeable among the remaining displayed
lots), applied per event, with arrivals never changing Q_ahead.
Boundary cases now stated and verified: zero queue ahead (any
execution fills us; P degenerates to the touch case), all
quantity ahead (cancels remove ahead w.p. 1), no cancellation
(P becomes deterministic E-subtraction), all-execution
(deterministic), all-cancellation (pure hypergeometric), arrivals
mid-interval (population update only), partial own execution
(own lots fill lot-by-lot once Q_ahead = 0).
* **FINDING F10 (MINOR) — arithmetic error.** The v1.0 worked
example claimed SD ≈ 2.8 lots for the hypergeometric case
(Q_p=100, Q_ahead=40, d=10); exact computation: Var = 10·0.4·0.6·
(90/99) = 2.1818, SD = 1.48. The FORMULA written in v1.0 was
correct; the number was wrong. Corrected, and the example redone
in two-channel form.
* **θ identifiability — verified honestly handled, one wording
fix (F12, folded into the §3.6 rewrite, MINOR).** Under
exchangeability, the per-cancelled-lot ahead-removal probability is
DERIVED (Q_ahead′/Q_p′), not a free parameter; the v1.0 wording
("report P at allocation probabilities evenly in [0,1]") blurred
scenario and model. §3.6 now defines a TILT scenario grid
b ∈ {−1,−0.5, 0, +0.5, +1} over cancellation-location bias, with
b labeled SCENARIO in every table and the explicit sentence: no
data obtainable identifies cancellation location. Verified: no
calibration claim of θ exists anywhere in the doc set.

### 3.3 Fill probability (Phase-4 audit)

* **Unit-lot case re-derived and verified.** With lot-level Poisson
rate λ and m = Q_ahead + 1 lots-to-front: survival S(τ) =
P(N(τ) ≤ m−1); P(fill) = 1 − Σ_{k<m} e^{−λτ}(λτ)ᵏ/k! ✓;
partial-fill probabilities P(k) = P(N = m+k−1) (k < n) ✓;
E[T_first fill] = m/λ, E[T_full] = (Q_ahead+n)/λ ✓; hazard h(τ)
= λ·P(N(τ)=m−1)/S(τ), verified increasing from 0 with asymptote
h → λ (Erlang IFR property): recomputed values for m=10, λ=2:
h(2s)=0.027, h(5s)=0.546, h(10s)=1.164, h(20s)=1.563,
h(50s)=1.822 → 2. The v1.0 claim of increase was correct; the
asymptote was unstated (F11, corrected). Worked example numbers
verified: τ=2 s → 0.813% ✓; τ=10 s → 99.50%.
* **FINDING F2 (MAJOR) — compound-Poisson extension missing.**
v1.0 declared the unit-lot simplification but never derived the
random-size case, and applied the Poisson-count formula as the
baseline. Independent check (seeded MC, 50–60k reps): same λ and
horizon, sizes {1,2} equiprobable → P(fill by 10 s) ≈ 0.9996 vs
unit-lot 0.9950; deterministic v=2 → 0.99998. At EQUAL executed-
lot rate (20 lots/s): v=1 → 0.542, v=2 → 0.560, v=4 → 0.456 — the
dependence on trade size is MATERIALLY non-monotone, so the
unit-lot model is neither an upper nor a lower bound for the
compound model. Correction: FOUNDATION §4.2 now derives the
compound formulation: Y(τ) = Σ_{i≤N(τ)} V_i, P(T_fill ≤ τ) =
P(Y(τ) ≥ m), E[Y] = λτE[V], Var[Y] = λτE[V²], the deterministic-v
reduction to the count formula via ⌈m/v⌉, and the general case by
Panjer recursion (Panjer-class sizes) or seeded MC — with the
explicit statement that M0-null and compound-M0 are different
models and neither bounds the other. Test: U-FP-COMP asserts
closed form vs MC for deterministic and two-point size
 distributions within pre-registered CI.
* **FINDING F11 (MINOR) — percent error.** v1.0 said "P(N(10) <
10) ≈ 0.005%"; correct value is 0.50% (0.004995). Off by 100×
(percent confusion). Corrected.

### 3.4 Optimal execution (Phase-5 audit)

* **FINDING F7 (MAJOR) — garbled E[C] line + missing units.** The
v1.0 cost line read "E[C] = ½ γ X² + η̃/τ Σ v_k² (+ ½ σ τ Σ x_k
... variance below)" — an unfinished parenthetical on the central
formula of the module. Verified standard results: Var[C] = σ²τ
Σx_k² ✓; trajectory x_k* = X·sinh(κ(T−t_k))/sinh(κT) ✓; κ
relation cosh(κτ) = 1 + λσ²τ²/(2η̃) ✓ (algebraically equivalent
to the v1.0 form). Correction: §6.1 rewritten with clean E[C] =
½γX² + η̃/τ Σ v_k², a units/dimensions table (γ, η̃ in ticks·per
lot-rate; σ in ticks/√time; κ 1/time; C in tick·lot units), the
integer-domain conversion note (analytic lab in FP; simulator
executes integer schedules; cross-check tolerance covers
rounding), and a defined discretization-error measurement: AC
schedule executed in-simulator vs closed form across slice counts
N ∈ {10, 50, 100}, error attributed to time-slicing vs event-
versus-slice mapping, tolerance pre-registered. Verified: no
Binance-calibration claim for impact parameters exists anywhere
(no correction needed there) — AC params are synthetic/declared,
consistent with FOUNDATION §6.1's laboratory framing.
* Baselines-before-optimizer ordering (TWAP/VWAP/zero-alpha/AC
before any policy search) is present and preserved. ✓

### 3.5 aggTrade identifiability (Phase-3 audit)

* **FINDING F6 (MAJOR) — cross-stream alignment over-claim.**
DATA_REQ §3 said "trade-id join resolves most" of the A/E/C split.
Trade aggregate ids (a/A fields) and depth update ids (U/u) are
DISJOINT sequence spaces — no shared identifier exists between
the streams; ordering across streams is observable only via venue
ms timestamps, with same-millisecond trade/diff ordering
structurally unresolvable. Correction: DATA_REQ §5 and FOUNDATION
§2.4 now specify timestamp-based alignment with an explicit
same-ms alignment-uncertainty class; exact E/C attribution is
claimed only for batches whose trades and net changes are
unambiguous under the window; all other events fall in the
uncertainty class and are reported. The §2.4 bound lines were also
garbled in v1.0 ("C_p ≥ max(0, −(δQ_p) − ...)") — corrected to
the verified form: with E_p = V_p, A_p − C_p = δQ_p + V_p, hence
A_p ≥ max(0, δQ_p + V_p) and C_p ≥ max(0, −(δQ_p + V_p)).
* **Duplicate handling (MINOR, corrected):** WS redeliveries on
reconnect dedupe by aggregate trade id, idempotent replay; gap =
id discontinuity → REST `/api/v3/aggTrades` backfill (M3 gap
policy transposed). Out-of-order trades: ids strictly increase,
violations counted and resequenced; reconnection ⇒ resume from
last id + backfill.
* **Frozen-format impact: none.** New `T`-namespace log beside the
canonical files; no S/D/B/A/V/F line changes; no depth-connector
change; no CR required — verified against the frozen-interface
audit.
* **E_p = V_p caveat:** valid for executions against displayed
quantity; iceberg replenishment appears as arrivals (A8 stands).
Multi-level sweeps produce per-level aggregate trade events —
verified against venue doc semantics at fixture time (T2),
OBSERVATION O1.

## 4. Semantic contradictions

* **FINDING F3 (MAJOR) — effective-spread normalization
inconsistent.** METRICS §2's formula ES = dir·(2P_f − mid2) gives
FULL-spread units (taker at touch = +s), while §3's own worked
example uses conventional half-spread values ("ES at mid 99.8 =
+0.2"), §2's prose contained an unfinished interpretation
("paid inside… no —"), and the claimed identity "ES − RS =
markout" is false (ES − RS equals the SIGNED MID DRIFT, not the
markout). Corrected identity set, derived and verified
numerically (a=100, b=98, buy at 100, mid 99):

    ES = dir · (2·P_f − mid2(t_pre)) / 2     [ticks; = textbook ES]
    RS(τ) = dir · (2·P_f − mid2(t_pre+τ)) / 2
    Markout(τ) = −RS(τ)                       (exact identity)
    ES − RS(τ) = dir·(mid(t_pre+τ) − mid(t_pre))  (signed drift)

  Taker at touch: ES = +s/2; maker at far touch: ES = −s/2;
worked example: buy at 100, pre-mid 99 → ES = +1; mid still 99 at
τ → RS = +1 → Markout = −1 (paid a tick, not recovered); mid 100.4
at τ → RS = −0.4 → Markout = +0.4 ✓.
* **FINDING F4 (MAJOR) — IS residual sign flipped.** METRICS §4's
formula second term read dir·(P_bench − P_close)·q_unfilled,
which for a buy in a rising market yields a NEGATIVE (favorable)
cost for missed acquisition — opposite of the intent — while the
section's own worked example used the correct sign (+4 with
P_close = 101 > bench 100; formula-literal total −2.8 vs example
+5.2). Corrected: term = dir·(P_close − P_bench)·q_unfilled,
with the convention stated explicitly (revised-paper-portfolio:
the unfilled residual is assumed still required and completed at
P_close; the cash-residual alternative reported as a secondary
line, since IS convention choice changes the number).
* **FINDING F5 (MAJOR) — lifecycle gaps.** ACCOUNTING §1's
transition table has no PendingAck → Expired path: an IOC that
finds no liquidity or a FOK that fails its all-or-nothing check
expires AT ARRIVAL (during ack processing), not from Live —
v1.0's Live → Expired row cannot fire for them because they never
rest. Missing rows added: PendingAck → Expired (zero-fill
IOC/FOK) and PendingAck → PartiallyFilled → Expired (IOC partial
then residual expires); the Live → Expired row relabeled for
genuinely time-bound TIFs only. Also added: the cancel-before-ack
rule (cancel requests for orders in Created/Submitted/PendingAck
are rejected at the gateway — a typed rejection, not a lifecycle
transition). The exhaustive-enumeration test U1 now includes every
row AND every missing-row check — this finding is exactly what
that test exists to catch, and it would have.
* No contradictions found between M4 docs and the frozen texts on
TIF/STP semantics, fee arithmetic, four-term identity, adverse-
selection definition (SPEC §2.7 mid-drift-T-ms — preserved
verbatim), or zero-impact disclosure. Verified.

## 5. Data-identifiability findings

Summary of §3.3 + the parameter table re-audit: identifiable-today
unchanged (book dynamics, imbalance, spread, vol, L_feed);
blocked-on-aggTrade unchanged (fill labels, intensities, B/C
validation, Hawkes fine structure); never-identifiable unchanged
(FIFO position, iceberg size). CORRECTED (F6): E/C split is now
bound-identified + same-ms-uncertainty-class, NOT
"mostly-resolved-by-join". Additional OBSERVATION: without
aggTrade, ALL passive fill triggers (A/B/C) are inert — no trade
prints exist — so BOOK-ONLY runs support taker-only execution
research; the DATA_REQ table already implies this, now stated
explicitly in IMPL_PLAN T5.

## 6. Worked-example verification (all recomputed)

| Example | Source | Result |
| --- | --- | --- |
| Queue hypergeom E/SD | FOUND §3.6 | E = 36 ✓; SD 1.48 (v1.0 said 2.8 ✗ — F10) |
| Two-channel queue | recomputed | 32.55, SD 0.95 (v1.0 conflated → 36 ✗ — F1) |
| Fill prob τ=2 s / 10 s | FOUND §4.2 | 0.813% ✓ / 99.50% (v1.0 wrote 0.005% for the miss ✗ — F11) |
| Compound vs unit (seeded MC) | recomputed | 0.9996 vs 0.9950; equal-lot-rate non-monotone (F2) |
| Hazard table | recomputed | IFR ✓, asymptote λ (unstated in v1.0 — F11) |
| A/B/C three-outcome sequence | FOUND §5 | consistent under frozen semantics ✓ |
| E1–E6 accounting | ACCT §7 | identities ✓; fee floor(9999·4·10/10⁴) = 39 ✓ |
| IS example | MET §4 | +5.2 ✓ but formula sign flipped ✗ (F4) |
| ES/RS/markout | MET §2–3 | values ✓ under conventional normalization; formula/identity ✗ (F3) |
| Round-trip latency flip | EVENT §7 | consistent with INV-1 ✓ |
| Metrics §7 sign fixture | MET §7 | corrected values hand-verified: maker buy at bid 100.10 (ask 100.20, s=10 ticks): ES = −5 ticks; taker at ask: +5 ticks; Markout(1 s) with mid→100.15 on the maker fill: +0.05 tick ✓ |

## 7. Event-time audit: adversarial timelines (Phase-6)

Six constructed; all resolve correctly under EVENT_MODEL v1.0 — no
defect found in that document:

1. **Fill-before-cancel** (EVENT §7): cancel arrives 10 ms after a
through-print; B fires the fill; the late cancel is recorded
Rejected; identity intact. ✓
2. **Cancel-before-trade** (L_outbound=0 variant): cancelled at
100_010_000 ns; no fill. One latency parameter flips the outcome —
tie/latency sensitivity is reported, not hidden. ✓
3. **Older update after newer**: impossible to APPLY out of order —
frozen `U/u` sequencing rejects; gap ⇒ fail-closed resync (M3
contract). The strategy never sees a non-monotone applied book.
✓
4. **Shared sim_ns**: (sim_ns, class_rank, seq) total order — trade
rank 1 delivered before the decision rank 2; own arrival rank 3
behind market data. ✓
5. **Future-information attempt**: interface exposes no future
accessor (compile-time); P4 asserts decision-stream invariance
under pending-queue shuffles; NC-L injects a +1-event window shift
and must trip. Mathematical statement: any decision function
measurable w.r.t. F_recv(t) is invariant under permutations of
events not in F_recv(t) — the test verifies measurability
operationally. ✓
6. **Ack-gap cancel + same-ns opposite own orders**: a cancel sent
while PendingAck (fill already occurred at venue, notification in
flight) is resolved at the venue: Filled wins, cancel Rejected,
reconciliation R6 covers the out-of-order notifications; two own
orders at identical sim_ns on opposite sides cannot cross — STP
guard applies with the frozen policies at arrival rank. ✓

## 8. Critical findings (all severities; corrections applied)

| ID | Sev | Doc § | Finding | Correction (applied) | Recurrence test |
| --- | --- | --- | --- | --- | --- |
| F1 | MAJOR | FOUND §3.6 | exchangeable removal applied to executions (FIFO front-removals) | two-channel update + boundary cases | U-QUEUE-2CH: E/C split fixtures incl. pure-E, pure-C, mixed |
| F2 | MAJOR | FOUND §4.2 | compound-Poisson fill prob not derived; unit-lot applied as baseline | full derivation + non-bound statement + Panjer/MC | U-FP-COMP closed-form-vs-MC |
| F3 | MAJOR | MET §2–3 | ES normalization inconsistent; false ES−RS=Markout identity | conventional ES + verified identity set | U-M1 + P-M (identity property) |
| F4 | MAJOR | MET §4 | IS residual sign flipped vs own example | corrected term + convention note | U-M3 fixture matrix incl. rising/falling close |
| F5 | MAJOR | ACCT §1 | lifecycle missing IOC/FOK arrival-expiry paths; cancel-before-ack unstated | rows added + gateway rule | U1 exhaustive legal/illegal enumeration |
| F6 | MAJOR | DATA §5, FOUND §2.4 | cross-stream join over-claim; garbled bounds; no dedup rule | timestamp alignment + same-ms class + corrected bounds + id-dedupe | T2 anchor-style cross-check reports the uncertainty class by construction |
| F7 | MAJOR | FOUND §6.1 | garbled E[C]; no units table; no discretization-error spec | clean formulas + units table + N-sweep error protocol | T11 analytic-vs-simulated gate with pre-registered tolerance |
| F8 | MAJOR | FOUND §3.7 | trigger/allocation factorization implicit | explicit factor table; sensitivity may vary P's allocation only | report schema validation (A/B/C cells ≠ P runs) |
| F9 | MAJOR | FOUND §5, PLAN T5 | FillModel C "events vs levels" ambiguity across restatements | events reading retained (frozen text) + owner-confirmation gate at T5 | U-FM-C dual-reading fixture |
| F10 | MINOR | FOUND §3.6 | hypergeometric SD 2.8 → 1.48 | corrected + example redone | fixture now hand-verified in review §6 |
| F11 | MINOR | FOUND §4.2 | 0.005% → 0.5%; hazard asymptote unstated | corrected; h→λ stated | numeric fixture asserts 0.5% |
| F12 | MINOR | FOUND §3.6 | θ wording blurred scenario vs model | tilt grid b, SCENARIO label | report linter rejects 'calibrated θ' phrasing |
| F13 | MINOR | MET §7–8 | sign fixture needed corrected values; unit labels | corrected numbers in U-M1 | U-M1 |
| F14 | MINOR | STATS §4,7–8 | no small-n HAC guard; no min-bin reliability rule; no concrete purge example | guards + worked purge/embargo example added | stats unit fixtures |
| F15 | MINOR | ACC §5 | performance gate lacks workload/hardware methodology | reference workload + host + build config defined | acceptance run manifest records it |
| F16 | MINOR | PLAN §1 | T8∥T7 ambiguity; T5 C-reading gate | T8-after-T7 for outputs; T5 gate | plan review checklist |

## 9. Non-critical findings (OBSERVATIONS — no correction required)

* O1: multi-level taker sweeps produce per-price-level aggTrade
  events — verify at T2 fixtures (venue-doc semantics).
* O2: E_p = V_p valid for displayed executions; iceberg
  replenishment = arrivals (A8) — already disclosed; retained.
* O3: MET §7's deliberately preserved sign-slip audit trail
  retained as U-M1's motivation, now with corrected verified
  numbers.
* O4: markout-as-adverse-selection exact only under zero-impact A1
  — already disclosed in every report template; retained.
* O5: Hawkes sub-100 ms unidentifiability — already stated; the
  decision rule prevents silent misuse; retained.
* O6: EVENT_MODEL passed all six adversarial timelines without
  modification — recorded as verified-clean.
* O7: PSI 0.25 is an industry heuristic, not derived — labeled as
  such in STATS (flag, not threshold of truth).

## 10. Final implementation-readiness decision

**APPROVED WITH DOCUMENTED LIMITATIONS.** Rationale: zero
BLOCKERs; all 9 MAJOR defects were in the new-model math
documentation (queue-P, fill-probability compound form, metric
normalizations, lifecycle table, cross-stream claims, AC cleanup,
factorization, C-interpretation record) — each corrected in this
same commit with its recurrence test specified; the frozen-model
layer (A/B/C semantics, TIF/STP, fees, identity, SPEC safeguards)
and the event/leakage architecture verified intact, including
under six adversarial timelines.

**Documented limitations carried forward:** (1) FillModel C
interpretation = "N trade-through events" per frozen text, owner
confirmation gate at T5; (2) treatment P parameters are
scenario-only (tilt grid), never estimated; (3) cross-stream
alignment carries a same-ms uncertainty class; (4) AC impact
parameters are synthetic/declared; (5) performance gate
methodology defined, measurement deferred to the acceptance run;
(6) BOOK-ONLY until T2 lands (passive fills inert without trade
prints — taker-only research in the interim).

**Implementation starting point (T2 and T3 may proceed in
parallel, both after this review):**

* **T2 (aggTrade adapter)** prerequisites: frozen `ws_shell`/
`rest_shell`/`backoff` reuse; new `AggTradeConnector` + `T`-log
namespace; id-dedupe, gap→REST backfill, same-ms alignment class;
unit fixtures incl. O1 multi-level sweep semantics; live smoke
with anchor-style trade-vs-depth-depletion cross-check (≥2
symbol-days recommended); no frozen contract touched.
* **T3 (EventScheduler + LatencyModel)** prerequisites: EVENT_MODEL
§§4–6 (INV-1, total order, tie ranks) unchanged by this review;
U/P/N tests from EVENT §9 including the six adversarial timelines
of §7 above as fixtures; schedule serialization manifest.
* Both tasks feed T4/T5 (which additionally needs the C-reading
owner confirmation) — the plan's T1 gate is hereby closed with
this document.

— End of M4_T1_INDEPENDENT_REVIEW.md (v1.0).