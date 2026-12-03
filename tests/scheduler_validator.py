#!/usr/bin/env python3
"""M4 T3 Phase 6 — independent validator for the deterministic scheduler.

Contracts (frozen before the C++ code, mirrored here from scratch):
  docs/T3_DESIGN.md          — canonical trace Q/C/X/N/Z + FNV-1a 64 digest
  docs/T3_EVENT_ORDERING.md  — total order (sim_ns, class_rank, seq)
  docs/T3_LATENCY_MODEL.md  — splitmix64 + Lemire floor(u*W/2^64) sampling

This file shares NO code with the C++ side. It re-implements the
specification in Python and checks the golden fixture produced by
`aegis_sched_integration_tests emit-fixture`:

  1. Semantic replay of golden.trace: every X must be the MINIMUM key
     (sim_ns, class_rank, seq) among live pending events at that point,
     fields must match its Q line, sim time monotone; every C must refer to
     a pending event; Z counters must match the replay; all accepted events
     resolve (executed or cancelled) by the end.
  2. Independent latency reference: splitmix64 + Lemire sampling computed
     here (Python big ints, exact) must reproduce every draw in
     golden.latency, in the order implied by the trace, and every chain
     time in the trace must equal the accumulated draws.
  3. Digest: FNV-1a 64 over the exact trace bytes must equal golden.digest.
  4. Negative controls: corrupted variants (reordered X, duplicated X,
     duplicated seq, time mismatch, past execution, execution of a
     cancelled event, removed C line, corrupted Z, corrupted latency,
     corrupted digest) must each FAIL validation.

Usage: scheduler_validator.py <fixture_dir>
  <fixture_dir> contains golden.trace, golden.latency, golden.digest.
Exit status: 0 = fixture valid and every negative control caught.
"""

import heapq
import sys

MASK64 = (1 << 64) - 1
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3

# ----------------------------------------------------------- frozen spec

# T3_EVENT_ORDERING §2 / M4_EVENT_MODEL §6: the rank IS the class id.
CLASS_RANK = {
    "market_data": 1,
    "decision": 2,
    "order_arrival": 3,
    "ack": 4,
    "fill_notification": 5,
    "internal": 6,
}

# Golden scenario latency configuration — mirrors golden_latency_config()
# in tests/scheduler_integration_tests.cpp (frozen golden fixture v1).
GOLDEN_SEED = 20260101
GOLDEN_DISTS = {
    "feed": [(1_000_000, 1), (2_000_000, 2), (5_000_000, 7)],
    "decision": [(500_000, 1), (1_500_000, 3)],
    "outbound": [(250_000, 5), (750_000, 5)],
    "exchange": [(10_000_000, 1), (20_000_000, 1), (30_000_000, 8)],
}

# Draw protocol (frozen): market_data X draws feed then decision;
# decision X draws outbound; order_arrival X draws exchange; ack X draws
# feed. Other classes draw nothing.
DRAW_LEGS = {
    "market_data": ["feed", "decision"],
    "decision": ["outbound"],
    "order_arrival": ["exchange"],
    "ack": ["feed"],
}

N_CODES = {
    "ok", "empty", "time_past", "time_overflow", "seq_overflow",
    "queue_limit", "budget_exhausted", "cancel_not_found", "cancel_final",
    "internal", "reentrant",
}


class Invalid(Exception):
    """Raised when any validation check fails."""


def splitmix64(state):
    """T3_LATENCY_MODEL splitmix64, exact 64-bit semantics."""
    state = (state + 0x9E3779B97F4A7C15) & MASK64
    z = state
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK64
    return state, z ^ (z >> 31)


