#!/usr/bin/env python3
"""AEGIS G4 T6 — offline replay-timing tool (CR-4 withdrawn: timing is
driver-side + this offline replay; NO timing code touches the frozen
connector or the canonical path).

Re-runs the frozen pipeline stages over a captured raw frame stream
(committed fixture and real smoke artifacts):

  * parse phase     — strict depthUpdate parse (syntax + shape + decimal
                      scaling + level validation), the same rules the
                      frozen parse_depth_message enforces;
  * sequencer phase — the frozen sequencing state machine + book apply
                      (stale drops, applies, resync attempt paths), seeded
                      from the run's first snapshot record when a log is
                      supplied.

Reports the parse vs sequencer/apply split in `timing_replay.json`, with
per-phase count/mean/median/p95/max in microseconds. All numbers are a
Python re-implementation and are labeled APPROXIMATE for live conditions
(language and allocator differ; the C++ live sample comes from the
T5 driver-side duplicate-parse wrap in sidecar.tsv `dup_parse` lines).

Usage:
  replay_timing.py <raw> [--log feed.log] [--symbol SYM]
      [--price-scale 8] [--qty-scale 8] [--out timing_replay.json]

The inputs are opened read-only; canonical artifacts are never rewritten.
"""

import argparse
import json
import sys
import time

sys.path.insert(0, __file__.rsplit("/", 1)[0])
import anchor_validator as av  # noqa: E402  (parse + Sequencer + Book)


def stats_us(samples):
    if not samples:
        return {"count": 0, "mean_us": 0.0, "median_us": 0.0,
                "p95_us": 0.0, "max_us": 0.0, "total_us": 0.0}
    xs = sorted(samples)
    n = len(xs)
    mean = sum(xs) / n
    p95 = xs[min(n - 1, int(0.95 * n))]
    return {"count": n, "mean_us": round(mean, 3),
            "median_us": round(xs[n // 2], 3), "p95_us": round(p95, 3),
            "max_us": round(xs[-1], 3), "total_us": round(sum(xs), 3)}


def first_snapshot_levels(log_path):
    """Seed levels for the sequencing phase: the log's first S record."""
    with open(log_path) as f:
        lines = [ln.rstrip("\n") for ln in f]
    head = lines[0].split("\t")
    if head[0] != "S":
        raise SystemExit("log must start with S: %r" % lines[0])
    nb, na = int(head[2]), int(head[3])
    bids, asks = [], []
    i = 1
    for _ in range(nb + na):
        t, px, q = lines[i].split("\t")
        (bids if t == "B" else asks).append((int(px), int(q)))
        i += 1
    return int(head[1]), bids, asks


def replay(raw_path, log_path=None, symbol="BTCUSDT", pscale=8, qscale=8):
    with open(raw_path) as f:
        raw_lines = [ln.rstrip("\n") for ln in f if ln.strip()]

    parse_us = []
    apply_us = []
    parsed = rejected = 0

    # Sequencing phase setup: seed from the log's first S record when
    # available, else from the first parseable frame's levels (timing-only
    # stand-in; the split remains representative of apply work).
    seed_L, seed_bids, seed_asks = None, None, None
    if log_path:
        seed_L, seed_bids, seed_asks = first_snapshot_levels(log_path)

    class Source:
        """Resync fetch: returns the seed snapshot again (bounded: the
        sequencer marks a second failed attempt exhausted — the frozen
        resync path still gets timed)."""

        def fetch(self):
            return 0, seed_L, seed_bids, seed_asks

    book = av.Book()
    seq = av.Sequencer(book, Source()) if seed_L is not None else None
    if seq is not None:
        seq.start()  # consumes the seed snapshot (start fetch)

    for ln in raw_lines:
        t0 = time.perf_counter_ns()
        frame = av.parse_raw_frame(ln, symbol, pscale, qscale)
        t1 = time.perf_counter_ns()
        parse_us.append((t1 - t0) / 1000.0)
        if frame is None:
            rejected += 1
            continue
        parsed += 1
        if seq is None:
            seed_L, seed_bids, seed_asks = frame[0], frame[2], frame[3]
            seq = av.Sequencer(book, Source())
            seq.start()
        U, u, bids, asks = frame
        seq.on_diff(U, u, bids, asks)
        t2 = time.perf_counter_ns()
        apply_us.append((t2 - t1) / 1000.0)

    p_st = stats_us(parse_us)
    a_st = stats_us(apply_us)
    total = p_st["total_us"] + a_st["total_us"]
    report = {
        "raw": raw_path,
        "symbol": symbol,
        "frames": len(raw_lines),
        "parsed": parsed,
        "rejected": rejected,
        "applied": seq.diffs if seq else 0,
        "stale_dropped": seq.stale if seq else 0,
        "resyncs": seq.resyncs if seq else 0,
        "parse_phase_us": p_st,
        "sequencer_apply_phase_us": a_st,
        "parse_fraction": round(p_st["total_us"] / total, 4) if total else 0.0,
        "apply_fraction": round(a_st["total_us"] / total, 4) if total else 0.0,
        "note": ("APPROXIMATE: Python re-implementation of the frozen "
                 "parse/sequencer stages; live C++ timings come from the "
                 "driver-side duplicate-parse sample (sidecar.tsv "
                 "dup_parse lines)."),
    }
    return report


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("raw")
    ap.add_argument("--log", default=None)
    ap.add_argument("--symbol", default="BTCUSDT")
    ap.add_argument("--price-scale", type=int, default=8)
    ap.add_argument("--qty-scale", type=int, default=8)
    ap.add_argument("--out", default="timing_replay.json")
    args = ap.parse_args(argv)

    rep = replay(args.raw, args.log, args.symbol, args.price_scale,
                 args.qty_scale)
    with open(args.out, "w") as f:
        json.dump(rep, f, indent=2)
        f.write("\n")
    print("replay_timing: %d frames (parsed %d, rejected %d) -> %s"
          % (rep["frames"], rep["parsed"], rep["rejected"], args.out))
    print("  parse   mean=%.1fus p95=%.1fus (%.1f%% of total)"
          % (rep["parse_phase_us"]["mean_us"], rep["parse_phase_us"]["p95_us"],
             100 * rep["parse_fraction"]))
    print("  apply   mean=%.1fus p95=%.1fus (%.1f%% of total)"
          % (rep["sequencer_apply_phase_us"]["mean_us"],
             rep["sequencer_apply_phase_us"]["p95_us"],
             100 * rep["apply_fraction"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
