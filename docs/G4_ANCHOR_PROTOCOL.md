# G4 — Exact Second-Snapshot Anchor Protocol (v1.1, review-corrected)

**Status: DESIGN, awaiting approval. v1.1 incorporates the owner's
review: Derivation A corrected to start from the latest suitable
snapshot (never assuming `S1` survives a resync), a formal proof of
the dual-derivation algorithm, an explicit edge-case matrix, and the
continuation-point rule between canonical D records and raw frames.**
Everything here is offline or transport-level; the frozen
deterministic core and canonical formats are untouched.

## 1. The problem: update-id batching makes naive comparison invalid

Notation: `S1` = initial snapshot (base of the session), `L1` = its
`lastUpdateId`; `u_head` = last update id **applied** by the live
sequencer before `finalize()`; `S_a` = anchor snapshot, `L2` = its
`lastUpdateId`; venue diff events are ranges `[U, u]` (observed live:
batched, ~10–30 update ids per event — e.g. U=103961994832, u=103961994861).

Three facts drive the whole protocol:

1. **The local diff-built book is always at an event boundary** — some
   `u_i` (the last applied event's `u`), never mid-event.
2. **A REST snapshot's `L2` is generally NOT an event boundary.** The
   snapshot reflects the venue state after update `L2`; if `L2` falls
   inside an event `[U_i, u_i]`, the mid-event state is **not derivable
   from the diff stream**: the event carries only the net absolute
   levels after `u_i`. Comparing the diff-built book (at `u_head`) or
   any reconstruction against `S_a` (at `L2`) is therefore invalid
   unless the ids coincide exactly. Two snapshots at different update
   ids are never comparable — no tolerance can fix an id mismatch.
3. **The venue cover guarantee [DOC]:** from a snapshot base at `L`, the
   first event with `U ≤ L+1 ≤ u` may be applied whole — updates after
   `L` are exactly `[L+1, u] ⊆ [U, u]`, and the event's absolute values
   are the post-`u` values of exactly the levels touched in that range.
   (This is Binance's documented sync procedure and the reason the frozen
   `U ≤ L+1 ≤ u` rule is correct.)

Consequences:

* Naive “live book vs anchor levels” fails spuriously (ids differ).
* Waiting for `L2` to land on an event boundary is not a protocol
  (~1/25–1/30 chance per anchor at observed batching).
* A live shadow book or pre-snapshot buffer in the connector is
  forbidden (frozen).

## 2. Protocol overview — dual-base derivation at a common boundary

**The comparison point is not `L2` itself but `u_b` := the boundary of
the first applied event whose `u ≥ L2`.** At `u_b` two *independent*
exact derivations exist:

* **Derivation A (diff chain):** the state produced by replaying the
  session the way the live sequencer did — rooted **not** necessarily
  at `S1` but at the chain that actually contains `u_b` (per §3–§4:
  normally the latest snapshot `S_k` with `L_k ≤ L2`; the run fails
  honestly if a resync gap provably breaks the anchor bridge), then
  every applied event of that chain, continued through the post-anchor
  frames up to `u_b`. This is exactly what
  `python/independent_l2_ledger.py` already reconstructs and asserts
  against every V line; we extend it past `u_head` using the recorded
  post-anchor frames. **`S1` is never assumed to remain a valid
  uninterrupted base after an interior resynchronization.**
* **Derivation B (anchor chain):** base `S_a` (the anchor's own levels,
  state at `L2`), then the events covering `(L2, u_b]` applied per the
  frozen cover/continuity rules. Since `u_b` is the first boundary ≥
 `L2`, this chain consumes the cover event (which contains L2+1) and
  at most a few following events.

Both derivations end at the same update id `u_b`, where both states are
exactly defined. **Acceptance test: derivation A and derivation B must
agree level-for-level — every price present/absent and every quantity
on both sides — with zero tolerance.**

Why this is a genuine validation of the local book: derivation A never
touches `S_a`; derivation B never touches `S1` or any pre-anchor diff.
They agree only if the initial snapshot, the entire applied diff chain,
the anchor snapshot, and the sequencing verdicts are jointly correct.
A single missed, corrupted, or misapplied level anywhere in the day
breaks the equality at `u_b` (levels are absolute; stale or missing
updates surface as quantity or presence mismatches).

**Degenerate case `L2 == u_head` (or `L2` on any event boundary ≤
u_b):** the `(L2, u_b]` chain is empty and `u_b == L2`; derivation B is
`S_a` alone and the test reduces to the direct “reconstruct the book
at the anchor's update id and compare level-for-level” comparison —
i.e. the general protocol degenerates gracefully into the exact
comparison the G4 plan asked for, whenever the ids actually align.

## 3. Structure of the applied history: chains

The live session's applied history is a sequence of **chains**. A
chain is a maximal run of consecutively applied events rooted at one
snapshot:

* Chain `C(S)` rooted at snapshot `S` — either `S1` from `start()`, or
  an **interior resync** snapshot `S_k` fetched when a gap or malformed
  event forced a resynchronization. Its first applied event covers
  `L(S)+1`, and each subsequent applied event satisfies
  `U = prev_u + 1` (frozen continuity). A chain **ends** at the next
  resync (or at the anchor).
* Events lost inside a gap were **never delivered** — they exist in no
  artifact. A chain's events cover exactly `(L(root), chain_end]` with
  no internal holes; the positive id interval between the end of one
  chain and the root of the next is **unrecoverable**.
* `python/independent_l2_ledger.py` already reconstructs exactly these
  chains when it replays the log (each interior `S` record re-bases
  its state); the anchor validator re-derives them with its own
  implementation.

`u_b` := the `u` of the **first applied event with `u ≥ L2`** across the
applied history plus the post-anchor bridge (§7). Both comparisons
happen at `u_b`, never at `L2` itself unless `L2` is already an applied
boundary.

## 4. Derivation A — corrected (never assume `S1` survives a resync)

1. **Candidate base:** `S_k` := the **latest recorded snapshot with
   `L_k ≤ L2`**. It always exists in a normal run (`L1 ≤ L2`); if even
   `L1 > L2`, see case 4 below.
2. **Chain containment test:** find the chain that contains `u_b` and
   its root `S_j`.
   * **Case 1 — `S_j == S_k`:** the chain rooted at the latest ≤`L2`
     snapshot spans `L_k+1` through `u_b`. Derivation A = `S_k` plus
     that chain's applied events through `u_b`. Everything before
     `S_k` — including all pre-resync history — is irrelevant.
   * **Case 2 — `S_k`'s chain died below `L2`:** the chain containing
     `u_b` is rooted at some `S_m` fetched *after* `S_k`, necessarily
     with `L_m > L2` (otherwise `S_m` would itself be the latest ≤`L2`
     snapshot). The id interval `(L2, L_m]` was lost in the gap that
     forced the resync and exists in no artifact. Exact
     reconstruction is impossible → **FAIL
     `unrecoverable_gap_in_anchor_bridge`** (matrix EC-8). Never
     guessed, never tolerated.
   * **Case 3 — consistency assertion:** if `S_k`'s chain contains any
     boundary ≥ `L2` then `u_b` lies in `S_k`'s chain by definition
     (first such boundary); a later chain can contain `u_b` only in
     case 2. The validator asserts this; a violation is a validator
     logic error, reported.
3. **Continuity:** within the containing chain, `U = prev_u + 1` from
   `L_j+1` through `u_b` is asserted event by event (the frozen rules
   guarantee it live; the validator re-derives it independently). A
   violation → `LEDGER_MISMATCH` (the run was already invalid).
4. **No snapshot at or below `L2` (`L1 > L2`, matrix EC-12):** the
   anchor is older than the session's first snapshot (extreme mirror
   staleness) → FAIL `ANCHOR_STALE` +
   `unrecoverable_gap_in_anchor_bridge`.