def discrete_sample(u, points):
    """Lemire floor(u*W/2^64) + prefix-sum binary search (exact big-int)."""
    delays = [d for d, _ in points]
    cum = []
    total = 0
    for _, w in points:
        total += w
        cum.append(total)
    pick = (u * total) >> 64
    lo, hi = 0, len(cum)
    while lo < hi:
        mid = (lo + hi) // 2
        if cum[mid] > pick:
            hi = mid
        else:
            lo = mid + 1
    if lo >= len(delays):
        raise Invalid("sampling selected past end of distribution")
    return delays[lo]


def compute_draws(leg_sequence, seed=GOLDEN_SEED):
    """Independent reference: expected delays for the given leg order."""
    state = seed
    out = []
    for leg in leg_sequence:
        state, u = splitmix64(state)
        out.append(discrete_sample(u, GOLDEN_DISTS[leg]))
    return out


def fnv1a64(lines):
    """FNV-1a 64 over each line followed by 0x0A (T3_DESIGN §6)."""
    h = FNV_OFFSET
    for line in lines:
        for byte in (line + "\n").encode():
            h = ((h ^ byte) * FNV_PRIME) & MASK64
    return h


# ------------------------------------------------------------ replay core

def parse_line(line, nfields, kinds):
    parts = line.split("\t")
    if len(parts) != nfields:
        raise Invalid("field count %d != %d in %r" % (len(parts), nfields, line))
    try:
        return [k(p) for k, p in zip(kinds, parts)]
    except ValueError:
        raise Invalid("non-numeric field in %r" % line)


def expected_leg_sequence(trace_lines):
    """The ordered legs drawn, derived from the X order and the protocol."""
    legs = []
    for line in trace_lines:
        if line.startswith("X\t"):
            f = line.split("\t")
            if len(f) != 7:
                raise Invalid("bad X field count in %r" % line)
            legs.extend(DRAW_LEGS.get(f[4], []))
    return legs


