"""AEGIS playground backend — bundled sample datasets and a synthetic
generator.

Every sample is labeled SYNTHETIC in the data itself: the playground
demonstrates real engine computation on honestly-labeled data, never
passes generated numbers off as market data.
"""

from __future__ import annotations

import io
from typing import Any

# Deterministic, small, and pedagogically dense: every demo exercises
# multiple engine behaviors (crosses, STP, gaps, resyncs, causal children).

SAMPLE_ORDERS_CSV = """seq,owner,side,type,price,lots,timestamp
1,101,buy,limit,100.10,5,2026-09-01T10:00:00Z
2,102,buy,limit,100.10,3,2026-09-01T10:00:01Z
3,103,sell,limit,100.10,4,2026-09-01T10:00:02Z
4,101,sell,limit,100.05,2,2026-09-01T10:00:03Z
5,104,buy,limit,100.15,6,2026-09-01T10:00:04Z
6,104,sell,limit,100.15,2,2026-09-01T10:00:05Z
7,105,sell,market,,7,2026-09-01T10:00:06Z
8,106,buy,ioc,100.20,10,2026-09-01T10:00:07Z
"""
# note: row 3 crosses rows 1+2 at 100.10 (partial fill + STP sibling owner
# none here); row 7 market sweeps; row 8 IOC residual cancelled.

SAMPLE_TRADES_CSV = """a,p,q,f,l,T,m,timestamp
1001,50100.5,2.0,11,12,1756720800000,false,2026-09-01T10:00:00Z
1002,50100.7,1.25,13,13,1756720801000,true,2026-09-01T10:00:01Z
1003,50101.0,0.5,14,14,1756720802000,true,2026-09-01T10:00:02Z
1004,50101.2,1.0,15,16,1756720803000,true,2026-09-01T10:00:03Z
1005,50101.5,3.0,17,17,1756720804000,false,2026-09-01T10:00:04Z
1005,50101.5,3.0,17,17,1756720804000,false,2026-09-01T10:00:04Z
1006,50102.0,1.0,18,18,1756720805000,true,2026-09-01T10:00:05Z
"""
# note: with backfill_split=[3,4) row 4 (id 1004) becomes the REST pool:
# the WS stream skips from 1003 to 1005, the sequencer detects the gap and
# recovers it from the pool; the duplicate 1005 row exercises dedup.

SAMPLE_TOB_CSV = """seq,bid_price,bid_qty,ask_price,ask_qty,timestamp
1,100.10,5.0,100.20,4.0,2026-09-01T10:00:00Z
2,100.10,4.0,100.20,4.0,2026-09-01T10:00:01Z
3,100.15,2.0,100.20,0.0,2026-09-01T10:00:02Z
4,100.15,2.0,100.25,3.0,2026-09-01T10:00:03Z
5,100.05,7.0,100.25,3.0,2026-09-01T10:00:04Z
"""
# note: row 3 ask qty 0 deletes the ask level (real M3 semantics); rows
# move the top of book around a stale-free contiguous update-id sequence.

SAMPLES = {
    "orders": {
        "filename": "sample_orders.csv",
        "csv": SAMPLE_ORDERS_CSV,
        "recommended_module": "match",
        "recommended_mapping": {
            "order_id": {"column": "seq"},
            "owner": {"column": "owner"},
            "side": {"column": "side"},
            "type": {"column": "type"},
            "price": {"column": "price"},
            "quantity": {"column": "lots"},
        },
        "note": "SYNTHETIC hand-written order stream: crosses, a market "
                "sweep and an IOC residual are all present."
    },
    "trades": {
        "filename": "sample_trades.csv",
        "csv": SAMPLE_TRADES_CSV,
        "recommended_module": "trades",
        "recommended_mapping": {
            "sequence_id": {"column": "a"},
            "price": {"column": "p"},
            "quantity": {"column": "q"},
            "first_id": {"column": "f"},
            "last_id": {"column": "l"},
            "is_buyer_maker": {"column": "m"},
            "timestamp": {"column": "timestamp"},
        },
        "recommended_config": {
            "price_scale": 10, "qty_scale": 4, "backfill_split": [3, 4],
        },
        "note": "SYNTHETIC aggTrade stream with a missing id (gap + REST "
                "backfill recovery) and an exact duplicate (dedup).",
    },
    "tob": {
        "filename": "sample_tob.csv",
        "csv": SAMPLE_TOB_CSV,
        "recommended_module": "l2",
        "recommended_mapping": {
            "update_id": {"column": "seq"},
            "bid_price": {"column": "bid_price"},
            "bid_qty": {"column": "bid_qty"},
            "ask_price": {"column": "ask_price"},
            "ask_qty": {"column": "ask_qty"},
        },
        "recommended_config": {"price_scale": 100, "qty_scale": 4},
        "note": "SYNTHETIC top-of-book feed; one row deletes the ask level "
                "with qty 0 (real M3 delete semantics).",
    },
}


def generate_synthetic(kind: str, rows: int, seed: int) -> bytes:
    """Deterministic synthetic datasets for scale demos.

    kind: orders | trades | tob. Values are plainly artificial (round
    numbers, monotone timestamps); every file carries a comment header.
    """
    rows = max(1, min(rows, 200_000))
    x = seed & 0xFFFFFFFF

    def rnd() -> int:
        nonlocal x
        x = (1103515245 * x + 12345) & 0x7FFFFFFF
        return x

    out = io.StringIO()
    if kind == "orders":
        out.write("# AEGIS synthetic dataset (seed=%d) - NOT market data\n" % seed)
        out.write("seq,owner,side,type,price,lots\n")
        px = 10000
        for i in range(1, rows + 1):
            px += (rnd() % 7) - 3
            side = "buy" if rnd() % 2 == 0 else "sell"
            owner = 100 + (rnd() % 3)
            lots = 1 + rnd() % 5
            out.write(f"{i},{owner},{side},limit,{px / 100:.2f},{lots}\n")
    elif kind == "trades":
        out.write("# AEGIS synthetic dataset (seed=%d) - NOT market data\n" % seed)
        out.write("a,p,q,f,l,T,m\n")
        a = 1000
        px = 50000
        t = 1_756_720_800_000
        for i in range(rows):
            a += 1 + (rnd() % 3)  # occasional id gaps
            px += (rnd() % 11) - 5
            q = 1 + rnd() % 4
            out.write(
                f"{a},{px / 10:.1f},{q}.0,{a},{a},{t + i * 1000},"
                f"{'true' if rnd() % 2 else 'false'}\n")
    elif kind == "tob":
        out.write("# AEGIS synthetic dataset (seed=%d) - NOT market data\n" % seed)
        out.write("seq,bid_price,bid_qty,ask_price,ask_qty\n")
        bp, ap = 10010, 10020
        for i in range(1, rows + 1):
            bp += (rnd() % 5) - 2
            ap = max(bp + 1, ap + (rnd() % 5) - 2)
            bq = 1 + rnd() % 9
            aq = 0 if rnd() % 17 == 0 else 1 + rnd() % 9  # occasional deletes
            out.write(f"{i},{bp / 100:.2f},{bq}.0,{ap / 100:.2f},{aq}.0\n")
    else:
        raise ValueError(f"unknown synthetic kind '{kind}'")
    return out.getvalue().encode()