5. Derivation A never reads `S_a`, any post-anchor snapshot, or any
   chain other than its own root and events.

**Summary rule: Derivation A is rooted at whatever snapshot roots the
chain that actually contains `u_b` — normally exactly the latest
snapshot with `L_k ≤ L2`; when it is not, the anchor bridge is provably
broken and the run fails honestly.**

## 5. Proof of the dual-derivation algorithm

Venue model (assumptions A1–A3, §11): update ids form a totally
ordered sequence; `V(L)` = venue book state after update `L`; a
snapshot with `lastUpdateId = L` returns `V(L)` exactly. Events tile
the update sequence (consecutive `U_{i+1} = u_i + 1`); event
`E_i = [U_i, u_i]` reports, for every level modified within
`[U_i, u_i]`, that level's **absolute value in `V(u_i)`**; unmentioned
levels are unchanged over `[U_i, u_i]`.

**Lemma (cover bridging).** If `E = [U, u]` satisfies `U ≤ L+1 ≤ u`,
then `apply(V(L), E) = V(u)`.
*Proof.* Partition levels. (i) Levels in `E`: after application they
hold their `V(u)` values (absolute quantities). (ii) Levels not in
`E`: unchanged over `[U, u] ⊇ [L+1, u]`; updates in `[U, L]` precede
the base and are already incorporated in `V(L)`; so their `V(L)`
values are still their `V(u)` values. ∎