def replay(trace_lines, latency_delays, digest):
    """Full semantic replay + latency/digest cross-checks.
    Raises Invalid on the first violation. Returns a summary dict."""
    if not trace_lines:
        raise Invalid("empty trace")

    # --- derive the draw sequence and cross-check against latency fixture
    legs = expected_leg_sequence(trace_lines)
    if len(latency_delays) != len(legs):
        raise Invalid("latency fixture has %d draws, trace implies %d"
                      % (len(latency_delays), len(legs)))
    expected = compute_draws(legs)
    for idx, (leg, exp, got) in enumerate(zip(legs, expected, latency_delays)):
        got_leg, got_val = got  # fixture entry: (leg_name, delay)
        if got_leg != leg:
            raise Invalid("draw %d: fixture leg %r != trace-implied %r"
                          % (idx, got_leg, leg))
        if exp != got_val:
            raise Invalid("draw %d (%s): expected %d, fixture says %d"
                          % (idx, leg, exp, got_val))

    # --- semantic replay
    pending = {}        # seq -> dict(at, rank, cls, id, payload)
    cancelled = set()   # seqs cancelled (C seen, not yet skipped)
    executed = set()
    heap = []           # (at, rank, seq)
    n_q = n_c = n_x = 0
    n_rej = {"time_past": 0, "time_overflow": 0, "queue_limit": 0,
             "budget_exhausted": 0}
    last_x_time = None
    z_seen = False
    # Chain bookkeeping for the time-propagation cross-check (payload -> tag).
    chain = {}          # tag -> dict of expected absolute times per class
    draw_cursor = 0

    def take_draws(cls, tag):
        nonlocal draw_cursor
        got = []
        for _ in DRAW_LEGS.get(cls, []):
            leg_name, delay = latency_delays[draw_cursor]
            got.append((leg_name, delay))
            draw_cursor += 1
        return got

    for lineno, line in enumerate(trace_lines):
        if z_seen:
            raise Invalid("line after Z: %r" % line)
        tag0 = line[:1]
        if tag0 == "Q":
            f = parse_line(line, 7, [str, int, int, int, str, int, int])
            _, seq, at, rank, cls, ident, payload = f
            if cls not in CLASS_RANK:
                raise Invalid("unknown class %r in Q" % cls)
            if rank != CLASS_RANK[cls]:
                raise Invalid("rank/class mismatch in Q: %r" % line)
            if seq != n_q:
                raise Invalid("Q seq %d out of order (expected %d)" % (seq, n_q))
            if seq in pending or seq in executed or seq in cancelled:
                raise Invalid("duplicate seq %d in Q" % seq)
            if at < 0:
                raise Invalid("negative Q time in %r" % line)
            pending[seq] = {"at": at, "rank": rank, "cls": cls, "id": ident,
                            "payload": payload}
            heapq.heappush(heap, (at, rank, seq))
            n_q += 1
        elif tag0 == "C":
            f = parse_line(line, 2, [str, int])
            _, seq = f
            if seq not in pending or seq in cancelled or seq in executed:
                raise Invalid("C refers to non-pending seq %d" % seq)
            cancelled.add(seq)
            n_c += 1
        elif tag0 == "N":
            parts = line.split("\t")
            if len(parts) != 3 or parts[0] != "N":
                raise Invalid("bad N line %r" % line)
            op, code = parts[1], parts[2]
            if op not in "SARUCZ" or len(op) != 1:
                raise Invalid("bad N op %r" % op)
            if code not in N_CODES:
                raise Invalid("bad N code %r" % code)
            if code in n_rej:
                n_rej[code] += 1
        elif tag0 == "X":
            f = parse_line(line, 7, [str, int, int, int, str, int, int])
            _, seq, at, rank, cls, ident, payload = f
            if cls not in CLASS_RANK or rank != CLASS_RANK[cls]:
                raise Invalid("rank/class mismatch in X: %r" % line)
            rec = pending.get(seq)
            if rec is None:
                raise Invalid("X for unknown seq %d" % seq)
            if seq in cancelled:
                raise Invalid("X for cancelled seq %d" % seq)
            if seq in executed:
                raise Invalid("duplicate X for seq %d" % seq)
            if (at, rank, cls, ident, payload) != (rec["at"], rec["rank"],
                                                   rec["cls"], rec["id"],
                                                   rec["payload"]):
                raise Invalid("X fields do not match Q: %r" % line)
            if last_x_time is not None and at < last_x_time:
                raise Invalid("time went backwards at X seq %d" % seq)
            # The executed event must be the minimum live key right now.
            while heap and (heap[0][2] in executed or heap[0][2] in cancelled):
                heapq.heappop(heap)
            if not heap or heap[0] != (at, rank, seq):
                top = heap[0] if heap else None
                raise Invalid("X seq %d is not the minimum live key (top=%r)"
                              % (seq, top))
            heapq.heappop(heap)
            executed.add(seq)
            last_x_time = at
            n_x += 1

            # Chain time-propagation cross-check (golden scenario protocol).
            draws = take_draws(cls, payload)
            if cls == "market_data":
                tv = at + draws[0][1] if isinstance(draws[0], tuple) else at + draws[0]
                td = tv + draws[1][1]
                chain[payload] = {"decision": td}
            elif cls == "decision":
                want = chain.get(payload, {}).get("decision")
                if want is None or at != want:
                    raise Invalid("chain %s decision time %d != expected %r"
                                  % (payload, at, want))
                chain[payload]["order_arrival"] = at + draws[0][1]
            elif cls == "order_arrival":
                want = chain.get(payload, {}).get("order_arrival")
                if want is None or at != want:
                    raise Invalid("chain %s arrival time %d != expected %r"
                                  % (payload, at, want))
                chain[payload]["ack"] = at + draws[0][1]
            elif cls == "ack":
                want = chain.get(payload, {}).get("ack")
                if want is None or at != want:
                    raise Invalid("chain %s ack time %d != expected %r"
                                  % (payload, at, want))
                chain[payload]["fill_notification"] = at + draws[0][1]
            elif cls == "fill_notification":
                want = chain.get(payload, {}).get("fill_notification")
                if want is None or at != want:
                    raise Invalid("chain %s notification time %d != expected %r"
                                  % (payload, at, want))
        elif tag0 == "Z":
            f = parse_line(line, 10, [str] + [int] * 9)
            if f[0] != "Z":
                raise Invalid("bad Z line %r" % line)
            (z_exec, z_canc, z_skip, z_past, z_ovf, z_lim, z_bud, z_seq,
             z_now) = f[1:]
            if z_exec != n_x:
                raise Invalid("Z executed %d != replay %d" % (z_exec, n_x))
            if z_canc != n_c:
                raise Invalid("Z cancelled %d != replay %d" % (z_canc, n_c))
            if z_seq != n_q:
                raise Invalid("Z seq_next %d != accepted %d" % (z_seq, n_q))
            if z_past != n_rej["time_past"]:
                raise Invalid("Z rejected_past mismatch")
            if z_ovf != n_rej["time_overflow"]:
                raise Invalid("Z rejected_overflow mismatch")
            if z_lim != n_rej["queue_limit"]:
                raise Invalid("Z rejected_limit mismatch")
            if z_bud != n_rej["budget_exhausted"]:
                raise Invalid("Z rejected_budget mismatch")
            if last_x_time is not None and z_now < last_x_time:
                raise Invalid("Z now %d before last X %d" % (z_now, last_x_time))
            unresolved = [s for s in pending
                          if s not in executed and s not in cancelled]
            if unresolved:
                raise Invalid("events never executed or cancelled: %r" % unresolved[:8])
            # Golden scenario drains every cancelled entry, so skipped == C.
            if z_skip != len(cancelled - executed):
                raise Invalid("Z skipped_cancelled %d != %d"
                              % (z_skip, len(cancelled - executed)))
            z_seen = True
        else:
            raise Invalid("unknown line tag %r" % tag0)

    if not z_seen:
        raise Invalid("missing Z line")

    # --- digest over the exact trace bytes
    if fnv1a64(trace_lines) != digest:
        raise Invalid("digest mismatch: computed %016X != fixture %016X"
                      % (fnv1a64(trace_lines), digest))

    return {"accepted": n_q, "executed": n_x, "cancelled": n_c,
            "draws": len(legs)}


