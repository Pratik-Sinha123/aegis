#!/usr/bin/env python3
"""AEGIS G4 T6 — replay-timing tests.

Runs the offline replay over the committed fixture raw capture (with the
log as sequencing seed) and over the committed live-run evidence, then
asserts:

  * timing_replay.json exists with plausible distributions (counts match
    the raw line count, mean/median/p95/max ordered, split fractions in
    (0,1) and summing to ~1);
  * canonical artifacts are byte-identical before/after (the replay is
    read-only);
  * when the driver-side duplicate-parse sample exists in a sidecar
    (live smoke runs), its C++ per-frame parse µs distribution is
    present and the Python-vs-C++ magnitudes are reported for the
    approximate cross-check.

Usage: python3 tests/replay_timing_tests.py  (exit 0 iff all pass)
"""

import hashlib
import json
import os
import statistics
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = os.path.join(ROOT, "python")
sys.path.insert(0, PY)

import replay_timing  # noqa: E402

PASS, FAIL = 0, 0


def check(name, cond, extra=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS  %s %s" % (name, extra))
    else:
        FAIL += 1
        print("  FAIL  %s %s" % (name, extra))


def md5(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def plausible(rep, raw_path):
    with open(raw_path) as f:
        n = sum(1 for ln in f if ln.strip())
    p, a = rep["parse_phase_us"], rep["sequencer_apply_phase_us"]
    ok = (
        rep["frames"] == n
        and rep["parsed"] + rep["rejected"] == n
        and p["count"] == n and p["mean_us"] > 0
        and 0 < p["median_us"] <= p["p95_us"] <= p["max_us"]
        and a["count"] == rep["parsed"]
        and (a["count"] == 0 or a["mean_us"] > 0)
        and 0.0 < rep["parse_fraction"] < 1.0
        and abs(rep["parse_fraction"] + rep["apply_fraction"] - 1.0) < 1e-6
        and "APPROXIMATE" in rep["note"]
    )
    return ok


def main():
    fx = os.path.join(ROOT, "tests", "fixtures")
    tmp = tempfile.mkdtemp(prefix="replay_timing_")

    # --- committed fixture -------------------------------------------------
    raw = os.path.join(fx, "live_fixture.raw")
    log = os.path.join(fx, "live_fixture.log")
    h_raw, h_log = md5(raw), md5(log)
    out = os.path.join(tmp, "fixture_timing.json")
    rc = replay_timing.main([raw, "--log", log, "--symbol", "TESTUSDT",
                             "--price-scale", "2", "--qty-scale", "3",
                             "--out", out])
    with open(out) as f:
        rep = json.load(f)
    check("fixture replay plausible distributions", plausible(rep, raw),
          "(frames=%d parse_mean=%.1fus apply_mean=%.1fus)"
          % (rep["frames"], rep["parse_phase_us"]["mean_us"],
             rep["sequencer_apply_phase_us"]["mean_us"]))
    check("fixture canonical artifacts byte-identical",
          h_raw == md5(raw) and h_log == md5(log))

    # --- live-run evidence (newest committed run) -------------------------
    import glob
    runs = sorted(glob.glob(os.path.join(ROOT, "evidence",
                                         "g4-live-run-*")))
    ev = next((d for d in reversed(runs)
               if os.path.exists(os.path.join(d, "raw.jsonl"))), runs[-1])
    lraw, llog = os.path.join(ev, "raw.jsonl"), os.path.join(ev, "feed.log")
    out2 = os.path.join(tmp, "live_timing.json")
    replay_timing.main([lraw, "--log", llog, "--symbol", "BTCUSDT",
                        "--price-scale", "8", "--qty-scale", "8",
                        "--out", out2])
    with open(out2) as f:
        rep2 = json.load(f)
    check("live-run replay plausible distributions", plausible(rep2, lraw),
          "(frames=%d applied=%d stale=%d)"
          % (rep2["frames"], rep2["applied"], rep2["stale_dropped"]))

    # Cross-check sample from the driver-side duplicate-parse wrap
    # (driver_sidecar.tsv; pre-window runs have none — skip gracefully).
    side = os.path.join(ev, "driver_sidecar.tsv")
    if not os.path.exists(side):
        side = os.path.join(ev, "sidecar.tsv")
    dups = []
    if os.path.exists(side):
        with open(side) as f:
            for ln in f:
                t = ln.split("\t")
                if t[0] == "dup_parse" and t[2].strip() == "ok":
                    dups.append(float(t[1]))
    if dups:
        py_mean = rep2["parse_phase_us"]["mean_us"]
        cpp_mean = statistics.mean(dups)
        ratio = py_mean / cpp_mean if cpp_mean else 0.0
        check("driver-side dup_parse cross-check present",
              len(dups) > 0 and ratio > 0.1,
              "(c++ mean %.2fus, python mean %.2fus, ratio %.1fx)"
              % (cpp_mean, py_mean, ratio))
    else:
        print("  NOTE  live evidence run predates the driver-side wrap: "
              "dup_parse cross-check deferred to the next smoke run")

    print("replay_timing_tests: %d passed, %d failed" % (PASS, FAIL))
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