**Theorem A (diff chain).** Let chain `C(S_j)` have root id `L_j` and
applied events `E_1…E_n` (first covers `L_j+1`, consecutive
`U_{i+1} = u_i+1`). Then `S_j + E_1…E_n = V(u_n)`.
*Proof.* Induction: base `S_j = V(L_j)`; each `E_i` covers
`u_{i-1}+1` (continuity), so the Lemma applies stepwise. ∎
Hence Derivation A at `u_b ∈ C(S_j)` equals `V(u_b)`.

**Theorem B (anchor chain).** If the record contains a contiguous,
covering event sequence for `(L2, u_b]` — the first such event
satisfies `U ≤ L2+1 ≤ u` (the **cover event**) and each subsequent
event continues `U = prev_u+1` through `u_b` — then `S_a` + that
sequence `= V(u_b)`.
*Proof.* Same induction from base `V(L2) = S_a`. ∎ Such a sequence
exists exactly when no unrecoverable gap lies in `(L2, u_b]` (§4).

**Theorem C (equality).** Both derivations equal `V(u_b)`, so their
bid and ask level sets (every price present/absent, every integer
quantity) are **identical**. Contrapositive: any discrepancy implies
(i) a snapshot is not the `V(·)` it claims, (ii) an event record is
not a true venue event, or (iii) a sequencing/bridging violation — in
every case a genuine defect. Zero tolerance is sound because both are
exact integer states at the **same** update id `u_b`; no approximation
exists anywhere in either derivation.

**Special case — `L2` inside a batched event (`U_i < L2 < u_i`):** the
mid-event state is unobservable, so no direct comparison at `L2` is
even definable; `u_b := u_i` of that containing event, which is
Derivation B's cover event (`U_i ≤ L2 < u_i ⇒ U_i ≤ L2+1`), and both
derivations are compared at `u_b`.