# ---------------------------------------------------------- entry points

def load_fixture(fdir):
    with open(fdir + "/golden.trace") as f:
        trace = f.read().split("\n")
    if trace and trace[-1] == "":
        trace.pop()
    with open(fdir + "/golden.latency") as f:
        lat = []
        for line in f:
            line = line.rstrip("\n")
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) != 2 or parts[0] not in GOLDEN_DISTS:
                raise Invalid("bad latency fixture line %r" % line)
            lat.append((parts[0], int(parts[1])))
    with open(fdir + "/golden.digest") as f:
        digest = int(f.read().strip(), 16)
    return trace, lat, digest


def validate(trace, lat, digest):
    """Validate a (possibly corrupted) fixture copy. True iff all checks pass."""
    try:
        replay(trace, lat, digest)
        return True
    except (Invalid, IndexError, KeyError, ValueError) as why:
        return False


def run_negative_controls(trace, lat, digest):
    """Each control mutates the fixture; validation MUST fail on each."""
    def find(prefix):
        return [i for i, l in enumerate(trace) if l.startswith(prefix)]

    def copy_trace():
        return list(trace)

    controls = []

    # 1. Reordered events: swap the first two X lines.
    xs = find("X\t")
    t = copy_trace()
    t[xs[0]], t[xs[1]] = t[xs[1]], t[xs[0]]
    controls.append(("reordered X lines", t, list(lat), digest))

    # 2. Duplicate X: repeat the first X line.
    t = copy_trace()
    t.insert(xs[0] + 1, t[xs[0]])
    controls.append(("duplicated X", t, list(lat), digest))

    # 3. Corrupted event time: bump the first X's time by 1 (Q mismatch).
    t = copy_trace()
    f = t[xs[0]].split("\t")
    f[2] = str(int(f[2]) + 1)
    t[xs[0]] = "\t".join(f)
    controls.append(("X time != Q time", t, list(lat), digest))

    # 4. Past execution: move the LAST X and its Q earlier than the
    #    preceding executed event (both changed, so Q-match survives).
    qs = {int(l.split("\t")[1]): i for i, l in enumerate(trace)
          if l.startswith("Q\t")}
    t = copy_trace()
    f = t[xs[-1]].split("\t")
    seq, new_at = int(f[1]), int(f[2]) - 200_000_000
    f[2] = str(new_at)
    t[xs[-1]] = "\t".join(f)
    q = t[qs[seq]].split("\t")
    q[2] = str(new_at)
    t[qs[seq]] = "\t".join(q)
    controls.append(("past execution", t, list(lat), digest))

    # 5. Duplicate seq in Q: rewrite the last Q's seq to 0.
    t = copy_trace()
    qidx = find("Q\t")[-1]
    q = t[qidx].split("\t")
    q[1] = "0"
    t[qidx] = "\t".join(q)
    controls.append(("duplicate Q seq", t, list(lat), digest))

    # 6. Cancelled event executed: insert an X for the cancelled seq right
    #    before its C line.
    cs = find("C\t")
    c_seq = int(trace[cs[0]].split("\t")[1])
    rec = next(l for l in trace if l.startswith("Q\t")
               and int(l.split("\t")[1]) == c_seq)
    xline = "X" + rec[1:]
    t = copy_trace()
    t.insert(cs[0], xline)
    controls.append(("executed cancelled event", t, list(lat), digest))

    # 7. Removed C line: the event stays pending forever.
    t = copy_trace()
    del t[cs[0]]
    controls.append(("removed C line", t, list(lat), digest))

    # 8. Corrupted Z counters.
    zi = find("Z\t")[0]
    t = copy_trace()
    z = t[zi].split("\t")
    z[1] = str(int(z[1]) + 1)
    t[zi] = "\t".join(z)
    controls.append(("corrupted Z executed", t, list(lat), digest))

    # 9. Corrupted latency: change one draw's delay.
    bad_lat = list(lat)
    leg, val = bad_lat[0]
    bad_lat[0] = (leg, val + 1)
    controls.append(("corrupted latency draw", copy_trace(), bad_lat, digest))

    # 10. Corrupted digest.
    controls.append(("corrupted digest", copy_trace(), list(lat),
                     digest ^ 0xFFFF))

    failures = 0
    for name, t, l, d in controls:
        if validate(t, l, d):
            print("  NEGATIVE CONTROL NOT CAUGHT: %s" % name)
            failures += 1
        else:
            print("  caught: %s" % name)
    return failures


def main(argv):
    if len(argv) != 2:
        print("usage: %s <fixture_dir>" % argv[0], file=sys.stderr)
        return 2
    try:
        trace, lat, digest = load_fixture(argv[1])
    except (OSError, Invalid) as why:
        print("cannot load fixture: %s" % why, file=sys.stderr)
        return 2

    print("scheduler_validator: %d trace lines, %d latency draws"
          % (len(trace), len(lat)))
    try:
        summary = replay(trace, lat, digest)
    except Invalid as why:
        print("FAIL: golden fixture rejected: %s" % why)
        return 1
    print("  golden fixture valid: accepted=%(accepted)d executed=%(executed)d "
          "cancelled=%(cancelled)d draws=%(draws)d" % summary)

    missed = run_negative_controls(trace, lat, digest)
    if missed:
        print("FAIL: %d negative control(s) not caught" % missed)
        return 1
    print("PASS: golden fixture valid, all 10 negative controls caught")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
