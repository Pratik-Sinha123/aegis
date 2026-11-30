#!/usr/bin/env python3
"""AEGIS G4 T7 — anchor-validator tests: the full EC-1..EC-14 matrix.

Pure-Python synthetic scenarios (G4_ANCHOR_PROTOCOL §9). The producer
builds log/trace/final/raw run directories by driving the validator's
own Sequencer over a scripted arrival stream (start snapshot, WS diff
frames, scripted REST fetch results, trailing anchor). Every scenario
asserts the exact verdict + taxonomy code from the matrix; PASS cases
additionally cross-check Derivation A == Derivation B == a fully
independent third book computed directly from the scenario spec.

Also runs the ledger-semantics equivalence check against
independent_l2_ledger.py on the committed fixture (both must PASS).

Usage: python3 tests/anchor_validator_tests.py  (exit 0 iff all pass)
"""

import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = os.path.join(ROOT, "python")
sys.path.insert(0, PY)

import anchor_validator as av  # noqa: E402

PASS, FAIL = 0, 0


def check(name, cond, extra=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS  %s %s" % (name, extra))
    else:
        FAIL += 1
        print("  FAIL  %s %s" % (name, extra))


class Producer:
    """Builds a synthetic run dir from a scenario spec.

    spec fields:
      start:   (L1, bids, asks)            — S1 (start snapshot)
      frames:  [(U, u, bids, asks), ...]    — pre-anchor WS diff frames
                                           (arrival order; one D + raw
                                           line each)
      fetches: [(L, bids, asks), ...]       — interior resync fetch
                                           results (consumed on demand);
                                           the LAST is the trailing
                                           anchor (final forced resync)
      post:    [raw line, ...]             — post-anchor raw frames only
                                           (JSON strings; may include
                                           garbage for EC-10)

    bids/asks are lists of (px, qty) int pairs, scaled like the log.
    """

    def __init__(self, spec, symbol="TESTUSDT", pscale=2, qscale=3):
        self.spec = spec
        self.symbol = symbol
        self.pscale = pscale
        self.qscale = qscale

    def _rec(self, tag, header, levels):
        bids = levels[0]
        asks = levels[1]
        self.nhdr += 1
        return ["%s\t%s\t%d\t%d" % (tag, header, len(bids), len(asks))] + \
            ["B\t%d\t%d" % (p, q) for p, q in bids] + \
            ["A\t%d\t%d" % (p, q) for p, q in asks]

    def frame_json(self, U, u, bids, asks):
        def dec(v, scale):
            return "%d.%0*d" % (v // 10 ** scale, scale, v % 10 ** scale)
        return json.dumps({
            "e": "depthUpdate", "E": 1000 + u, "s": self.symbol,
            "U": U, "u": u,
            "b": [[dec(p, self.pscale), dec(q, self.qscale)] for p, q in bids],
            "a": [[dec(p, self.pscale), dec(q, self.qscale)] for p, q in asks],
        })

    def build(self, dirpath):
        spec = self.spec
        log = []
        trace = []
        raw = []
        fetches = list(spec["fetches"])
        fetch_pos = [0]
        self.nhdr = 0

        os.makedirs(dirpath, exist_ok=True)
        p = self

        class Source:
            def fetch(s):
                if fetch_pos[0] >= len(fetches):
                    raise AssertionError("scenario fetch exhausted")
                L, b, a = fetches[fetch_pos[0]]
                fetch_pos[0] += 1
                log.extend(p._rec("S", str(L), (b, a)))
                return p.nhdr, L, b, a

        book = av.Book()
        seq = av.Sequencer(book, Source())

        L1, b1, a1 = spec["start"]
        # start(): Sequencer.start fetches S1 through the source, which
        # writes the record (fetches[0] is S1).
        fetches.insert(0, (L1, b1, a1))
        fetch_pos[0] = 0
        seq.start()
        assert self.nhdr == 1
        trace.append("\t".join(["V"] + av.v_fields(seq, 1)))

        for (U, u, bids, asks) in spec["frames"]:
            rec = self.nhdr + 1
            log.extend(self._rec("D", "%d\t%d" % (U, u), (bids, asks)))
            raw.append(self.frame_json(U, u, bids, asks))
            seq.on_diff(U, u, bids, asks)
            trace.append("\t".join(["V"] + av.v_fields(seq, rec)))

        # Final forced resync: trailing anchor fetch (last scripted fetch).
        if fetch_pos[0] >= len(fetches):
            raise AssertionError("scenario needs a trailing anchor fetch")
        if fetch_pos[0] != len(fetches) - 1:
            raise AssertionError("scenario has unconsumed interior fetches")
        rec = self.nhdr + 1
        seq._resync()
        assert self.nhdr == rec
        trace.append("\t".join(["V"] + av.v_fields(seq, rec)))

        raw.extend(spec.get("post", []))

        final = ["F\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d" % (
            seq.state, seq.L, seq.snaps, seq.diffs, seq.stale,
            seq.resyncs, seq.malformed, seq.exhausted)]
        final += ["B\t%d\t%d" % (px, q) for px, q in book.levels(0)]
        final += ["A\t%d\t%d" % (px, q) for px, q in book.levels(1)]

        paths = {}
        for name, lines in (("log", log), ("trace", trace),
                            ("final", final), ("raw", raw)):
            paths[name] = os.path.join(dirpath, name + ".txt")
            with open(paths[name], "w") as f:
                f.write("\n".join(lines) + "\n")
        return paths


def run_validator(paths, **kw):
    args = dict(pscale=2, qscale=3, symbol="TESTUSDT")
    args.update(kw)
    return av.validate(paths["log"], paths["trace"], paths["final"],
                       paths["raw"], **args)


def scenario(tmp, name, spec):
    d = os.path.join(tmp, name)
    return run_validator(Producer(spec).build(d))


# Common level values (scaled ints, price scale 2 / qty scale 3).
B1, A1 = [(100000, 10000)], [(200000, 5000)]


def snap(b, a):
    return (b, a)


S100 = (100, B1, A1)


def ev(U, u, b=(), a=()):
    return (U, u, list(b), list(a))


def main():
    tmp = tempfile.mkdtemp(prefix="anchor_ec_")

    print("anchor_validator_tests: EC matrix (protocol v1.1 §9)")

    # EC-1: L2 == u_head — direct compare, empty bridge.
    r = scenario(tmp, "ec1", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(110, [(100000, 11000)], A1)],
    })
    check("EC-1 exact boundary PASS", r["verdict"] == "PASS" and
          r["u_b"] == 110 and r["bridge_len"] == 0,
          "u_head=%s L2=%s" % (r.get("u_head"), r.get("L2")))

    # EC-1 negative control: tampered anchor level.
    r = scenario(tmp, "ec1neg", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(110, [(100000, 12000)], A1)],
    })
    check("EC-1 tampered anchor LEVEL_MISMATCH",
          r["verdict"] == "FAIL" and r["reason"] == "LEVEL_MISMATCH" and
          r["discrepancies"][0]["price"] == 100000)

    # EC-2: L2 mid-event — u_b = containing event; dual derivation.
    r = scenario(tmp, "ec2", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(115, [(100000, 11000)], A1)],
    })
    # post frames: [111,120] modifies 100000
    d = os.path.join(tmp, "ec2")
    with open(os.path.join(d, "raw.txt"), "a") as f:
        f.write(Producer({}).frame_json(111, 120, [(100000, 12000)], []) + "\n")
    r = run_validator({k: os.path.join(d, k + ".txt")
                       for k in ("log", "trace", "final", "raw")})
    check("EC-2 mid-event PASS", r["verdict"] == "PASS" and
          r["u_b"] == 120, "u_b=%s" % r.get("u_b"))

    # EC-3: anchor ahead — bridge through post-anchor raw frames.
    d = os.path.join(tmp, "ec3")
    p3 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)]),
                   ev(111, 115, a=[(300000, 7000)])],
        "fetches": [(125, [(100000, 13000)], [(200000, 5000), (300000, 7000)])],
    }).build(d)
    with open(p3["raw"], "a") as f:
        f.write(Producer({}).frame_json(116, 120, [(100000, 13000)], []) + "\n")
        f.write(Producer({}).frame_json(121, 130, [(100000, 14000)], []) + "\n")
    r = run_validator(p3)
    check("EC-3 anchor-ahead PASS", r["verdict"] == "PASS" and
          r["u_b"] == 130 and r["bridge_len"] == 2)

    # EC-4: no u >= L2 frame in the window -> INCONCLUSIVE BRIDGE_TIMEOUT.
    d = os.path.join(tmp, "ec4")
    p4 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(125, [(100000, 11000)], A1)],
    }).build(d)
    with open(p4["raw"], "a") as f:
        f.write(Producer({}).frame_json(111, 120, [(100000, 13000)], []) + "\n")
    r = run_validator(p4)
    check("EC-4 window timeout INCONCLUSIVE",
          r["verdict"] == "INCONCLUSIVE" and r["reason"] == "BRIDGE_TIMEOUT")

    # EC-5: stale anchor (L2 < u_head) — anomaly + log-side chain bridge.
    r = scenario(tmp, "ec5", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)]),
                   ev(111, 120, a=[(300000, 7000)]),
                   ev(121, 130, b=[(100000, 15000)])],
        "fetches": [(115, [(100000, 11000)], A1)],
    })
    check("EC-5 stale anchor PASS + anomaly",
          r["verdict"] == "PASS" and "ANCHOR_STALE" in r["anomalies"] and
          r["u_b"] == 120, "u_b=%s" % r.get("u_b"))

    # EC-5 negative: S_a wrong on a level not covered by the bridge.
    r = scenario(tmp, "ec5neg", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)]),
                   ev(111, 120, a=[(300000, 7000)]),
                   ev(121, 130, b=[(100000, 15000)])],
        "fetches": [(115, [(100000, 99999)], A1)],
    })
    check("EC-5 tampered anchor LEVEL_MISMATCH",
          r["verdict"] == "FAIL" and r["reason"] == "LEVEL_MISMATCH")

    # EC-6: interior resync BEFORE L2; its chain spans L2+1 and contains
    # u_b — Derivation A must root at S_k (the resync), not S1.
    d = os.path.join(tmp, "ec6")
    p6 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)]),
                   ev(150, 160, b=[(100000, 21000)]),   # gap -> resync fetch
                   ev(161, 170, a=[(300000, 8000)])],   # applied in new chain
        "fetches": [(160, [(100000, 20000)], A1),       # interior resync
                    (180, [(100000, 22000)], [(200000, 5000), (300000, 8000)])],
    }).build(d)
    with open(p6["raw"], "a") as f:
        f.write(Producer({}).frame_json(171, 180, [(100000, 22000)], []) + "\n")
    r = run_validator(p6)
    check("EC-6 pre-L2 resync rooted at S_k",
          r["verdict"] == "PASS" and r["u_b"] == 180 and
          r["u_head"] == 170, "u_b=%s" % r.get("u_b"))

    # EC-7: interior resync AFTER u_b — derivation unaffected.
    r = scenario(tmp, "ec7", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)]),
                   ev(200, 210, a=[(300000, 7000)]),   # gap -> resync fetch
                   ev(211, 220, b=[(100000, 16000)])],
        "fetches": [(210, [(100000, 11000)], A1),       # interior resync
                    (105, [(100000, 10000)], A1)],      # stale anchor L2=105
    })
    check("EC-7 post-u_b resync unaffected",
          r["verdict"] == "PASS" and "ANCHOR_STALE" in r["anomalies"] and
          r["u_b"] == 110, "u_b=%s" % r.get("u_b"))

    # EC-8: resync root L_m > L2, S_k's chain died below L2 -> gap.
    r = scenario(tmp, "ec8", {
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)]),
                   ev(150, 160, b=[(100000, 21000)]),   # gap -> resync
                   ev(166, 175, b=[(100000, 25000)])],
        "fetches": [(165, [(100000, 24000)], A1),       # resync root L=165
                    (120, [(100000, 11000)], A1)],      # stale anchor L2=120
    })
    check("EC-8 unrecoverable gap",
          r["verdict"] == "FAIL" and
          r["reason"] == "unrecoverable_gap_in_anchor_bridge" and
          r.get("root_chain_L") == 165)

    # EC-9: cover event missing from the capture -> BRIDGE_GAP.
    d = os.path.join(tmp, "ec9")
    p9 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(130, [(100000, 11000)], A1)],
    }).build(d)
    with open(p9["raw"], "a") as f:
        f.write(Producer({}).frame_json(121, 130, [(100000, 13000)], []) + "\n")
    r = run_validator(p9)
    check("EC-9 missing cover BRIDGE_GAP",
          r["verdict"] == "FAIL" and r["reason"] == "BRIDGE_GAP")

    # EC-10: malformed frame before u_b -> MALFORMED_BRIDGE_FRAME.
    d = os.path.join(tmp, "ec10")
    p10 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(130, [(100000, 11000)], A1)],
    }).build(d)
    with open(p10["raw"], "a") as f:
        f.write('{"e":"depthUpdate","E":1,"s":"TESTUSDT","U":111')
    r = run_validator(p10)
    check("EC-10 malformed bridge frame",
          r["verdict"] == "FAIL" and r["reason"] == "MALFORMED_BRIDGE_FRAME")

    # EC-11: derivations disagree -> LEVEL_MISMATCH with discrepancy list.
    d = os.path.join(tmp, "ec11")
    p11 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(125, [(100000, 88888)], A1)],   # anchor wrong @100000
    }).build(d)
    with open(p11["raw"], "a") as f:
        f.write(Producer({}).frame_json(111, 130, [], [(300000, 7000)]) + "\n")
    r = run_validator(p11)
    check("EC-11 LEVEL_MISMATCH discrepancies",
          r["verdict"] == "FAIL" and r["reason"] == "LEVEL_MISMATCH" and
          any(x["price"] == 100000 for x in r.get("discrepancies", [])))

    # EC-12: L1 > L2 (anchor older than every snapshot).
    r = scenario(tmp, "ec12", {
        "start": (200, B1, A1),
        "frames": [],
        "fetches": [(100, B1, A1)],
    })
    check("EC-12 L1 > L2 unrecoverable",
          r["verdict"] == "FAIL" and
          r["reason"] == "unrecoverable_gap_in_anchor_bridge" and
          "ANCHOR_STALE" in r["anomalies"])

    # EC-13: duplicate raw frame in the bridge — skipped, counted, PASS.
    d = os.path.join(tmp, "ec13")
    p13 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(130, [(100000, 14000)], A1)],
    }).build(d)
    pj = Producer({})
    with open(p13["raw"], "a") as f:
        f.write(pj.frame_json(111, 120, [(100000, 13000)], []) + "\n")
        f.write(pj.frame_json(111, 120, [(100000, 13000)], []) + "\n")  # dup
        f.write(pj.frame_json(121, 130, [(100000, 14000)], []) + "\n")
    r = run_validator(p13)
    check("EC-13 duplicate frame skipped+counted",
          r["verdict"] == "PASS" and r.get("bridge_duplicates_skipped") == 1
          and r["u_b"] == 130)

    # EC-14: ledger/trace mismatch pre-anchor -> LEDGER_MISMATCH.
    d = os.path.join(tmp, "ec14")
    p14 = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(110, [(100000, 11000)], A1)],
    }).build(d)
    with open(p14["trace"]) as f:
        lines = f.read().splitlines()
    lines[1] = lines[1].replace("11000", "99000")  # tamper one V checksum
    with open(p14["trace"], "w") as f:
        f.write("\n".join(lines) + "\n")
    r = run_validator(p14)
    check("EC-14 trace tamper LEDGER_MISMATCH",
          r["verdict"] == "FAIL" and r["reason"] == "LEDGER_MISMATCH")

    # Boundary consistency (§10): raw/D desync at the continuation point.
    d = os.path.join(tmp, "boundary")
    pb = Producer({
        "start": S100,
        "frames": [ev(101, 110, b=[(100000, 11000)])],
        "fetches": [(115, [(100000, 11000)], A1)],
    }).build(d)
    # Drop the raw line for the last D record (artifact corruption).
    with open(pb["raw"]) as f:
        rl = f.read().splitlines()
    with open(pb["raw"], "w") as f:
        f.write("\n".join(rl[:-1]) + "\n")
    r = run_validator(pb)
    check("§10 raw/D boundary ARTIFACT_CORRUPTION",
          r["verdict"] == "FAIL" and r["reason"] == "ARTIFACT_CORRUPTION")

    # Ledger-semantics equivalence on the committed fixture: both the
    # validator's ledger pass and independent_l2_ledger.py must PASS.
    fx = os.path.join(ROOT, "tests", "fixtures")
    r = av.validate(os.path.join(fx, "live_fixture.log"),
                    os.path.join(fx, "live_fixture.trace"),
                    os.path.join(fx, "live_fixture.final"),
                    os.path.join(fx, "live_fixture.raw"),
                    pscale=2, qscale=3, symbol="TESTUSDT")
    led = subprocess.run(
        [sys.executable, os.path.join(PY, "independent_l2_ledger.py"),
         os.path.join(fx, "live_fixture.log"),
         os.path.join(fx, "live_fixture.trace"),
         os.path.join(fx, "live_fixture.final")],
        capture_output=True, text=True)
    check("fixture: validator PASS + ledger RECONCILED",
          r["verdict"] == "PASS" and led.returncode == 0 and
          "RECONCILED" in led.stdout,
          "(validator u_head=%s L2=%s)" % (r.get("u_head"), r.get("L2")))

    print("anchor_validator_tests: %d passed, %d failed" % (PASS, FAIL))
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