**Special case — `L2` exactly an event boundary (`L2 = u_{i-1}`, i.e.
the next event's `U = L2+1`):** `u_b = L2`, Derivation B's bridge is
empty, and the protocol degenerates to the direct comparison — the
diff-chain state at `L2` vs `S_a`'s own levels. **The protocol never
compares books at different update ids.**

## 6. Live-session procedure (driver)

1. **Initiation.** At the configured end of the capture (or a graceful
   signal after the minimum duration), the driver calls
   `connector.finalize()`. `finalize()` fetches `S_a` through the
   wrapped `SnapshotSource` (the fetch is logged as the trailing anchor
   `S` in the canonical log, in arrival order — frozen), applies it
   (`book := S_a`, `L := L2`, state Syncing), writes the closing V line
   and `final.txt`, and flushes. **The canonical log's last S is the
   anchor; no D/V records may follow it.**
2. **Events during the fetch.** The REST fetch is a blocking call on
   the single-threaded driver; WS frames that arrive during it sit in
   the kernel socket buffer (transport mechanics — not connector
   buffering, which remains nonexistent). After `finalize()` returns,
   the driver **stops feeding the connector** and routes every further
   frame to the raw capture and timing sidecar only (status
   `post_anchor`). This preserves the frozen log shape: a post-anchor
   event that would gap (`U > L2+1`) can never trigger a resync S after
   the trailing anchor S.
3. **Anchor-completion window.** The driver keeps reading frames until
   the **completion criterion**: a raw frame parses as a depth event with
   `u ≥ L2` arrives AND continuity is observable from `u_head` (each
   post-anchor event's `U` equals the previous event's `u + 1, starting
   at `u_head + 1`; the validator re-checks this — the driver's
   criterion is just “first frame with `u ≥ L2`, then N more frames”
   (default 3) to make continuity visible). Timeout (default 120 s,
   with the 30 s watchdog reconnecting as needed) → run status
   `FAILED_ANCHOR_WINDOW`; the anchor comparison for that run is
   reported INCONCLUSIVE — never quietly passed.
4. **Shutdown.** Close the connection, flush, manifest, `status.json`.

## 7. Offline procedure (`python/anchor_validator.py`, NEW, independent)

The validator shares no code with the C++ implementation. It parses the
canonical log with its own S/D/B/A parser, parses raw frames with its
own strict JSON parser, and implements the frozen sequencing rules
itself (the same discipline as `independent_l2_ledger.py`). Steps:

1. **Ledger pass.** Run the existing independent ledger semantics over
   `log.txt`/`trace.txt`/`final.txt`: replay S/D, re-derive every verdict,
   assert every V line (state, L, counters, both checksums) and the
   final state. Any mismatch → the run is invalid before the anchor is
   even considered.
2. **Identify the applied event stream.** From the replay, collect the
   applied diffs in order (their U/u are known from the log; interior
   resync S records re-base the chain). `u_head` = the u of the last
   applied diff (if none, `u_head = L1` from S1 — a quiet session).
   `L2` = the trailing anchor S's id; `S_a`'s levels = the trailing S
   record's own B/A lines.
3. **Locate `u_b` and the event bridge.** Merge the applied events from
   the log with post-anchor raw frames (continuation point per §10:
    raw line index `count(D)`, with the boundary consistency
    assertion): the validator consumes events with the frozen
   rules, starting from a virtual state at `u_head` and asserting
   continuity `U = prev_u + 1` from `u_head` onward:
   * normal case `L2 ≥ u_head`: bridge = raw frames from `u_head + 1`
     up to the first event with `u ≥ L2`; `u_b` := that event's `u`.
   * anomalous case `L2 < u_head` (stale/cached mirror — risk R1):
      apply §4's chain rule — find the chain containing the first
      boundary ≥ `L2` and its root `S_j`. Bridge = that chain's applied
      events with ids in `(L2, u_head]`, then raw frames onward to
      `u_b`. If `S_j`'s root id is `> L2` (§4 case 2 — the gap that
      forced the resync sits inside `(L2, u_b]`) or no snapshot has
      id ≤ `L2` at all (§4 case 4, `L1 > L2`), the bridge is impossible
      → anchor comparison FAILS with reason
      `unrecoverable_gap_in_anchor_bridge` (matrix EC-8 / EC-12).
   * `u_b` boundary special case: if `L2 == u_head`, the bridge is empty
     and the comparison is direct (§2).
4. **Derivation A.** Continue the ledger's reconstructed book past
   `u_head` by applying the bridge events (absolute quantities, qty 0
   erases, last duplicate wins, atomic). State at `u_b`.
5. **Derivation B.** Fresh book := `S_a` levels; apply the same bridge
   events, but only those covering ids `> L2`: the first bridge event
   with `U ≤ L2 + 1` (the cover event — guaranteed to exist when the
   bridge is well-formed) and everything after it through `u_b`.
   Events entirely `≤ L2` are incorporated in `S_a` already and are
   skipped (applying a stale absolute level over a fresher base would
   corrupt the derivation — this mirrors the frozen stale rule).
6. **Exact compare at `u_b`:** level-for-level both sides — missing
   levels, extra levels, and quantity mismatches, per side, with exact
   integer values. Output `anchor_report.json`: derivation checksums,
   `u_head`, `L2`, `u_b`, bridge length, verdict `PASS` only if the
   level sets are identical and every continuity assertion held.
7. **Failure taxonomy** (every failure is *reported*, never tolerated):
   `LEDGER_MISMATCH` (step 1), `BRIDGE_GAP` (missing post-anchor events),
 `BRIDGE_TIMEOUT` (no `u ≥ L2` frame in the window),
   `ANCHOR_STALE` (`L2 < u_head` — reported as an anomaly **and** the
   comparison still attempted per step 3), `MALFORMED_BRIDGE_FRAME`,
   `LEVEL_MISMATCH` (with the full discrepancy list: side, price,
   qty_A, qty_B, missing/extra).

## 8. Pseudocode (v1.1)

```
run_ledger(log, trace, final); assert all V lines   # else LEDGER_MISMATCH
chains = derive_chains(log)         # roots + applied events, incl. interior S
u_head = u of last applied event, else L1
S_a, L2 = trailing_anchor(log)      # id + B/A levels
S_k = latest snapshot in log with L_k <= L2          # candidate base (§4)

if L2 == u_head:                    # exact boundary: direct compare (EC-1)
    u_b = L2; A = ledger state at u_head
    B = L2Book(S_a.levels)
    assert A.levels == B.levels exact            # else LEVEL_MISMATCH
    report(u_head, L2, u_b, checksums)

u_b = u of first applied event with u >= L2        # extended by bridge below
bridge = []
if L2 > u_head:                                      # normal: anchor ahead
    src = raw_frames_from_index(count(D_records))  # §10 continuation point
    for ev in src:                                   # strict independent parse
        require ev.U == (bridge[-1].u if bridge else u_head) + 1  # BRIDGE_GAP
        bridge.append(ev)
        if ev.u >= L2: break
else:                                                # ANOMALY: stale anchor
    report ANCHOR_STALE
    root = chain containing first boundary >= L2
    if root.L > L2 or S_k is none: FAIL unrecoverable_gap_in_anchor_bridge
    bridge = chain events with u in (L2, u_head] + raw continuation to u_b
u_b = bridge[-1].u
require first bridge event with u > L2 has U <= L2 + 1   # cover (BRIDGE_GAP)

A = ledger_state_at(root of chain containing u_b)
A.apply(bridge events past u_head)
B = L2Book(S_a.levels)
for ev in bridge:
    if ev.u <= L2: continue                          # incorporated in S_a
    B.apply(ev.levels)
assert A.levels == B.levels per side, exact         # else LEVEL_MISMATCH
report(u_head, L2, u_b, root ids, checksums, verdict)
```

## 9. Edge-case matrix (synthetic scenarios; all become tests)

| # | Scenario | Expected result | Reason |
| --- | --- | --- | --- |
| EC-1 | `L2 == u_head` (exact boundary) | `u_b = L2`, direct compare diff-chain vs `S_a`; PASS iff level-identical | Degenerate bridge (§5) |
| EC-2 | `L2` mid-event (batched) | `u_b =` containing event's `u`; dual derivation; PASS iff identical | §5 special case; direct at-`L2` compare not definable |
| EC-3 | `L2 > u_head` (anchor ahead — normal) | Bridge extends through post-anchor raw frames; PASS iff bridge complete + identical | Events covering `(u_head, L2]` arrive during/after fetch |
| EC-4 | No `u ≥ L2` frame within window | INCONCLUSIVE `BRIDGE_TIMEOUT`; run `FAILED_ANCHOR_WINDOW`; never PASS | Stream stalled or quiet beyond window |
| EC-5 | `L2 < u_head` (anchor behind local book) | `ANCHOR_STALE` anomaly reported; comparison attempted via log-side chain bridge; PASS/FAIL per data; unrecoverable hole → FAIL | Mirror staleness (risk R1); §7 case 3 |
| EC-6 | Interior resync **before** `L2`, its chain spans `L2+1` and contains `u_b` | Derivation A rooted at that resync's `S_k` (latest ≤ L2), NOT `S1`; normal dual derivation; PASS iff identical | §4 case 1 — pre-resync history irrelevant |
| EC-7 | Interior resync **after** `u_b` (gap later than first boundary ≥ L2) | Unaffected: Derivation A needs only `S_k`'s chain through `u_b`; PASS iff identical | `u_b` still lies in the earlier chain (§4 case 3 assertion) |
| EC-8 | Resync root `S_m` with `L_m > L2`, `S_k`'s chain died below `L2` (gap inside `(L2, u_b]`) | FAIL `unrecoverable_gap_in_anchor_bridge` | Ids `(L2, L_m]` never delivered; no artifact can reconstruct them (§4 case 2) |
| EC-9 | Cover event missing from the capture (raw-window delivery gap) | FAIL `BRIDGE_GAP` | Theorem B's premise (contiguous covering sequence) violated |
| EC-10 | Malformed frame before `u_b` in the bridge | FAIL `MALFORMED_BRIDGE_FRAME` (unparseable → hole ≡ EC-9; parseable-but-invalid, e.g. `u < U` → venue/stream defect) | No tolerance for a defective bridge |
| EC-11 | Derivations disagree | FAIL `LEVEL_MISMATCH` with exact discrepancy list; run fails acceptance | Theorem C contrapositive: a real defect exists |
| EC-12 | Anchor older than every snapshot (`L1 > L2`) | FAIL `ANCHOR_STALE` + `unrecoverable_gap_in_anchor_bridge` | §4 case 4; extreme mirror staleness |
| EC-13 | Duplicate raw frame in the bridge | Skipped by the frozen stale rule (`u ≤` current head), counted; derivations unaffected | Idempotent absolute levels; duplicates are re-deliveries (A6) |
| EC-14 | Ledger/trace mismatch pre-anchor | `LEDGER_MISMATCH`; run invalid before anchor evaluation | Independent replay disagreement = invalid evidence |

## 10. Raw capture, post-finalize handling, and the continuation point

Confirmations (all verified against the frozen implementation):

1. **Trailing anchor S:** `finalize()` is the only writer of the last S
   record; post-finalize the driver never calls `on_ws_message`, so no
   D/V — and no resync-fetch S — can follow it. The frozen "one
   trailing anchor S" shape is preserved by construction.
2. **Post-finalize frames captured separately:** routed by the driver
   to `raw.ws` and the timing sidecar only (status `post_anchor`).
3. **Never fed into the frozen connector:** post-finalize there is
   simply no `on_ws_message` call; the connector's own abort contract
   is untouched.
4. **Raw sufficiency:** every delivered frame is written to `raw.ws`
   verbatim **before** parsing (rejected frames included), and the
   driver appends post-anchor frames to the same file after
   `flush_artifacts()`. `raw.ws` therefore contains the complete
   arrival-ordered frame stream — every level change in the bridge,
   including frames the live sequencer never judged. This is exactly
   the "diagnostics and offline re-derivation" role M3_LIVE_DESIGN §1.5
   assigns to raw capture.
5. **No canonical format changes:** none needed — D records already
   carry full level data for every delivered frame, the trailing
   anchor S carries the anchor's levels, and post-anchor frames live
   only in raw. No new canonical record, no timestamp, no connector
   buffer. Only non-canonical artifacts are added (rest captures,
   sidecars, reports).

**Continuation point between D records and raw frames.**
`on_ws_message` writes exactly one raw line and exactly one D record
(a real diff or the sentinel) per call, in lockstep, single-threaded.
Therefore:

* The continuation point is the **D-record count**: raw line indices
  `< count(D)` correspond 1:1 to the log's D records in arrival order;
  the bridge starts at raw line index `count(D)`.
* **Consistency assertion:** the validator additionally matches the
  last applied D record's `(U, u)` and levels against the raw line at
  the boundary (sentinel case: the corresponding raw line is an
  unparseable frame). Any mismatch → artifact-corruption report; the
  run is not validated further.
* **Duplicate and stale frames in the bridge** are handled by the
  frozen rules inside the validator: duplicate `u ≤` current head →
  skip and count (idempotent absolute levels); events wholly `≤ L2`
  are skipped in Derivation B only (EC-13).

## 11. Derivation assumptions and failure conditions

**Assumptions (each verified, documented, or risk-tracked):**

* **A1 Snapshot semantics:** a depth response with `lastUpdateId = L`
  reports `V(L)` exactly (documented venue behavior; violations surface
  as systematic `LEVEL_MISMATCH` or `ANCHOR_STALE`).
* **A2 Event tiling:** consecutive venue events satisfy
  `U_{i+1} = u_i + 1` (observed live; asserted by the validator).
* **A3 Event semantics:** levels are absolute `V(u)` values of exactly
  the levels modified in `[U, u]` (documented; basis of the Lemma).
* **A4 Mirror freshness:** no cached snapshots (risk R1; detected as
  `ANCHOR_STALE`; smoke cross-checks two consecutive fetches).
* **A5 Raw/D lockstep:** one raw line and one D record per
  `on_ws_message` call (verified in the frozen source; asserted via
  the §10 consistency check).
* **A6 No id-range republication:** the venue never re-publishes an id
  range (observed; would-be duplicates are re-deliveries, EC-13).

**Failure conditions and verdicts (exhaustive):** `LEDGER_MISMATCH` →
run invalid; `BRIDGE_TIMEOUT` → INCONCLUSIVE (run
`FAILED_ANCHOR_WINDOW`); `BRIDGE_GAP` and
`unrecoverable_gap_in_anchor_bridge` (incl. EC-12) → FAILED;
`MALFORMED_BRIDGE_FRAME` → FAILED; `LEVEL_MISMATCH` → FAILED with
exact discrepancy list; `ANCHOR_STALE` (with successful comparison) →
PASS **plus a mandatory anomaly report** to the risk register. Every
verdict appears in `anchor_report.json`; none is silently downgraded.

## 12. Answers to the eleven required questions (v1.1 refs)

1. **Initiation:** the driver calls `finalize()` at the capture end;
   the anchor fetch is logged as the trailing anchor S (frozen).
2. **Capture during the request:** kernel socket buffers + the shell's
   receive path — transport only; the connector stays unbuffered. The
   driver drains them post-`finalize()` into raw/sidecar only.
3. **U/u vs L2:** events entirely `≤ L2` are incorporated in `S_a`
   (stale); the event containing `L2 + 1` is the cover event (`U ≤
   L2+1 ≤ u`); events after continue with `U = prev_u + 1`.
4. **Stale relative to the anchor:** every bridge event with `u ≤ L2`
   (skipped in derivation B; their data still validated in derivation A).
5. **Cover of L2+1:** the first bridge event with `u ≥ L2` must satisfy
   `U ≤ L2 + 1` — asserted by the validator (else `BRIDGE_GAP`).
6. **Continuity:** asserted for every bridge event from `u_head` through
   `u_b`; each post-anchor event's `U` equals the previous `u + 1.
7. **Reconstruction after anchoring:** the *live* book is re-based to
   `S_a` by `finalize()` (frozen semantics — it applies, it is not
   read-only); the *diff chain* lives in the log and raw capture and
   is reconstructed offline only.
8. **Comparison:** offline dual derivation A/B at `u_b` (§2, §7) — the
   diff-derived history against the REST anchor, exact; plus the
   ledger's per-event assertion of the live V trace, which validates
   the live book's every intermediate state.
9. **Gap/malformed during the window:** reported as `BRIDGE_GAP` /
   `MALFORMED_BRIDGE_FRAME` → the run's anchor FAILS (no tolerance, no
   retry across it). Pre-anchor gaps already took frozen resync paths
   and are accounted in the ledger pass.
10. **Anchor older than the local book (`L2 < u_head`):** reported as
   `ANCHOR_STALE` (evidence of a cached/stale mirror response — a
   risk-register anomaly), and the comparison is still attempted via
    the log-side chain bridge (§7 step 3). If the chain containing the
    first boundary ≥ `L2` is rooted above `L2` (EC-8) or no snapshot
    has id ≤ `L2` (EC-12), the bridge fails honestly
    (`unrecoverable_gap_in_anchor_bridge`).
11. **Unreconcilable anchor:** the run is reported FAILED — a failed
   comparison fails acceptance; it is never hidden, averaged, or
   retried silently. Failures feed the risk register; a re-run is a new
   run with its own artifacts.

